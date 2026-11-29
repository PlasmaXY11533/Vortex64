#pragma once

#include "vortex64/sensor_types.hpp"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace vortex64 {

constexpr UINT WM_VORTEX64_TRAY = WM_APP + 101;
constexpr UINT ID_TRAY_SHOW = 40001;
constexpr UINT ID_TRAY_OSD  = 40002;
constexpr UINT ID_TRAY_EXIT = 40003;

class TrayIconManager final {
public:
    ~TrayIconManager();

    bool attach(HWND main_hwnd);
    void detach();
    void update_tooltip(const std::vector<SensorReading>& sensors);
    void show_balloon(const std::string& title, const std::string& message);
    void show_context_menu(HWND hwnd, bool osd_enabled);

    [[nodiscard]] bool is_attached() const noexcept { return attached_; }

private:
    HWND owner_hwnd_ = nullptr;
    bool attached_ = false;
};

struct OsdConfig {
    bool enabled = false;
    int pos_x = 24;
    int pos_y = 24;
    int font_size = 16;
    COLORREF text_color = RGB(110, 235, 140);
    std::vector<std::string> selected_sensor_ids;
};

class OsdOverlayWindow final {
public:
    ~OsdOverlayWindow();

    bool set_enabled(bool enable, HINSTANCE hinst);
    void update(const std::vector<SensorReading>& sensors, const OsdConfig& cfg);
    void destroy();

    [[nodiscard]] bool is_visible() const noexcept { return hwnd_ != nullptr && visible_; }

private:
    static LRESULT CALLBACK OsdWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    HWND hwnd_ = nullptr;
    HFONT font_ = nullptr;
    int current_font_size_ = 0;
    COLORREF current_color_ = RGB(110, 235, 140);
    std::wstring current_text_;
    bool visible_ = false;
};

} // namespace vortex64
