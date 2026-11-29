#pragma once

#include <filesystem>
#include <string>

namespace vortex64 {

enum class ThemeMode : int {
    AutoWindows = 0,
    Dark = 1,
    Light = 2,
    ClassicBlue = 3
};

enum class StartupWindowMode : int {
    ShowMain = 0,
    MinimizeTaskbar = 1,
    MinimizeTray = 2
};

enum class UiLanguage : int {
    Russian = 0,
    English = 1
};

struct AppSettings {
    bool run_at_windows_startup = false;
    bool auto_load_driver = true;
    bool show_splash_on_start = false;
    bool minimize_to_tray = false;
    bool close_to_tray = false;
    bool auto_refresh_clocks = true;
    bool enable_smbus_spd = true;
    bool enable_ecam_pci = true;
    bool auto_check_updates = true;

    StartupWindowMode startup_window_mode = StartupWindowMode::ShowMain;
    ThemeMode theme_mode = ThemeMode::AutoWindows;
    UiLanguage language = UiLanguage::Russian;
    int ui_scale_percent = 100; // 75 .. 200
    int refresh_interval_ms = 1000;

    bool operator==(const AppSettings&) const = default;
};

class SettingsManager final {
public:
    [[nodiscard]] static std::filesystem::path default_config_path();
    [[nodiscard]] static AppSettings load(const std::filesystem::path& path = default_config_path());
    static bool save(const AppSettings& settings, const std::filesystem::path& path = default_config_path());

    /// Syncs HKCU\Software\Microsoft\Windows\CurrentVersion\Run\Vortex64 with run_at_windows_startup.
    static bool apply_windows_startup(bool enabled);

    /// Detects whether Windows apps use Light theme (AppsUseLightTheme == 1).
    [[nodiscard]] static bool is_windows_light_theme();
};

} // namespace vortex64
