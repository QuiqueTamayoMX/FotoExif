#pragma once

#include <cstdint>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fotoexif {

struct RamTrimResult {
    uint64_t avail_before_mb = 0;
    uint64_t avail_after_mb  = 0;
    uint64_t total_mb        = 0;
    int trimmed_processes    = 0;
};

// 1-click safe RAM trim: trims inactive working sets of accessible user processes (never closes apps).
RamTrimResult trim_inactive_ram();

// Formats a friendly Spanish status message for RamTrimResult.
std::string format_ram_trim_message(const RamTrimResult& r);

#ifdef _WIN32
// Opens a safe modal dialog listing heavy user apps (with visible windows, never Windows system processes)
// so the user can gracefully close selected apps (WM_CLOSE) and trim RAM.
void show_ram_manager_dialog(HWND parent, HINSTANCE hInst, HFONT uiFont, bool dark_mode,
                             std::string& summary_utf8);
#endif

} // namespace fotoexif
