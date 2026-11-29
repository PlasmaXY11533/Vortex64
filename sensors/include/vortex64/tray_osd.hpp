#pragma once

#include "vortex64/sensor_types.hpp"

#ifdef _WIN32
#include <windows.h>
using v64_wnd_t = HWND;
using v64_inst_t = HINSTANCE;
using v64_color_t = COLORREF;
constexpr uint32_t kV64DefaultOsdColor = RGB(110, 235, 140);
#else
using v64_wnd_t = void*;
using v64_inst_t = void*;
using v64_color_t = uint32_t;
constexpr uint32_t kV64DefaultOsdColor = (110U | (235U << 8) | (140U << 16));
#endif

#include <cstdint>
#include <string>
#include <vector>

namespace vortex64 {

constexpr unsigned int WM_VORTEX64_TRAY = 0x8000U + 101U;
constexpr unsigned int ID_TRAY_SHOW = 40001;
constexpr unsigned int ID_TRAY_OSD  = 40002;
constexpr unsigned int ID_TRAY_EXIT = 40003;

class TrayIconManager final {
public:
    ~TrayIconManager();

    bool attach(v64_wnd_t main_hwnd);
    void detach();
    void update_tooltip(const std::vector<SensorReading>& sensors);
    void show_balloon(const std::string& title, const std::string& message);
    void show_context_menu(v64_wnd_t hwnd, bool osd_enabled);

    [[nodiscard]] bool is_attached() const noexcept { return attached_; }

private:
    v64_wnd_t owner_hwnd_ = nullptr;
    bool attached_ = false;
};

struct OsdConfig {
    bool enabled = false;
    int pos_x = 24;
    int pos_y = 24;
    int font_size = 16;
    v64_color_t text_color = kV64DefaultOsdColor;
    std::vector<std::string> selected_sensor_ids;
};

class OsdOverlayWindow final {
public:
    ~OsdOverlayWindow();

    bool set_enabled(bool enable, v64_inst_t hinst);
    void update(const std::vector<SensorReading>& sensors, const OsdConfig& cfg);
    void destroy();

    [[nodiscard]] bool is_visible() const noexcept { return hwnd_ != nullptr && visible_; }

private:
#ifdef _WIN32
    static LRESULT CALLBACK OsdWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    HFONT font_ = nullptr;
    std::wstring current_text_;
#endif

    v64_wnd_t hwnd_ = nullptr;
    int current_font_size_ = 0;
    v64_color_t current_color_ = kV64DefaultOsdColor;
    bool visible_ = false;
};

} // namespace vortex64
