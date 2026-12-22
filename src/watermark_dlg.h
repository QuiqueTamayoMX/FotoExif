#pragma once

#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace fotoexif {

struct WatermarkDialogParams {
    std::vector<std::string> photo_paths_utf8;
    std::string text;
    int position = 0;
    int size_preset = 1;
    int opacity_percent = 55;
    int color = 0;
    bool overwrite_originals = false;
    bool dark_mode = false;
};

// Opens modal dialog with live preview. Updates `params` with user's chosen settings if applied.
// Returns number of photos successfully processed (0 if canceled).
int show_batch_watermark_dialog(HWND parent,
                                HINSTANCE hInst,
                                HFONT uiFont,
                                WatermarkDialogParams& params,
                                std::string& summary_utf8);

} // namespace fotoexif
#endif
