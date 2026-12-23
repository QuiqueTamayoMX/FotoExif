#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <objidl.h>
#include <algorithm>
using std::min;
using std::max;
#include <gdiplus.h>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "exif_jpeg.h"
#include "image_ops.h"
#include "ram_optimizer.h"
#include "resource.h"
#include "settings.h"
#include "shell_integration.h"
#include "watermark_dlg.h"

namespace fotoexif {

namespace {

std::wstring utf8_to_w(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

std::string w_to_utf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}

std::string get_ctrl_utf8(HWND hwnd) {
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return "";
    std::wstring w(len + 1, L'\0');
    GetWindowTextW(hwnd, &w[0], len + 1);
    w.resize(len);
    return w_to_utf8(w);
}

void set_ctrl_utf8(HWND hwnd, const std::string& s) {
    SetWindowTextW(hwnd, utf8_to_w(s).c_str());
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool is_jpeg_ext(const std::string& ext_lower) {
    return ext_lower == ".jpg" || ext_lower == ".jpeg";
}

bool is_supported_image_ext(const std::string& ext_lower) {
    return ext_lower == ".jpg" || ext_lower == ".jpeg" ||
           ext_lower == ".png" || ext_lower == ".bmp" ||
           ext_lower == ".tif" || ext_lower == ".tiff" ||
           ext_lower == ".gif";
}

std::string get_ext_lower(const std::string& name) {
    size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return "";
    return to_lower_ascii(name.substr(dot));
}

std::string format_size_human(uint64_t bytes) {
    char buf[64];
    if (bytes < 1024) {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", bytes / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f MB", bytes / (1024.0 * 1024.0));
    }
    return buf;
}

std::wstring stars_string(int rating) {
    if (rating <= 0) return L"";
    rating = std::clamp(rating, 0, 5);
    std::wstring s;
    for (int i = 0; i < rating; ++i) s += L"\u2605";
    return s;
}

void apply_dwm_dark_titlebar(HWND hwnd, bool dark) {
    HMODULE hDwm = LoadLibraryW(L"dwmapi.dll");
    if (!hDwm) return;
    using DwmSetAttrFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    auto fn = reinterpret_cast<DwmSetAttrFn>(
        reinterpret_cast<void*>(GetProcAddress(hDwm, "DwmSetWindowAttribute")));
    if (fn) {
        BOOL val = dark ? TRUE : FALSE;
        // Try Windows 10 2004+/Win11 attr 20, fallback to Win10 1809/1903 attr 19
        if (FAILED(fn(hwnd, 20, &val, sizeof(val)))) {
            fn(hwnd, 19, &val, sizeof(val));
        }
    }
    FreeLibrary(hDwm);
}

struct FileItem {
    std::string name;
    std::string full_path;
    std::string ext_lower;
    bool is_dir = false;
    uint64_t file_size = 0;
    std::string modified_str;
    ExifData exif;
    int thumb_idx = 1;       // 0=folder, 1=placeholder, >=2 loaded photo thumbnail
    bool thumb_loaded = false;
};

constexpr int THUMB_SIZE = 112;
constexpr UINT_PTR TIMER_THUMBS = 101;

struct AppState {
    HINSTANCE hInst = nullptr;
    HWND hwnd = nullptr;
    HFONT hFont = nullptr;
    HFONT hFontBold = nullptr;
    HFONT hFontSmall = nullptr;

    // Theme & settings
    AppSettings settings;
    HBRUSH hBrushBg = nullptr;
    HBRUSH hBrushEdit = nullptr;

    // Top bar
    HWND hBtnBack = nullptr;
    HWND hBtnUp = nullptr;
    HWND hBtnBrowse = nullptr;
    HWND hEditPath = nullptr;
    HWND hEditFilter = nullptr;
    HWND hBtnRam = nullptr;
    HWND hBtnMenu = nullptr;

    // Left pane (Large Thumbnails by default; optional Details toggle)
    HWND hList = nullptr;
    HIMAGELIST hThumbList = nullptr;
    bool details_view = false;

    // Resizable 3-pane splitters
    double left_ratio = 0.31;
    double right_ratio = 0.28;
    RECT split1_rc{};
    RECT split2_rc{};
    int active_splitter = 0; // 0=none, 1=left|center, 2=center|right

    // Center pane
    HWND hBtnRotL = nullptr;
    HWND hBtnRotR = nullptr;
    HWND hBtnFlipH = nullptr;
    HWND hBtnFlipV = nullptr;
    HWND hBtnZoomOut = nullptr;
    HWND hBtnZoomFit = nullptr;
    HWND hBtnZoomIn = nullptr;
    HWND hBtnZoom100 = nullptr;
    HWND hBtnWatermark = nullptr;
    HWND hPreview = nullptr;

    // Right pane: 2-tab inspector ("Datos EXIF" | "Editar foto")
    HWND hTabRight = nullptr;
    int active_tab = 0; // 0 = EXIF, 1 = Editar foto

    // Tab 0: EXIF editor
    HWND hLblExifHdr = nullptr;
    HWND hChkAuthor = nullptr;
    HWND hEditAuthor = nullptr;
    HWND hChkTitle = nullptr;
    HWND hEditTitle = nullptr;
    HWND hChkDate = nullptr;
    HWND hEditDate = nullptr;
    HWND hChkKeywords = nullptr;
    HWND hEditKeywords = nullptr;
    HWND hChkComments = nullptr;
    HWND hEditComments = nullptr;
    HWND hChkCopyright = nullptr;
    HWND hEditCopyright = nullptr;
    HWND hChkRating = nullptr;
    HWND hComboRating = nullptr;
    HWND hBtnSaveExif = nullptr;
    HWND hBtnResetExif = nullptr;
    HWND hLblCamInfo = nullptr;

    // Tab 1: Edit photo (8 sliders + Crop + Before/After + Save)
    HWND hLblBrightTitle = nullptr;   HWND hSliderBright = nullptr;   HWND hLblBrightVal = nullptr;
    HWND hLblExpTitle = nullptr;      HWND hSliderExp = nullptr;      HWND hLblExpVal = nullptr;
    HWND hLblContrastTitle = nullptr; HWND hSliderContrast = nullptr; HWND hLblContrastVal = nullptr;
    HWND hLblHighTitle = nullptr;     HWND hSliderHigh = nullptr;     HWND hLblHighVal = nullptr;
    HWND hLblShadTitle = nullptr;     HWND hSliderShad = nullptr;     HWND hLblShadVal = nullptr;
    HWND hLblSatTitle = nullptr;      HWND hSliderSat = nullptr;      HWND hLblSatVal = nullptr;
    HWND hLblTempTitle = nullptr;     HWND hSliderTemp = nullptr;     HWND hLblTempVal = nullptr;
    HWND hLblSharpTitle = nullptr;    HWND hSliderSharp = nullptr;    HWND hLblSharpVal = nullptr;

    HWND hBtnCropMode = nullptr;
    HWND hComboCropRatio = nullptr;
    HWND hBtnCropApply = nullptr;
    HWND hBtnCropCancel = nullptr;
    HWND hBtnBeforeAfter = nullptr;
    HWND hBtnAdjReset = nullptr;
    HWND hBtnSaveCopy = nullptr;
    HWND hBtnSaveOver = nullptr;

    // Status bar
    HWND hStatus = nullptr;

    // Navigation & files
    std::string current_dir;
    std::vector<std::string> history;
    std::vector<FileItem> all_items;
    std::vector<int> visible_indices;
    int sort_col = 0;
    bool sort_asc = true;

    // Selection & preview
    std::vector<int> selected_item_indices;
    int active_photo_idx = -1;
    std::unique_ptr<Gdiplus::Bitmap> base_preview;
    std::unique_ptr<Gdiplus::Bitmap> disp_preview;
    int orig_w = 0;
    int orig_h = 0;
    int rotate_steps = 0;
    ImageAdjustments adj;
    bool show_original_hold = false;

    // Preview zoom/pan/nav
    bool fit_mode = true;
    double zoom_scale = 1.0;
    double pan_x = 0.0;
    double pan_y = 0.0;
    bool dragging = false;
    POINT drag_start{};
    double pan_start_x = 0.0;
    double pan_start_y = 0.0;
    int nav_hover = 0; // 0=none, 1=prev, 2=next
    bool nav_tracking = false;

    // Interactive crop state
    bool crop_mode = false;
    CropRect pending_crop;
    bool crop_dragging = false;
    POINT crop_anchor{};
    RECT last_img_rect{}; // image draw rect inside preview canvas

    bool updating_ui = false;
    WNDPROC orig_path_proc = nullptr;
    WNDPROC orig_ba_proc = nullptr;
};

AppState* g_app = nullptr;

void set_status(AppState* app, const std::string& msg) {
    if (app && app->hStatus) {
        SendMessageW(app->hStatus, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(utf8_to_w(msg).c_str()));
    }
}

void update_preview_bitmap(AppState* app) {
    app->disp_preview.reset();
    if (app->base_preview) {
        // When crop_mode is active, show uncropped image so user can adjust the crop box freely
        app->disp_preview.reset(create_adjusted_bitmap(
            app->base_preview.get(), app->rotate_steps, app->adj, !app->crop_mode));
    }
    if (app->hPreview) {
        InvalidateRect(app->hPreview, nullptr, FALSE);
    }
}

void reset_adjustments_ui(AppState* app) {
    app->adj = ImageAdjustments{};
    app->rotate_steps = 0;
    app->crop_mode = false;
    app->pending_crop = CropRect{};
    app->show_original_hold = false;
    app->updating_ui = true;
    for (HWND s : {app->hSliderBright, app->hSliderExp, app->hSliderContrast,
                   app->hSliderHigh, app->hSliderShad, app->hSliderSat,
                   app->hSliderTemp, app->hSliderSharp}) {
        SendMessageW(s, TBM_SETPOS, TRUE, 0);
    }
    for (HWND l : {app->hLblBrightVal, app->hLblExpVal, app->hLblContrastVal,
                   app->hLblHighVal, app->hLblShadVal, app->hLblSatVal,
                   app->hLblTempVal, app->hLblSharpVal}) {
        SetWindowTextW(l, L"0");
    }
    EnableWindow(app->hBtnCropApply, FALSE);
    EnableWindow(app->hBtnCropCancel, FALSE);
    app->updating_ui = false;
}

void sync_selection_from_listview(AppState* app);

std::vector<int> get_visible_photo_rows(const AppState* app) {
    std::vector<int> rows;
    if (!app) return rows;
    for (int r = 0; r < static_cast<int>(app->visible_indices.size()); ++r) {
        if (!app->all_items[app->visible_indices[r]].is_dir) {
            rows.push_back(r);
        }
    }
    return rows;
}

void navigate_photo(AppState* app, int delta) {
    if (!app) return;
    auto photo_rows = get_visible_photo_rows(app);
    if (photo_rows.empty()) return;

    int cur_pos = -1;
    for (int i = 0; i < static_cast<int>(photo_rows.size()); ++i) {
        if (app->visible_indices[photo_rows[i]] == app->active_photo_idx) {
            cur_pos = i;
            break;
        }
    }

    int target_pos = 0;
    if (cur_pos < 0) {
        target_pos = (delta >= 0) ? 0 : static_cast<int>(photo_rows.size()) - 1;
    } else {
        target_pos = std::clamp(cur_pos + delta, 0, static_cast<int>(photo_rows.size()) - 1);
    }

    int target_row = photo_rows[target_pos];
    ListView_SetItemState(app->hList, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemState(app->hList, target_row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(app->hList, target_row, FALSE);
    sync_selection_from_listview(app);
}

void load_active_preview(AppState* app, int item_idx) {
    app->active_photo_idx = item_idx;
    app->base_preview.reset();
    app->disp_preview.reset();
    app->orig_w = 0;
    app->orig_h = 0;
    app->fit_mode = true;
    app->zoom_scale = 1.0;
    app->pan_x = 0.0;
    app->pan_y = 0.0;
    reset_adjustments_ui(app);

    if (item_idx >= 0 && item_idx < static_cast<int>(app->all_items.size())) {
        const FileItem& item = app->all_items[item_idx];
        if (!item.is_dir) {
            app->base_preview.reset(load_bitmap_for_preview(item.full_path, 1600, app->orig_w, app->orig_h));
            update_preview_bitmap(app);
        }
    } else if (app->hPreview) {
        InvalidateRect(app->hPreview, nullptr, FALSE);
    }
}

void update_right_tab_visibility(AppState* app) {
    int show_exif = (app->active_tab == 0) ? SW_SHOW : SW_HIDE;
    int show_edit = (app->active_tab == 1) ? SW_SHOW : SW_HIDE;

    HWND exif_ctrls[] = {
        app->hLblExifHdr, app->hChkAuthor, app->hEditAuthor,
        app->hChkTitle, app->hEditTitle, app->hChkDate, app->hEditDate,
        app->hChkKeywords, app->hEditKeywords, app->hChkComments, app->hEditComments,
        app->hChkCopyright, app->hEditCopyright, app->hChkRating, app->hComboRating,
        app->hBtnSaveExif, app->hBtnResetExif, app->hLblCamInfo
    };
    for (HWND c : exif_ctrls) if (c) ShowWindow(c, show_exif);

    HWND edit_ctrls[] = {
        app->hLblBrightTitle, app->hSliderBright, app->hLblBrightVal,
        app->hLblExpTitle, app->hSliderExp, app->hLblExpVal,
        app->hLblContrastTitle, app->hSliderContrast, app->hLblContrastVal,
        app->hLblHighTitle, app->hSliderHigh, app->hLblHighVal,
        app->hLblShadTitle, app->hSliderShad, app->hLblShadVal,
        app->hLblSatTitle, app->hSliderSat, app->hLblSatVal,
        app->hLblTempTitle, app->hSliderTemp, app->hLblTempVal,
        app->hLblSharpTitle, app->hSliderSharp, app->hLblSharpVal,
        app->hBtnCropMode, app->hComboCropRatio, app->hBtnCropApply, app->hBtnCropCancel,
        app->hBtnBeforeAfter, app->hBtnAdjReset, app->hBtnSaveCopy, app->hBtnSaveOver
    };
    for (HWND c : edit_ctrls) if (c) ShowWindow(c, show_edit);
}

void populate_exif_panel(AppState* app) {
    app->updating_ui = true;

    const size_t sel_cnt = app->selected_item_indices.size();
    const bool batch = (sel_cnt > 1);
    const bool has_any = (sel_cnt >= 1);

    auto enable_all = [&](BOOL en) {
        EnableWindow(app->hEditAuthor, en);
        EnableWindow(app->hEditTitle, en);
        EnableWindow(app->hEditDate, en);
        EnableWindow(app->hEditKeywords, en);
        EnableWindow(app->hEditComments, en);
        EnableWindow(app->hEditCopyright, en);
        EnableWindow(app->hComboRating, en);
        EnableWindow(app->hBtnSaveExif, en);
        EnableWindow(app->hBtnResetExif, en);
    };

    if (!has_any) {
        SetWindowTextW(app->hLblExifHdr, L"Detalles EXIF (selecciona una foto)");
        set_ctrl_utf8(app->hEditAuthor, "");
        set_ctrl_utf8(app->hEditTitle, "");
        set_ctrl_utf8(app->hEditDate, "");
        set_ctrl_utf8(app->hEditKeywords, "");
        set_ctrl_utf8(app->hEditComments, "");
        set_ctrl_utf8(app->hEditCopyright, "");
        SendMessageW(app->hComboRating, CB_SETCURSEL, 0, 0);
        SetWindowTextW(app->hLblCamInfo, L"Selecciona una fotografía para ver y editar sus metadatos EXIF.");
        for (HWND chk : {app->hChkAuthor, app->hChkTitle, app->hChkDate, app->hChkKeywords,
                         app->hChkComments, app->hChkCopyright, app->hChkRating}) {
            SendMessageW(chk, BM_SETCHECK, BST_UNCHECKED, 0);
            EnableWindow(chk, FALSE);
        }
        enable_all(FALSE);
        app->updating_ui = false;
        return;
    }

    if (!batch) {
        const FileItem& item = app->all_items[app->selected_item_indices[0]];
        bool is_jpg = is_jpeg_ext(item.ext_lower);
        std::wstring hdr = is_jpg ? utf8_to_w(item.name)
                                  : (L"Solo lectura (no JPG) — " + utf8_to_w(item.name));
        SetWindowTextW(app->hLblExifHdr, hdr.c_str());

        set_ctrl_utf8(app->hEditAuthor, item.exif.author);
        set_ctrl_utf8(app->hEditTitle, item.exif.title);
        set_ctrl_utf8(app->hEditDate, item.exif.date_taken);
        set_ctrl_utf8(app->hEditKeywords, item.exif.keywords);
        set_ctrl_utf8(app->hEditComments, item.exif.comments);
        set_ctrl_utf8(app->hEditCopyright, item.exif.copyright);
        SendMessageW(app->hComboRating, CB_SETCURSEL, std::clamp(item.exif.rating, 0, 5), 0);

        for (HWND chk : {app->hChkAuthor, app->hChkTitle, app->hChkDate, app->hChkKeywords,
                         app->hChkComments, app->hChkCopyright, app->hChkRating}) {
            SendMessageW(chk, BM_SETCHECK, BST_CHECKED, 0);
            EnableWindow(chk, FALSE);
        }
        enable_all(is_jpg ? TRUE : FALSE);
        SetWindowTextW(app->hBtnSaveExif, L"Guardar EXIF (Ctrl+S)");

        std::ostringstream info;
        if (app->orig_w > 0 && app->orig_h > 0) {
            info << "Resolución: " << app->orig_w << " x " << app->orig_h << " px   |   ";
        }
        info << "Tamaño: " << format_size_human(item.file_size);
        if (!item.exif.camera_make.empty() || !item.exif.camera_model.empty()) {
            info << "\r\nCámara: " << item.exif.camera_make;
            if (!item.exif.camera_make.empty() && !item.exif.camera_model.empty()) info << " ";
            info << item.exif.camera_model;
        }
        std::vector<std::string> tech;
        if (!item.exif.focal_length.empty()) tech.push_back(item.exif.focal_length);
        if (!item.exif.f_number.empty()) tech.push_back(item.exif.f_number);
        if (!item.exif.exposure_time.empty()) tech.push_back(item.exif.exposure_time);
        if (!item.exif.iso.empty()) tech.push_back(item.exif.iso);
        if (!tech.empty()) {
            info << "\r\nAjustes: ";
            for (size_t i = 0; i < tech.size(); ++i) {
                if (i) info << "  ·  ";
                info << tech[i];
            }
        }
        set_ctrl_utf8(app->hLblCamInfo, info.str());
    } else {
        int jpg_count = 0;
        for (int idx : app->selected_item_indices) {
            if (is_jpeg_ext(app->all_items[idx].ext_lower)) ++jpg_count;
        }
        std::wstring hdr = L"Edición en lote: " + std::to_wstring(sel_cnt) + L" fotos (" +
                           std::to_wstring(jpg_count) + L" JPG)";
        SetWindowTextW(app->hLblExifHdr, hdr.c_str());

        const ExifData& first = app->all_items[app->selected_item_indices[0]].exif;
        auto common_str = [&](auto getter) -> std::string {
            std::string v = getter(first);
            for (size_t i = 1; i < sel_cnt; ++i) {
                if (getter(app->all_items[app->selected_item_indices[i]].exif) != v) return "";
            }
            return v;
        };

        set_ctrl_utf8(app->hEditAuthor, common_str([](const ExifData& e) { return e.author; }));
        set_ctrl_utf8(app->hEditTitle, common_str([](const ExifData& e) { return e.title; }));
        set_ctrl_utf8(app->hEditDate, common_str([](const ExifData& e) { return e.date_taken; }));
        set_ctrl_utf8(app->hEditKeywords, common_str([](const ExifData& e) { return e.keywords; }));
        set_ctrl_utf8(app->hEditComments, common_str([](const ExifData& e) { return e.comments; }));
        set_ctrl_utf8(app->hEditCopyright, common_str([](const ExifData& e) { return e.copyright; }));

        int common_rating = first.rating;
        for (size_t i = 1; i < sel_cnt; ++i) {
            if (app->all_items[app->selected_item_indices[i]].exif.rating != common_rating) {
                common_rating = 0;
                break;
            }
        }
        SendMessageW(app->hComboRating, CB_SETCURSEL, std::clamp(common_rating, 0, 5), 0);

        for (HWND chk : {app->hChkAuthor, app->hChkTitle, app->hChkDate, app->hChkKeywords,
                         app->hChkComments, app->hChkCopyright, app->hChkRating}) {
            SendMessageW(chk, BM_SETCHECK, BST_UNCHECKED, 0);
            EnableWindow(chk, jpg_count > 0 ? TRUE : FALSE);
        }
        enable_all(jpg_count > 0 ? TRUE : FALSE);
        std::wstring btnTxt = L"Aplicar a " + std::to_wstring(jpg_count) + L" JPG(s)";
        SetWindowTextW(app->hBtnSaveExif, btnTxt.c_str());

        SetWindowTextW(app->hLblCamInfo,
                       L"Modo en lote: marca la casilla de cada campo a modificar (se marca sola al escribir).");
    }

    app->updating_ui = false;
}

void reset_thumbnail_imagelist(AppState* app) {
    if (!app || !app->hList) return;
    KillTimer(app->hwnd, TIMER_THUMBS);

    HIMAGELIST old = app->hThumbList;
    app->hThumbList = ImageList_Create(THUMB_SIZE, THUMB_SIZE, ILC_COLOR32, 32, 32);
    if (app->hThumbList) {
        HBITMAP hFolder = create_folder_thumbnail_hbitmap(THUMB_SIZE, app->settings.dark_mode);
        if (hFolder) { ImageList_Add(app->hThumbList, hFolder, nullptr); DeleteObject(hFolder); }
        HBITMAP hPlace = create_placeholder_thumbnail_hbitmap(THUMB_SIZE, app->settings.dark_mode);
        if (hPlace) { ImageList_Add(app->hThumbList, hPlace, nullptr); DeleteObject(hPlace); }
    }
    ListView_SetImageList(app->hList, app->hThumbList, LVSIL_NORMAL);
    if (old) ImageList_Destroy(old);

    for (auto& it : app->all_items) {
        it.thumb_idx = it.is_dir ? 0 : 1;
        it.thumb_loaded = it.is_dir;
    }
}

void pump_thumbnails_step(AppState* app) {
    if (!app || !app->hThumbList || !app->hList || app->details_view) {
        if (app && app->hwnd) KillTimer(app->hwnd, TIMER_THUMBS);
        return;
    }

    const int n = static_cast<int>(app->visible_indices.size());
    if (n == 0) {
        KillTimer(app->hwnd, TIMER_THUMBS);
        return;
    }

    // Prioritize items currently visible in the ListView viewport
    int top = std::max(0, ListView_GetTopIndex(app->hList));
    int loaded_this_tick = 0;
    constexpr int MAX_PER_TICK = 3;

    auto try_load_row = [&](int row) {
        if (loaded_this_tick >= MAX_PER_TICK) return;
        int idx = app->visible_indices[row];
        FileItem& item = app->all_items[idx];
        if (item.is_dir || item.thumb_loaded) return;

        item.thumb_loaded = true;
        HBITMAP hbm = create_thumbnail_hbitmap(item.full_path, THUMB_SIZE, app->settings.dark_mode);
        if (hbm) {
            int img_idx = ImageList_Add(app->hThumbList, hbm, nullptr);
            DeleteObject(hbm);
            if (img_idx >= 0) {
                item.thumb_idx = img_idx;
                LVITEMW lvi{};
                lvi.mask = LVIF_IMAGE;
                lvi.iItem = row;
                lvi.iImage = img_idx;
                ListView_SetItem(app->hList, &lvi);
            }
        }
        ++loaded_this_tick;
    };

    for (int r = top; r < n && loaded_this_tick < MAX_PER_TICK; ++r) try_load_row(r);
    for (int r = 0; r < top && loaded_this_tick < MAX_PER_TICK; ++r) try_load_row(r);

    if (loaded_this_tick == 0) {
        KillTimer(app->hwnd, TIMER_THUMBS);
    }
}

void apply_listview_mode(AppState* app) {
    if (!app || !app->hList) return;
    LONG_PTR style = GetWindowLongPtrW(app->hList, GWL_STYLE);
    style &= ~LVS_TYPEMASK;
    style |= app->details_view ? LVS_REPORT : LVS_ICON;
    SetWindowLongPtrW(app->hList, GWL_STYLE, style);
    if (!app->details_view) {
        ListView_SetIconSpacing(app->hList, THUMB_SIZE + 26, THUMB_SIZE + 44);
        SetTimer(app->hwnd, TIMER_THUMBS, 25, nullptr);
    } else {
        KillTimer(app->hwnd, TIMER_THUMBS);
    }
    InvalidateRect(app->hList, nullptr, TRUE);
}

void refresh_listview_row(AppState* app, int lv_row, const FileItem& item) {
    std::wstring wname = (item.is_dir && app->details_view)
        ? (L"[Carpeta] " + utf8_to_w(item.name))
        : utf8_to_w(item.name);
    std::wstring wauthor = item.is_dir ? L"" : utf8_to_w(item.exif.author);
    std::wstring wdate = item.is_dir ? utf8_to_w(item.modified_str)
                                     : utf8_to_w(item.exif.date_taken.empty() ? item.modified_str : item.exif.date_taken);
    std::wstring wrating = item.is_dir ? L"" : stars_string(item.exif.rating);
    std::wstring wsize = item.is_dir ? L"" : utf8_to_w(format_size_human(item.file_size));

    ListView_SetItemText(app->hList, lv_row, 0, const_cast<LPWSTR>(wname.c_str()));
    ListView_SetItemText(app->hList, lv_row, 1, const_cast<LPWSTR>(wauthor.c_str()));
    ListView_SetItemText(app->hList, lv_row, 2, const_cast<LPWSTR>(wdate.c_str()));
    ListView_SetItemText(app->hList, lv_row, 3, const_cast<LPWSTR>(wrating.c_str()));
    ListView_SetItemText(app->hList, lv_row, 4, const_cast<LPWSTR>(wsize.c_str()));
}

void populate_listview(AppState* app) {
    std::string filter = to_lower_ascii(get_ctrl_utf8(app->hEditFilter));

    app->visible_indices.clear();
    for (int i = 0; i < static_cast<int>(app->all_items.size()); ++i) {
        const FileItem& it = app->all_items[i];
        if (!filter.empty()) {
            std::string hay = to_lower_ascii(it.name + " " + it.exif.author + " " + it.exif.keywords + " " + it.exif.title);
            if (hay.find(filter) == std::string::npos) continue;
        }
        app->visible_indices.push_back(i);
    }

    int col = app->sort_col;
    bool asc = app->sort_asc;
    std::sort(app->visible_indices.begin(), app->visible_indices.end(), [&](int a, int b) {
        const FileItem& ia = app->all_items[a];
        const FileItem& ib = app->all_items[b];
        if (ia.is_dir != ib.is_dir) return ia.is_dir > ib.is_dir;
        int cmp = 0;
        switch (col) {
            case 0: cmp = to_lower_ascii(ia.name).compare(to_lower_ascii(ib.name)); break;
            case 1: cmp = to_lower_ascii(ia.exif.author).compare(to_lower_ascii(ib.exif.author)); break;
            case 2: {
                const std::string& da = ia.exif.date_taken.empty() ? ia.modified_str : ia.exif.date_taken;
                const std::string& db = ib.exif.date_taken.empty() ? ib.modified_str : ib.exif.date_taken;
                cmp = da.compare(db);
                break;
            }
            case 3: cmp = (ia.exif.rating < ib.exif.rating) ? -1 : (ia.exif.rating > ib.exif.rating ? 1 : 0); break;
            case 4: cmp = (ia.file_size < ib.file_size) ? -1 : (ia.file_size > ib.file_size ? 1 : 0); break;
        }
        if (cmp == 0) cmp = to_lower_ascii(ia.name).compare(to_lower_ascii(ib.name));
        return asc ? (cmp < 0) : (cmp > 0);
    });

    SendMessageW(app->hList, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(app->hList);

    for (int row = 0; row < static_cast<int>(app->visible_indices.size()); ++row) {
        const FileItem& item = app->all_items[app->visible_indices[row]];
        std::wstring wname = (item.is_dir && app->details_view)
            ? (L"[Carpeta] " + utf8_to_w(item.name))
            : utf8_to_w(item.name);
        LVITEMW lvi{};
        lvi.mask = LVIF_TEXT | LVIF_PARAM | LVIF_IMAGE;
        lvi.iItem = row;
        lvi.pszText = const_cast<LPWSTR>(wname.c_str());
        lvi.lParam = app->visible_indices[row];
        lvi.iImage = item.thumb_idx;
        ListView_InsertItem(app->hList, &lvi);
        refresh_listview_row(app, row, item);
    }

    SendMessageW(app->hList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(app->hList, nullptr, TRUE);

    if (!app->details_view && app->hwnd) {
        SetTimer(app->hwnd, TIMER_THUMBS, 25, nullptr);
    }
}

void sync_selection_from_listview(AppState* app) {
    app->selected_item_indices.clear();
    int i = -1;
    while ((i = ListView_GetNextItem(app->hList, i, LVNI_SELECTED)) != -1) {
        if (i >= 0 && i < static_cast<int>(app->visible_indices.size())) {
            int idx = app->visible_indices[i];
            if (!app->all_items[idx].is_dir) {
                app->selected_item_indices.push_back(idx);
            }
        }
    }

    int primary = app->selected_item_indices.empty() ? -1 : app->selected_item_indices[0];
    if (primary != app->active_photo_idx) {
        load_active_preview(app, primary);
    }
    populate_exif_panel(app);

    if (app->selected_item_indices.empty()) {
        set_status(app, "Carpeta: " + app->current_dir + " — " + std::to_string(app->visible_indices.size()) + " elementos");
    } else if (app->selected_item_indices.size() == 1) {
        const FileItem& it = app->all_items[app->selected_item_indices[0]];
        set_status(app, it.name + "  (" + format_size_human(it.file_size) + ")");
    } else {
        set_status(app, std::to_string(app->selected_item_indices.size()) + " fotos seleccionadas (modo en lote)");
    }
}

void load_directory(AppState* app, const std::string& dir_utf8, bool push_history = true,
                    const std::string& select_filename = "") {
    std::string clean_dir = dir_utf8;
    while (clean_dir.size() > 3 && (clean_dir.back() == '\\' || clean_dir.back() == '/')) {
        clean_dir.pop_back();
    }

    std::wstring wdir = utf8_to_w(clean_dir);
    DWORD attr = GetFileAttributesW(wdir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        set_status(app, "No se encontró la carpeta: " + clean_dir);
        return;
    }

    if (push_history && !app->current_dir.empty() && app->current_dir != clean_dir) {
        app->history.push_back(app->current_dir);
    }
    app->current_dir = clean_dir;
    app->settings.last_dir = clean_dir;
    set_ctrl_utf8(app->hEditPath, clean_dir);

    app->all_items.clear();
    app->selected_item_indices.clear();
    app->active_photo_idx = -1;
    load_active_preview(app, -1);

    std::wstring pattern = wdir;
    if (!pattern.empty() && pattern.back() != L'\\') pattern += L'\\';
    pattern += L'*';

    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    int photo_count = 0;

    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) continue;

            FileItem item;
            item.name = w_to_utf8(fd.cFileName);
            item.is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            item.full_path = clean_dir;
            if (!item.full_path.empty() && item.full_path.back() != '\\') item.full_path += '\\';
            item.full_path += item.name;

            if (!item.is_dir) {
                item.ext_lower = get_ext_lower(item.name);
                if (!is_supported_image_ext(item.ext_lower)) continue;
                item.file_size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                ++photo_count;
            }

            FILETIME lft{};
            SYSTEMTIME st{};
            FileTimeToLocalFileTime(&fd.ftLastWriteTime, &lft);
            FileTimeToSystemTime(&lft, &st);
            char dtbuf[32];
            std::snprintf(dtbuf, sizeof(dtbuf), "%04d:%02d:%02d %02d:%02d:%02d",
                          st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
            item.modified_str = dtbuf;

            if (!item.is_dir && is_jpeg_ext(item.ext_lower)) {
                read_exif_from_file(item.full_path, item.exif);
            }

            app->all_items.push_back(std::move(item));
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    reset_thumbnail_imagelist(app);
    populate_listview(app);

    int target_row = -1;
    for (int row = 0; row < static_cast<int>(app->visible_indices.size()); ++row) {
        const FileItem& it = app->all_items[app->visible_indices[row]];
        if (!select_filename.empty()) {
            if (to_lower_ascii(it.name) == to_lower_ascii(select_filename)) {
                target_row = row;
                break;
            }
        } else if (!it.is_dir && target_row < 0) {
            target_row = row;
            break;
        }
    }

    if (target_row >= 0) {
        ListView_SetItemState(app->hList, target_row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(app->hList, target_row, FALSE);
    }
    sync_selection_from_listview(app);
    set_status(app, "Cargada: " + clean_dir + " — " + std::to_string(photo_count) + " fotos");
}

void save_exif_changes(AppState* app) {
    if (app->selected_item_indices.empty()) return;

    const bool batch = (app->selected_item_indices.size() > 1);
    ExifPatch patch;

    auto is_checked = [&](HWND chk) {
        return !batch || (SendMessageW(chk, BM_GETCHECK, 0, 0) == BST_CHECKED);
    };

    if (is_checked(app->hChkAuthor))     patch.author     = get_ctrl_utf8(app->hEditAuthor);
    if (is_checked(app->hChkTitle))      patch.title      = get_ctrl_utf8(app->hEditTitle);
    if (is_checked(app->hChkDate))       patch.date_taken = get_ctrl_utf8(app->hEditDate);
    if (is_checked(app->hChkKeywords))   patch.keywords   = get_ctrl_utf8(app->hEditKeywords);
    if (is_checked(app->hChkComments))   patch.comments   = get_ctrl_utf8(app->hEditComments);
    if (is_checked(app->hChkCopyright))  patch.copyright  = get_ctrl_utf8(app->hEditCopyright);
    if (is_checked(app->hChkRating)) {
        int sel = static_cast<int>(SendMessageW(app->hComboRating, CB_GETCURSEL, 0, 0));
        if (sel >= 0 && sel <= 5) patch.rating = sel;
    }

    if (batch && !patch.author && !patch.title && !patch.date_taken &&
        !patch.keywords && !patch.comments && !patch.copyright && !patch.rating) {
        MessageBoxW(app->hwnd, L"Marca al menos una casilla de campo para aplicar en lote.", L"FotoExif", MB_ICONINFORMATION | MB_OK);
        return;
    }

    int ok = 0, fail = 0;
    std::string last_err;
    for (int idx : app->selected_item_indices) {
        FileItem& item = app->all_items[idx];
        if (!is_jpeg_ext(item.ext_lower)) continue;
        std::string err;
        if (patch_jpeg_exif_file(item.full_path, patch, err)) {
            ++ok;
            read_exif_from_file(item.full_path, item.exif);
            for (int row = 0; row < static_cast<int>(app->visible_indices.size()); ++row) {
                if (app->visible_indices[row] == idx) {
                    refresh_listview_row(app, row, item);
                    break;
                }
            }
        } else {
            ++fail;
            last_err = err;
        }
    }

    populate_exif_panel(app);
    if (fail == 0) {
        set_status(app, "EXIF guardado sin pérdida en " + std::to_string(ok) + " foto(s).");
    } else {
        std::string msg = "Guardado en " + std::to_string(ok) + " foto(s), error en " + std::to_string(fail) + ": " + last_err;
        set_status(app, msg);
        MessageBoxW(app->hwnd, utf8_to_w(msg).c_str(), L"FotoExif", MB_ICONWARNING | MB_OK);
    }
}

void save_image_adjustments(AppState* app, bool overwrite) {
    if (app->active_photo_idx < 0 || app->active_photo_idx >= static_cast<int>(app->all_items.size())) return;
    if (app->adj.is_identity() && (app->rotate_steps % 4) == 0) {
        set_status(app, "No hay cambios de edición para guardar.");
        return;
    }

    const FileItem& item = app->all_items[app->active_photo_idx];
    std::string dst_path = item.full_path;

    if (overwrite) {
        int res = MessageBoxW(
            app->hwnd,
            L"¿Sobrescribir la fotografía original con los ajustes aplicados?\n\n(Los metadatos EXIF se conservarán intactos).",
            L"Confirmar sobrescritura",
            MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2);
        if (res != IDYES) return;
    } else {
        size_t dot = item.full_path.find_last_of('.');
        std::string stem = (dot == std::string::npos) ? item.full_path : item.full_path.substr(0, dot);
        dst_path = stem + "_editada.jpg";
        int suffix = 2;
        while (GetFileAttributesW(utf8_to_w(dst_path).c_str()) != INVALID_FILE_ATTRIBUTES) {
            dst_path = stem + "_editada_" + std::to_string(suffix++) + ".jpg";
        }
    }

    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    std::string err;
    bool ok = save_edited_image_file(item.full_path, dst_path, app->rotate_steps, app->adj, 92, err);
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));

    if (!ok) {
        MessageBoxW(app->hwnd, utf8_to_w("Error al guardar imagen: " + err).c_str(), L"FotoExif", MB_ICONERROR | MB_OK);
        return;
    }

    size_t slash = dst_path.find_last_of("\\/");
    std::string saved_name = (slash == std::string::npos) ? dst_path : dst_path.substr(slash + 1);
    load_directory(app, app->current_dir, false, saved_name);
    set_status(app, "Imagen guardada con EXIF preservado: " + saved_name);
}

void open_folder_picker(AppState* app) {
    std::string picked;
    IFileOpenDialog* pDlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg)))) {
        DWORD opts = 0;
        pDlg->GetOptions(&opts);
        pDlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        pDlg->SetTitle(L"Seleccionar carpeta de fotografías");
        if (SUCCEEDED(pDlg->Show(app->hwnd))) {
            IShellItem* pItem = nullptr;
            if (SUCCEEDED(pDlg->GetResult(&pItem))) {
                PWSTR pszPath = nullptr;
                if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszPath))) {
                    picked = w_to_utf8(pszPath);
                    CoTaskMemFree(pszPath);
                }
                pItem->Release();
            }
        }
        pDlg->Release();
    } else {
        BROWSEINFOW bi{};
        bi.hwndOwner = app->hwnd;
        bi.lpszTitle = L"Seleccionar carpeta de fotografías";
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
        if (pidl) {
            wchar_t path[MAX_PATH]{};
            if (SHGetPathFromIDListW(pidl, path)) picked = w_to_utf8(path);
            CoTaskMemFree(pidl);
        }
    }

    if (!picked.empty()) {
        load_directory(app, picked, true);
    }
}

void open_batch_watermark(AppState* app) {
    WatermarkDialogParams params;
    std::string default_author;

    if (!app->selected_item_indices.empty()) {
        for (int idx : app->selected_item_indices) {
            params.photo_paths_utf8.push_back(app->all_items[idx].full_path);
            if (default_author.empty() && !app->all_items[idx].exif.author.empty()) {
                default_author = app->all_items[idx].exif.author;
            }
        }
    } else {
        for (int idx : app->visible_indices) {
            if (!app->all_items[idx].is_dir) {
                params.photo_paths_utf8.push_back(app->all_items[idx].full_path);
                if (default_author.empty() && !app->all_items[idx].exif.author.empty()) {
                    default_author = app->all_items[idx].exif.author;
                }
            }
        }
    }

    if (params.photo_paths_utf8.empty()) {
        MessageBoxW(app->hwnd, L"No hay fotografías en esta carpeta para aplicar marca de agua.", L"FotoExif", MB_ICONINFORMATION | MB_OK);
        return;
    }

    if (!app->settings.watermark_text.empty()) {
        params.text = app->settings.watermark_text;
    } else {
        params.text = default_author.empty() ? "© Mi Fotografía" : ("© " + default_author);
    }
    params.position = app->settings.watermark_pos;
    params.size_preset = app->settings.watermark_size;
    params.opacity_percent = app->settings.watermark_opacity;
    params.color = app->settings.watermark_color;
    params.overwrite_originals = app->settings.watermark_overwrite;
    params.dark_mode = app->settings.dark_mode;

    std::string summary;
    int done = show_batch_watermark_dialog(app->hwnd, app->hInst, app->hFont, params, summary);
    if (done > 0) {
        app->settings.watermark_text = params.text;
        app->settings.watermark_pos = params.position;
        app->settings.watermark_size = params.size_preset;
        app->settings.watermark_opacity = params.opacity_percent;
        app->settings.watermark_color = params.color;
        app->settings.watermark_overwrite = params.overwrite_originals;
        save_settings(app->settings);

        load_directory(app, app->current_dir, false);
        set_status(app, summary);
    }
}

void rebuild_fonts_and_theme(AppState* app);
void layout_controls(AppState* app, int W, int H);

void show_options_menu(AppState* app) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    AppendMenuW(hMenu, MF_STRING | (app->settings.dark_mode ? MF_CHECKED : 0),
                IDM_THEME_DARK, L"Modo oscuro");
    AppendMenuW(hMenu, MF_STRING | (app->settings.large_font ? MF_CHECKED : 0),
                IDM_LARGE_FONT, L"Letra grande");
    AppendMenuW(hMenu, MF_STRING | (app->details_view ? MF_CHECKED : 0),
                IDM_VIEW_DETAILS, L"Vista en lista Detalles (en lugar de miniaturas)");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_WATERMARK, L"Marca de agua en bloque...");
    AppendMenuW(hMenu, MF_STRING, IDM_RAM_MANAGER, L"Liberar RAM y cerrar apps pesadas...");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING | (is_shell_integrated() ? MF_CHECKED : 0),
                IDM_SHELL_INTEGRATE, L"Agregar \"Abrir con FotoExif\" al clic derecho de Windows");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_ABOUT, L"Acerca de FotoExif...");

    RECT r{};
    GetWindowRect(app->hBtnMenu, &r);
    TrackPopupMenu(hMenu, TPM_RIGHTALIGN | TPM_TOPALIGN, r.right, r.bottom, 0, app->hwnd, nullptr);
    DestroyMenu(hMenu);
}

static void get_nav_button_rects(int w, int h, RECT& left_rc, RECT& right_rc) {
    const int btn_w = 34;
    const int btn_h = 62;
    const int margin = 8;
    int top = std::max(8, (h - btn_h) / 2);
    left_rc  = {margin, top, margin + btn_w, top + btn_h};
    right_rc = {w - margin - btn_w, top, w - margin, top + btn_h};
}

static void draw_round_rect(Gdiplus::Graphics& g, const RECT& r, float radius,
                            const Gdiplus::Color& fill, const Gdiplus::Color& border) {
    Gdiplus::GraphicsPath path;
    float x = static_cast<float>(r.left);
    float y = static_cast<float>(r.top);
    float w = static_cast<float>(r.right - r.left);
    float h = static_cast<float>(r.bottom - r.top);
    float d = radius * 2.0f;
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
    Gdiplus::SolidBrush br(fill);
    Gdiplus::Pen pen(border, 1.0f);
    g.FillPath(&br, &path);
    g.DrawPath(&pen, &path);
}

static double get_selected_crop_ratio(AppState* app) {
    int idx = static_cast<int>(SendMessageW(app->hComboCropRatio, CB_GETCURSEL, 0, 0));
    switch (idx) {
        case 1: return 4.0 / 3.0;
        case 2: return 16.0 / 9.0;
        case 3: return 1.0;
        default: return 0.0; // Free
    }
}

LRESULT CALLBACK PreviewWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    AppState* app = g_app;
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            int w = rc.right - rc.left;
            int h = rc.bottom - rc.top;
            if (w <= 0 || h <= 0) {
                EndPaint(hwnd, &ps);
                return 0;
            }

            HDC memDC = CreateCompatibleDC(hdc);
            HBITMAP memBmp = CreateCompatibleBitmap(hdc, w, h);
            HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

            COLORREF bgCol = (app && app->settings.dark_mode) ? RGB(24, 24, 26) : RGB(36, 36, 38);
            HBRUSH bgBrush = CreateSolidBrush(bgCol);
            FillRect(memDC, &rc, bgBrush);
            DeleteObject(bgBrush);

            Gdiplus::Bitmap* bmp = nullptr;
            if (app) {
                bmp = app->show_original_hold ? app->base_preview.get() : app->disp_preview.get();
            }

            if (app && bmp) {
                Gdiplus::Graphics g(memDC);
                g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBilinear);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

                double bw = static_cast<double>(bmp->GetWidth());
                double bh = static_cast<double>(bmp->GetHeight());
                double fit_scale = std::min((w - 16.0) / bw, (h - 16.0) / bh);
                if (fit_scale <= 0.01) fit_scale = 0.01;
                double scale = (app->fit_mode || app->crop_mode) ? fit_scale : app->zoom_scale;

                double dw = bw * scale;
                double dh = bh * scale;
                double dx = (w - dw) * 0.5 + (app->crop_mode ? 0.0 : app->pan_x);
                double dy = (h - dh) * 0.5 + (app->crop_mode ? 0.0 : app->pan_y);

                app->last_img_rect = {
                    static_cast<LONG>(std::round(dx)),
                    static_cast<LONG>(std::round(dy)),
                    static_cast<LONG>(std::round(dx + dw)),
                    static_cast<LONG>(std::round(dy + dh))
                };

                g.DrawImage(bmp,
                            static_cast<Gdiplus::REAL>(dx),
                            static_cast<Gdiplus::REAL>(dy),
                            static_cast<Gdiplus::REAL>(dw),
                            static_cast<Gdiplus::REAL>(dh));

                // Interactive Crop Overlay
                if (app->crop_mode) {
                    float cx1 = static_cast<float>(dx + app->pending_crop.x * dw);
                    float cy1 = static_cast<float>(dy + app->pending_crop.y * dh);
                    float cw  = static_cast<float>(app->pending_crop.w * dw);
                    float ch  = static_cast<float>(app->pending_crop.h * dh);
                    float cx2 = cx1 + cw;
                    float cy2 = cy1 + ch;

                    // Darken outside crop box
                    Gdiplus::SolidBrush dimBr(Gdiplus::Color(140, 0, 0, 0));
                    g.FillRectangle(&dimBr, static_cast<float>(dx), static_cast<float>(dy),
                                    static_cast<float>(dw), std::max(0.0f, cy1 - static_cast<float>(dy)));
                    g.FillRectangle(&dimBr, static_cast<float>(dx), cy2,
                                    static_cast<float>(dw), std::max(0.0f, static_cast<float>(dy + dh) - cy2));
                    g.FillRectangle(&dimBr, static_cast<float>(dx), cy1,
                                    std::max(0.0f, cx1 - static_cast<float>(dx)), ch);
                    g.FillRectangle(&dimBr, cx2, cy1,
                                    std::max(0.0f, static_cast<float>(dx + dw) - cx2), ch);

                    // Rule of thirds + border
                    Gdiplus::Pen gridPen(Gdiplus::Color(120, 255, 255, 255), 1.0f);
                    g.DrawLine(&gridPen, cx1 + cw / 3.0f, cy1, cx1 + cw / 3.0f, cy2);
                    g.DrawLine(&gridPen, cx1 + 2.0f * cw / 3.0f, cy1, cx1 + 2.0f * cw / 3.0f, cy2);
                    g.DrawLine(&gridPen, cx1, cy1 + ch / 3.0f, cx2, cy1 + ch / 3.0f);
                    g.DrawLine(&gridPen, cx1, cy1 + 2.0f * ch / 3.0f, cx2, cy1 + 2.0f * ch / 3.0f);

                    Gdiplus::Pen borderPen(Gdiplus::Color(255, 0, 210, 200), 2.0f);
                    g.DrawRectangle(&borderPen, cx1, cy1, cw, ch);
                } else {
                    // Draw lateral Anterior / Siguiente buttons
                    auto photo_rows = get_visible_photo_rows(app);
                    if (photo_rows.size() > 1) {
                        int cur_pos = -1;
                        for (int i = 0; i < static_cast<int>(photo_rows.size()); ++i) {
                            if (app->visible_indices[photo_rows[i]] == app->active_photo_idx) {
                                cur_pos = i;
                                break;
                            }
                        }
                        bool has_prev = (cur_pos > 0);
                        bool has_next = (cur_pos >= 0 && cur_pos + 1 < static_cast<int>(photo_rows.size()));

                        RECT lrc, rrc;
                        get_nav_button_rects(w, h, lrc, rrc);

                        auto draw_nav = [&](const RECT& br, bool is_right, bool enabled, bool hovered) {
                            BYTE bg_a = !enabled ? 70 : (hovered ? 215 : 135);
                            BYTE fg_a = !enabled ? 95 : (hovered ? 255 : 220);
                            draw_round_rect(g, br, 6.0f,
                                            Gdiplus::Color(bg_a, 42, 42, 42),
                                            Gdiplus::Color(hovered ? 160 : 80, 255, 255, 255));
                            float cx = (br.left + br.right) * 0.5f;
                            float cy = (br.top + br.bottom) * 0.5f;
                            Gdiplus::PointF tri[3];
                            if (is_right) {
                                tri[0] = {cx - 4.0f, cy - 8.0f};
                                tri[1] = {cx + 6.0f, cy};
                                tri[2] = {cx - 4.0f, cy + 8.0f};
                            } else {
                                tri[0] = {cx + 4.0f, cy - 8.0f};
                                tri[1] = {cx - 6.0f, cy};
                                tri[2] = {cx + 4.0f, cy + 8.0f};
                            }
                            Gdiplus::SolidBrush triBr(Gdiplus::Color(fg_a, 240, 240, 240));
                            g.FillPolygon(&triBr, tri, 3);

                            if (hovered && enabled) {
                                const wchar_t* tip = is_right ? L"Siguiente" : L"Anterior";
                                RECT tip_rc = is_right
                                    ? RECT{br.left - 86, br.bottom - 28, br.left - 6, br.bottom + 2}
                                    : RECT{br.right + 6, br.bottom - 28, br.right + 82, br.bottom + 2};
                                draw_round_rect(g, tip_rc, 5.0f,
                                                Gdiplus::Color(235, 36, 36, 36),
                                                Gdiplus::Color(110, 255, 255, 255));
                                SetBkMode(memDC, TRANSPARENT);
                                SetTextColor(memDC, RGB(245, 245, 245));
                                HGDIOBJ oldF = SelectObject(memDC, app->hFontSmall);
                                DrawTextW(memDC, tip, -1, &tip_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                                SelectObject(memDC, oldF);
                            }
                        };

                        draw_nav(lrc, false, has_prev, app->nav_hover == 1);
                        draw_nav(rrc, true,  has_next, app->nav_hover == 2);
                    }
                }

                // ORIGINAL badge when holding Before/After
                if (app->show_original_hold) {
                    RECT brc{12, 12, 118, 38};
                    draw_round_rect(g, brc, 5.0f, Gdiplus::Color(210, 0, 150, 136), Gdiplus::Color(200, 255, 255, 255));
                    SetBkMode(memDC, TRANSPARENT);
                    SetTextColor(memDC, RGB(255, 255, 255));
                    HGDIOBJ oldF = SelectObject(memDC, app->hFontSmall);
                    DrawTextW(memDC, L"ORIGINAL", -1, &brc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    SelectObject(memDC, oldF);
                }

                // Zoom / Crop hint badge in bottom-right
                int pct = static_cast<int>(std::round(scale * 100.0));
                std::wstring badge = app->crop_mode
                    ? L"Arrastra para recortar"
                    : (app->fit_mode ? (L"Ajustar (" + std::to_wstring(pct) + L"%)") : (std::to_wstring(pct) + L"%"));
                SetBkMode(memDC, TRANSPARENT);
                SetTextColor(memDC, RGB(210, 210, 210));
                HGDIOBJ oldF = SelectObject(memDC, app->hFontSmall);
                RECT tr{w - 170, h - 24, w - 8, h - 4};
                DrawTextW(memDC, badge.c_str(), -1, &tr, DT_RIGHT | DT_SINGLELINE);
                SelectObject(memDC, oldF);
            } else {
                SetBkMode(memDC, TRANSPARENT);
                SetTextColor(memDC, RGB(170, 170, 170));
                HGDIOBJ oldF = SelectObject(memDC, app ? app->hFont : GetStockObject(DEFAULT_GUI_FONT));
                DrawTextW(memDC, L"Selecciona una fotografía para ver la vista previa", -1, &rc,
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                SelectObject(memDC, oldF);
            }

            BitBlt(hdc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
            SelectObject(memDC, oldBmp);
            DeleteObject(memBmp);
            DeleteDC(memDC);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            if (app && app->disp_preview && !app->crop_mode) {
                int delta = GET_WHEEL_DELTA_WPARAM(wp);
                if (app->fit_mode) {
                    RECT rc;
                    GetClientRect(hwnd, &rc);
                    double bw = static_cast<double>(app->disp_preview->GetWidth());
                    double bh = static_cast<double>(app->disp_preview->GetHeight());
                    app->zoom_scale = std::min((rc.right - 16.0) / bw, (rc.bottom - 16.0) / bh);
                    app->fit_mode = false;
                }
                double factor = (delta > 0) ? 1.18 : (1.0 / 1.18);
                app->zoom_scale = std::clamp(app->zoom_scale * factor, 0.1, 6.0);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            if (app && app->disp_preview && !app->crop_mode) {
                RECT rc, lrc, rrc;
                GetClientRect(hwnd, &rc);
                get_nav_button_rects(rc.right - rc.left, rc.bottom - rc.top, lrc, rrc);
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (PtInRect(&lrc, pt)) { navigate_photo(app, -1); return 0; }
                if (PtInRect(&rrc, pt)) { navigate_photo(app, +1); return 0; }

                app->fit_mode = !app->fit_mode;
                app->zoom_scale = 1.0;
                app->pan_x = 0.0;
                app->pan_y = 0.0;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (app && app->disp_preview) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (app->crop_mode) {
                    app->crop_dragging = true;
                    app->crop_anchor = pt;
                    SetCapture(hwnd);
                    return 0;
                }
                RECT rc, lrc, rrc;
                GetClientRect(hwnd, &rc);
                get_nav_button_rects(rc.right - rc.left, rc.bottom - rc.top, lrc, rrc);
                if (PtInRect(&lrc, pt)) { navigate_photo(app, -1); return 0; }
                if (PtInRect(&rrc, pt)) { navigate_photo(app, +1); return 0; }

                if (!app->fit_mode) {
                    app->dragging = true;
                    app->drag_start = pt;
                    app->pan_start_x = app->pan_x;
                    app->pan_start_y = app->pan_y;
                    SetCapture(hwnd);
                }
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!app) return 0;
            int x = GET_X_LPARAM(lp);
            int y = GET_Y_LPARAM(lp);
            if (app->crop_mode && app->crop_dragging) {
                const RECT& ir = app->last_img_rect;
                double iw = std::max(1.0, static_cast<double>(ir.right - ir.left));
                double ih = std::max(1.0, static_cast<double>(ir.bottom - ir.top));
                double x0 = std::clamp<double>(app->crop_anchor.x, ir.left, ir.right);
                double y0 = std::clamp<double>(app->crop_anchor.y, ir.top, ir.bottom);
                double x1 = std::clamp<double>(x, ir.left, ir.right);
                double y1 = std::clamp<double>(y, ir.top, ir.bottom);

                double ratio = get_selected_crop_ratio(app);
                if (ratio > 0.0) {
                    double dx = x1 - x0;
                    double dy = y1 - y0;
                    double adx = std::abs(dx);
                    double ady = std::abs(dy);
                    if (adx / ratio > ady) {
                        ady = adx / ratio;
                    } else {
                        adx = ady * ratio;
                    }
                    x1 = std::clamp<double>(x0 + (dx >= 0 ? adx : -adx), ir.left, ir.right);
                    y1 = std::clamp<double>(y0 + (dy >= 0 ? ady : -ady), ir.top, ir.bottom);
                }

                double lx = std::min(x0, x1);
                double ty = std::min(y0, y1);
                double rw = std::max(10.0, std::abs(x1 - x0));
                double rh = std::max(10.0, std::abs(y1 - y0));

                app->pending_crop.x = static_cast<float>(std::clamp((lx - ir.left) / iw, 0.0, 0.95));
                app->pending_crop.y = static_cast<float>(std::clamp((ty - ir.top) / ih, 0.0, 0.95));
                app->pending_crop.w = static_cast<float>(std::clamp(rw / iw, 0.05, 1.0 - app->pending_crop.x));
                app->pending_crop.h = static_cast<float>(std::clamp(rh / ih, 0.05, 1.0 - app->pending_crop.y));
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (app->dragging) {
                app->pan_x = app->pan_start_x + (x - app->drag_start.x);
                app->pan_y = app->pan_start_y + (y - app->drag_start.y);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (!app->crop_mode) {
                if (!app->nav_tracking) {
                    TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                    TrackMouseEvent(&tme);
                    app->nav_tracking = true;
                }
                RECT rc, lrc, rrc;
                GetClientRect(hwnd, &rc);
                get_nav_button_rects(rc.right - rc.left, rc.bottom - rc.top, lrc, rrc);
                POINT pt{x, y};
                int new_hover = 0;
                if (PtInRect(&lrc, pt)) new_hover = 1;
                else if (PtInRect(&rrc, pt)) new_hover = 2;
                if (new_hover != app->nav_hover) {
                    app->nav_hover = new_hover;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        case WM_SETCURSOR: {
            if (app && LOWORD(lp) == HTCLIENT) {
                if (app->crop_mode) {
                    SetCursor(LoadCursorW(nullptr, IDC_CROSS));
                    return TRUE;
                }
                if (app->nav_hover != 0) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
            break;
        }
        case WM_MOUSELEAVE: {
            if (app) {
                app->nav_tracking = false;
                if (app->nav_hover != 0) {
                    app->nav_hover = 0;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (app && app->crop_dragging) {
                app->crop_dragging = false;
                ReleaseCapture();
            }
            if (app && app->dragging) {
                app->dragging = false;
                ReleaseCapture();
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK PathEditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN && g_app) {
        load_directory(g_app, get_ctrl_utf8(hwnd), true);
        return 0;
    }
    return CallWindowProcW(g_app->orig_path_proc, hwnd, msg, wp, lp);
}

// Hold-to-compare Before/After button subclass
LRESULT CALLBACK BeforeAfterBtnProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_app) {
        if (msg == WM_LBUTTONDOWN) {
            g_app->show_original_hold = true;
            InvalidateRect(g_app->hPreview, nullptr, FALSE);
        } else if (msg == WM_LBUTTONUP || msg == WM_CAPTURECHANGED) {
            if (g_app->show_original_hold) {
                g_app->show_original_hold = false;
                InvalidateRect(g_app->hPreview, nullptr, FALSE);
            }
        }
    }
    return CallWindowProcW(g_app->orig_ba_proc, hwnd, msg, wp, lp);
}

static void place_ctrl(HWND h, int x, int y, int w, int ht) {
    if (!h) return;
    SetWindowPos(h, nullptr, x, y, std::max(1, w), std::max(1, ht),
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
}

void layout_controls(AppState* app, int W, int H) {
    if (W < 400 || H < 300) return;

    const bool big = app->settings.large_font;
    const int pad = 8;
    const int split_w = 8;
    const int top_h = big ? 34 : 30;
    const int status_h = 24;
    SendMessageW(app->hStatus, WM_SIZE, 0, 0);

    // Top navigation bar (minimalist, strictly non-overlapping)
    int x = pad;
    place_ctrl(app->hBtnBack, x, pad, 34, top_h); x += 38;
    place_ctrl(app->hBtnUp, x, pad, 34, top_h); x += 38;
    int browse_w = big ? 114 : 98;
    place_ctrl(app->hBtnBrowse, x, pad, browse_w, top_h); x += browse_w + 6;

    int menu_w = big ? 104 : 88;
    int ram_w = big ? 110 : 94;
    int filter_w = (W >= 1050) ? 175 : 135;
    int right_edge = W - pad;
    place_ctrl(app->hBtnMenu, right_edge - menu_w, pad, menu_w, top_h);
    right_edge -= (menu_w + 6);
    place_ctrl(app->hBtnRam, right_edge - ram_w, pad, ram_w, top_h);
    right_edge -= (ram_w + 6);
    place_ctrl(app->hEditFilter, right_edge - filter_w, pad + 2, filter_w, top_h - 4);
    right_edge -= (filter_w + 6);

    int path_w = std::max(100, right_edge - x);
    place_ctrl(app->hEditPath, x, pad + 2, path_w, top_h - 4);

    // Resizable 3-pane body with 2 draggable splitters
    int body_y = pad + top_h + pad;
    int body_h = std::max(240, H - body_y - status_h - pad);

    int avail_w = std::max(600, W - pad * 2 - split_w * 2);
    int min_left = 180;
    int min_center = 260;
    int min_right = big ? 310 : 280;

    int left_w = static_cast<int>(std::round(avail_w * app->left_ratio));
    int right_w = static_cast<int>(std::round(avail_w * app->right_ratio));
    left_w = std::clamp(left_w, min_left, std::max(min_left, avail_w - min_center - min_right));
    right_w = std::clamp(right_w, min_right, std::max(min_right, avail_w - left_w - min_center));
    int center_w = std::max(min_center, avail_w - left_w - right_w);

    int left_x = pad;
    app->split1_rc = {left_x + left_w, body_y, left_x + left_w + split_w, body_y + body_h};
    int center_x = app->split1_rc.right;
    app->split2_rc = {center_x + center_w, body_y, center_x + center_w + split_w, body_y + body_h};
    int right_x = app->split2_rc.right;

    // Left pane: Large Thumbnails / Details ListView
    place_ctrl(app->hList, left_x, body_y, left_w, body_h);
    if (!app->details_view) {
        ListView_Arrange(app->hList, LVA_DEFAULT);
    }

    // Center pane: responsive 1-row or 2-row toolbar (NEVER clips or overlaps!)
    const int ptool_h = big ? 32 : 28;
    const int gap = 4;
    int toolbar_total_h = ptool_h;

    if (center_w >= 560) {
        // Spacious 1-row layout using proportional widths summing exactly to center_w
        int weights[9] = {70, 70, 68, 68, 30, 62, 30, 48, 110};
        int sum_w = 0;
        for (int wv : weights) sum_w += wv;
        int usable = center_w - gap * 8;
        HWND btns[9] = {
            app->hBtnRotL, app->hBtnRotR, app->hBtnFlipH, app->hBtnFlipV,
            app->hBtnZoomOut, app->hBtnZoomFit, app->hBtnZoomIn, app->hBtnZoom100,
            app->hBtnWatermark
        };
        int cx = center_x;
        for (int i = 0; i < 9; ++i) {
            int bw = (i == 8) ? (center_x + center_w - cx) : std::max(24, usable * weights[i] / sum_w);
            place_ctrl(btns[i], cx, body_y, bw, ptool_h);
            cx += bw + gap;
        }
    } else {
        // Clean 2-row layout when center pane is narrower
        toolbar_total_h = ptool_h * 2 + gap;
        // Row 1: Rotar -90, Rotar +90, Voltear H, Voltear V
        int r1_w = (center_w - gap * 3) / 4;
        place_ctrl(app->hBtnRotL,  center_x,                  body_y, r1_w, ptool_h);
        place_ctrl(app->hBtnRotR,  center_x + (r1_w + gap),   body_y, r1_w, ptool_h);
        place_ctrl(app->hBtnFlipH, center_x + (r1_w + gap)*2, body_y, r1_w, ptool_h);
        place_ctrl(app->hBtnFlipV, center_x + (r1_w + gap)*3, body_y, center_w - (r1_w + gap)*3, ptool_h);

        // Row 2: -, Ajustar, +, 100%, Marca de agua
        int r2y = body_y + ptool_h + gap;
        int w2[5] = {32, 66, 32, 50, 118};
        int s2 = 32 + 66 + 32 + 50 + 118;
        int u2 = center_w - gap * 4;
        HWND b2[5] = {app->hBtnZoomOut, app->hBtnZoomFit, app->hBtnZoomIn, app->hBtnZoom100, app->hBtnWatermark};
        int cx = center_x;
        for (int i = 0; i < 5; ++i) {
            int bw = (i == 4) ? (center_x + center_w - cx) : std::max(24, u2 * w2[i] / s2);
            place_ctrl(b2[i], cx, r2y, bw, ptool_h);
            cx += bw + gap;
        }
    }

    int prev_y = body_y + toolbar_total_h + 6;
    int prev_h = std::max(140, body_h - toolbar_total_h - 6);
    place_ctrl(app->hPreview, center_x, prev_y, center_w, prev_h);

    // Right pane: Tab control + inner content area
    place_ctrl(app->hTabRight, right_x, body_y, right_w, body_h);
    RECT tabRc{right_x, body_y, right_x + right_w, body_y + body_h};
    TabCtrl_AdjustRect(app->hTabRight, FALSE, &tabRc);

    int ix = tabRc.left + 8;
    int iw = std::max<int>(180, static_cast<int>(tabRc.right - tabRc.left) - 16);
    int iy = tabRc.top + 6;
    int bottom_y = tabRc.bottom - 8;

    // --- Tab 0: EXIF layout ---
    int ry = iy;
    int row_edit_h = big ? 28 : 24;
    int chk_h = big ? 22 : 19;
    MoveWindow(app->hLblExifHdr, ix, ry, iw, chk_h + 2, TRUE); ry += chk_h + 6;

    auto place_field = [&](HWND chk, HWND edit, int eh) {
        MoveWindow(chk, ix, ry, iw, chk_h, TRUE); ry += chk_h + 1;
        MoveWindow(edit, ix, ry, iw, eh, TRUE); ry += eh + 6;
    };

    place_field(app->hChkAuthor, app->hEditAuthor, row_edit_h);
    place_field(app->hChkTitle, app->hEditTitle, row_edit_h);
    place_field(app->hChkDate, app->hEditDate, row_edit_h);
    place_field(app->hChkKeywords, app->hEditKeywords, row_edit_h);
    place_field(app->hChkComments, app->hEditComments, big ? 58 : 52);
    place_field(app->hChkCopyright, app->hEditCopyright, row_edit_h);

    MoveWindow(app->hChkRating, ix, ry, iw, chk_h, TRUE); ry += chk_h + 1;
    MoveWindow(app->hComboRating, ix, ry, iw, 160, TRUE); ry += row_edit_h + 10;

    int save_w = iw * 64 / 100;
    int btn_h = big ? 34 : 30;
    MoveWindow(app->hBtnSaveExif, ix, ry, save_w, btn_h, TRUE);
    MoveWindow(app->hBtnResetExif, ix + save_w + 6, ry, iw - save_w - 6, btn_h, TRUE);
    ry += btn_h + 8;

    int info_h = std::max(48, bottom_y - ry);
    MoveWindow(app->hLblCamInfo, ix, ry, iw, info_h, TRUE);

    // --- Tab 1: Edit photo layout (8 sliders + Crop + Before/After + Save) ---
    int ey = iy + 2;
    int lbl_w = big ? 98 : 82;
    int val_w = 34;
    int sld_w = std::max(60, iw - lbl_w - val_w - 4);
    int sld_step = big ? 34 : 30;

    auto place_sld = [&](HWND lbl, HWND sld, HWND val) {
        MoveWindow(lbl, ix, ey + 4, lbl_w, 22, TRUE);
        MoveWindow(sld, ix + lbl_w, ey, sld_w, 26, TRUE);
        MoveWindow(val, ix + lbl_w + sld_w + 2, ey + 4, val_w, 22, TRUE);
        ey += sld_step;
    };

    place_sld(app->hLblBrightTitle,   app->hSliderBright,   app->hLblBrightVal);
    place_sld(app->hLblExpTitle,      app->hSliderExp,      app->hLblExpVal);
    place_sld(app->hLblContrastTitle, app->hSliderContrast, app->hLblContrastVal);
    place_sld(app->hLblHighTitle,     app->hSliderHigh,     app->hLblHighVal);
    place_sld(app->hLblShadTitle,     app->hSliderShad,     app->hLblShadVal);
    place_sld(app->hLblSatTitle,      app->hSliderSat,      app->hLblSatVal);
    place_sld(app->hLblTempTitle,     app->hSliderTemp,     app->hLblTempVal);
    place_sld(app->hLblSharpTitle,    app->hSliderSharp,    app->hLblSharpVal);

    ey += 6;
    // Crop controls row 1: toggle + aspect ratio
    int half_w = (iw - 6) / 2;
    MoveWindow(app->hBtnCropMode, ix, ey, half_w, btn_h, TRUE);
    MoveWindow(app->hComboCropRatio, ix + half_w + 6, ey + 2, iw - half_w - 6, 140, TRUE);
    ey += btn_h + 6;
    // Crop controls row 2: Apply / Cancel
    MoveWindow(app->hBtnCropApply, ix, ey, half_w, btn_h - 2, TRUE);
    MoveWindow(app->hBtnCropCancel, ix + half_w + 6, ey, iw - half_w - 6, btn_h - 2, TRUE);
    ey += btn_h + 8;

    // Before/After hold button
    MoveWindow(app->hBtnBeforeAfter, ix, ey, iw, btn_h, TRUE);
    ey += btn_h + 8;

    // Reset + Save Copy + Overwrite
    int b3 = (iw - 12) / 3;
    MoveWindow(app->hBtnAdjReset, ix, ey, b3, btn_h, TRUE);
    MoveWindow(app->hBtnSaveCopy, ix + b3 + 6, ey, b3, btn_h, TRUE);
    MoveWindow(app->hBtnSaveOver, ix + (b3 + 6) * 2, ey, iw - (b3 + 6) * 2, btn_h, TRUE);
}

void apply_font_to_children(HWND parent, HFONT font) {
    EnumChildWindows(parent, [](HWND child, LPARAM lp) -> BOOL {
        SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(lp), TRUE);
        return TRUE;
    }, reinterpret_cast<LPARAM>(font));
}

void rebuild_fonts_and_theme(AppState* app) {
    if (app->hFont) DeleteObject(app->hFont);
    if (app->hFontBold) DeleteObject(app->hFontBold);
    if (app->hFontSmall) DeleteObject(app->hFontSmall);

    int main_px  = app->settings.large_font ? -17 : -14;
    int small_px = app->settings.large_font ? -14 : -12;

    app->hFont = CreateFontW(main_px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    app->hFontBold = CreateFontW(main_px, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    app->hFontSmall = CreateFontW(small_px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    if (app->hBrushBg) DeleteObject(app->hBrushBg);
    if (app->hBrushEdit) DeleteObject(app->hBrushEdit);
    if (app->settings.dark_mode) {
        app->hBrushBg   = CreateSolidBrush(RGB(32, 32, 35));
        app->hBrushEdit = CreateSolidBrush(RGB(44, 44, 48));
    } else {
        app->hBrushBg   = CreateSolidBrush(GetSysColor(COLOR_BTNFACE));
        app->hBrushEdit = CreateSolidBrush(RGB(255, 255, 255));
    }

    if (app->hwnd) {
        apply_dwm_dark_titlebar(app->hwnd, app->settings.dark_mode);
        apply_font_to_children(app->hwnd, app->hFont);
        if (app->hLblExifHdr) SendMessageW(app->hLblExifHdr, WM_SETFONT, reinterpret_cast<WPARAM>(app->hFontBold), TRUE);
        if (app->hBtnSaveExif) SendMessageW(app->hBtnSaveExif, WM_SETFONT, reinterpret_cast<WPARAM>(app->hFontBold), TRUE);
        if (app->hLblCamInfo) SendMessageW(app->hLblCamInfo, WM_SETFONT, reinterpret_cast<WPARAM>(app->hFontSmall), TRUE);

        if (app->hList) {
            if (app->settings.dark_mode) {
                ListView_SetBkColor(app->hList, RGB(30, 30, 34));
                ListView_SetTextBkColor(app->hList, RGB(30, 30, 34));
                ListView_SetTextColor(app->hList, RGB(235, 235, 235));
            } else {
                ListView_SetBkColor(app->hList, RGB(255, 255, 255));
                ListView_SetTextBkColor(app->hList, RGB(255, 255, 255));
                ListView_SetTextColor(app->hList, RGB(20, 20, 20));
            }
        }

        RECT rc{};
        GetClientRect(app->hwnd, &rc);
        layout_controls(app, rc.right - rc.left, rc.bottom - rc.top);
        RedrawWindow(app->hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
}

void create_all_controls(AppState* app) {
    auto mk = [&](DWORD ex, const wchar_t* cls, const wchar_t* txt, DWORD style, int id, HFONT font = nullptr) -> HWND {
        HWND c = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style,
                                 0, 0, 10, 10, app->hwnd,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), app->hInst, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : app->hFont), TRUE);
        return c;
    };

    // Top bar (100% crisp Segoe UI labels, zero missing Unicode glyphs)
    app->hBtnBack    = mk(0, L"BUTTON", L"<", BS_PUSHBUTTON, IDC_BTN_BACK);
    app->hBtnUp      = mk(0, L"BUTTON", L"^", BS_PUSHBUTTON, IDC_BTN_UP);
    app->hBtnBrowse  = mk(0, L"BUTTON", L"Carpeta...", BS_PUSHBUTTON, IDC_BTN_BROWSE);
    app->hEditPath   = mk(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL, IDC_EDIT_PATH);
    app->hEditFilter = mk(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL, IDC_EDIT_FILTER);
    app->hBtnRam     = mk(0, L"BUTTON", L"Liberar RAM", BS_PUSHBUTTON, IDC_BTN_RAM);
    app->hBtnMenu    = mk(0, L"BUTTON", L"Opciones", BS_PUSHBUTTON, IDC_BTN_MENU);
    SendMessageW(app->hEditFilter, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(L"Filtrar nombre o autor..."));

    app->orig_path_proc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(app->hEditPath, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(PathEditProc)));

    // Left pane: Large Thumbnail Icons by default (toggleable to Details in Opciones)
    app->hList = mk(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                    LVS_ICON | LVS_AUTOARRANGE | LVS_SHOWSELALWAYS, IDC_LIST_FILES);
    ListView_SetExtendedListViewStyle(app->hList, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetIconSpacing(app->hList, THUMB_SIZE + 26, THUMB_SIZE + 44);

    struct ColDef { const wchar_t* title; int width; int fmt; };
    const ColDef cols[] = {
        {L"Nombre",        165, LVCFMT_LEFT},
        {L"Autor",         115, LVCFMT_LEFT},
        {L"Fecha captura", 125, LVCFMT_LEFT},
        {L"Calif.",         58, LVCFMT_CENTER},
        {L"Tamaño",         72, LVCFMT_RIGHT},
    };
    for (int i = 0; i < 5; ++i) {
        LVCOLUMNW lvc{};
        lvc.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        lvc.pszText = const_cast<LPWSTR>(cols[i].title);
        lvc.cx = cols[i].width;
        lvc.fmt = cols[i].fmt;
        ListView_InsertColumn(app->hList, i, &lvc);
    }

    // Center pane: Preview toolbar (100% crisp Segoe UI labels, zero clipping)
    app->hBtnRotL      = mk(0, L"BUTTON", L"Rotar -90", BS_PUSHBUTTON, IDC_BTN_ROT_LEFT);
    app->hBtnRotR      = mk(0, L"BUTTON", L"Rotar +90", BS_PUSHBUTTON, IDC_BTN_ROT_RIGHT);
    app->hBtnFlipH     = mk(0, L"BUTTON", L"Voltear H", BS_PUSHBUTTON, IDC_BTN_FLIP_H);
    app->hBtnFlipV     = mk(0, L"BUTTON", L"Voltear V", BS_PUSHBUTTON, IDC_BTN_FLIP_V);
    app->hBtnZoomOut   = mk(0, L"BUTTON", L"-", BS_PUSHBUTTON, IDC_BTN_ZOOM_OUT);
    app->hBtnZoomFit   = mk(0, L"BUTTON", L"Ajustar", BS_PUSHBUTTON, IDC_BTN_ZOOM_FIT);
    app->hBtnZoomIn    = mk(0, L"BUTTON", L"+", BS_PUSHBUTTON, IDC_BTN_ZOOM_IN);
    app->hBtnZoom100   = mk(0, L"BUTTON", L"100%", BS_PUSHBUTTON, IDC_BTN_ZOOM_100);
    app->hBtnWatermark = mk(0, L"BUTTON", L"Marca de agua", BS_PUSHBUTTON, IDC_BTN_WATERMARK);

    WNDCLASSEXW pwc{};
    pwc.cbSize = sizeof(pwc);
    pwc.style = CS_DBLCLKS;
    pwc.lpfnWndProc = PreviewWndProc;
    pwc.hInstance = app->hInst;
    pwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    pwc.lpszClassName = L"FotoExifPreviewCanvas";
    RegisterClassExW(&pwc);

    app->hPreview = CreateWindowExW(WS_EX_CLIENTEDGE, L"FotoExifPreviewCanvas", L"",
                                    WS_CHILD | WS_VISIBLE, 0, 0, 10, 10,
                                    app->hwnd, nullptr, app->hInst, nullptr);

    // Right pane: 2-tab control
    app->hTabRight = mk(0, WC_TABCONTROLW, L"", WS_CLIPSIBLINGS, IDC_TAB_RIGHT);
    TCITEMW tci{};
    tci.mask = TCIF_TEXT;
    tci.pszText = const_cast<LPWSTR>(L"Datos EXIF");
    TabCtrl_InsertItem(app->hTabRight, 0, &tci);
    tci.pszText = const_cast<LPWSTR>(L"Editar foto");
    TabCtrl_InsertItem(app->hTabRight, 1, &tci);

    // Tab 0: EXIF editor
    app->hLblExifHdr    = mk(0, L"STATIC", L"Detalles EXIF", SS_PATHELLIPSIS, IDC_LBL_EXIF_HDR, app->hFontBold);
    app->hChkAuthor     = mk(0, L"BUTTON", L"Autor:", BS_AUTOCHECKBOX, IDC_CHK_AUTHOR);
    app->hEditAuthor    = mk(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, IDC_EDIT_AUTHOR);
    app->hChkTitle      = mk(0, L"BUTTON", L"Título:", BS_AUTOCHECKBOX, IDC_CHK_TITLE);
    app->hEditTitle     = mk(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, IDC_EDIT_TITLE);
    app->hChkDate       = mk(0, L"BUTTON", L"Fecha captura (AAAA:MM:DD HH:MM:SS):", BS_AUTOCHECKBOX, IDC_CHK_DATE);
    app->hEditDate      = mk(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, IDC_EDIT_DATE);
    app->hChkKeywords   = mk(0, L"BUTTON", L"Etiquetas (separadas por ;):", BS_AUTOCHECKBOX, IDC_CHK_KEYWORDS);
    app->hEditKeywords  = mk(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, IDC_EDIT_KEYWORDS);
    app->hChkComments   = mk(0, L"BUTTON", L"Comentarios:", BS_AUTOCHECKBOX, IDC_CHK_COMMENTS);
    app->hEditComments  = mk(WS_EX_CLIENTEDGE, L"EDIT", L"",
                             ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP, IDC_EDIT_COMMENTS);
    app->hChkCopyright  = mk(0, L"BUTTON", L"Copyright:", BS_AUTOCHECKBOX, IDC_CHK_COPYRIGHT);
    app->hEditCopyright = mk(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, IDC_EDIT_COPYRIGHT);
    app->hChkRating     = mk(0, L"BUTTON", L"Calificación:", BS_AUTOCHECKBOX, IDC_CHK_RATING);
    app->hComboRating   = mk(0, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, IDC_COMBO_RATING);

    const wchar_t* ratings[] = {
        L"Sin calificar",
        L"\u2605 (1 estrella)",
        L"\u2605\u2605 (2 estrellas)",
        L"\u2605\u2605\u2605 (3 estrellas)",
        L"\u2605\u2605\u2605\u2605 (4 estrellas)",
        L"\u2605\u2605\u2605\u2605\u2605 (5 estrellas)"
    };
    for (const wchar_t* r : ratings) {
        SendMessageW(app->hComboRating, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(r));
    }
    SendMessageW(app->hComboRating, CB_SETCURSEL, 0, 0);

    app->hBtnSaveExif  = mk(0, L"BUTTON", L"Guardar EXIF (Ctrl+S)", BS_DEFPUSHBUTTON | WS_TABSTOP, IDC_BTN_SAVE_EXIF, app->hFontBold);
    app->hBtnResetExif = mk(0, L"BUTTON", L"Descartar", BS_PUSHBUTTON | WS_TABSTOP, IDC_BTN_RESET_EXIF);
    app->hLblCamInfo   = mk(WS_EX_STATICEDGE, L"STATIC", L"", SS_LEFT, IDC_LBL_CAMERA_INFO, app->hFontSmall);

    // Tab 1: Edit photo controls (8 sliders + Crop + Before/After + Save)
    auto mk_slider = [&](int id, int min_v, int max_v) -> HWND {
        HWND s = mk(0, TRACKBAR_CLASSW, L"", TBS_NOTICKS, id);
        SendMessageW(s, TBM_SETRANGEMIN, FALSE, min_v);
        SendMessageW(s, TBM_SETRANGEMAX, TRUE, max_v);
        SendMessageW(s, TBM_SETPOS, TRUE, 0);
        return s;
    };

    app->hLblBrightTitle   = mk(0, L"STATIC", L"Brillo:", 0, 0);
    app->hSliderBright     = mk_slider(IDC_SLIDER_BRIGHT, -100, 100);
    app->hLblBrightVal     = mk(0, L"STATIC", L"0", SS_RIGHT, IDC_LBL_BRIGHT);

    app->hLblExpTitle      = mk(0, L"STATIC", L"Exposición:", 0, 0);
    app->hSliderExp        = mk_slider(IDC_SLIDER_EXPOSURE, -100, 100);
    app->hLblExpVal        = mk(0, L"STATIC", L"0", SS_RIGHT, IDC_LBL_EXPOSURE);

    app->hLblContrastTitle = mk(0, L"STATIC", L"Contraste:", 0, 0);
    app->hSliderContrast   = mk_slider(IDC_SLIDER_CONTRAST, -100, 100);
    app->hLblContrastVal   = mk(0, L"STATIC", L"0", SS_RIGHT, IDC_LBL_CONTRAST);

    app->hLblHighTitle     = mk(0, L"STATIC", L"Luces:", 0, 0);
    app->hSliderHigh       = mk_slider(IDC_SLIDER_HIGHLIGHTS, -100, 100);
    app->hLblHighVal       = mk(0, L"STATIC", L"0", SS_RIGHT, IDC_LBL_HIGHLIGHTS);

    app->hLblShadTitle     = mk(0, L"STATIC", L"Sombras:", 0, 0);
    app->hSliderShad       = mk_slider(IDC_SLIDER_SHADOWS, -100, 100);
    app->hLblShadVal       = mk(0, L"STATIC", L"0", SS_RIGHT, IDC_LBL_SHADOWS);

    app->hLblSatTitle      = mk(0, L"STATIC", L"Saturación:", 0, 0);
    app->hSliderSat        = mk_slider(IDC_SLIDER_SAT, -100, 100);
    app->hLblSatVal        = mk(0, L"STATIC", L"0", SS_RIGHT, IDC_LBL_SAT);

    app->hLblTempTitle     = mk(0, L"STATIC", L"Temperatura:", 0, 0);
    app->hSliderTemp       = mk_slider(IDC_SLIDER_TEMP, -100, 100);
    app->hLblTempVal       = mk(0, L"STATIC", L"0", SS_RIGHT, IDC_LBL_TEMP);

    app->hLblSharpTitle    = mk(0, L"STATIC", L"Nitidez:", 0, 0);
    app->hSliderSharp      = mk_slider(IDC_SLIDER_SHARPEN, 0, 100);
    app->hLblSharpVal      = mk(0, L"STATIC", L"0", SS_RIGHT, IDC_LBL_SHARPEN);

    app->hBtnCropMode    = mk(0, L"BUTTON", L"Recortar...", BS_PUSHBUTTON, IDC_BTN_CROP_MODE);
    app->hComboCropRatio = mk(0, L"COMBOBOX", L"", CBS_DROPDOWNLIST, IDC_COMBO_CROP_RATIO);
    SendMessageW(app->hComboCropRatio, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Proporción: Libre"));
    SendMessageW(app->hComboCropRatio, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Proporción: 4:3"));
    SendMessageW(app->hComboCropRatio, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Proporción: 16:9"));
    SendMessageW(app->hComboCropRatio, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Proporción: 1:1"));
    SendMessageW(app->hComboCropRatio, CB_SETCURSEL, 0, 0);

    app->hBtnCropApply  = mk(0, L"BUTTON", L"Aplicar recorte", BS_PUSHBUTTON, IDC_BTN_CROP_APPLY);
    app->hBtnCropCancel = mk(0, L"BUTTON", L"Cancelar recorte", BS_PUSHBUTTON, IDC_BTN_CROP_CANCEL);
    EnableWindow(app->hBtnCropApply, FALSE);
    EnableWindow(app->hBtnCropCancel, FALSE);

    app->hBtnBeforeAfter = mk(0, L"BUTTON", L"Mantener presionado: Ver original", BS_PUSHBUTTON, IDC_BTN_BEFORE_AFTER);
    app->orig_ba_proc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(app->hBtnBeforeAfter, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(BeforeAfterBtnProc)));

    app->hBtnAdjReset = mk(0, L"BUTTON", L"Restablecer", BS_PUSHBUTTON, IDC_BTN_ADJ_RESET);
    app->hBtnSaveCopy = mk(0, L"BUTTON", L"Guardar copia", BS_PUSHBUTTON, IDC_BTN_SAVE_COPY);
    app->hBtnSaveOver = mk(0, L"BUTTON", L"Sobrescribir", BS_PUSHBUTTON, IDC_BTN_SAVE_OVER);

    // Status bar
    app->hStatus = CreateWindowExW(0, STATUSCLASSNAMEW, L"", WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
                                   0, 0, 0, 0, app->hwnd, reinterpret_cast<HMENU>(IDC_STATUSBAR), app->hInst, nullptr);

    update_right_tab_visibility(app);
}

struct AboutDlgState {
    HWND hwnd = nullptr;
    HINSTANCE hInst = nullptr;
    HICON hIcon = nullptr;
    bool dark_mode = false;
    bool closed = false;
    HFONT fTitle = nullptr;
    HFONT fSub = nullptr;
    HFONT fLabel = nullptr;
    HFONT fDedName = nullptr;
    HFONT fDedSub = nullptr;
    HFONT fBody = nullptr;
};

LRESULT CALLBACK AboutDlgProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<AboutDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            st = reinterpret_cast<AboutDlgState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            st->hwnd = hwnd;
            apply_dwm_dark_titlebar(hwnd, st->dark_mode);

            st->fTitle   = CreateFontW(-26, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            st->fSub     = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            st->fLabel   = CreateFontW(-11, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            st->fDedName = CreateFontW(-21, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Georgia");
            st->fDedSub  = CreateFontW(-15, 0, 0, 0, FW_NORMAL, TRUE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Georgia");
            st->fBody    = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

            HWND btn = CreateWindowExW(0, L"BUTTON", L"Cerrar",
                                       WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP,
                                       378, 344, 102, 32, hwnd, reinterpret_cast<HMENU>(IDOK),
                                       st->hInst, nullptr);
            SendMessageW(btn, WM_SETFONT, reinterpret_cast<WPARAM>(st->fBody), TRUE);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            if (st) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                const bool dk = st->dark_mode;

                COLORREF bgCol     = dk ? RGB(28, 28, 32)  : RGB(248, 249, 251);
                COLORREF cardCol   = dk ? RGB(38, 41, 48)  : RGB(255, 255, 255);
                COLORREF borderCol = dk ? RGB(64, 70, 82)  : RGB(214, 220, 228);
                COLORREF accentCol = dk ? RGB(45, 212, 191): RGB(15, 118, 110);
                COLORREF txtMain   = dk ? RGB(242, 244, 248): RGB(22, 28, 36);
                COLORREF txtMuted  = dk ? RGB(170, 178, 190): RGB(92, 102, 116);

                HBRUSH bgBr = CreateSolidBrush(bgCol);
                FillRect(hdc, &rc, bgBr);
                DeleteObject(bgBr);

                // Top accent bar
                RECT topBar{0, 0, rc.right, 5};
                HBRUSH accBr = CreateSolidBrush(accentCol);
                FillRect(hdc, &topBar, accBr);
                DeleteObject(accBr);

                // App icon (48x48)
                if (st->hIcon) {
                    DrawIconEx(hdc, 24, 24, st->hIcon, 48, 48, 0, nullptr, DI_NORMAL);
                }

                SetBkMode(hdc, TRANSPARENT);
                HGDIOBJ oldF = SelectObject(hdc, st->fTitle);
                SetTextColor(hdc, txtMain);
                RECT rTitle{86, 22, rc.right - 20, 52};
                DrawTextW(hdc, L"FotoExif", -1, &rTitle, DT_LEFT | DT_SINGLELINE);

                SelectObject(hdc, st->fSub);
                SetTextColor(hdc, txtMuted);
                RECT rSub{86, 52, rc.right - 20, 74};
                DrawTextW(hdc, L"Edición Especial  ·  Versión 1.2.2  (Windows 10 Nativo x64)", -1, &rSub, DT_LEFT | DT_SINGLELINE);

                // Dedication card
                RECT card{24, 90, rc.right - 24, 192};
                HBRUSH cBr = CreateSolidBrush(cardCol);
                HPEN cPen = CreatePen(PS_SOLID, 1, borderCol);
                HGDIOBJ oldBr = SelectObject(hdc, cBr);
                HGDIOBJ oldPen = SelectObject(hdc, cPen);
                RoundRect(hdc, card.left, card.top, card.right, card.bottom, 8, 8);
                SelectObject(hdc, oldBr);
                SelectObject(hdc, oldPen);
                DeleteObject(cBr);
                DeleteObject(cPen);

                // Left teal stripe on dedication card
                RECT stripe{card.left, card.top + 10, card.left + 4, card.bottom - 10};
                HBRUSH stBr = CreateSolidBrush(accentCol);
                FillRect(hdc, &stripe, stBr);
                DeleteObject(stBr);

                SelectObject(hdc, st->fLabel);
                SetTextColor(hdc, accentCol);
                RECT rLbl{card.left + 18, card.top + 14, card.right - 16, card.top + 32};
                DrawTextW(hdc, L"FABRICACIÓN ESPECIAL PARA", -1, &rLbl, DT_CENTER | DT_SINGLELINE);

                SelectObject(hdc, st->fDedName);
                SetTextColor(hdc, txtMain);
                RECT rName{card.left + 14, card.top + 36, card.right - 14, card.top + 68};
                DrawTextW(hdc, L"Enrique López-Tamayo Biosca", -1, &rName, DT_CENTER | DT_SINGLELINE);

                SelectObject(hdc, st->fDedSub);
                SetTextColor(hdc, txtMuted);
                RECT rDedSub{card.left + 14, card.top + 68, card.right - 14, card.bottom - 10};
                DrawTextW(hdc, L"Catedrales e Iglesias", -1, &rDedSub, DT_CENTER | DT_SINGLELINE);

                // Professional description
                SelectObject(hdc, st->fBody);
                SetTextColor(hdc, txtMain);
                RECT rDesc{24, 206, rc.right - 24, 260};
                DrawTextW(hdc,
                          L"Explorador fotográfico nativo de alto rendimiento y editor de metadatos EXIF "
                          L"sin pérdida de calidad, diseñado para la catalogación, preservación y edición "
                          L"de fotografía arquitectónica e histórica en equipos Windows 10.",
                          -1, &rDesc, DT_LEFT | DT_WORDBREAK);

                // Quick shortcuts footer
                SetTextColor(hdc, txtMuted);
                RECT rKeys{24, 268, rc.right - 24, 336};
                DrawTextW(hdc,
                          L"Atajos rápidos:\n"
                          L"  •  Flechas Izq / Der : Foto anterior / siguiente       •  Ctrl + S : Guardar EXIF\n"
                          L"  •  Ctrl + A : Seleccionar todas (edición en lote)      •  F5 : Actualizar carpeta\n"
                          L"  •  Rueda del ratón / Doble clic : Acercar, alejar o ajustar vista previa",
                          -1, &rKeys, DT_LEFT | DT_WORDBREAK);

                SelectObject(hdc, oldF);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_COMMAND:
            if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) {
                if (st) st->closed = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE || wp == VK_RETURN) {
                if (st) st->closed = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        case WM_CLOSE:
            if (st) st->closed = true;
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st) {
                if (st->fTitle)   DeleteObject(st->fTitle);
                if (st->fSub)     DeleteObject(st->fSub);
                if (st->fLabel)   DeleteObject(st->fLabel);
                if (st->fDedName) DeleteObject(st->fDedName);
                if (st->fDedSub)  DeleteObject(st->fDedSub);
                if (st->fBody)    DeleteObject(st->fBody);
                st->closed = true;
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void show_about_dialog(AppState* app) {
    static bool registered = false;
    const wchar_t* cls = L"FotoExifAboutDlg";
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = AboutDlgProc;
        wc.hInstance = app->hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = cls;
        RegisterClassExW(&wc);
        registered = true;
    }

    AboutDlgState st;
    st.hInst = app->hInst;
    st.dark_mode = app->settings.dark_mode;
    st.hIcon = static_cast<HICON>(LoadImageW(
        app->hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, 48, 48, LR_DEFAULTCOLOR));

    RECT pr{};
    GetWindowRect(app->hwnd, &pr);
    int w = 516, h = 426;
    int x = pr.left + (pr.right - pr.left - w) / 2;
    int y = pr.top + (pr.bottom - pr.top - h) / 2;

    EnableWindow(app->hwnd, FALSE);
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, cls, L"Acerca de FotoExif",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, w, h, app->hwnd, nullptr, app->hInst, &st);

    MSG msg;
    while (!st.closed && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (st.hIcon) DestroyIcon(st.hIcon);
    EnableWindow(app->hwnd, TRUE);
    SetForegroundWindow(app->hwnd);
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    AppState* app = g_app;
    switch (msg) {
        case WM_CREATE: {
            app->hwnd = hwnd;
            rebuild_fonts_and_theme(app);
            create_all_controls(app);
            rebuild_fonts_and_theme(app);
            DragAcceptFiles(hwnd, TRUE);
            return 0;
        }
        case WM_ERASEBKGND: {
            if (app && app->hBrushBg) {
                HDC hdc = reinterpret_cast<HDC>(wp);
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(hdc, &rc, app->hBrushBg);
                return 1;
            }
            break;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            if (app && app->settings.dark_mode && app->hBrushBg) {
                HDC hdc = reinterpret_cast<HDC>(wp);
                SetTextColor(hdc, RGB(235, 235, 235));
                SetBkColor(hdc, RGB(32, 32, 35));
                return reinterpret_cast<LRESULT>(app->hBrushBg);
            }
            break;
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            if (app && app->settings.dark_mode && app->hBrushEdit) {
                HDC hdc = reinterpret_cast<HDC>(wp);
                SetTextColor(hdc, RGB(240, 240, 240));
                SetBkColor(hdc, RGB(44, 44, 48));
                return reinterpret_cast<LRESULT>(app->hBrushEdit);
            }
            break;
        }
        case WM_SIZE: {
            if (app) {
                layout_controls(app, LOWORD(lp), HIWORD(lp));
                RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
            }
            return 0;
        }
        case WM_TIMER: {
            if (app && wp == TIMER_THUMBS) {
                pump_thumbnails_step(app);
                return 0;
            }
            break;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            if (app) {
                COLORREF dotCol = app->settings.dark_mode ? RGB(105, 105, 115) : RGB(155, 155, 165);
                HBRUSH dotBr = CreateSolidBrush(dotCol);
                auto draw_grip = [&](const RECT& sr) {
                    int mx = (sr.left + sr.right) / 2;
                    int my = (sr.top + sr.bottom) / 2;
                    for (int dy = -16; dy <= 16; dy += 8) {
                        RECT d{mx - 1, my + dy - 1, mx + 2, my + dy + 2};
                        FillRect(hdc, &d, dotBr);
                    }
                };
                draw_grip(app->split1_rc);
                draw_grip(app->split2_rc);
                DeleteObject(dotBr);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SETCURSOR: {
            if (app && LOWORD(lp) == HTCLIENT) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                if (PtInRect(&app->split1_rc, pt) || PtInRect(&app->split2_rc, pt) || app->active_splitter != 0) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                    return TRUE;
                }
            }
            break;
        }
        case WM_LBUTTONDOWN: {
            if (app) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (PtInRect(&app->split1_rc, pt)) {
                    app->active_splitter = 1;
                    SetCapture(hwnd);
                    return 0;
                }
                if (PtInRect(&app->split2_rc, pt)) {
                    app->active_splitter = 2;
                    SetCapture(hwnd);
                    return 0;
                }
            }
            break;
        }
        case WM_MOUSEMOVE: {
            if (app && app->active_splitter != 0) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                int W = rc.right - rc.left;
                int H = rc.bottom - rc.top;
                int x = GET_X_LPARAM(lp);
                const int pad = 8;
                const int split_w = 8;
                int avail_w = std::max(600, W - pad * 2 - split_w * 2);

                if (app->active_splitter == 1) {
                    double new_left = static_cast<double>(x - pad) / avail_w;
                    app->left_ratio = std::clamp(new_left, 0.14, 0.55);
                } else if (app->active_splitter == 2) {
                    double new_right = static_cast<double>((W - pad) - x) / avail_w;
                    app->right_ratio = std::clamp(new_right, 0.18, 0.48);
                }
                layout_controls(app, W, H);
                RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
                return 0;
            }
            break;
        }
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED: {
            if (app && app->active_splitter != 0) {
                app->active_splitter = 0;
                ReleaseCapture();
                return 0;
            }
            break;
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            mmi->ptMinTrackSize.x = 900;
            mmi->ptMinTrackSize.y = 600;
            return 0;
        }
        case WM_DROPFILES: {
            HDROP hDrop = reinterpret_cast<HDROP>(wp);
            wchar_t path[MAX_PATH]{};
            if (DragQueryFileW(hDrop, 0, path, MAX_PATH)) {
                DWORD attr = GetFileAttributesW(path);
                std::string p = w_to_utf8(path);
                if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
                    load_directory(app, p, true);
                } else {
                    size_t slash = p.find_last_of("\\/");
                    if (slash != std::string::npos) {
                        load_directory(app, p.substr(0, slash), true, p.substr(slash + 1));
                    }
                }
            }
            DragFinish(hDrop);
            return 0;
        }
        case WM_HSCROLL: {
            if (!app || app->updating_ui) return 0;
            HWND src = reinterpret_cast<HWND>(lp);
            if (src == app->hSliderBright || src == app->hSliderExp || src == app->hSliderContrast ||
                src == app->hSliderHigh || src == app->hSliderShad || src == app->hSliderSat ||
                src == app->hSliderTemp || src == app->hSliderSharp) {
                app->adj.brightness  = static_cast<int>(SendMessageW(app->hSliderBright, TBM_GETPOS, 0, 0));
                app->adj.exposure    = static_cast<int>(SendMessageW(app->hSliderExp, TBM_GETPOS, 0, 0));
                app->adj.contrast    = static_cast<int>(SendMessageW(app->hSliderContrast, TBM_GETPOS, 0, 0));
                app->adj.highlights  = static_cast<int>(SendMessageW(app->hSliderHigh, TBM_GETPOS, 0, 0));
                app->adj.shadows     = static_cast<int>(SendMessageW(app->hSliderShad, TBM_GETPOS, 0, 0));
                app->adj.saturation  = static_cast<int>(SendMessageW(app->hSliderSat, TBM_GETPOS, 0, 0));
                app->adj.temperature = static_cast<int>(SendMessageW(app->hSliderTemp, TBM_GETPOS, 0, 0));
                app->adj.sharpen     = static_cast<int>(SendMessageW(app->hSliderSharp, TBM_GETPOS, 0, 0));

                SetWindowTextW(app->hLblBrightVal, std::to_wstring(app->adj.brightness).c_str());
                SetWindowTextW(app->hLblExpVal, std::to_wstring(app->adj.exposure).c_str());
                SetWindowTextW(app->hLblContrastVal, std::to_wstring(app->adj.contrast).c_str());
                SetWindowTextW(app->hLblHighVal, std::to_wstring(app->adj.highlights).c_str());
                SetWindowTextW(app->hLblShadVal, std::to_wstring(app->adj.shadows).c_str());
                SetWindowTextW(app->hLblSatVal, std::to_wstring(app->adj.saturation).c_str());
                SetWindowTextW(app->hLblTempVal, std::to_wstring(app->adj.temperature).c_str());
                SetWindowTextW(app->hLblSharpVal, std::to_wstring(app->adj.sharpen).c_str());
                update_preview_bitmap(app);
            }
            return 0;
        }
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            if (app && nm->hwndFrom == app->hTabRight && nm->code == TCN_SELCHANGE) {
                app->active_tab = TabCtrl_GetCurSel(app->hTabRight);
                if (app->active_tab != 1 && app->crop_mode) {
                    app->crop_mode = false;
                    EnableWindow(app->hBtnCropApply, FALSE);
                    EnableWindow(app->hBtnCropCancel, FALSE);
                    update_preview_bitmap(app);
                }
                update_right_tab_visibility(app);
                return 0;
            }
            if (app && nm->hwndFrom == app->hList) {
                if (nm->code == LVN_ITEMCHANGED) {
                    auto* nmlv = reinterpret_cast<NMLISTVIEW*>(lp);
                    if ((nmlv->uChanged & LVIF_STATE) &&
                        ((nmlv->uNewState ^ nmlv->uOldState) & LVIS_SELECTED)) {
                        sync_selection_from_listview(app);
                    }
                } else if (nm->code == NM_DBLCLK) {
                    auto* nmia = reinterpret_cast<NMITEMACTIVATE*>(lp);
                    if (nmia->iItem >= 0 && nmia->iItem < static_cast<int>(app->visible_indices.size())) {
                        const FileItem& item = app->all_items[app->visible_indices[nmia->iItem]];
                        if (item.is_dir) load_directory(app, item.full_path, true);
                    }
                } else if (nm->code == LVN_COLUMNCLICK) {
                    auto* nmlv = reinterpret_cast<NMLISTVIEW*>(lp);
                    if (app->sort_col == nmlv->iSubItem) app->sort_asc = !app->sort_asc;
                    else { app->sort_col = nmlv->iSubItem; app->sort_asc = true; }
                    populate_listview(app);
                } else if (nm->code == LVN_KEYDOWN) {
                    auto* kd = reinterpret_cast<NMLVKEYDOWN*>(lp);
                    if (kd->wVKey == VK_BACK) {
                        SendMessageW(hwnd, WM_COMMAND, IDC_BTN_UP, 0);
                    } else if (kd->wVKey == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                        for (int r = 0; r < static_cast<int>(app->visible_indices.size()); ++r) {
                            if (!app->all_items[app->visible_indices[r]].is_dir) {
                                ListView_SetItemState(app->hList, r, LVIS_SELECTED, LVIS_SELECTED);
                            }
                        }
                        sync_selection_from_listview(app);
                    } else if (kd->wVKey == VK_RETURN) {
                        int sel = ListView_GetNextItem(app->hList, -1, LVNI_FOCUSED);
                        if (sel >= 0 && sel < static_cast<int>(app->visible_indices.size())) {
                            const FileItem& it = app->all_items[app->visible_indices[sel]];
                            if (it.is_dir) load_directory(app, it.full_path, true);
                        }
                    }
                }
            }
            return 0;
        }
        case WM_COMMAND: {
            if (!app) break;
            int id = LOWORD(wp);
            int code = HIWORD(wp);

            if (!app->updating_ui && app->selected_item_indices.size() > 1) {
                if (code == EN_CHANGE) {
                    if (id == IDC_EDIT_AUTHOR)    SendMessageW(app->hChkAuthor, BM_SETCHECK, BST_CHECKED, 0);
                    if (id == IDC_EDIT_TITLE)     SendMessageW(app->hChkTitle, BM_SETCHECK, BST_CHECKED, 0);
                    if (id == IDC_EDIT_DATE)      SendMessageW(app->hChkDate, BM_SETCHECK, BST_CHECKED, 0);
                    if (id == IDC_EDIT_KEYWORDS)  SendMessageW(app->hChkKeywords, BM_SETCHECK, BST_CHECKED, 0);
                    if (id == IDC_EDIT_COMMENTS)  SendMessageW(app->hChkComments, BM_SETCHECK, BST_CHECKED, 0);
                    if (id == IDC_EDIT_COPYRIGHT) SendMessageW(app->hChkCopyright, BM_SETCHECK, BST_CHECKED, 0);
                } else if (code == CBN_SELCHANGE && id == IDC_COMBO_RATING) {
                    SendMessageW(app->hChkRating, BM_SETCHECK, BST_CHECKED, 0);
                }
            }

            if (id == IDC_EDIT_FILTER && code == EN_CHANGE) {
                populate_listview(app);
                return 0;
            }

            switch (id) {
                case IDC_BTN_BACK:
                    if (!app->history.empty()) {
                        std::string prev = app->history.back();
                        app->history.pop_back();
                        load_directory(app, prev, false);
                    }
                    return 0;
                case IDC_BTN_UP: {
                    size_t slash = app->current_dir.find_last_of("\\/");
                    if (slash != std::string::npos && slash >= 2) {
                        std::string parent = app->current_dir.substr(0, slash);
                        if (parent.size() == 2 && parent[1] == ':') parent += "\\";
                        load_directory(app, parent, true);
                    }
                    return 0;
                }
                case IDC_BTN_BROWSE:
                    open_folder_picker(app);
                    return 0;
                case IDC_BTN_RAM: {
                    if (GetKeyState(VK_SHIFT) & 0x8000) {
                        std::string summary;
                        show_ram_manager_dialog(hwnd, app->hInst, app->hFont, app->settings.dark_mode, summary);
                        if (!summary.empty()) set_status(app, summary);
                    } else {
                        SetCursor(LoadCursorW(nullptr, IDC_WAIT));
                        RamTrimResult res = trim_inactive_ram();
                        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                        std::string status_msg = format_ram_trim_message(res);
                        set_status(app, status_msg);

                        int64_t gained = static_cast<int64_t>(res.avail_after_mb) - static_cast<int64_t>(res.avail_before_mb);
                        int free_pct = (res.total_mb > 0)
                            ? static_cast<int>(res.avail_after_mb * 100 / res.total_mb)
                            : 0;
                        std::ostringstream oss;
                        oss << "Memoria optimizada correctamente.\n\n"
                            << "• RAM disponible antes: " << res.avail_before_mb << " MB\n"
                            << "• RAM disponible ahora: " << res.avail_after_mb << " MB";
                        if (gained > 0) oss << "  (+" << gained << " MB)";
                        oss << "\n• Memoria total del equipo: " << res.total_mb << " MB (" << free_pct << "% libre)\n\n"
                            << "¿Deseas ver las ventanas abiertas para cerrar otros programas y liberar más memoria?";

                        int ans = MessageBoxW(hwnd, utf8_to_w(oss.str()).c_str(),
                                              L"FotoExif — Liberar RAM",
                                              MB_ICONINFORMATION | MB_YESNO | MB_DEFBUTTON2);
                        if (ans == IDYES) {
                            std::string summary;
                            show_ram_manager_dialog(hwnd, app->hInst, app->hFont, app->settings.dark_mode, summary);
                            if (!summary.empty()) set_status(app, summary);
                        }
                    }
                    return 0;
                }
                case IDM_RAM_MANAGER: {
                    std::string summary;
                    show_ram_manager_dialog(hwnd, app->hInst, app->hFont, app->settings.dark_mode, summary);
                    if (!summary.empty()) set_status(app, summary);
                    return 0;
                }
                case IDC_BTN_MENU:
                    show_options_menu(app);
                    return 0;
                case IDM_THEME_DARK:
                    app->settings.dark_mode = !app->settings.dark_mode;
                    save_settings(app->settings);
                    rebuild_fonts_and_theme(app);
                    if (!app->all_items.empty()) {
                        reset_thumbnail_imagelist(app);
                        populate_listview(app);
                    }
                    return 0;
                case IDM_LARGE_FONT:
                    app->settings.large_font = !app->settings.large_font;
                    save_settings(app->settings);
                    rebuild_fonts_and_theme(app);
                    return 0;
                case IDM_VIEW_DETAILS:
                    app->details_view = !app->details_view;
                    apply_listview_mode(app);
                    populate_listview(app);
                    return 0;
                case IDM_WATERMARK:
                case IDC_BTN_WATERMARK:
                    open_batch_watermark(app);
                    return 0;
                case IDM_SHELL_INTEGRATE: {
                    std::string err;
                    if (is_shell_integrated()) {
                        if (remove_shell_integration(err)) {
                            set_status(app, "Se quitó \"Abrir con FotoExif\" del clic derecho de Windows.");
                        } else {
                            MessageBoxW(hwnd, utf8_to_w(err).c_str(), L"FotoExif", MB_ICONWARNING | MB_OK);
                        }
                    } else {
                        if (install_shell_integration(err)) {
                            MessageBoxW(hwnd,
                                L"Listo: ahora puedes hacer clic derecho en cualquier carpeta o foto JPG en Windows y elegir \"Abrir con FotoExif\".",
                                L"FotoExif", MB_ICONINFORMATION | MB_OK);
                            set_status(app, "Integrado en el menú contextual de Windows.");
                        } else {
                            MessageBoxW(hwnd, utf8_to_w(err).c_str(), L"FotoExif", MB_ICONWARNING | MB_OK);
                        }
                    }
                    return 0;
                }
                case IDM_ABOUT:
                    show_about_dialog(app);
                    return 0;
                case IDC_BTN_ROT_LEFT:
                    if (app->base_preview) {
                        app->rotate_steps = (app->rotate_steps + 3) % 4;
                        update_preview_bitmap(app);
                    }
                    return 0;
                case IDC_BTN_ROT_RIGHT:
                    if (app->base_preview) {
                        app->rotate_steps = (app->rotate_steps + 1) % 4;
                        update_preview_bitmap(app);
                    }
                    return 0;
                case IDC_BTN_FLIP_H:
                    if (app->base_preview) {
                        app->adj.flip_h = !app->adj.flip_h;
                        update_preview_bitmap(app);
                    }
                    return 0;
                case IDC_BTN_FLIP_V:
                    if (app->base_preview) {
                        app->adj.flip_v = !app->adj.flip_v;
                        update_preview_bitmap(app);
                    }
                    return 0;
                case IDC_BTN_ZOOM_FIT:
                    app->fit_mode = true;
                    app->pan_x = 0.0;
                    app->pan_y = 0.0;
                    InvalidateRect(app->hPreview, nullptr, FALSE);
                    return 0;
                case IDC_BTN_ZOOM_100:
                    app->fit_mode = false;
                    app->zoom_scale = 1.0;
                    app->pan_x = 0.0;
                    app->pan_y = 0.0;
                    InvalidateRect(app->hPreview, nullptr, FALSE);
                    return 0;
                case IDC_BTN_ZOOM_IN:
                case IDC_BTN_ZOOM_OUT:
                    if (app->disp_preview && !app->crop_mode) {
                        if (app->fit_mode) {
                            RECT rc;
                            GetClientRect(app->hPreview, &rc);
                            double bw = static_cast<double>(app->disp_preview->GetWidth());
                            double bh = static_cast<double>(app->disp_preview->GetHeight());
                            app->zoom_scale = std::min((rc.right - 16.0) / bw, (rc.bottom - 16.0) / bh);
                            app->fit_mode = false;
                        }
                        double f = (id == IDC_BTN_ZOOM_IN) ? 1.25 : 0.8;
                        app->zoom_scale = std::clamp(app->zoom_scale * f, 0.1, 6.0);
                        InvalidateRect(app->hPreview, nullptr, FALSE);
                    }
                    return 0;
                case IDC_BTN_CROP_MODE:
                    if (app->base_preview) {
                        app->crop_mode = !app->crop_mode;
                        if (app->crop_mode) {
                            app->pending_crop = app->adj.crop.is_full()
                                ? CropRect{0.1f, 0.1f, 0.8f, 0.8f}
                                : app->adj.crop;
                        }
                        EnableWindow(app->hBtnCropApply, app->crop_mode ? TRUE : FALSE);
                        EnableWindow(app->hBtnCropCancel, app->crop_mode ? TRUE : FALSE);
                        update_preview_bitmap(app);
                    }
                    return 0;
                case IDC_BTN_CROP_APPLY:
                    if (app->crop_mode) {
                        app->adj.crop = app->pending_crop;
                        app->crop_mode = false;
                        EnableWindow(app->hBtnCropApply, FALSE);
                        EnableWindow(app->hBtnCropCancel, FALSE);
                        update_preview_bitmap(app);
                        set_status(app, "Recorte aplicado en vista previa. Usa \"Guardar copia\" o \"Sobrescribir\" para guardar.");
                    }
                    return 0;
                case IDC_BTN_CROP_CANCEL:
                    app->crop_mode = false;
                    app->adj.crop = CropRect{};
                    app->pending_crop = CropRect{};
                    EnableWindow(app->hBtnCropApply, FALSE);
                    EnableWindow(app->hBtnCropCancel, FALSE);
                    update_preview_bitmap(app);
                    return 0;
                case IDC_BTN_ADJ_RESET:
                    reset_adjustments_ui(app);
                    update_preview_bitmap(app);
                    return 0;
                case IDC_BTN_SAVE_COPY:
                    save_image_adjustments(app, false);
                    return 0;
                case IDC_BTN_SAVE_OVER:
                    save_image_adjustments(app, true);
                    return 0;
                case IDC_BTN_SAVE_EXIF:
                    save_exif_changes(app);
                    return 0;
                case IDC_BTN_RESET_EXIF:
                    populate_exif_panel(app);
                    set_status(app, "Cambios EXIF descartados.");
                    return 0;
            }
            break;
        }
        case WM_DESTROY: {
            if (app) {
                KillTimer(hwnd, TIMER_THUMBS);
                save_settings(app->settings);
                app->disp_preview.reset();
                app->base_preview.reset();
                if (app->hThumbList) { ImageList_Destroy(app->hThumbList); app->hThumbList = nullptr; }
                if (app->hFont) DeleteObject(app->hFont);
                if (app->hFontBold) DeleteObject(app->hFontBold);
                if (app->hFontSmall) DeleteObject(app->hFontSmall);
                if (app->hBrushBg) DeleteObject(app->hBrushBg);
                if (app->hBrushEdit) DeleteObject(app->hBrushEdit);
            }
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

std::string get_default_pictures_dir() {
    wchar_t path[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_MYPICTURES, nullptr, SHGFP_TYPE_CURRENT, path))) {
        return w_to_utf8(path);
    }
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PROFILE, nullptr, SHGFP_TYPE_CURRENT, path))) {
        return w_to_utf8(path);
    }
    return "C:\\";
}

} // namespace

} // namespace fotoexif

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int nCmdShow) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_PROGRESS_CLASS |
                ICC_STANDARD_CLASSES | ICC_TAB_CLASSES;
    InitCommonControlsEx(&icc);

    Gdiplus::GdiplusStartupInput gdiInput;
    ULONG_PTR gdiToken = 0;
    Gdiplus::GdiplusStartup(&gdiToken, &gdiInput, nullptr);

    fotoexif::AppState app;
    app.hInst = hInstance;
    load_settings(app.settings);
    fotoexif::g_app = &app;

    HICON hIconBig = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
    HICON hIconSmall = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = fotoexif::MainWndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = hIconBig ? hIconBig : LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = hIconSmall ? hIconSmall : wc.hIcon;
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"FotoExifMainWindow";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0,
        L"FotoExifMainWindow",
        L"FotoExif — Explorador de Fotos y Editor EXIF",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 780,
        nullptr, nullptr, hInstance, nullptr);

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    // Determine initial folder: CLI arg > saved last_dir > My Pictures
    std::string start_dir = !app.settings.last_dir.empty()
        ? app.settings.last_dir
        : fotoexif::get_default_pictures_dir();
    if (GetFileAttributesW(fotoexif::utf8_to_w(start_dir).c_str()) == INVALID_FILE_ATTRIBUTES) {
        start_dir = fotoexif::get_default_pictures_dir();
    }
    std::string start_file;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 2) {
        std::wstring arg1 = argv[1];
        DWORD attr = GetFileAttributesW(arg1.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES) {
            std::string p = fotoexif::w_to_utf8(arg1);
            if (attr & FILE_ATTRIBUTE_DIRECTORY) {
                start_dir = p;
            } else {
                size_t slash = p.find_last_of("\\/");
                if (slash != std::string::npos) {
                    start_dir = p.substr(0, slash);
                    start_file = p.substr(slash + 1);
                }
            }
        }
    }
    if (argv) LocalFree(argv);

    fotoexif::load_directory(&app, start_dir, false, start_file);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN) {
            if (msg.wParam == 'S' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                fotoexif::save_exif_changes(&app);
                continue;
            }
            if (msg.wParam == VK_F5) {
                fotoexif::load_directory(&app, app.current_dir, false);
                continue;
            }
            if (msg.wParam == VK_LEFT || msg.wParam == VK_RIGHT) {
                HWND focused = GetFocus();
                wchar_t cls[64]{};
                if (focused) GetClassNameW(focused, cls, 64);
                if (wcscmp(cls, L"Edit") != 0 && wcscmp(cls, L"msctls_trackbar32") != 0) {
                    fotoexif::navigate_photo(&app, (msg.wParam == VK_RIGHT) ? +1 : -1);
                    continue;
                }
            }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    Gdiplus::GdiplusShutdown(gdiToken);
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
