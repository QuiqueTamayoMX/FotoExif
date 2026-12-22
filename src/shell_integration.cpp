#include "shell_integration.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>

#include <vector>

namespace {

constexpr const wchar_t* kMenuLabel = L"Abrir con FotoExif";

constexpr const wchar_t* kShellKeys[] = {
    L"Software\\Classes\\Directory\\shell\\FotoExif",
    L"Software\\Classes\\Directory\\Background\\shell\\FotoExif",
    L"Software\\Classes\\SystemFileAssociations\\.jpg\\shell\\FotoExif",
    L"Software\\Classes\\SystemFileAssociations\\.jpeg\\shell\\FotoExif",
};

constexpr const wchar_t* kShellArgs[] = {
    L"%1",
    L"%V",
    L"%1",
    L"%1",
};

std::wstring get_exe_path() {
    std::vector<wchar_t> buf(MAX_PATH);
    for (;;) {
        DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return {};
        if (len < buf.size() - 1) {
            return std::wstring(buf.data(), len);
        }
        if (buf.size() >= 32768) return {};
        buf.resize(buf.size() * 2);
    }
}

std::string format_win32_error(const char* action, LONG err) {
    return std::string(action) + " (error Win32 " + std::to_string(err) + ")";
}

LONG set_reg_sz(HKEY hkey, const wchar_t* value_name, const std::wstring& data) {
    const DWORD bytes = static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t));
    return RegSetValueExW(
        hkey,
        value_name,
        0,
        REG_SZ,
        reinterpret_cast<const BYTE*>(data.c_str()),
        bytes);
}

bool install_one_entry(const wchar_t* base_subkey,
                       const std::wstring& exe_path,
                       const wchar_t* arg_placeholder,
                       std::string& error_msg) {
    HKEY hkey = nullptr;
    LONG rc = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        base_subkey,
        0,
        nullptr,
        REG_OPTION_NON_VOLATILE,
        KEY_WRITE,
        nullptr,
        &hkey,
        nullptr);
    if (rc != ERROR_SUCCESS) {
        error_msg = format_win32_error("No se pudo crear la clave de registro", rc);
        return false;
    }

    rc = set_reg_sz(hkey, nullptr, kMenuLabel);
    if (rc == ERROR_SUCCESS) {
        std::wstring icon_val = exe_path + L",0";
        rc = set_reg_sz(hkey, L"Icon", icon_val);
    }
    RegCloseKey(hkey);

    if (rc != ERROR_SUCCESS) {
        error_msg = format_win32_error("No se pudo escribir el valor de registro", rc);
        return false;
    }

    std::wstring cmd_subkey = std::wstring(base_subkey) + L"\\command";
    HKEY hcmd = nullptr;
    rc = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        cmd_subkey.c_str(),
        0,
        nullptr,
        REG_OPTION_NON_VOLATILE,
        KEY_WRITE,
        nullptr,
        &hcmd,
        nullptr);
    if (rc != ERROR_SUCCESS) {
        error_msg = format_win32_error("No se pudo crear la clave command", rc);
        return false;
    }

    std::wstring cmd_val = L"\"" + exe_path + L"\" \"" + arg_placeholder + L"\"";
    rc = set_reg_sz(hcmd, nullptr, cmd_val);
    RegCloseKey(hcmd);

    if (rc != ERROR_SUCCESS) {
        error_msg = format_win32_error("No se pudo escribir el comando de registro", rc);
        return false;
    }
    return true;
}

} // namespace

bool is_shell_integrated() {
    std::wstring cmd_subkey = std::wstring(kShellKeys[0]) + L"\\command";
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, cmd_subkey.c_str(), 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    LONG rc = RegQueryValueExW(hkey, nullptr, nullptr, &type, nullptr, &size);
    RegCloseKey(hkey);
    return rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size > sizeof(wchar_t);
}

bool install_shell_integration(std::string& error_msg) {
    error_msg.clear();
    std::wstring exe_path = get_exe_path();
    if (exe_path.empty()) {
        error_msg = "No se pudo obtener la ruta del ejecutable.";
        return false;
    }

    for (size_t i = 0; i < sizeof(kShellKeys) / sizeof(kShellKeys[0]); ++i) {
        if (!install_one_entry(kShellKeys[i], exe_path, kShellArgs[i], error_msg)) {
            return false;
        }
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

bool remove_shell_integration(std::string& error_msg) {
    error_msg.clear();
    for (const wchar_t* subkey : kShellKeys) {
        LONG rc = RegDeleteTreeW(HKEY_CURRENT_USER, subkey);
        if (rc != ERROR_SUCCESS && rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND) {
            error_msg = format_win32_error("No se pudo eliminar la clave de registro", rc);
            return false;
        }
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

#else

bool is_shell_integrated() {
    return false;
}

bool install_shell_integration(std::string& error_msg) {
    error_msg = "La integracion con el Explorador solo esta disponible en Windows.";
    return false;
}

bool remove_shell_integration(std::string& error_msg) {
    error_msg = "La integracion con el Explorador solo esta disponible en Windows.";
    return false;
}

#endif
