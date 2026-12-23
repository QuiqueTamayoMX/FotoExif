#include "ram_optimizer.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <commctrl.h>
#endif

namespace fotoexif {

std::string format_ram_trim_message(const RamTrimResult& r) {
    char buf[160];
    int64_t gained = static_cast<int64_t>(r.avail_after_mb) - static_cast<int64_t>(r.avail_before_mb);
    if (gained > 0) {
        std::snprintf(buf, sizeof(buf),
                      "Memoria optimizada: +%lld MB (%llu MB disponibles de %llu MB)",
                      static_cast<long long>(gained),
                      static_cast<unsigned long long>(r.avail_after_mb),
                      static_cast<unsigned long long>(r.total_mb));
    } else {
        std::snprintf(buf, sizeof(buf),
                      "Memoria optimizada (%llu MB disponibles de %llu MB)",
                      static_cast<unsigned long long>(r.avail_after_mb),
                      static_cast<unsigned long long>(r.total_mb));
    }
    return buf;
}

#ifndef _WIN32

RamTrimResult trim_inactive_ram() {
    return RamTrimResult{};
}

#else

namespace {

std::wstring utf8_to_w_ram(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

void get_mem_mb(uint64_t& avail_mb, uint64_t& total_mb) {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        avail_mb = ms.ullAvailPhys / (1024ULL * 1024ULL);
        total_mb = ms.ullTotalPhys / (1024ULL * 1024ULL);
    } else {
        avail_mb = 0;
        total_mb = 0;
    }
}

struct OpenWindowEntry {
    HWND hwnd = nullptr;
    std::wstring title;
};

struct EnumWinCtx {
    DWORD self_pid = 0;
    std::vector<OpenWindowEntry> list;
};

BOOL CALLBACK EnumVisibleWindowsProc(HWND hwnd, LPARAM lp) {
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (exStyle & WS_EX_TOOLWINDOW) return TRUE;

    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    auto* ctx = reinterpret_cast<EnumWinCtx*>(lp);
    if (pid == 0 || pid == ctx->self_pid) return TRUE;

    std::wstring title(len + 1, L'\0');
    GetWindowTextW(hwnd, &title[0], len + 1);
    title.resize(len);

    // Skip Windows desktop shell windows
    if (title == L"Program Manager" || title == L"Windows Input Experience") return TRUE;

    ctx->list.push_back({hwnd, std::move(title)});
    return TRUE;
}

constexpr int IDC_RAM_INFO  = 2201;
constexpr int IDC_RAM_LIST  = 2202;
constexpr int IDC_RAM_TRIM  = 2203;
constexpr int IDC_RAM_CLOSE = 2204;
constexpr int IDC_RAM_DONE  = 2205;

struct RamDlgState {
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    bool dark_mode = false;
    HBRUSH hBg = nullptr;
    HWND hLblInfo = nullptr;
    HWND hList = nullptr;
    std::vector<OpenWindowEntry> windows;
    std::string summary;
    bool closed = false;
};

void refresh_ram_dialog(RamDlgState* st) {
    uint64_t avail = 0, total = 0;
    get_mem_mb(avail, total);
    uint64_t used = (total > avail) ? (total - avail) : 0;
    int pct = (total > 0) ? static_cast<int>(used * 100 / total) : 0;

    wchar_t buf[256];
    std::swprintf(buf, 256,
                  L"Memoria RAM en uso: %llu MB / %llu MB (%d%%)  —  Disponible: %llu MB\n"
                  L"Marca las ventanas que deseas cerrar de forma segura para liberar memoria:",
                  static_cast<unsigned long long>(used),
                  static_cast<unsigned long long>(total),
                  pct,
                  static_cast<unsigned long long>(avail));
    SetWindowTextW(st->hLblInfo, buf);

    EnumWinCtx ctx;
    ctx.self_pid = GetCurrentProcessId();
    EnumWindows(EnumVisibleWindowsProc, reinterpret_cast<LPARAM>(&ctx));
    st->windows = std::move(ctx.list);

    ListView_DeleteAllItems(st->hList);
    for (int i = 0; i < static_cast<int>(st->windows.size()); ++i) {
        LVITEMW lvi{};
        lvi.mask = LVIF_TEXT;
        lvi.iItem = i;
        lvi.pszText = const_cast<LPWSTR>(st->windows[i].title.c_str());
        ListView_InsertItem(st->hList, &lvi);
    }
}

LRESULT CALLBACK RamDlgProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<RamDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            st = reinterpret_cast<RamDlgState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            st->hwnd = hwnd;
            if (st->dark_mode) st->hBg = CreateSolidBrush(RGB(32, 32, 35));

            auto mk = [&](DWORD ex, const wchar_t* cls, const wchar_t* txt, DWORD style,
                          int x, int y, int w, int h, int id) -> HWND {
                HWND c = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style,
                                         x, y, w, h, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                         cs->hInstance, nullptr);
                SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
                return c;
            };

            st->hLblInfo = mk(0, L"STATIC", L"", 0, 16, 12, 548, 38, IDC_RAM_INFO);
            st->hList = mk(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                           LVS_REPORT | LVS_SHOWSELALWAYS, 16, 56, 548, 240, IDC_RAM_LIST);
            ListView_SetExtendedListViewStyle(
                st->hList, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
            if (st->dark_mode) {
                ListView_SetBkColor(st->hList, RGB(30, 30, 34));
                ListView_SetTextBkColor(st->hList, RGB(30, 30, 34));
                ListView_SetTextColor(st->hList, RGB(235, 235, 235));
            }

            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
            col.pszText = const_cast<LPWSTR>(L"Ventana abierta");
            col.cx = 520;
            col.fmt = LVCFMT_LEFT;
            ListView_InsertColumn(st->hList, 0, &col);

            mk(0, L"BUTTON", L"Optimizar memoria", BS_PUSHBUTTON, 16, 308, 160, 32, IDC_RAM_TRIM);
            mk(0, L"BUTTON", L"Cerrar ventanas seleccionadas", BS_DEFPUSHBUTTON, 184, 308, 268, 32, IDC_RAM_CLOSE);
            mk(0, L"BUTTON", L"Cerrar", BS_PUSHBUTTON, 462, 308, 102, 32, IDC_RAM_DONE);

            refresh_ram_dialog(st);
            return 0;
        }
        case WM_ERASEBKGND:
            if (st && st->dark_mode && st->hBg) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(reinterpret_cast<HDC>(wp), &rc, st->hBg);
                return 1;
            }
            break;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
            if (st && st->dark_mode && st->hBg) {
                HDC hdc = reinterpret_cast<HDC>(wp);
                SetTextColor(hdc, RGB(235, 235, 235));
                SetBkColor(hdc, RGB(32, 32, 35));
                return reinterpret_cast<LRESULT>(st->hBg);
            }
            break;
        case WM_COMMAND: {
            if (!st) break;
            int id = LOWORD(wp);
            if (id == IDC_RAM_TRIM) {
                RamTrimResult res = trim_inactive_ram();
                st->summary = format_ram_trim_message(res);
                refresh_ram_dialog(st);
                MessageBoxW(hwnd, utf8_to_w_ram(st->summary).c_str(), L"FotoExif — RAM", MB_ICONINFORMATION | MB_OK);
                return 0;
            }
            if (id == IDC_RAM_CLOSE) {
                int closed_wins = 0;
                for (int i = 0; i < static_cast<int>(st->windows.size()); ++i) {
                    if (ListView_GetCheckState(st->hList, i)) {
                        PostMessageW(st->windows[i].hwnd, WM_CLOSE, 0, 0);
                        ++closed_wins;
                    }
                }
                if (closed_wins > 0) Sleep(500);
                RamTrimResult res = trim_inactive_ram();
                st->summary = (closed_wins > 0
                    ? ("Se solicitó cerrar " + std::to_string(closed_wins) + " ventana(s). ")
                    : "") + format_ram_trim_message(res);
                refresh_ram_dialog(st);
                MessageBoxW(hwnd, utf8_to_w_ram(st->summary).c_str(), L"FotoExif — RAM", MB_ICONINFORMATION | MB_OK);
                return 0;
            }
            if (id == IDC_RAM_DONE) {
                st->closed = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            if (st) st->closed = true;
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st) {
                if (st->hBg) DeleteObject(st->hBg);
                st->closed = true;
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

RamTrimResult trim_inactive_ram() {
    RamTrimResult r;
    get_mem_mb(r.avail_before_mb, r.total_mb);

    // Only trim our own process working set (100% clean, zero foreign process handles)
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
    r.trimmed_processes = 1;

    get_mem_mb(r.avail_after_mb, r.total_mb);
    return r;
}

void show_ram_manager_dialog(HWND parent, HINSTANCE hInst, HFONT uiFont, bool dark_mode,
                             std::string& summary_utf8) {
    static bool registered = false;
    const wchar_t* cls = L"FotoExifRamMgrDlg";
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = RamDlgProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = cls;
        RegisterClassExW(&wc);
        registered = true;
    }

    RamDlgState st;
    st.font = uiFont;
    st.dark_mode = dark_mode;

    RECT pr{};
    GetWindowRect(parent, &pr);
    int w = 596, h = 392;
    int x = pr.left + (pr.right - pr.left - w) / 2;
    int y = pr.top + (pr.bottom - pr.top - h) / 2;

    EnableWindow(parent, FALSE);
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, cls, L"Liberar RAM y cerrar ventanas",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, w, h, parent, nullptr, hInst, &st);

    MSG msg;
    while (!st.closed && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    EnableWindow(parent, TRUE);
    SetForegroundWindow(parent);
    summary_utf8 = st.summary;
}

#endif // _WIN32

} // namespace fotoexif
