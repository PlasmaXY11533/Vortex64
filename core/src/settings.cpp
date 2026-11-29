#include "vortex64/settings.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>

namespace vortex64 {

namespace {

constexpr const wchar_t* kSectionGeneral = L"General";
constexpr const wchar_t* kRunRegKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunValueName = L"Vortex64";

void write_int(const wchar_t* key, int val, const wchar_t* path) {
    wchar_t buf[32]{};
    std::swprintf(buf, 32, L"%d", val);
    WritePrivateProfileStringW(kSectionGeneral, key, buf, path);
}

} // namespace

std::filesystem::path SettingsManager::default_config_path() {
    wchar_t module_path[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, module_path, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(module_path).parent_path() / L"vortex64.ini";
    }
    return std::filesystem::current_path() / L"vortex64.ini";
}

AppSettings SettingsManager::load(const std::filesystem::path& path) {
    AppSettings s;
    std::wstring p = path.wstring();

    s.run_at_windows_startup = GetPrivateProfileIntW(kSectionGeneral, L"RunAtStartup", 0, p.c_str()) != 0;
    s.auto_load_driver       = GetPrivateProfileIntW(kSectionGeneral, L"AutoLoadDriver", 1, p.c_str()) != 0;
    s.show_splash_on_start   = GetPrivateProfileIntW(kSectionGeneral, L"ShowSplash", 0, p.c_str()) != 0;
    s.minimize_to_tray       = GetPrivateProfileIntW(kSectionGeneral, L"MinimizeToTray", 0, p.c_str()) != 0;
    s.close_to_tray          = GetPrivateProfileIntW(kSectionGeneral, L"CloseToTray", 0, p.c_str()) != 0;
    s.auto_refresh_clocks    = GetPrivateProfileIntW(kSectionGeneral, L"AutoRefreshClocks", 1, p.c_str()) != 0;
    s.enable_smbus_spd       = GetPrivateProfileIntW(kSectionGeneral, L"EnableSmbusSpd", 1, p.c_str()) != 0;
    s.enable_ecam_pci        = GetPrivateProfileIntW(kSectionGeneral, L"EnableEcamPci", 1, p.c_str()) != 0;

    int win_mode = static_cast<int>(GetPrivateProfileIntW(kSectionGeneral, L"StartupWindowMode", 0, p.c_str()));
    s.startup_window_mode = static_cast<StartupWindowMode>(std::clamp(win_mode, 0, 2));

    int theme = static_cast<int>(GetPrivateProfileIntW(kSectionGeneral, L"ThemeMode", 0, p.c_str()));
    s.theme_mode = static_cast<ThemeMode>(std::clamp(theme, 0, 3));

    int lang = static_cast<int>(GetPrivateProfileIntW(kSectionGeneral, L"Language", 0, p.c_str()));
    s.language = static_cast<UiLanguage>(std::clamp(lang, 0, 1));

    int scale = static_cast<int>(GetPrivateProfileIntW(kSectionGeneral, L"UiScalePercent", 100, p.c_str()));
    s.ui_scale_percent = std::clamp(scale, 75, 200);

    int interval = static_cast<int>(GetPrivateProfileIntW(kSectionGeneral, L"RefreshIntervalMs", 1000, p.c_str()));
    s.refresh_interval_ms = std::clamp(interval, 250, 10000);

    return s;
}

bool SettingsManager::save(const AppSettings& s, const std::filesystem::path& path) {
    std::wstring p = path.wstring();
    write_int(L"RunAtStartup",      s.run_at_windows_startup ? 1 : 0, p.c_str());
    write_int(L"AutoLoadDriver",    s.auto_load_driver ? 1 : 0, p.c_str());
    write_int(L"ShowSplash",        s.show_splash_on_start ? 1 : 0, p.c_str());
    write_int(L"MinimizeToTray",    s.minimize_to_tray ? 1 : 0, p.c_str());
    write_int(L"CloseToTray",       s.close_to_tray ? 1 : 0, p.c_str());
    write_int(L"AutoRefreshClocks", s.auto_refresh_clocks ? 1 : 0, p.c_str());
    write_int(L"EnableSmbusSpd",    s.enable_smbus_spd ? 1 : 0, p.c_str());
    write_int(L"EnableEcamPci",     s.enable_ecam_pci ? 1 : 0, p.c_str());
    write_int(L"StartupWindowMode", static_cast<int>(s.startup_window_mode), p.c_str());
    write_int(L"ThemeMode",         static_cast<int>(s.theme_mode), p.c_str());
    write_int(L"Language",          static_cast<int>(s.language), p.c_str());
    write_int(L"UiScalePercent",    s.ui_scale_percent, p.c_str());
    write_int(L"RefreshIntervalMs", s.refresh_interval_ms, p.c_str());
    return true;
}

bool SettingsManager::apply_windows_startup(bool enabled) {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegKey, 0, KEY_SET_VALUE, &hkey) != ERROR_SUCCESS) {
        return false;
    }

    bool ok = false;
    if (enabled) {
        wchar_t exe_path[MAX_PATH]{};
        DWORD len = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            std::wstring quoted = std::wstring(L"\"") + exe_path + L"\"";
            ok = RegSetValueExW(
                hkey,
                kRunValueName,
                0,
                REG_SZ,
                reinterpret_cast<const BYTE*>(quoted.c_str()),
                static_cast<DWORD>((quoted.size() + 1) * sizeof(wchar_t))
            ) == ERROR_SUCCESS;
        }
    } else {
        LONG res = RegDeleteValueW(hkey, kRunValueName);
        ok = (res == ERROR_SUCCESS || res == ERROR_FILE_NOT_FOUND);
    }

    RegCloseKey(hkey);
    return ok;
}

bool SettingsManager::is_windows_light_theme() {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0,
            KEY_READ,
            &hkey) != ERROR_SUCCESS) {
        return false;
    }

    DWORD val = 0;
    DWORD sz = sizeof(val);
    DWORD type = 0;
    bool light = false;
    if (RegQueryValueExW(hkey, L"AppsUseLightTheme", nullptr, &type, reinterpret_cast<LPBYTE>(&val), &sz) == ERROR_SUCCESS &&
        type == REG_DWORD) {
        light = (val != 0);
    }
    RegCloseKey(hkey);
    return light;
}

} // namespace vortex64
