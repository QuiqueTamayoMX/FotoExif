#include "settings.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>

namespace {

std::wstring get_settings_dir() {
    wchar_t path[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, path)) && path[0] != L'\0') {
        std::wstring dir(path);
        if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') {
            dir.push_back(L'\\');
        }
        dir += L"FotoExif";
        return dir;
    }
    const wchar_t* env = _wgetenv(L"APPDATA");
    if (env && env[0] != L'\0') {
        std::wstring dir(env);
        if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') {
            dir.push_back(L'\\');
        }
        dir += L"FotoExif";
        return dir;
    }
    return {};
}

std::wstring get_settings_path() {
    std::wstring dir = get_settings_dir();
    if (dir.empty()) return {};
    return dir + L"\\config.ini";
}

bool read_utf8_file(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || size.QuadPart > 1024 * 1024) {
        CloseHandle(h);
        return false;
    }

    out.resize(static_cast<size_t>(size.QuadPart));
    DWORD total = 0;
    while (total < static_cast<DWORD>(out.size())) {
        DWORD chunk = 0;
        if (!ReadFile(h, out.data() + total, static_cast<DWORD>(out.size()) - total, &chunk, nullptr)) {
            CloseHandle(h);
            return false;
        }
        if (chunk == 0) break;
        total += chunk;
    }
    out.resize(total);
    CloseHandle(h);
    return true;
}

bool write_utf8_file(const std::wstring& path, const std::string& content) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    DWORD total = 0;
    while (total < static_cast<DWORD>(content.size())) {
        DWORD written = 0;
        if (!WriteFile(h, content.data() + total, static_cast<DWORD>(content.size()) - total, &written, nullptr)) {
            CloseHandle(h);
            return false;
        }
        if (written == 0) break;
        total += written;
    }
    CloseHandle(h);
    return total == static_cast<DWORD>(content.size());
}

std::string trim_copy(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string sanitize_value(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\r' || c == '\n') continue;
        out.push_back(c);
    }
    return out;
}

bool parse_bool(const std::string& v, bool fallback) {
    std::string t = trim_copy(v);
    if (t == "1" || t == "true" || t == "TRUE" || t == "yes" || t == "on") return true;
    if (t == "0" || t == "false" || t == "FALSE" || t == "no" || t == "off") return false;
    return fallback;
}

int parse_int(const std::string& v, int fallback) {
    std::string t = trim_copy(v);
    if (t.empty()) return fallback;
    char* end = nullptr;
    long val = std::strtol(t.c_str(), &end, 10);
    if (end == t.c_str() || *end != '\0') return fallback;
    return static_cast<int>(val);
}

} // namespace

void load_settings(AppSettings& out) {
    std::wstring path = get_settings_path();
    if (path.empty()) return;

    std::string content;
    if (!read_utf8_file(path, content)) return;

    // Strip optional UTF-8 BOM
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
        content.erase(0, 3);
    }

    std::istringstream iss(content);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::string trimmed = trim_copy(line);
        if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#' || trimmed[0] == '[') {
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key = trim_copy(line.substr(0, eq));
        std::string val = line.substr(eq + 1);
        // Strip trailing CR if present
        while (!val.empty() && (val.back() == '\r' || val.back() == '\n')) {
            val.pop_back();
        }

        if (key == "last_dir") {
            out.last_dir = val;
        } else if (key == "dark_mode") {
            out.dark_mode = parse_bool(val, out.dark_mode);
        } else if (key == "large_font") {
            out.large_font = parse_bool(val, out.large_font);
        } else if (key == "watermark_text") {
            out.watermark_text = val;
        } else if (key == "watermark_pos") {
            out.watermark_pos = parse_int(val, out.watermark_pos);
        } else if (key == "watermark_size") {
            out.watermark_size = parse_int(val, out.watermark_size);
        } else if (key == "watermark_opacity") {
            out.watermark_opacity = std::clamp(parse_int(val, out.watermark_opacity), 0, 100);
        } else if (key == "watermark_color") {
            out.watermark_color = parse_int(val, out.watermark_color);
        } else if (key == "watermark_overwrite") {
            out.watermark_overwrite = parse_bool(val, out.watermark_overwrite);
        }
    }
}

void save_settings(const AppSettings& s) {
    std::wstring dir = get_settings_dir();
    if (dir.empty()) return;

    CreateDirectoryW(dir.c_str(), nullptr);

    std::ostringstream oss;
    oss << "[FotoExif]\n";
    oss << "last_dir=" << sanitize_value(s.last_dir) << "\n";
    oss << "dark_mode=" << (s.dark_mode ? 1 : 0) << "\n";
    oss << "large_font=" << (s.large_font ? 1 : 0) << "\n";
    oss << "watermark_text=" << sanitize_value(s.watermark_text) << "\n";
    oss << "watermark_pos=" << s.watermark_pos << "\n";
    oss << "watermark_size=" << s.watermark_size << "\n";
    oss << "watermark_opacity=" << std::clamp(s.watermark_opacity, 0, 100) << "\n";
    oss << "watermark_color=" << s.watermark_color << "\n";
    oss << "watermark_overwrite=" << (s.watermark_overwrite ? 1 : 0) << "\n";

    std::wstring path = dir + L"\\config.ini";
    std::wstring tmp_path = dir + L"\\config.ini.tmp";
    std::string data = oss.str();

    if (write_utf8_file(tmp_path, data)) {
        if (!MoveFileExW(tmp_path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tmp_path.c_str());
            write_utf8_file(path, data);
        }
    } else {
        write_utf8_file(path, data);
    }
}

#else

void load_settings(AppSettings& out) {
    (void)out;
}

void save_settings(const AppSettings& s) {
    (void)s;
}

#endif
