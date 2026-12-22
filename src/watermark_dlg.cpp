#include "watermark_dlg.h"
#include "image_ops.h"

#ifdef _WIN32
#include "resource.h"
#include <commctrl.h>
#include <algorithm>
#include <cstring>
#include <sstream>

#ifndef IDC_WM_PREVIEW
#define IDC_WM_PREVIEW 2013
#endif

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

std::string get_window_text_utf8(HWND hwnd) {
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return "";
    std::wstring w(len + 1, L'\0');
    GetWindowTextW(hwnd, &w[0], len + 1);
    w.resize(len);
    return w_to_utf8(w);
}

std::string basename_utf8(const std::string& path) {
    size_t slash = path.find_last_of("\\/");
    return (slash == std::string::npos) ? path : path.substr(slash + 1);
}

void try_enable_dark_titlebar(HWND hwnd) {
    HMODULE hDwm = LoadLibraryW(L"dwmapi.dll");
    if (!hDwm) return;
    using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    FARPROC proc = GetProcAddress(hDwm, "DwmSetWindowAttribute");
    if (proc) {
        DwmSetWindowAttributeFn fn = nullptr;
        std::memcpy(&fn, &proc, sizeof(fn));
        BOOL dark = TRUE;
        // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE (Win10 20H1+ / Win11), 19 = older Win10
        if (FAILED(fn(hwnd, 20, &dark, sizeof(dark)))) {
            fn(hwnd, 19, &dark, sizeof(dark));
        }
    }
    FreeLibrary(hDwm);
}

void try_disable_theme(HWND ctrl) {
    HMODULE hUx = LoadLibraryW(L"uxtheme.dll");
    if (!hUx) return;
    using SetWindowThemeFn = HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR);
    FARPROC proc = GetProcAddress(hUx, "SetWindowTheme");
    if (proc) {
        SetWindowThemeFn fn = nullptr;
        std::memcpy(&fn, &proc, sizeof(fn));
        fn(ctrl, L"", L"");
    }
    FreeLibrary(hUx);
}

constexpr COLORREF kDarkBgColor     = RGB(32, 32, 32);
constexpr COLORREF kDarkEditColor   = RGB(45, 45, 48);
constexpr COLORREF kDarkTextColor   = RGB(232, 232, 232);
constexpr COLORREF kPreviewBgColor  = RGB(30, 30, 30);

struct WatermarkDlgState {
    HWND hwnd = nullptr;
    HWND parent = nullptr;
    HFONT font = nullptr;
    WatermarkDialogParams* params = nullptr;
    std::string summary;
    int processed_ok = 0;
    bool initialized = false;
    bool running = false;
    bool closed = false;

    // Live preview bitmaps (owned by dialog, freed on WM_DESTROY)
    Gdiplus::Bitmap* base_bmp = nullptr;
    Gdiplus::Bitmap* preview_bmp = nullptr;
    int orig_w = 0;
    int orig_h = 0;

    // Dark mode brushes
    HBRUSH hBrDarkBg = nullptr;
    HBRUSH hBrDarkEdit = nullptr;

    // Controls
    HWND hPreview = nullptr;
    HWND hLblPreviewInfo = nullptr;
    HWND hEditText = nullptr;
    HWND hComboPos = nullptr;
    HWND hComboSize = nullptr;
    HWND hSliderOpacity = nullptr;
    HWND hLblOpacity = nullptr;
    HWND hComboColor = nullptr;
    HWND hRadSubdir = nullptr;
    HWND hRadOver = nullptr;
    HWND hProgress = nullptr;
    HWND hLblStatus = nullptr;
    HWND hBtnApply = nullptr;
    HWND hBtnCancel = nullptr;
};

WatermarkOptions read_current_options(const WatermarkDlgState* st) {
    WatermarkOptions opts;
    opts.text = get_window_text_utf8(st->hEditText);

    int pos = static_cast<int>(SendMessageW(st->hComboPos, CB_GETCURSEL, 0, 0));
    pos = std::clamp(pos, 0, 5);
    opts.position = static_cast<WatermarkPosition>(pos);

    int sz = static_cast<int>(SendMessageW(st->hComboSize, CB_GETCURSEL, 0, 0));
    opts.size_preset = std::clamp(sz, 0, 3);

    int op = static_cast<int>(SendMessageW(st->hSliderOpacity, TBM_GETPOS, 0, 0));
    opts.opacity_percent = std::clamp(op, 10, 100);

    int col = static_cast<int>(SendMessageW(st->hComboColor, CB_GETCURSEL, 0, 0));
    col = std::clamp(col, 0, 2);
    opts.color = static_cast<WatermarkColor>(col);

    opts.overwrite_originals = (SendMessageW(st->hRadOver, BM_GETCHECK, 0, 0) == BST_CHECKED);
    return opts;
}

void update_live_preview(WatermarkDlgState* st) {
    if (!st || !st->hPreview) return;

    delete st->preview_bmp;
    st->preview_bmp = nullptr;

    if (st->base_bmp) {
        WatermarkOptions opts = read_current_options(st);
        if (!opts.text.empty()) {
            st->preview_bmp = create_watermarked_preview(st->base_bmp, opts);
        }
    }

    InvalidateRect(st->hPreview, nullptr, FALSE);
}

LRESULT CALLBACK PreviewCanvasWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<WatermarkDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            int w = rc.right - rc.left;
            int h = rc.bottom - rc.top;

            if (w > 0 && h > 0) {
                HDC memDC = CreateCompatibleDC(hdc);
                HBITMAP memBmp = CreateCompatibleBitmap(hdc, w, h);
                HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

                // Dark neutral #1E1E1E background
                HBRUSH bgBrush = CreateSolidBrush(kPreviewBgColor);
                FillRect(memDC, &rc, bgBrush);
                DeleteObject(bgBrush);

                // Subtle 1px frame border
                HBRUSH borderBrush = CreateSolidBrush(
                    (st && st->params && st->params->dark_mode) ? RGB(68, 68, 72) : RGB(150, 150, 155));
                FrameRect(memDC, &rc, borderBrush);
                DeleteObject(borderBrush);

                Gdiplus::Bitmap* bmp = nullptr;
                if (st) {
                    bmp = st->preview_bmp ? st->preview_bmp : st->base_bmp;
                }

                if (bmp && bmp->GetWidth() > 0 && bmp->GetHeight() > 0) {
                    const int pad = 6;
                    int availW = std::max(1, w - pad * 2);
                    int availH = std::max(1, h - pad * 2);
                    double imgW = static_cast<double>(bmp->GetWidth());
                    double imgH = static_cast<double>(bmp->GetHeight());
                    double scale = std::min(static_cast<double>(availW) / imgW,
                                            static_cast<double>(availH) / imgH);
                    int drawW = std::max(1, static_cast<int>(imgW * scale + 0.5));
                    int drawH = std::max(1, static_cast<int>(imgH * scale + 0.5));
                    int drawX = (w - drawW) / 2;
                    int drawY = (h - drawH) / 2;

                    Gdiplus::Graphics g(memDC);
                    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
                    g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
                    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                    g.DrawImage(bmp, drawX, drawY, drawW, drawH);
                } else {
                    SetBkMode(memDC, TRANSPARENT);
                    SetTextColor(memDC, RGB(170, 170, 175));
                    HGDIOBJ oldFont = nullptr;
                    if (st && st->font) oldFont = SelectObject(memDC, st->font);
                    DrawTextW(memDC, L"No se pudo cargar la vista previa", -1, &rc,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    if (oldFont) SelectObject(memDC, oldFont);
                }

                BitBlt(hdc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
                SelectObject(memDC, oldBmp);
                DeleteObject(memBmp);
                DeleteDC(memDC);
            }

            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void run_batch_watermark(WatermarkDlgState* st) {
    WatermarkOptions opts = read_current_options(st);
    if (opts.text.empty()) {
        MessageBoxW(st->hwnd, L"Escribe el texto de la marca de agua antes de aplicar.", L"FotoExif", MB_ICONWARNING | MB_OK);
        SetFocus(st->hEditText);
        return;
    }

    if (opts.overwrite_originals) {
        int res = MessageBoxW(
            st->hwnd,
            L"¿Seguro que deseas sobrescribir las fotos originales?\n\nEsta acción modificará los archivos originales permanentemente.",
            L"Confirmar sobrescritura",
            MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2);
        if (res != IDYES) return;
    }

    // Persist chosen settings back into params
    st->params->text = opts.text;
    st->params->position = static_cast<int>(opts.position);
    st->params->size_preset = opts.size_preset;
    st->params->opacity_percent = opts.opacity_percent;
    st->params->color = static_cast<int>(opts.color);
    st->params->overwrite_originals = opts.overwrite_originals;

    st->running = true;
    EnableWindow(st->hBtnApply, FALSE);
    EnableWindow(st->hBtnCancel, FALSE);
    EnableWindow(st->hEditText, FALSE);
    EnableWindow(st->hComboPos, FALSE);
    EnableWindow(st->hComboSize, FALSE);
    EnableWindow(st->hSliderOpacity, FALSE);
    EnableWindow(st->hComboColor, FALSE);
    EnableWindow(st->hRadSubdir, FALSE);
    EnableWindow(st->hRadOver, FALSE);

    const auto& photos = st->params->photo_paths_utf8;
    int total = static_cast<int>(photos.size());
    SendMessageW(st->hProgress, PBM_SETRANGE32, 0, total);
    SendMessageW(st->hProgress, PBM_SETPOS, 0, 0);

    int ok_count = 0;
    int fail_count = 0;
    std::string last_err;

    for (int i = 0; i < total; ++i) {
        const std::string& src = photos[i];
        std::string dst = src;

        if (!opts.overwrite_originals) {
            size_t slash = src.find_last_of("\\/");
            std::string dir = (slash == std::string::npos) ? "." : src.substr(0, slash);
            std::string fname = (slash == std::string::npos) ? src : src.substr(slash + 1);
            std::string subdir = dir + "\\con_marca";
            std::wstring wsubdir = utf8_to_w(subdir);
            CreateDirectoryW(wsubdir.c_str(), nullptr);

            // Ensure .jpg extension for output
            size_t dot = fname.find_last_of('.');
            std::string stem = (dot == std::string::npos) ? fname : fname.substr(0, dot);
            dst = subdir + "\\" + stem + ".jpg";
        }

        std::wstring status_w = L"Procesando " + std::to_wstring(i + 1) + L" de " + std::to_wstring(total) + L"...";
        SetWindowTextW(st->hLblStatus, status_w.c_str());

        // Pump UI messages so window stays responsive
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        std::string err;
        if (apply_watermark_to_file(src, dst, opts, 92, err)) {
            ++ok_count;
        } else {
            ++fail_count;
            last_err = err;
        }
        SendMessageW(st->hProgress, PBM_SETPOS, i + 1, 0);
    }

    st->processed_ok = ok_count;
    std::ostringstream oss;
    oss << "Marca de agua aplicada a " << ok_count << " de " << total << " foto(s)";
    if (!opts.overwrite_originals) oss << " (guardadas en carpeta 'con_marca')";
    if (fail_count > 0) oss << " — " << fail_count << " con error: " << last_err;
    st->summary = oss.str();

    st->running = false;
    MessageBoxW(st->hwnd, utf8_to_w(st->summary).c_str(), L"Marca de agua completada", MB_ICONINFORMATION | MB_OK);
    st->closed = true;
    DestroyWindow(st->hwnd);
}

LRESULT CALLBACK WatermarkWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<WatermarkDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            st = reinterpret_cast<WatermarkDlgState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            st->hwnd = hwnd;

            const bool dark = st->params->dark_mode;
            if (dark) {
                st->hBrDarkBg = CreateSolidBrush(kDarkBgColor);
                st->hBrDarkEdit = CreateSolidBrush(kDarkEditColor);
                try_enable_dark_titlebar(hwnd);
            }

            auto makeCtrl = [&](const wchar_t* cls, const wchar_t* txt, DWORD style,
                                int x, int y, int w, int h, int id) -> HWND {
                HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style,
                                         x, y, w, h, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                         cs->hInstance, nullptr);
                SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
                return c;
            };

            // ---- Left Column: Live Preview Canvas (~370x354 px) ----
            makeCtrl(L"STATIC", L"Vista previa en vivo (1ª foto):", 0, 16, 12, 370, 20, 0);

            st->hPreview = CreateWindowExW(
                0,
                L"FotoExifWmPreviewCanvas",
                L"",
                WS_CHILD | WS_VISIBLE,
                16, 36, 370, 354,
                hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_WM_PREVIEW)),
                cs->hInstance,
                st);

            // Load first photo once at max 600px so memory stays tiny
            if (!st->params->photo_paths_utf8.empty()) {
                const std::string& firstPath = st->params->photo_paths_utf8[0];
                st->base_bmp = load_bitmap_for_preview(firstPath, 600, st->orig_w, st->orig_h);

                std::wstring info = utf8_to_w(basename_utf8(firstPath));
                if (st->orig_w > 0 && st->orig_h > 0) {
                    info += L"  (" + std::to_wstring(st->orig_w) + L" × " + std::to_wstring(st->orig_h) + L" px)";
                }
                st->hLblPreviewInfo = makeCtrl(L"STATIC", info.c_str(), SS_ENDELLIPSIS, 16, 396, 370, 20, 0);
            }

            // ---- Right Column: Controls (~400 px wide) ----
            const int rx = 404;
            const int rw = 400;
            int y = 12;

            std::wstring hdr = L"Se aplicará marca de agua a " +
                               std::to_wstring(st->params->photo_paths_utf8.size()) +
                               L" fotografía(s).";
            makeCtrl(L"STATIC", hdr.c_str(), 0, rx, y, rw, 22, 0);
            y += 28;

            makeCtrl(L"STATIC", L"Texto de la marca de agua:", 0, rx, y, 240, 20, 0);
            y += 22;
            std::string initialText = st->params->text.empty() ? "© Mi Fotografía" : st->params->text;
            st->hEditText = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", utf8_to_w(initialText).c_str(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                rx, y, rw, 26, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_WM_TEXT)),
                cs->hInstance, nullptr);
            SendMessageW(st->hEditText, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            y += 36;

            makeCtrl(L"STATIC", L"Posición:", 0, rx, y + 3, 74, 20, 0);
            st->hComboPos = makeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP,
                                     rx + 78, y, rw - 78, 220, IDC_WM_POS);
            SendMessageW(st->hComboPos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Esquina inferior derecha (Recomendado)"));
            SendMessageW(st->hComboPos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Esquina inferior izquierda"));
            SendMessageW(st->hComboPos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Esquina superior derecha"));
            SendMessageW(st->hComboPos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Esquina superior izquierda"));
            SendMessageW(st->hComboPos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Centro"));
            SendMessageW(st->hComboPos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Mosaico diagonal (toda la foto)"));
            SendMessageW(st->hComboPos, CB_SETCURSEL, std::clamp(st->params->position, 0, 5), 0);
            y += 34;

            makeCtrl(L"STATIC", L"Tamaño:", 0, rx, y + 3, 74, 20, 0);
            st->hComboSize = makeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP,
                                      rx + 78, y, 130, 150, IDC_WM_SIZE);
            SendMessageW(st->hComboSize, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Pequeño"));
            SendMessageW(st->hComboSize, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Mediano"));
            SendMessageW(st->hComboSize, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Grande"));
            SendMessageW(st->hComboSize, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Muy grande"));
            SendMessageW(st->hComboSize, CB_SETCURSEL, std::clamp(st->params->size_preset, 0, 3), 0);

            makeCtrl(L"STATIC", L"Color:", 0, rx + 220, y + 3, 44, 20, 0);
            st->hComboColor = makeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP,
                                       rx + 266, y, rw - 266, 150, IDC_WM_COLOR);
            SendMessageW(st->hComboColor, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Blanco"));
            SendMessageW(st->hComboColor, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Negro"));
            SendMessageW(st->hComboColor, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Gris claro"));
            SendMessageW(st->hComboColor, CB_SETCURSEL, std::clamp(st->params->color, 0, 2), 0);
            y += 36;

            int initOpacity = std::clamp(st->params->opacity_percent, 10, 100);
            makeCtrl(L"STATIC", L"Opacidad:", 0, rx, y + 4, 74, 20, 0);
            st->hSliderOpacity = CreateWindowExW(
                0, TRACKBAR_CLASSW, L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_AUTOTICKS,
                rx + 78, y, 270, 28, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_WM_OPACITY)),
                cs->hInstance, nullptr);
            SendMessageW(st->hSliderOpacity, TBM_SETRANGE, TRUE, MAKELONG(10, 100));
            SendMessageW(st->hSliderOpacity, TBM_SETTICFREQ, 10, 0);
            SendMessageW(st->hSliderOpacity, TBM_SETPOS, TRUE, initOpacity);
            std::wstring opTxt = std::to_wstring(initOpacity) + L"%";
            st->hLblOpacity = makeCtrl(L"STATIC", opTxt.c_str(), SS_RIGHT, rx + 352, y + 4, 48, 20, IDC_WM_OPACITY_LBL);
            y += 38;

            makeCtrl(L"STATIC", L"Destino de las fotos con marca de agua:", 0, rx, y, rw, 20, 0);
            y += 22;
            st->hRadSubdir = makeCtrl(L"BUTTON", L"Guardar copias en subcarpeta \"con_marca\" (Recomendado)",
                                      BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, rx + 8, y, rw - 8, 22, IDC_WM_RAD_SUBDIR);
            y += 24;
            st->hRadOver = makeCtrl(L"BUTTON", L"Sobrescribir las fotos originales",
                                    BS_AUTORADIOBUTTON | WS_TABSTOP, rx + 8, y, rw - 8, 22, IDC_WM_RAD_OVER);
            SendMessageW(st->params->overwrite_originals ? st->hRadOver : st->hRadSubdir, BM_SETCHECK, BST_CHECKED, 0);
            if (dark) {
                // Allow WM_CTLCOLORSTATIC to paint light text on radio buttons under visual styles
                try_disable_theme(st->hRadSubdir);
                try_disable_theme(st->hRadOver);
            }
            y += 34;

            st->hProgress = CreateWindowExW(
                0, PROGRESS_CLASSW, L"", WS_CHILD | WS_VISIBLE,
                rx, y, rw, 18, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_WM_PROGRESS)),
                cs->hInstance, nullptr);
            y += 24;
            st->hLblStatus = makeCtrl(L"STATIC", L"Listo para aplicar.", 0, rx, y, rw, 20, IDC_WM_STATUS);

            // Bottom action buttons aligned with preview bottom
            st->hBtnApply = makeCtrl(L"BUTTON", L"Aplicar marca de agua", BS_DEFPUSHBUTTON | WS_TABSTOP,
                                     rx + rw - 260, 382, 166, 32, IDC_WM_APPLY);
            st->hBtnCancel = makeCtrl(L"BUTTON", L"Cancelar", BS_PUSHBUTTON | WS_TABSTOP,
                                      rx + rw - 86, 382, 86, 32, IDC_WM_CANCEL);

            st->initialized = true;
            update_live_preview(st);
            return 0;
        }
        case WM_ERASEBKGND: {
            if (st && st->params && st->params->dark_mode && st->hBrDarkBg) {
                HDC hdc = reinterpret_cast<HDC>(wp);
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(hdc, &rc, st->hBrDarkBg);
                return 1;
            }
            break;
        }
        case WM_CTLCOLORDLG: {
            if (st && st->params && st->params->dark_mode && st->hBrDarkBg) {
                return reinterpret_cast<LRESULT>(st->hBrDarkBg);
            }
            break;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            if (st && st->params && st->params->dark_mode && st->hBrDarkBg) {
                HDC hdc = reinterpret_cast<HDC>(wp);
                SetTextColor(hdc, kDarkTextColor);
                SetBkColor(hdc, kDarkBgColor);
                SetBkMode(hdc, OPAQUE);
                return reinterpret_cast<LRESULT>(st->hBrDarkBg);
            }
            break;
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            if (st && st->params && st->params->dark_mode && st->hBrDarkEdit) {
                HDC hdc = reinterpret_cast<HDC>(wp);
                SetTextColor(hdc, RGB(242, 242, 242));
                SetBkColor(hdc, kDarkEditColor);
                return reinterpret_cast<LRESULT>(st->hBrDarkEdit);
            }
            break;
        }
        case WM_HSCROLL: {
            if (st && reinterpret_cast<HWND>(lp) == st->hSliderOpacity) {
                int pos = static_cast<int>(SendMessageW(st->hSliderOpacity, TBM_GETPOS, 0, 0));
                std::wstring txt = std::to_wstring(pos) + L"%";
                SetWindowTextW(st->hLblOpacity, txt.c_str());
                if (st->initialized && !st->running && LOWORD(wp) != TB_ENDTRACK) {
                    update_live_preview(st);
                }
            }
            return 0;
        }
        case WM_COMMAND: {
            if (!st) break;
            int id = LOWORD(wp);
            int code = HIWORD(wp);

            if (st->initialized && !st->running) {
                if (id == IDC_WM_TEXT && code == EN_CHANGE) {
                    update_live_preview(st);
                    return 0;
                }
                if ((id == IDC_WM_POS || id == IDC_WM_SIZE || id == IDC_WM_COLOR) && code == CBN_SELCHANGE) {
                    update_live_preview(st);
                    return 0;
                }
            }

            if ((id == IDC_WM_APPLY || id == IDOK) && !st->running) {
                run_batch_watermark(st);
                return 0;
            }
            if ((id == IDC_WM_CANCEL || id == IDCANCEL) && !st->running) {
                st->closed = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_CLOSE: {
            if (st && !st->running) {
                st->closed = true;
                DestroyWindow(hwnd);
            }
            return 0;
        }
        case WM_DESTROY: {
            if (st) {
                delete st->preview_bmp;
                st->preview_bmp = nullptr;
                delete st->base_bmp;
                st->base_bmp = nullptr;
                if (st->hBrDarkBg) {
                    DeleteObject(st->hBrDarkBg);
                    st->hBrDarkBg = nullptr;
                }
                if (st->hBrDarkEdit) {
                    DeleteObject(st->hBrDarkEdit);
                    st->hBrDarkEdit = nullptr;
                }
                st->closed = true;
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int show_batch_watermark_dialog(HWND parent,
                                HINSTANCE hInst,
                                HFONT uiFont,
                                WatermarkDialogParams& params,
                                std::string& summary_utf8) {
    if (params.photo_paths_utf8.empty()) return 0;

    static bool registered = false;
    const wchar_t* clsName = L"FotoExifWatermarkDlg";
    const wchar_t* canvasClsName = L"FotoExifWmPreviewCanvas";
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = WatermarkWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = clsName;
        RegisterClassExW(&wc);

        WNDCLASSEXW pwc{};
        pwc.cbSize = sizeof(pwc);
        pwc.style = CS_HREDRAW | CS_VREDRAW;
        pwc.lpfnWndProc = PreviewCanvasWndProc;
        pwc.hInstance = hInst;
        pwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        pwc.hbrBackground = nullptr;
        pwc.lpszClassName = canvasClsName;
        RegisterClassExW(&pwc);

        registered = true;
    }

    WatermarkDlgState state;
    state.parent = parent;
    state.font = uiFont;
    state.params = &params;

    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE;
    const DWORD exStyle = WS_EX_DLGMODALFRAME;
    RECT rc{0, 0, 820, 428};
    AdjustWindowRectEx(&rc, style, FALSE, exStyle);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;

    RECT pr{};
    GetWindowRect(parent, &pr);
    int x = pr.left + (pr.right - pr.left - w) / 2;
    int y = pr.top + (pr.bottom - pr.top - h) / 2;

    // Keep dialog within the monitor work area
    HMONITOR hMon = MonitorFromWindow(parent, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hMon, &mi)) {
        x = std::clamp(x, static_cast<int>(mi.rcWork.left),
                       std::max(static_cast<int>(mi.rcWork.left), static_cast<int>(mi.rcWork.right) - w));
        y = std::clamp(y, static_cast<int>(mi.rcWork.top),
                       std::max(static_cast<int>(mi.rcWork.top), static_cast<int>(mi.rcWork.bottom) - h));
    }

    EnableWindow(parent, FALSE);
    HWND dlg = CreateWindowExW(
        exStyle,
        clsName,
        L"Marca de agua en bloque",
        style,
        x, y, w, h,
        parent, nullptr, hInst, &state);

    MSG msg;
    while (!state.closed && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    EnableWindow(parent, TRUE);
    SetForegroundWindow(parent);

    summary_utf8 = state.summary;
    return state.processed_ok;
}

} // namespace fotoexif
#endif
