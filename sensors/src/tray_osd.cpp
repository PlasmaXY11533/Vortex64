#include "vortex64/tray_osd.hpp"

#ifdef _WIN32
#include <shellapi.h>
#else
#include <cstdlib>
#endif

#include <algorithm>
#include <cstdio>
#include <cwchar>

namespace vortex64 {

#ifdef _WIN32

namespace {

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (len <= 1) return {};
    std::wstring out(static_cast<size_t>(len - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
    return out;
}

constexpr COLORREF kOsdTransparentKey = RGB(1, 2, 3);

} // namespace

// =========================================================================
// TrayIconManager
// =========================================================================

TrayIconManager::~TrayIconManager() {
    detach();
}

bool TrayIconManager::attach(HWND main_hwnd) {
    if (attached_) return true;
    owner_hwnd_ = main_hwnd;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = main_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_VORTEX64_TRAY;
    HICON app_icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101));
    nid.hIcon = app_icon ? app_icon : LoadIconW(nullptr, IDI_APPLICATION);
    std::wcsncpy(nid.szTip, L"Vortex64 Extreme", ARRAYSIZE(nid.szTip) - 1);

    if (!Shell_NotifyIconW(NIM_ADD, &nid)) {
        return false;
    }
    attached_ = true;
    return true;
}

void TrayIconManager::detach() {
    if (!attached_ || owner_hwnd_ == nullptr) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = owner_hwnd_;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    attached_ = false;
}

void TrayIconManager::update_tooltip(const std::vector<SensorReading>& sensors) {
    if (!attached_ || owner_hwnd_ == nullptr) return;

    std::string tip = "Vortex64:";
    int count = 0;
    for (const auto& s : sensors) {
        if (s.category == SensorCategory::Temperature || s.category == SensorCategory::Utilization) {
            char seg[48]{};
            std::snprintf(seg, sizeof(seg), "\n%s: %.0f%s", s.name.c_str(), s.current, s.unit.c_str());
            if (tip.size() + std::strlen(seg) < 124) {
                tip += seg;
                if (++count >= 4) break;
            }
        }
    }

    std::wstring wtip = utf8_to_wide(tip);
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = owner_hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_TIP;
    std::wcsncpy(nid.szTip, wtip.c_str(), ARRAYSIZE(nid.szTip) - 1);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIconManager::show_balloon(const std::string& title, const std::string& message) {
    if (!attached_ || owner_hwnd_ == nullptr) return;

    std::wstring wtitle = utf8_to_wide(title);
    std::wstring wmsg = utf8_to_wide(message);

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = owner_hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_WARNING;
    std::wcsncpy(nid.szInfoTitle, wtitle.c_str(), ARRAYSIZE(nid.szInfoTitle) - 1);
    std::wcsncpy(nid.szInfo, wmsg.c_str(), ARRAYSIZE(nid.szInfo) - 1);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIconManager::show_context_menu(HWND hwnd, bool osd_enabled) {
    POINT pt{};
    GetCursorPos(&pt);

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"Open Vortex64");
    AppendMenuW(menu, MF_STRING | (osd_enabled ? MF_CHECKED : 0), ID_TRAY_OSD, L"Toggle OSD Overlay");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"Exit");

    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
}

// =========================================================================
// OsdOverlayWindow
// =========================================================================

OsdOverlayWindow::~OsdOverlayWindow() {
    destroy();
}

LRESULT CALLBACK OsdOverlayWindow::OsdWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<OsdOverlayWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }

    if (msg == WM_PAINT && self != nullptr) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);

        RECT rc{};
        GetClientRect(hwnd, &rc);
        HBRUSH bg = CreateSolidBrush(kOsdTransparentKey);
        FillRect(hdc, &rc, bg);
        DeleteObject(bg);

        if (!self->current_text_.empty()) {
            SetBkMode(hdc, TRANSPARENT);
            HFONT old_font = self->font_ ? static_cast<HFONT>(SelectObject(hdc, self->font_)) : nullptr;

            // Shadow pass for high contrast over bright games/desktops
            RECT shadow_rc = rc;
            OffsetRect(&shadow_rc, 1, 1);
            SetTextColor(hdc, RGB(0, 0, 0));
            DrawTextW(hdc, self->current_text_.c_str(), -1, &shadow_rc, DT_LEFT | DT_TOP | DT_NOPREFIX);

            SetTextColor(hdc, self->current_color_);
            DrawTextW(hdc, self->current_text_.c_str(), -1, &rc, DT_LEFT | DT_TOP | DT_NOPREFIX);

            if (old_font) SelectObject(hdc, old_font);
        }

        EndPaint(hwnd, &ps);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool OsdOverlayWindow::set_enabled(bool enable, HINSTANCE hinst) {
    if (!enable) {
        if (hwnd_ != nullptr) {
            ShowWindow(hwnd_, SW_HIDE);
        }
        visible_ = false;
        return true;
    }

    if (hwnd_ == nullptr) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = OsdWndProc;
        wc.hInstance = hinst;
        wc.lpszClassName = L"Vortex64OsdOverlayClass";
        RegisterClassExW(&wc);

        hwnd_ = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            wc.lpszClassName,
            L"Vortex64 OSD",
            WS_POPUP,
            24, 24, 420, 320,
            nullptr, nullptr, hinst, this
        );
        if (hwnd_ == nullptr) {
            return false;
        }
        SetLayeredWindowAttributes(hwnd_, kOsdTransparentKey, 255, LWA_COLORKEY);
    }

    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    visible_ = true;
    return true;
}

void OsdOverlayWindow::update(const std::vector<SensorReading>& sensors, const OsdConfig& cfg) {
    if (!visible_ || hwnd_ == nullptr) return;

    if (font_ == nullptr || current_font_size_ != cfg.font_size) {
        if (font_) DeleteObject(font_);
        current_font_size_ = std::clamp(cfg.font_size, 10, 48);
        font_ = CreateFontW(
            -current_font_size_, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            NONANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Consolas"
        );
    }
    current_color_ = cfg.text_color;

    std::string text;
    int shown = 0;
    for (const auto& s : sensors) {
        bool selected = cfg.selected_sensor_ids.empty()
            ? (s.category == SensorCategory::Temperature || s.category == SensorCategory::Power || s.category == SensorCategory::Utilization)
            : (std::find(cfg.selected_sensor_ids.begin(), cfg.selected_sensor_ids.end(), s.id) != cfg.selected_sensor_ids.end());
        if (!selected) continue;

        char line[128]{};
        std::snprintf(line, sizeof(line), "%-22s %6.1f %s\n", s.name.c_str(), s.current, s.unit.c_str());
        text += line;
        if (++shown >= 12) break;
    }

    if (text.empty()) {
        text = "Vortex64 OSD: No active sensors\n";
    }

    current_text_ = utf8_to_wide(text);
    int height = std::max(60, (shown + 1) * (current_font_size_ + 6));
    SetWindowPos(hwnd_, HWND_TOPMOST, cfg.pos_x, cfg.pos_y, 460, height,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void OsdOverlayWindow::destroy() {
    if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
    }
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    visible_ = false;
}

#else // Linux / POSIX desktop notification fallback

TrayIconManager::~TrayIconManager() { detach(); }
bool TrayIconManager::attach(v64_wnd_t main_hwnd) { owner_hwnd_ = main_hwnd; attached_ = true; return true; }
void TrayIconManager::detach() { attached_ = false; owner_hwnd_ = nullptr; }
void TrayIconManager::update_tooltip(const std::vector<SensorReading>&) {}
void TrayIconManager::show_balloon(const std::string& title, const std::string& message) {
    std::string cmd = "notify-send '" + title + "' '" + message + "' 2>/dev/null &";
    int rc = std::system(cmd.c_str());
    (void)rc;
}
void TrayIconManager::show_context_menu(v64_wnd_t, bool) {}

OsdOverlayWindow::~OsdOverlayWindow() { destroy(); }
bool OsdOverlayWindow::set_enabled(bool enable, v64_inst_t) { visible_ = enable; return true; }
void OsdOverlayWindow::update(const std::vector<SensorReading>&, const OsdConfig&) {}
void OsdOverlayWindow::destroy() { visible_ = false; hwnd_ = nullptr; }

#endif // _WIN32

} // namespace vortex64
