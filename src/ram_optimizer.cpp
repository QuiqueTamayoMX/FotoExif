#include "ram_optimizer.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <vector>

#ifdef _WIN32
#include <commctrl.h>
#include <psapi.h>
#include <tlhelp32.h>
#endif

namespace fotoexif {

std::string format_ram_trim_message(const RamTrimResult& r) {
    char buf[160];
    int64_t gained = static_cast<int64_t>(r.avail_after_mb) - static_cast<int64_t>(r.avail_before_mb);
    if (gained > 0) {
        std::snprintf(buf, sizeof(buf),
                      "RAM liberada: +%lld MB (%llu MB disponibles de %llu MB)",
                      static_cast<long long>(gained),
                      static_cast<unsigned long long>(r.avail_after_mb),
                      static_cast<unsigned long long>(r.total_mb));
    } else {
        std::snprintf(buf, sizeof(buf),
                      "RAM optimizada (%llu MB disponibles de %llu MB)",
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

std::wstring to_lower_w(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return s;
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

bool is_protected_system_exe(const std::wstring& exe_lower) {
    static const std::set<std::wstring> kProtected = {
        L"explorer.exe", L"dwm.exe", L"csrss.exe", L"winlogon.exe", L"wininit.exe",
        L"services.exe", L"lsass.exe", L"svchost.exe", L"smss.exe", L"system",
        L"taskmgr.exe", L"sihost.exe", L"shellexperiencehost.exe", L"startmenuexperiencehost.exe",
        L"searchhost.exe", L"searchui.exe", L"textinputhost.exe", L"ctfmon.exe",
        L"applicationframehost.exe", L"securityhealthsystray.exe", L"msmpeng.exe",
        L"fotoexif.exe"
    };
    return kProtected.count(exe_lower) > 0;
}

bool is_known_heavy_app(const std::wstring& exe_lower) {
    static const std::set<std::wstring> kHeavy = {
        L"chrome.exe", L"msedge.exe", L"firefox.exe", L"brave.exe", L"opera.exe",
        L"teams.exe", L"ms-teams.exe", L"spotify.exe", L"discord.exe", L"slack.exe",
        L"whatsapp.exe", L"telegram.exe", L"onedrive.exe", L"skype.exe", L"zoom.exe"
    };
    return kHeavy.count(exe_lower) > 0;
}

struct UserAppGroup {
    std::wstring exe_name;
    std::wstring exe_lower;
    std::wstring window_title;
    uint64_t total_ram_mb = 0;
    std::vector<HWND> windows;
    bool precheck = false;
};

struct EnumCtx {
    DWORD self_pid = 0;
    std::map<DWORD, std::vector<HWND>> pid_windows;
    std::map<DWORD, std::wstring> pid_title;
};

BOOL CALLBACK EnumTopWindowsProc(HWND hwnd, LPARAM lp) {
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    auto* ctx = reinterpret_cast<EnumCtx*>(lp);
    if (pid == 0 || pid == ctx->self_pid) return TRUE;

    std::wstring title(len + 1, L'\0');
    GetWindowTextW(hwnd, &title[0], len + 1);
    title.resize(len);

    ctx->pid_windows[pid].push_back(hwnd);
    if (ctx->pid_title.find(pid) == ctx->pid_title.end()) {
        ctx->pid_title[pid] = title;
    }
    return TRUE;
}

std::vector<UserAppGroup> scan_running_user_apps() {
    EnumCtx ctx;
    ctx.self_pid = GetCurrentProcessId();
    EnumWindows(EnumTopWindowsProc, reinterpret_cast<LPARAM>(&ctx));

    // Group by executable name so multi-process apps (Chrome/Edge/Firefox) show total RAM cleanly!
    std::map<std::wstring, UserAppGroup> groups;
    std::map<DWORD, std::wstring> pid_exe;
    std::map<DWORD, uint64_t> pid_ram;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                std::wstring exe = pe.szExeFile;
                std::wstring lower = to_lower_w(exe);
                if (is_protected_system_exe(lower)) continue;
                pid_exe[pe.th32ProcessID] = exe;

                HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pe.th32ProcessID);
                if (hProc) {
                    PROCESS_MEMORY_COUNTERS pmc{};
                    if (GetProcessMemoryInfo(hProc, &pmc, sizeof(pmc))) {
                        pid_ram[pe.th32ProcessID] = pmc.WorkingSetSize / (1024ULL * 1024ULL);
                    }
                    CloseHandle(hProc);
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    // Create groups for exes that have at least one visible top-level window
    for (const auto& kv : ctx.pid_windows) {
        DWORD pid = kv.first;
        auto it = pid_exe.find(pid);
        if (it == pid_exe.end()) continue;
        std::wstring lower = to_lower_w(it->second);
        auto& g = groups[lower];
        if (g.exe_name.empty()) {
            g.exe_name = it->second;
            g.exe_lower = lower;
            g.window_title = ctx.pid_title[pid];
        }
        for (HWND hw : kv.second) g.windows.push_back(hw);
    }

    // Sum RAM across all helper/renderer processes sharing the same exe name
    for (const auto& kv : pid_exe) {
        std::wstring lower = to_lower_w(kv.second);
        auto git = groups.find(lower);
        if (git != groups.end()) {
            git->second.total_ram_mb += pid_ram[kv.first];
        }
    }

    std::vector<UserAppGroup> out;
    for (auto& kv : groups) {
        kv.second.precheck = is_known_heavy_app(kv.second.exe_lower) || kv.second.total_ram_mb >= 180;
        out.push_back(std::move(kv.second));
    }

    std::sort(out.begin(), out.end(), [](const UserAppGroup& a, const UserAppGroup& b) {
        return a.total_ram_mb > b.total_ram_mb;
    });
    return out;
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
    std::vector<UserAppGroup> apps;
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
                  L"Marca las apps que deseas cerrar de forma segura (nunca se cierran procesos de Windows):",
                  static_cast<unsigned long long>(used),
                  static_cast<unsigned long long>(total),
                  pct,
                  static_cast<unsigned long long>(avail));
    SetWindowTextW(st->hLblInfo, buf);

    st->apps = scan_running_user_apps();
    ListView_DeleteAllItems(st->hList);
    for (int i = 0; i < static_cast<int>(st->apps.size()); ++i) {
        const auto& a = st->apps[i];
        LVITEMW lvi{};
        lvi.mask = LVIF_TEXT;
        lvi.iItem = i;
        lvi.pszText = const_cast<LPWSTR>(a.exe_name.c_str());
        ListView_InsertItem(st->hList, &lvi);

        std::wstring ram_s = std::to_wstring(a.total_ram_mb) + L" MB";
        ListView_SetItemText(st->hList, i, 1, const_cast<LPWSTR>(ram_s.c_str()));
        ListView_SetItemText(st->hList, i, 2, const_cast<LPWSTR>(a.window_title.c_str()));
        ListView_SetCheckState(st->hList, i, a.precheck ? TRUE : FALSE);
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
            col.pszText = const_cast<LPWSTR>(L"Aplicación"); col.cx = 155; col.fmt = LVCFMT_LEFT;
            ListView_InsertColumn(st->hList, 0, &col);
            col.pszText = const_cast<LPWSTR>(L"RAM"); col.cx = 82; col.fmt = LVCFMT_RIGHT;
            ListView_InsertColumn(st->hList, 1, &col);
            col.pszText = const_cast<LPWSTR>(L"Ventana abierta"); col.cx = 285; col.fmt = LVCFMT_LEFT;
            ListView_InsertColumn(st->hList, 2, &col);

            mk(0, L"BUTTON", L"Solo liberar RAM inactiva", BS_PUSHBUTTON, 16, 308, 178, 32, IDC_RAM_TRIM);
            mk(0, L"BUTTON", L"Cerrar seleccionadas + liberar RAM", BS_DEFPUSHBUTTON, 202, 308, 250, 32, IDC_RAM_CLOSE);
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
                int closed_apps = 0;
                for (int i = 0; i < static_cast<int>(st->apps.size()); ++i) {
                    if (ListView_GetCheckState(st->hList, i)) {
                        for (HWND target : st->apps[i].windows) {
                            PostMessageW(target, WM_CLOSE, 0, 0);
                        }
                        ++closed_apps;
                    }
                }
                if (closed_apps > 0) {
                    Sleep(600); // Give apps a moment to close cleanly
                }
                RamTrimResult res = trim_inactive_ram();
                st->summary = (closed_apps > 0
                    ? ("Se solicitó cerrar " + std::to_string(closed_apps) + " app(s). ")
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

    // Trim our own process working set first
    EmptyWorkingSet(GetCurrentProcess());
    ++r.trimmed_processes;

    // Safely trim accessible user processes (never fails or crashes if access denied)
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID == 0 || pe.th32ProcessID == GetCurrentProcessId()) continue;
                HANDLE hProc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                if (hProc) {
                    if (EmptyWorkingSet(hProc)) {
                        ++r.trimmed_processes;
                    }
                    CloseHandle(hProc);
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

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
        WS_EX_DLGMODALFRAME, cls, L"Liberar RAM y cerrar apps pesadas",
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
