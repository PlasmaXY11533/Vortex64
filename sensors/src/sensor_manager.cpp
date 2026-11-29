#include "vortex64/sensor_manager.hpp"
#include "vortex64/driver_interface.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <cstdlib>
#include <fstream>
#endif

#include <cstdio>

namespace vortex64 {

void SensorManager::initialize(DriverInterface* driver) {
    shm_.init();
    if (driver != nullptr && driver->is_open()) {
        superio_.detect(*driver);
    }
    load_panel_layout();
    seed_default_panel_if_empty();
}

void SensorManager::record_sample(
    const std::string& id,
    const std::string& name,
    const std::string& source,
    SensorCategory cat,
    const std::string& unit,
    double value,
    bool throttle,
    const std::string& display_text
) {
    for (auto& s : sensors_) {
        if (s.id == id) {
            s.name = name;
            s.source = source;
            s.display_text = display_text;
            s.record(value, throttle);
            return;
        }
    }

    SensorReading r;
    r.id = id;
    r.name = name;
    r.source = source;
    r.category = cat;
    r.unit = unit;
    r.display_text = display_text;
    r.record(value, throttle);
    sensors_.push_back(std::move(r));
}

void SensorManager::poll_once(
    const CpuTopologyAndInfo& cpu,
    DriverInterface* driver,
    const AlertEngine::NotifyCallback& notify_cb
) {
    if (driver != nullptr && driver->is_open() && !superio_.detected()) {
        superio_.detect(*driver);
    }

    auto samples = probe_.poll(cpu, driver);
    for (const auto& s : samples) {
        record_sample(s.id, s.name, s.source, s.category, s.unit, s.value, s.throttling, s.display_text);
    }

    if (driver != nullptr && driver->is_open() && superio_.detected()) {
        auto sio_samples = superio_.poll(*driver);
        for (const auto& s : sio_samples) {
            record_sample(s.id, s.name, superio_.device_info().chip_name, s.category, s.unit, s.value);
        }
    }

    if (shm_export_enabled) {
        shm_.publish(sensors_, rtss_osd_enabled);
    }

    if (logger_.is_logging()) {
        logger_.log_row(sensors_);
    }

    alerts_.evaluate(alert_rules_, sensors_, notify_cb);

    if (http_.is_running()) {
        http_.update_snapshot(sensors_, panel_widgets_);
    }
}

void SensorManager::reset_statistics() {
    for (auto& s : sensors_) {
        s.reset_stats();
    }
}

std::filesystem::path SensorManager::default_panel_path() {
#ifdef _WIN32
    wchar_t module_path[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, module_path, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(module_path).parent_path() / L"sensorpanel.ini";
    }
    return std::filesystem::current_path() / L"sensorpanel.ini";
#else
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    const char* home = std::getenv("HOME");
    std::filesystem::path base = xdg ? std::filesystem::path(xdg)
                                     : (home ? std::filesystem::path(home) / ".config" : std::filesystem::current_path());
    return base / "vortex64" / "sensorpanel.ini";
#endif
}

void SensorManager::seed_default_panel_if_empty() {
    if (!panel_widgets_.empty()) return;

    panel_widgets_.push_back({next_widget_id_++, "os_cpu_load", "CPU Load", PanelWidgetType::RadialGauge,
                              20.0f, 20.0f, 170.0f, 150.0f, 0.0f, 100.0f, {0.24f, 0.72f, 1.0f, 1.0f}});
    panel_widgets_.push_back({next_widget_id_++, "os_ram_load", "RAM Usage", PanelWidgetType::ProgressBar,
                              210.0f, 20.0f, 240.0f, 70.0f, 0.0f, 100.0f, {0.35f, 0.85f, 0.48f, 1.0f}});
    panel_widgets_.push_back({next_widget_id_++, "cpu_avg_clock", "CPU Clock", PanelWidgetType::Sparkline,
                              210.0f, 105.0f, 240.0f, 110.0f, 500.0f, 6000.0f, {1.0f, 0.72f, 0.25f, 1.0f}});
    panel_widgets_.push_back({next_widget_id_++, "cpu_pkg_temp", "CPU Package Temp", PanelWidgetType::TextValue,
                              20.0f, 185.0f, 170.0f, 75.0f, 0.0f, 105.0f, {1.0f, 0.38f, 0.32f, 1.0f}});
}

void SensorManager::load_panel_layout(const std::filesystem::path& path) {
    panel_widgets_.clear();
#ifdef _WIN32
    std::wstring p = path.wstring();
    int count = static_cast<int>(GetPrivateProfileIntW(L"Panel", L"Count", 0, p.c_str()));
    for (int i = 0; i < count && i < 64; ++i) {
        wchar_t sec[32]{};
        std::swprintf(sec, 32, L"Widget%d", i);

        wchar_t sid_w[128]{};
        wchar_t lbl_w[128]{};
        GetPrivateProfileStringW(sec, L"SensorId", L"", sid_w, 128, p.c_str());
        GetPrivateProfileStringW(sec, L"Label", L"", lbl_w, 128, p.c_str());

        auto to_utf8 = [](const wchar_t* ws) -> std::string {
            int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
            if (n <= 1) return {};
            std::string s(static_cast<size_t>(n - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, ws, -1, s.data(), n, nullptr, nullptr);
            return s;
        };

        SensorPanelWidget w;
        w.id = next_widget_id_++;
        w.sensor_id = to_utf8(sid_w);
        w.label_override = to_utf8(lbl_w);
        w.type = static_cast<PanelWidgetType>(GetPrivateProfileIntW(sec, L"Type", 1, p.c_str()));
        w.x = static_cast<float>(GetPrivateProfileIntW(sec, L"X", 20, p.c_str()));
        w.y = static_cast<float>(GetPrivateProfileIntW(sec, L"Y", 20, p.c_str()));
        w.w = static_cast<float>(GetPrivateProfileIntW(sec, L"W", 220, p.c_str()));
        w.h = static_cast<float>(GetPrivateProfileIntW(sec, L"H", 80, p.c_str()));
        w.min_scale = static_cast<float>(GetPrivateProfileIntW(sec, L"Min", 0, p.c_str()));
        w.max_scale = static_cast<float>(GetPrivateProfileIntW(sec, L"Max", 100, p.c_str()));
        if (!w.sensor_id.empty()) {
            panel_widgets_.push_back(std::move(w));
        }
    }
#else
    (void)path;
#endif
}

bool SensorManager::save_panel_layout(const std::filesystem::path& path) const {
#ifdef _WIN32
    std::wstring p = path.wstring();
    wchar_t cnt_buf[32]{};
    std::swprintf(cnt_buf, 32, L"%zu", panel_widgets_.size());
    WritePrivateProfileStringW(L"Panel", L"Count", cnt_buf, p.c_str());

    auto to_wide = [](const std::string& s) -> std::wstring {
        if (s.empty()) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
        if (n <= 1) return {};
        std::wstring w(static_cast<size_t>(n - 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
        return w;
    };

    for (size_t i = 0; i < panel_widgets_.size(); ++i) {
        const auto& w = panel_widgets_[i];
        wchar_t sec[32]{};
        std::swprintf(sec, 32, L"Widget%zu", i);

        auto write_i = [&](const wchar_t* k, int v) {
            wchar_t b[32]{};
            std::swprintf(b, 32, L"%d", v);
            WritePrivateProfileStringW(sec, k, b, p.c_str());
        };
        WritePrivateProfileStringW(sec, L"SensorId", to_wide(w.sensor_id).c_str(), p.c_str());
        WritePrivateProfileStringW(sec, L"Label", to_wide(w.label_override).c_str(), p.c_str());
        write_i(L"Type", static_cast<int>(w.type));
        write_i(L"X", static_cast<int>(w.x));
        write_i(L"Y", static_cast<int>(w.y));
        write_i(L"W", static_cast<int>(w.w));
        write_i(L"H", static_cast<int>(w.h));
        write_i(L"Min", static_cast<int>(w.min_scale));
        write_i(L"Max", static_cast<int>(w.max_scale));
    }
    return true;
#else
    (void)path;
    return true;
#endif
}

} // namespace vortex64
