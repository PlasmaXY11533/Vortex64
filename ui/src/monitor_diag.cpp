#include "monitor_diag.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>

namespace vortex64 {

void MonitorDiagnosticsOverlay::open(v64_wnd_t host_hwnd, MonitorPattern initial) {
    current_ = initial;
    active_ = true;
    just_opened_ = true;
    host_hwnd_ = host_hwnd;

#ifdef _WIN32
    if (host_hwnd_ && !fullscreen_applied_) {
        saved_placement_.length = sizeof(WINDOWPLACEMENT);
        GetWindowPlacement(host_hwnd_, &saved_placement_);
        saved_style_ = GetWindowLongPtrW(host_hwnd_, GWL_STYLE);

        HMONITOR mon = MonitorFromWindow(host_hwnd_, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            LONG_PTR fs_style = (saved_style_ & ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU))
                              | WS_POPUP;
            SetWindowLongPtrW(host_hwnd_, GWL_STYLE, fs_style);
            SetWindowPos(
                host_hwnd_,
                HWND_TOPMOST,
                mi.rcMonitor.left,
                mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left,
                mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW
            );
            fullscreen_applied_ = true;
        }
    }
#endif
}

void MonitorDiagnosticsOverlay::close() {
    active_ = false;
    just_opened_ = false;
#ifdef _WIN32
    if (host_hwnd_ && fullscreen_applied_) {
        SetWindowLongPtrW(host_hwnd_, GWL_STYLE, saved_style_);
        SetWindowPos(host_hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        SetWindowPlacement(host_hwnd_, &saved_placement_);
        SetWindowPos(host_hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        fullscreen_applied_ = false;
    }
#endif
}

const char* MonitorDiagnosticsOverlay::pattern_name(MonitorPattern p) {
    switch (p) {
        case MonitorPattern::SolidRed:        return "Solid Red (Dead/Stuck Pixel)";
        case MonitorPattern::SolidGreen:      return "Solid Green (Dead/Stuck Pixel)";
        case MonitorPattern::SolidBlue:       return "Solid Blue (Dead/Stuck Pixel)";
        case MonitorPattern::SolidWhite:      return "Solid White (Uniformity / Dirty Screen)";
        case MonitorPattern::SolidBlack:      return "Solid Black (Backlight Bleed / Glow)";
        case MonitorPattern::SolidCyan:       return "Solid Cyan (CMYK)";
        case MonitorPattern::SolidMagenta:    return "Solid Magenta (CMYK)";
        case MonitorPattern::SolidYellow:     return "Solid Yellow (CMYK)";
        case MonitorPattern::GeometryGrid:    return "Geometry Alignment Grid & Sharpness";
        case MonitorPattern::RgbGradient:     return "256-Step RGB & Grayscale Gradient (Banding)";
        case MonitorPattern::GhostingChecker: return "Moving Ghosting & Burn-In Pattern";
        default:                              return "Pattern";
    }
}

void MonitorDiagnosticsOverlay::render() {
    if (!active_) return;

    if (ImGui::IsKeyPressed(ImGuiKey_Escape) ||
        (!just_opened_ && ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        close();
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) ||
        ImGui::IsKeyPressed(ImGuiKey_Space) ||
        (!just_opened_ && ImGui::IsMouseClicked(ImGuiMouseButton_Left))) {
        int next = (static_cast<int>(current_) + 1) % static_cast<int>(MonitorPattern::Count);
        current_ = static_cast<MonitorPattern>(next);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
        int prev = (static_cast<int>(current_) + static_cast<int>(MonitorPattern::Count) - 1) % static_cast<int>(MonitorPattern::Count);
        current_ = static_cast<MonitorPattern>(prev);
    }
    just_opened_ = false;

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::SetNextWindowFocus();

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration
                           | ImGuiWindowFlags_NoMove
                           | ImGuiWindowFlags_NoResize
                           | ImGuiWindowFlags_NoSavedSettings
                           | ImGuiWindowFlags_NoScrollbar;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    if (ImGui::Begin("##MonitorDiagFullscreen", nullptr, flags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p0 = vp->Pos;
        ImVec2 p1(p0.x + vp->Size.x, p0.y + vp->Size.y);
        float w = vp->Size.x;
        float h = vp->Size.y;

        auto fill_solid = [&](ImU32 col) {
            dl->AddRectFilled(p0, p1, col);
        };

        switch (current_) {
            case MonitorPattern::SolidRed:     fill_solid(IM_COL32(255, 0, 0, 255)); break;
            case MonitorPattern::SolidGreen:   fill_solid(IM_COL32(0, 255, 0, 255)); break;
            case MonitorPattern::SolidBlue:    fill_solid(IM_COL32(0, 0, 255, 255)); break;
            case MonitorPattern::SolidWhite:   fill_solid(IM_COL32(255, 255, 255, 255)); break;
            case MonitorPattern::SolidBlack:   fill_solid(IM_COL32(0, 0, 0, 255)); break;
            case MonitorPattern::SolidCyan:    fill_solid(IM_COL32(0, 255, 255, 255)); break;
            case MonitorPattern::SolidMagenta: fill_solid(IM_COL32(255, 0, 255, 255)); break;
            case MonitorPattern::SolidYellow:  fill_solid(IM_COL32(255, 255, 0, 255)); break;

            case MonitorPattern::GeometryGrid: {
                fill_solid(IM_COL32(12, 12, 14, 255));
                constexpr float step = 48.0f;
                for (float x = p0.x; x <= p1.x; x += step) {
                    dl->AddLine(ImVec2(x, p0.y), ImVec2(x, p1.y), IM_COL32(210, 210, 210, 255), 1.0f);
                }
                for (float y = p0.y; y <= p1.y; y += step) {
                    dl->AddLine(ImVec2(p0.x, y), ImVec2(p1.x, y), IM_COL32(210, 210, 210, 255), 1.0f);
                }
                ImVec2 c((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f);
                float r = std::min(w, h) * 0.38f;
                dl->AddCircle(c, r, IM_COL32(90, 200, 255, 255), 64, 2.0f);
                dl->AddCircle(c, r * 0.5f, IM_COL32(255, 160, 60, 255), 48, 2.0f);
                dl->AddRect(ImVec2(p0.x + 2, p0.y + 2), ImVec2(p1.x - 2, p1.y - 2), IM_COL32(255, 60, 60, 255), 0.0f, 0, 2.0f);
                break;
            }
            case MonitorPattern::RgbGradient: {
                fill_solid(IM_COL32(0, 0, 0, 255));
                float band_h = h / 4.0f;
                constexpr int steps = 256;
                float bw = w / static_cast<float>(steps);
                for (int i = 0; i < steps; ++i) {
                    int v = i;
                    float x0 = p0.x + i * bw;
                    float x1 = x0 + bw + 1.0f;
                    dl->AddRectFilled(ImVec2(x0, p0.y + band_h * 0), ImVec2(x1, p0.y + band_h * 1), IM_COL32(v, v, v, 255));
                    dl->AddRectFilled(ImVec2(x0, p0.y + band_h * 1), ImVec2(x1, p0.y + band_h * 2), IM_COL32(v, 0, 0, 255));
                    dl->AddRectFilled(ImVec2(x0, p0.y + band_h * 2), ImVec2(x1, p0.y + band_h * 3), IM_COL32(0, v, 0, 255));
                    dl->AddRectFilled(ImVec2(x0, p0.y + band_h * 3), ImVec2(x1, p0.y + band_h * 4), IM_COL32(0, 0, v, 255));
                }
                break;
            }
            case MonitorPattern::GhostingChecker: {
                fill_solid(IM_COL32(40, 48, 60, 255));
                ghost_x_ += ImGui::GetIO().DeltaTime * 520.0f;
                if (ghost_x_ > w) ghost_x_ = 0.0f;
                for (int lane = 0; lane < 4; ++lane) {
                    float ly = p0.y + (lane + 1) * (h / 5.0f);
                    float x = p0.x + std::fmod(ghost_x_ + lane * 180.0f, w);
                    dl->AddRectFilled(ImVec2(x, ly - 24), ImVec2(x + 64, ly + 24), IM_COL32(255, 255, 255, 255), 4.0f);
                    dl->AddRectFilled(ImVec2(x + 12, ly - 14), ImVec2(x + 52, ly + 14), IM_COL32(255, 70, 40, 255), 2.0f);
                }
                break;
            }
            default:
                break;
        }

        // Subtle floating HUD hint at top-left
        float scale = ImGui::GetIO().FontGlobalScale;
        ImGui::SetCursorScreenPos(ImVec2(p0.x + 16, p0.y + 16));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0.72f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        if (ImGui::BeginChild("MonHud", ImVec2(540.0f * scale, 64.0f * scale), ImGuiChildFlags_Borders)) {
            ImGui::TextUnformatted(pattern_name(current_));
            ImGui::TextColored(ImVec4(0.80f, 0.85f, 0.92f, 1.0f),
                               "Left Click / Space / Arrows: Next   |   Right Click / ESC: Exit");
        }
        ImGui::EndChild();
        ImGui::PopStyleColor(2);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

} // namespace vortex64
