#pragma once

#include <string>

struct AppSettings {
    std::string last_dir;
    bool dark_mode = false;       // false = Light Windows 10 Explorer, true = Dark
    bool large_font = false;      // false = Normal (10pt), true = Large (12pt)
    std::string watermark_text;
    int watermark_pos = 0;
    int watermark_size = 1;
    int watermark_opacity = 55;
    int watermark_color = 0;
    bool watermark_overwrite = false;
};

void load_settings(AppSettings& out);
void save_settings(const AppSettings& s);
