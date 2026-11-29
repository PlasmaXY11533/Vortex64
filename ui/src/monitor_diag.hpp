#pragma once

#include <windows.h>

namespace vortex64 {

enum class MonitorPattern : int {
    SolidRed = 0,
    SolidGreen,
    SolidBlue,
    SolidWhite,
    SolidBlack,
    SolidCyan,
    SolidMagenta,
    SolidYellow,
    GeometryGrid,
    RgbGradient,
    GhostingChecker,
    Count
};

class MonitorDiagnosticsOverlay final {
public:
    void open(HWND host_hwnd, MonitorPattern initial = MonitorPattern::GeometryGrid);
    void close();
    [[nodiscard]] bool is_open() const noexcept { return active_; }

    /// Renders fullscreen borderless test patterns when active; ESC/right-click exits, Left/Right/Space/left-click cycles.
    void render();

    [[nodiscard]] static const char* pattern_name(MonitorPattern p);

private:
    bool active_ = false;
    bool just_opened_ = false;
    MonitorPattern current_ = MonitorPattern::GeometryGrid;
    float ghost_x_ = 0.0f;

    HWND host_hwnd_ = nullptr;
    bool fullscreen_applied_ = false;
    LONG_PTR saved_style_ = 0;
    WINDOWPLACEMENT saved_placement_{};
};

} // namespace vortex64
