#include "app.hpp"
#include "page_hints.hpp"

#include "imgui.h"

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#else
#include <sys/sysinfo.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace vortex64 {

namespace {

void begin_kv_table(const char* id, float scale) {
    if (ImGui::BeginTable(id, 2,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
            ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 230.0f * scale);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
    }
}

void kv_row(const char* key, const std::string& val) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted(key);
    ImGui::TableSetColumnIndex(1);
    ImGui::TextUnformatted(val.empty() ? "-" : val.c_str());
}

void kv_row_fmt(const char* key, const char* fmt, ...) {
    char buf[512]{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    kv_row(key, buf);
}

void feature_badge(const char* name, bool supported, bool light_theme) {
    if (supported) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.48f, 0.27f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.14f, 0.48f, 0.27f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.14f, 0.48f, 0.27f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    } else {
        ImVec4 bg = light_theme ? ImVec4(0.84f, 0.85f, 0.88f, 0.8f) : ImVec4(0.20f, 0.21f, 0.24f, 0.6f);
        ImVec4 fg = light_theme ? ImVec4(0.42f, 0.44f, 0.48f, 1.0f) : ImVec4(0.65f, 0.67f, 0.70f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, bg);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, bg);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, bg);
        ImGui::PushStyleColor(ImGuiCol_Text, fg);
    }
    ImGui::SmallButton(name);
    ImGui::PopStyleColor(4);
}

std::string format_memory_size_mb(uint64_t mb) {
    if (mb >= 1024 && (mb % 1024) == 0) {
        return std::to_string(mb / 1024) + " GB (" + std::to_string(mb) + " MB)";
    }
    return std::to_string(mb) + " MB";
}

std::string format_bytes_gb(uint64_t bytes) {
    char buf[64]{};
    double gb = static_cast<double>(bytes) / 1e9;
    double gib = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
    std::snprintf(buf, sizeof(buf), "%.1f GB (%.1f GiB)", gb, gib);
    return buf;
}

bool contains_ci(const std::string& haystack, const char* needle) {
    if (needle == nullptr || needle[0] == '\0') return true;
    std::string h = haystack;
    std::string n = needle;
    std::transform(h.begin(), h.end(), h.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return h.find(n) != std::string::npos;
}

} // namespace

void Vortex64App::initialize(v64_wnd_t main_hwnd, v64_inst_t hinst, bool force_load_driver, bool smoke_test) {
    main_hwnd_ = main_hwnd;
    hinst_ = hinst;
    is_elevated_ = DriverInterface::is_process_elevated();
    settings_ = SettingsManager::load();
    draft_settings_ = settings_;

    auto& fonts = ImGui::GetIO().Fonts->Fonts;
    font_title_  = (fonts.Size > 1) ? fonts[1] : nullptr;
    font_metric_ = (fonts.Size > 2) ? fonts[2] : font_title_;
    font_small_  = (fonts.Size > 3) ? fonts[3] : nullptr;

    apply_theme_and_scale();

    if (settings_.minimize_to_tray || settings_.close_to_tray ||
        settings_.startup_window_mode == StartupWindowMode::MinimizeTray) {
        tray_.attach(main_hwnd_);
    }

    disk_drives_ = DiskBenchmark::enumerate_fixed_drives();
    last_sample_time_ = std::chrono::steady_clock::now();

    if (smoke_test) {
        cpu_ = CpuDetector::detect();
        hw_ready_.store(true, std::memory_order_release);
        status_banner_ = "Smoke Test Mode";
        return;
    }

    status_banner_ = tr("Инициализация драйвера и оборудования...", "Initializing driver & hardware...");
    start_async_hardware_init(force_load_driver || settings_.auto_load_driver);
    if (settings_.auto_check_updates) {
        start_update_check();
    }
}

void Vortex64App::shutdown() {
    monitor_diag_.close();
    hw_cancel_.store(true);
    update_cancel_.store(true);
    stop_telemetry_worker();
    if (hw_thread_.joinable()) hw_thread_.join();
    if (audit_thread_.joinable()) audit_thread_.join();
    if (update_thread_.joinable()) update_thread_.join();

    net_stability_.stop();
    bench_cancel_.store(true);
    if (bench_thread_.joinable()) bench_thread_.join();
    stress_engine_.stop();

    {
        std::lock_guard<std::mutex> lk(sensor_mutex_);
        sensor_mgr_.http_server().stop();
        sensor_mgr_.logger().stop();
        sensor_mgr_.shared_memory().shutdown();
    }
    osd_win_.destroy();
    tray_.detach();
}

void Vortex64App::start_async_hardware_init(bool install_if_needed) {
    if (hw_loading_.load()) return;

    stop_telemetry_worker();
    if (hw_thread_.joinable()) hw_thread_.join();

    hw_ready_.store(false, std::memory_order_release);
    hw_loading_.store(true, std::memory_order_release);
    hw_cancel_.store(false, std::memory_order_release);
    bool smbus_on = settings_.enable_smbus_spd;

    hw_thread_ = std::thread([this, install_if_needed, smbus_on]() {
        try_connect_driver(install_if_needed);
        if (hw_cancel_.load()) {
            hw_loading_.store(false, std::memory_order_release);
            return;
        }

        auto cpu_det = CpuDetector::detect();
        auto smbios_det = FirmwareDetector::detect_smbios();
        auto acpi_det = FirmwareDetector::detect_acpi();
        auto mem_det = smbus_on
            ? MemorySpdDetector::detect(driver_connected_ ? &driver_ : nullptr, smbios_det)
            : MemoryAndSpdInfo{};
        auto gpu_det = GpuDisplayDetector::detect();
        auto disk_det = StorageSmartDetector::detect();
        auto dev_det = DevicesNetworkDetector::detect();

        if (driver_connected_) {
            CpuDetector::sample_clocks(cpu_det, &driver_);
        }

        if (hw_cancel_.load()) {
            hw_loading_.store(false, std::memory_order_release);
            return;
        }

        {
            std::lock_guard<std::mutex> lk(hw_mutex_);
            cpu_ = std::move(cpu_det);
            smbios_ = std::move(smbios_det);
            acpi_ = std::move(acpi_det);
            mem_spd_ = std::move(mem_det);
            gpu_display_ = std::move(gpu_det);
            storage_drives_ = std::move(disk_det);
            devices_net_ = std::move(dev_det);
        }

        std::vector<SensorReading> init_sensors;
        bool sio_det = false;
        SuperIoDeviceInfo sio_info{};
        {
            std::lock_guard<std::mutex> lk(sensor_mutex_);
            sensor_mgr_.initialize(driver_connected_ ? &driver_ : nullptr);
            sensor_mgr_.poll_once(cpu_, driver_connected_ ? &driver_ : nullptr,
                [this](const std::string& title, const std::string& body) {
                    std::lock_guard<std::mutex> slk(snapshot_mutex_);
                    pending_balloons_.emplace_back(title, body);
                });
            init_sensors = sensor_mgr_.sensors();
            sio_det = sensor_mgr_.superio_detected();
            sio_info = sensor_mgr_.superio_info();
        }

        {
            std::lock_guard<std::mutex> slk(snapshot_mutex_);
            ui_sensors_ = std::move(init_sensors);
            ui_clocks_ = cpu_.logical_cpus;
            ui_tsc_mhz_ = cpu_.measured_tsc_mhz;
            ui_superio_detected_ = sio_det;
            ui_superio_info_ = std::move(sio_info);
        }

        hw_ready_.store(true, std::memory_order_release);
        hw_loading_.store(false, std::memory_order_release);
        telemetry_gen_.fetch_add(1, std::memory_order_release);
        start_telemetry_worker();
    });
}

void Vortex64App::start_telemetry_worker() {
    stop_telemetry_worker();
    telemetry_running_.store(true, std::memory_order_release);

    telemetry_thread_ = std::thread([this]() {
        CpuTopologyAndInfo local_cpu;
        {
            std::lock_guard<std::mutex> lk(hw_mutex_);
            local_cpu = cpu_;
        }

        while (telemetry_running_.load(std::memory_order_acquire)) {
            int wait_ms = std::clamp(settings_.refresh_interval_ms, 250, 5000);
            for (int elapsed = 0; elapsed < wait_ms && telemetry_running_.load(std::memory_order_acquire); elapsed += 50) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            if (!telemetry_running_.load(std::memory_order_acquire)) break;
            if (!settings_.auto_refresh_clocks) continue;

            DriverInterface* drv_ptr = driver_connected_ ? &driver_ : nullptr;
            CpuDetector::sample_clocks(local_cpu, drv_ptr);

            std::vector<SensorReading> sensors_copy;
            bool sio_det = false;
            SuperIoDeviceInfo sio_info{};
            {
                std::lock_guard<std::mutex> lk(sensor_mutex_);
                sensor_mgr_.poll_once(local_cpu, drv_ptr,
                    [this](const std::string& title, const std::string& body) {
                        std::lock_guard<std::mutex> slk(snapshot_mutex_);
                        pending_balloons_.emplace_back(title, body);
                    });
                sensors_copy = sensor_mgr_.sensors();
                sio_det = sensor_mgr_.superio_detected();
                sio_info = sensor_mgr_.superio_info();
            }

            {
                std::lock_guard<std::mutex> slk(snapshot_mutex_);
                ui_sensors_ = std::move(sensors_copy);
                ui_clocks_ = local_cpu.logical_cpus;
                ui_tsc_mhz_ = local_cpu.measured_tsc_mhz;
                ui_superio_detected_ = sio_det;
                ui_superio_info_ = std::move(sio_info);
            }
            telemetry_gen_.fetch_add(1, std::memory_order_release);
        }
    });
}

void Vortex64App::stop_telemetry_worker() {
    telemetry_running_.store(false, std::memory_order_release);
    if (telemetry_thread_.joinable()) {
        telemetry_thread_.join();
    }
}

void Vortex64App::sync_ui_snapshots() {
    uint64_t gen = telemetry_gen_.load(std::memory_order_acquire);
    if (gen == last_ui_telemetry_gen_) return;
    last_ui_telemetry_gen_ = gen;

    std::vector<std::pair<std::string, std::string>> balloons;
    {
        std::lock_guard<std::mutex> slk(snapshot_mutex_);
        if (hw_ready_.load(std::memory_order_acquire)) {
            cpu_.logical_cpus = ui_clocks_;
            cpu_.measured_tsc_mhz = ui_tsc_mhz_;
        }
        balloons.swap(pending_balloons_);
    }

    for (const auto& b : balloons) {
        if (!tray_.is_attached() && main_hwnd_ != nullptr) {
            tray_.attach(main_hwnd_);
        }
        tray_.show_balloon(b.first, b.second);
    }

    if (tray_.is_attached()) {
        tray_.update_tooltip(ui_sensors_);
    }
    if (sensor_mgr_.osd_config().enabled) {
        osd_win_.update(ui_sensors_, sensor_mgr_.osd_config());
    }
}

#ifdef _WIN32
void Vortex64App::handle_tray_message(LPARAM lparam) {
    if (lparam == WM_LBUTTONDBLCLK) {
        ShowWindow(main_hwnd_, SW_RESTORE);
        SetForegroundWindow(main_hwnd_);
    } else if (lparam == WM_RBUTTONUP) {
        tray_.show_context_menu(main_hwnd_, sensor_mgr_.osd_config().enabled);
    }
}
#endif

void Vortex64App::toggle_osd_from_tray() {
    OsdConfig cfg_copy{};
    {
        std::lock_guard<std::mutex> lk(sensor_mutex_);
        auto& cfg = sensor_mgr_.osd_config();
        cfg.enabled = !cfg.enabled;
        cfg_copy = cfg;
    }
    osd_win_.set_enabled(cfg_copy.enabled, hinst_);
    if (cfg_copy.enabled) {
        osd_win_.update(ui_sensors_, cfg_copy);
    }
}

std::array<float, 4> Vortex64App::clear_color() const noexcept {
    if (effective_light_theme_) {
        return {0.949f, 0.949f, 0.969f, 1.00f}; // Apple #F2F2F7
    }
    if (settings_.theme_mode == ThemeMode::ClassicBlue) {
        return {0.055f, 0.082f, 0.129f, 1.00f};
    }
    return {0.071f, 0.078f, 0.094f, 1.00f}; // Sequoia Obsidian #121418
}

void Vortex64App::apply_theme_and_scale() {
    ThemeMode mode = settings_.theme_mode;
    if (mode == ThemeMode::AutoWindows) {
        effective_light_theme_ = SettingsManager::is_windows_light_theme();
    } else {
        effective_light_theme_ = (mode == ThemeMode::Light);
    }

#ifdef _WIN32
    if (main_hwnd_) {
        BOOL dark_title = effective_light_theme_ ? FALSE : TRUE;
        DwmSetWindowAttribute(main_hwnd_, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark_title, sizeof(dark_title));
    }
#endif

    ImGuiIO& io = ImGui::GetIO();
    io.FontGlobalScale = static_cast<float>(settings_.ui_scale_percent) / 100.0f;

    ImGuiStyle style;
    if (effective_light_theme_) {
        ImGui::StyleColorsLight(&style);
        style.Colors[ImGuiCol_WindowBg]        = ImVec4(0.949f, 0.949f, 0.969f, 1.00f); // #F2F2F7
        style.Colors[ImGuiCol_ChildBg]         = ImVec4(1.000f, 1.000f, 1.000f, 1.00f); // #FFFFFF
        style.Colors[ImGuiCol_PopupBg]         = ImVec4(0.985f, 0.985f, 0.992f, 0.98f);
        style.Colors[ImGuiCol_Border]          = ImVec4(0.000f, 0.000f, 0.000f, 0.09f);
        style.Colors[ImGuiCol_FrameBg]         = ImVec4(0.898f, 0.902f, 0.922f, 1.00f);
        style.Colors[ImGuiCol_FrameBgHovered]  = ImVec4(0.840f, 0.855f, 0.890f, 1.00f);
        style.Colors[ImGuiCol_FrameBgActive]   = ImVec4(0.790f, 0.820f, 0.880f, 1.00f);
        style.Colors[ImGuiCol_Button]          = ImVec4(0.000f, 0.478f, 1.000f, 0.92f); // Apple Blue #007AFF
        style.Colors[ImGuiCol_ButtonHovered]   = ImVec4(0.000f, 0.435f, 0.940f, 1.00f);
        style.Colors[ImGuiCol_ButtonActive]    = ImVec4(0.000f, 0.370f, 0.820f, 1.00f);
        style.Colors[ImGuiCol_CheckMark]       = ImVec4(0.000f, 0.478f, 1.000f, 1.00f);
        style.Colors[ImGuiCol_SliderGrab]      = ImVec4(0.000f, 0.478f, 1.000f, 1.00f);
        style.Colors[ImGuiCol_Header]          = ImVec4(0.000f, 0.478f, 1.000f, 0.16f);
        style.Colors[ImGuiCol_HeaderHovered]   = ImVec4(0.000f, 0.478f, 1.000f, 0.24f);
        style.Colors[ImGuiCol_HeaderActive]    = ImVec4(0.000f, 0.478f, 1.000f, 0.32f);
        style.Colors[ImGuiCol_TableHeaderBg]   = ImVec4(0.925f, 0.935f, 0.955f, 1.00f);
        style.Colors[ImGuiCol_TableRowBg]      = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
        style.Colors[ImGuiCol_TableRowBgAlt]   = ImVec4(0.968f, 0.973f, 0.985f, 1.00f);
        style.Colors[ImGuiCol_TableBorderLight]= ImVec4(0.000f, 0.000f, 0.000f, 0.06f);
        style.Colors[ImGuiCol_TableBorderStrong]=ImVec4(0.000f, 0.000f, 0.000f, 0.10f);
        style.Colors[ImGuiCol_PlotHistogram]   = ImVec4(0.000f, 0.478f, 1.000f, 1.00f);
    } else if (mode == ThemeMode::ClassicBlue) {
        ImGui::StyleColorsDark(&style);
        style.Colors[ImGuiCol_WindowBg]        = ImVec4(0.055f, 0.082f, 0.129f, 1.00f);
        style.Colors[ImGuiCol_ChildBg]         = ImVec4(0.078f, 0.114f, 0.176f, 1.00f);
        style.Colors[ImGuiCol_PopupBg]         = ImVec4(0.086f, 0.125f, 0.192f, 0.98f);
        style.Colors[ImGuiCol_Border]          = ImVec4(0.420f, 0.650f, 0.950f, 0.14f);
        style.Colors[ImGuiCol_FrameBg]         = ImVec4(0.114f, 0.165f, 0.251f, 1.00f);
        style.Colors[ImGuiCol_FrameBgHovered]  = ImVec4(0.145f, 0.212f, 0.318f, 1.00f);
        style.Colors[ImGuiCol_FrameBgActive]   = ImVec4(0.176f, 0.259f, 0.388f, 1.00f);
        style.Colors[ImGuiCol_Button]          = ImVec4(0.086f, 0.451f, 0.902f, 0.90f);
        style.Colors[ImGuiCol_ButtonHovered]   = ImVec4(0.137f, 0.525f, 0.980f, 1.00f);
        style.Colors[ImGuiCol_ButtonActive]    = ImVec4(0.067f, 0.376f, 0.780f, 1.00f);
        style.Colors[ImGuiCol_CheckMark]       = ImVec4(0.240f, 0.620f, 1.000f, 1.00f);
        style.Colors[ImGuiCol_Header]          = ImVec4(0.118f, 0.471f, 1.000f, 0.28f);
        style.Colors[ImGuiCol_HeaderHovered]   = ImVec4(0.118f, 0.471f, 1.000f, 0.42f);
        style.Colors[ImGuiCol_HeaderActive]    = ImVec4(0.118f, 0.471f, 1.000f, 0.55f);
        style.Colors[ImGuiCol_TableHeaderBg]   = ImVec4(0.102f, 0.157f, 0.247f, 1.00f);
        style.Colors[ImGuiCol_TableRowBg]      = ImVec4(0.078f, 0.114f, 0.176f, 1.00f);
        style.Colors[ImGuiCol_TableRowBgAlt]   = ImVec4(0.094f, 0.137f, 0.208f, 1.00f);
        style.Colors[ImGuiCol_TableBorderLight]= ImVec4(1.000f, 1.000f, 1.000f, 0.05f);
        style.Colors[ImGuiCol_TableBorderStrong]=ImVec4(1.000f, 1.000f, 1.000f, 0.09f);
        style.Colors[ImGuiCol_PlotHistogram]   = ImVec4(0.196f, 0.588f, 1.000f, 1.00f);
    } else {
        // Apple macOS Sequoia Obsidian Dark
        ImGui::StyleColorsDark(&style);
        style.Colors[ImGuiCol_WindowBg]        = ImVec4(0.071f, 0.078f, 0.094f, 1.00f); // #121418
        style.Colors[ImGuiCol_ChildBg]         = ImVec4(0.098f, 0.110f, 0.133f, 1.00f); // #191C22
        style.Colors[ImGuiCol_PopupBg]         = ImVec4(0.118f, 0.129f, 0.157f, 0.98f);
        style.Colors[ImGuiCol_Border]          = ImVec4(1.000f, 1.000f, 1.000f, 0.08f);
        style.Colors[ImGuiCol_Separator]       = ImVec4(1.000f, 1.000f, 1.000f, 0.08f);
        style.Colors[ImGuiCol_FrameBg]         = ImVec4(0.137f, 0.153f, 0.188f, 1.00f); // #232730
        style.Colors[ImGuiCol_FrameBgHovered]  = ImVec4(0.173f, 0.192f, 0.235f, 1.00f);
        style.Colors[ImGuiCol_FrameBgActive]   = ImVec4(0.204f, 0.231f, 0.282f, 1.00f);
        style.Colors[ImGuiCol_Button]          = ImVec4(0.039f, 0.518f, 1.000f, 0.88f); // Apple Blue #0A84FF
        style.Colors[ImGuiCol_ButtonHovered]   = ImVec4(0.141f, 0.569f, 1.000f, 1.00f);
        style.Colors[ImGuiCol_ButtonActive]    = ImVec4(0.020f, 0.435f, 0.860f, 1.00f);
        style.Colors[ImGuiCol_CheckMark]       = ImVec4(0.039f, 0.518f, 1.000f, 1.00f);
        style.Colors[ImGuiCol_SliderGrab]      = ImVec4(0.039f, 0.518f, 1.000f, 1.00f);
        style.Colors[ImGuiCol_SliderGrabActive]= ImVec4(0.240f, 0.620f, 1.000f, 1.00f);
        style.Colors[ImGuiCol_Header]          = ImVec4(0.039f, 0.518f, 1.000f, 0.26f);
        style.Colors[ImGuiCol_HeaderHovered]   = ImVec4(0.039f, 0.518f, 1.000f, 0.38f);
        style.Colors[ImGuiCol_HeaderActive]    = ImVec4(0.039f, 0.518f, 1.000f, 0.52f);
        style.Colors[ImGuiCol_Tab]             = ImVec4(0.125f, 0.141f, 0.173f, 1.00f);
        style.Colors[ImGuiCol_TabHovered]      = ImVec4(0.039f, 0.518f, 1.000f, 0.45f);
        style.Colors[ImGuiCol_TabSelected]     = ImVec4(0.039f, 0.518f, 1.000f, 0.78f);
        style.Colors[ImGuiCol_TableHeaderBg]   = ImVec4(0.125f, 0.141f, 0.176f, 1.00f);
        style.Colors[ImGuiCol_TableRowBg]      = ImVec4(0.098f, 0.110f, 0.133f, 1.00f);
        style.Colors[ImGuiCol_TableRowBgAlt]   = ImVec4(0.116f, 0.129f, 0.157f, 1.00f);
        style.Colors[ImGuiCol_TableBorderLight]= ImVec4(1.000f, 1.000f, 1.000f, 0.05f);
        style.Colors[ImGuiCol_TableBorderStrong]=ImVec4(1.000f, 1.000f, 1.000f, 0.09f);
        style.Colors[ImGuiCol_PlotHistogram]   = ImVec4(0.039f, 0.518f, 1.000f, 1.00f);
        style.Colors[ImGuiCol_PlotLines]       = ImVec4(0.188f, 0.820f, 0.345f, 1.00f); // Apple Green
    }

    style.WindowRounding = 0.0f;
    style.ChildRounding = 10.0f;
    style.FrameRounding = 8.0f;
    style.PopupRounding = 10.0f;
    style.ScrollbarRounding = 8.0f;
    style.GrabRounding = 8.0f;
    style.TabRounding = 8.0f;
    style.ScrollbarSize = 11.0f;
    style.WindowPadding = ImVec2(14.0f, 12.0f);
    style.FramePadding = ImVec2(11.0f, 6.0f);
    style.ItemSpacing = ImVec2(10.0f, 7.0f);
    style.CellPadding = ImVec2(10.0f, 6.0f);
    style.IndentSpacing = 18.0f;
    style.FrameBorderSize = 0.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    ImGui::GetStyle() = style;
}

void Vortex64App::apply_and_save_settings(const AppSettings& next) {
    bool startup_changed = (settings_.run_at_windows_startup != next.run_at_windows_startup);
    bool smbus_changed = (settings_.enable_smbus_spd != next.enable_smbus_spd);
    settings_ = next;
    apply_theme_and_scale();
    SettingsManager::save(settings_);
    if (startup_changed) {
        SettingsManager::apply_windows_startup(settings_.run_at_windows_startup);
    }
    if (smbus_changed && settings_.enable_smbus_spd && !hw_loading_.load()) {
        auto sm = smbios_;
        bool drv_on = driver_connected_;
        std::thread([this, sm, drv_on]() {
            auto mem = MemorySpdDetector::detect(drv_on ? &driver_ : nullptr, sm);
            std::lock_guard<std::mutex> lk(hw_mutex_);
            mem_spd_ = std::move(mem);
        }).detach();
    }
}

void Vortex64App::try_connect_driver(bool install_if_needed) {
    bool ok = install_if_needed ? driver_.open_or_install() : driver_.open_existing();
    bool conn = ok && driver_.is_open();
    HWACCESS_VERSION_INFO ver{};
    bool has_v = false;
    std::string banner;

    if (conn) {
        if (auto v = driver_.get_version()) {
            ver = *v;
            has_v = true;
            char buf[128]{};
            std::snprintf(buf, sizeof(buf), "Ring-0 Driver v%u.%u.%u", v->major, v->minor, v->patch);
            banner = buf;
        }
    } else {
        if (install_if_needed && (driver_.last_error_code() == 577 || driver_.last_error_code() == 1275)) {
#ifdef _WIN32
            if (!driver_setup_prompt_shown_) {
                show_driver_setup_prompt_ = true;
                driver_setup_prompt_shown_ = true;
            }
#endif
            banner = tr(
                "Драйвер не подписан или testsigning выкл. (запустите scripts\\setup_dev_driver.ps1 -EnableTestSigning)",
                "Driver unsigned or testsigning off (run scripts\\setup_dev_driver.ps1 -EnableTestSigning)"
            );
        } else {
            banner = install_if_needed
                ? driver_.last_error_message()
                : tr("Режим Ring-3 (драйвер не загружен)", "Ring-3 Mode (driver not loaded)");
        }
    }

    std::lock_guard<std::mutex> lk(hw_mutex_);
    driver_connected_ = conn;
    driver_ver_ = ver;
    has_version_ = has_v;
    status_banner_ = std::move(banner);
}

void Vortex64App::ensure_audit_loaded(bool force_refresh) {
    if (audit_loading_.load(std::memory_order_acquire)) return;
    if (!audit_loaded_.load(std::memory_order_acquire) || force_refresh) {
        audit_loading_.store(true, std::memory_order_release);
        if (audit_thread_.joinable()) audit_thread_.join();
        audit_thread_ = std::thread([this]() {
            auto snap = SoftwareAuditDetector::detect_all();
            {
                std::lock_guard<std::mutex> lk(audit_mutex_);
                audit_ = std::move(snap);
            }
            audit_loaded_.store(true, std::memory_order_release);
            audit_loading_.store(false, std::memory_order_release);
        });
    }
}

bool Vortex64App::render_audit_loading_guard() {
    ensure_audit_loaded(false);
    if (!audit_loaded_.load(std::memory_order_acquire)) {
        ImGui::TextColored(ImVec4(0.45f, 0.78f, 1.0f, 1.0f), "%s",
                           tr("Сбор сведений о системе, ПО и безопасности...",
                              "Scanning Windows software, services, updates & security..."));
        return false;
    }
    return true;
}

void Vortex64App::render_frame() {
    sync_ui_snapshots();

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration
                           | ImGuiWindowFlags_NoMove
                           | ImGuiWindowFlags_NoResize
                           | ImGuiWindowFlags_NoSavedSettings
                           | ImGuiWindowFlags_NoBringToFrontOnFocus;

    if (ImGui::Begin("Vortex64Root", nullptr, flags)) {
        render_top_toolbar();
        ImGui::Separator();

        float scale = ImGui::GetIO().FontGlobalScale;
        float avail_h = ImGui::GetContentRegionAvail().y;
        ImGui::BeginChild("Sidebar", ImVec2(272.0f * scale, avail_h), ImGuiChildFlags_Borders);
        render_sidebar();
        ImGui::EndChild();

        ImGui::SameLine();

        ImGui::BeginChild("MainContent", ImVec2(0.0f, avail_h), ImGuiChildFlags_Borders);
        render_main_content();
        ImGui::EndChild();

        if (open_settings_popup_) {
            const char* modal_title = is_ru() ? "Настройки Vortex64###Vortex64SettingsModal"
                                              : "Vortex64 Settings###Vortex64SettingsModal";
            ImGui::OpenPopup(modal_title);
            settings_modal_open_ = true;
            open_settings_popup_ = false;
        }
        render_settings_modal();

#ifdef _WIN32
        if (show_driver_setup_prompt_) {
            ImGui::OpenPopup("###DriverSetupPromptModal");
            show_driver_setup_prompt_ = false;
        }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (ImGui::BeginPopupModal(
                is_ru() ? "Настройка драйвера hwaccess.sys###DriverSetupPromptModal"
                        : "hwaccess.sys Driver Setup###DriverSetupPromptModal",
                nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            static bool copied_cmd = false;
            static std::string cmd_str;
            if (cmd_str.empty()) {
                cmd_str = "powershell -NoProfile -ExecutionPolicy Bypass -File \"C:\\Users\\vadim\\Documents\\Antigravity Projects\\Vortex64\\scripts\\setup_dev_driver.ps1\" -EnableTestSigning";
                wchar_t exe_buf[MAX_PATH]{};
                if (GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0) {
                    std::filesystem::path exe_dir = std::filesystem::path(exe_buf).parent_path();
                    const std::filesystem::path candidates[] = {
                        exe_dir / L"scripts" / L"setup_dev_driver.ps1",
                        exe_dir.parent_path() / L"scripts" / L"setup_dev_driver.ps1",
                        exe_dir.parent_path().parent_path() / L"scripts" / L"setup_dev_driver.ps1",
                        std::filesystem::current_path() / L"scripts" / L"setup_dev_driver.ps1"
                    };
                    for (const auto& c : candidates) {
                        std::error_code ec;
                        if (std::filesystem::exists(c, ec)) {
                            cmd_str = "powershell -NoProfile -ExecutionPolicy Bypass -File \"" + c.string() + "\" -EnableTestSigning";
                            break;
                        }
                    }
                }
            }

            ImGui::TextWrapped("%s", tr(
                "Драйвер Ring-0 (hwaccess.sys) не загрузился: подпись не доверена или выключен режим testsigning.\n\n"
                "Как включить (один раз):",
                "Ring-0 driver (hwaccess.sys) failed to load: untrusted signature or testsigning is off.\n\n"
                "How to enable (one-time):"
            ));
            ImGui::BulletText("%s", tr("1. Откройте PowerShell от имени Администратора", "1. Open PowerShell as Administrator"));
            ImGui::BulletText("%s", tr("2. Вставьте (ПКМ или Ctrl+V на EN) и выполните команду:", "2. Paste and run the command below:"));
            ImGui::BulletText("%s", tr("3. Если скрипт включил testsigning - перезагрузите ПК.", "3. If testsigning was enabled, reboot your PC."));
            ImGui::Spacing();

            ImGui::SetNextItemWidth(520.0f * ImGui::GetIO().FontGlobalScale);
            ImGui::InputText("##DriverSetupCmd", cmd_str.data(), cmd_str.size() + 1, ImGuiInputTextFlags_ReadOnly);
            ImGui::Spacing();

            if (ImGui::Button(copied_cmd ? tr("Скопировано!", "Copied!") : tr("Скопировать команду", "Copy Command"))) {
                ImGui::SetClipboardText(cmd_str.c_str());
                copied_cmd = true;
            }
            ImGui::SameLine();
            if (ImGui::Button(tr("Продолжить в Ring-3", "Continue in Ring-3"))) {
                copied_cmd = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
#endif
    }
    ImGui::End();

    monitor_diag_.render();
}

void Vortex64App::render_top_toolbar() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImVec4 accent = effective_light_theme_ ? ImVec4(0.00f, 0.48f, 1.00f, 1.0f) : ImVec4(0.04f, 0.52f, 1.00f, 1.0f);

    if (font_title_) ImGui::PushFont(font_title_);
    ImGui::TextColored(accent, "Vortex64");
    if (font_title_) ImGui::PopFont();

    ImGui::SameLine();
    {
        // Translucent macOS status pill (Ring-0 / Ring-3)
        ImVec4 dot_col = driver_connected_ ? ImVec4(0.19f, 0.82f, 0.35f, 1.0f) : ImVec4(1.00f, 0.62f, 0.04f, 1.0f);
        ImVec4 pill_bg = driver_connected_ ? ImVec4(0.19f, 0.82f, 0.35f, 0.14f) : ImVec4(1.00f, 0.62f, 0.04f, 0.14f);
        ImGui::PushStyleColor(ImGuiCol_Button, pill_bg);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pill_bg);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, pill_bg);
        ImGui::PushStyleColor(ImGuiCol_Text, dot_col);
        char badge_txt[64]{};
        std::snprintf(badge_txt, sizeof(badge_txt), "%s (%s)",
                      driver_connected_ ? "Ring-0" : "Ring-3",
                      is_elevated_ ? tr("Админ", "Admin") : tr("Обычный", "User"));
        ImGui::SmallButton(badge_txt);
        ImGui::PopStyleColor(4);
    }

    ImGui::SameLine();
    bool is_hw_loading = hw_loading_.load(std::memory_order_acquire);
    ImVec4 neutral_btn = effective_light_theme_ ? ImVec4(0.86f, 0.87f, 0.90f, 1.0f) : ImVec4(0.18f, 0.20f, 0.24f, 1.0f);
    ImVec4 neutral_hov = effective_light_theme_ ? ImVec4(0.80f, 0.82f, 0.86f, 1.0f) : ImVec4(0.24f, 0.27f, 0.33f, 1.0f);
    ImVec4 neutral_txt = effective_light_theme_ ? ImVec4(0.10f, 0.12f, 0.15f, 1.0f) : ImVec4(0.92f, 0.94f, 0.98f, 1.0f);

    ImGui::BeginDisabled(is_hw_loading);
    ImGui::PushStyleColor(ImGuiCol_Button, neutral_btn);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, neutral_hov);
    ImGui::PushStyleColor(ImGuiCol_Text, neutral_txt);
    if (ImGui::Button(tr("Обновить", "Refresh"))) {
        start_async_hardware_init(false);
    }

    ImGui::SameLine();
    if (!driver_connected_) {
#ifdef _WIN32
        if (ImGui::Button(tr("Подключить hwaccess.sys", "Load hwaccess.sys"))) {
            if (!is_elevated_) {
                wchar_t exe_path[MAX_PATH]{};
                DWORD len = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
                if (len > 0 && len < MAX_PATH) {
                    std::wstring dir = std::filesystem::path(exe_path).parent_path().wstring();
                    HINSTANCE res = ShellExecuteW(
                        nullptr, L"runas", exe_path, L"--load-driver", dir.c_str(), SW_SHOWNORMAL);
                    if (reinterpret_cast<INT_PTR>(res) > 32) {
                        PostQuitMessage(0);
                    } else {
                        std::lock_guard<std::mutex> lk(hw_mutex_);
                        status_banner_ = tr("Требуются права Администратора (UAC отменён)",
                                            "Administrator privileges required (UAC cancelled)");
                    }
                }
            } else {
                start_async_hardware_init(true);
            }
        }
#else
        if (ImGui::Button(tr("Подключить /dev/cpu/msr", "Attach Kernel MSR"))) {
            start_async_hardware_init(true);
        }
#endif
    } else {
        if (ImGui::Button(tr("Отключить драйвер", "Disconnect Driver"))) {
            stop_telemetry_worker();
            driver_.close(false);
            {
                std::lock_guard<std::mutex> lk(hw_mutex_);
                driver_connected_ = false;
                has_version_ = false;
                status_banner_ = tr("Отключено от hwaccess.sys", "Disconnected from hwaccess.sys");
            }
            start_telemetry_worker();
        }
    }
    ImGui::PopStyleColor(3);
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::Checkbox(tr("Частоты", "Live Clocks"), &settings_.auto_refresh_clocks);

    ImGui::SameLine();
    if (ImGui::Button(tr("Отчёт...", "Report..."))) {
        active_page_ = NavPage::ReportWizard;
    }

    {
        UpdateCheckResult upd_snap;
        {
            std::lock_guard<std::mutex> lk(update_mutex_);
            upd_snap = update_result_;
        }
        if (upd_snap.update_available) {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.19f, 0.82f, 0.35f, 0.20f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.19f, 0.82f, 0.35f, 0.35f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.24f, 0.88f, 0.45f, 1.0f));
            std::string pill = tr("Обновление ", "Update ") + upd_snap.latest_tag;
            if (ImGui::SmallButton(pill.c_str())) {
                active_page_ = NavPage::Roadmap;
            }
            ImGui::PopStyleColor(3);
        }
    }

    ImGui::SameLine();
    std::string banner_copy;
    {
        std::lock_guard<std::mutex> lk(hw_mutex_);
        banner_copy = status_banner_;
    }
    if (font_small_) ImGui::PushFont(font_small_);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3.0f * scale);
    ImGui::TextDisabled("| %s", banner_copy.c_str());
    if (font_small_) ImGui::PopFont();
}

void Vortex64App::render_sidebar() {
    float scale = ImGui::GetIO().FontGlobalScale;
    float card_h = 128.0f * scale;
    float footer_h = card_h + ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 3.0f + 12.0f;

    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##SidebarFilter", tr("Поиск раздела...", "Search sections..."),
                             sidebar_filter_, sizeof(sidebar_filter_));
    ImGui::Spacing();

    float nav_h = std::max(60.0f, ImGui::GetContentRegionAvail().y - footer_h);
    hovered_sidebar_page_ = active_page_;
    ImVec4 accent = effective_light_theme_ ? ImVec4(0.00f, 0.48f, 1.00f, 1.0f) : ImVec4(0.04f, 0.52f, 1.00f, 1.0f);
    bool filtering = (sidebar_filter_[0] != '\0');

    if (ImGui::BeginChild("SidebarTree", ImVec2(0.0f, nav_h), ImGuiChildFlags_None)) {
        auto nav_item = [&](const char* label, NavPage page) {
            PageHintMeta meta = get_page_hint_meta(page, is_ru());
            if (filtering && !contains_ci(label, sidebar_filter_) &&
                !contains_ci(meta.data_summary, sidebar_filter_) &&
                !contains_ci(meta.use_case, sidebar_filter_)) {
                return;
            }
            bool selected = (active_page_ == page);
            if (selected) {
                ImGui::PushStyleColor(ImGuiCol_Header, accent);
                ImGui::PushStyleColor(ImGuiCol_HeaderHovered, accent);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Selectable(label, selected)) {
                active_page_ = page;
            }
            if (selected) {
                ImGui::PopStyleColor(3);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                hovered_sidebar_page_ = page;
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(360.0f * scale);
                ImGui::TextColored(accent, "%s", meta.title);
                ImGui::Separator();
                ImGui::TextDisabled("%s:", tr("Важные данные", "Key data"));
                ImGui::TextUnformatted(meta.data_summary);
                ImGui::Spacing();
                ImGui::TextDisabled("%s:", tr("Для чего используется", "Used for"));
                ImGui::TextUnformatted(meta.use_case);
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        };

        auto begin_group = [&](const char* ru_name, const char* en_name, bool default_open, const std::vector<const char*>& item_labels) -> bool {
            if (filtering) {
                bool any = false;
                for (const char* lbl : item_labels) {
                    if (contains_ci(lbl, sidebar_filter_)) { any = true; break; }
                }
                if (!any && !contains_ci(is_ru() ? ru_name : en_name, sidebar_filter_)) {
                    // Still allow matching via meta if needed by keeping nodes open when filtering
                }
                ImGui::SetNextItemOpen(true, ImGuiCond_Always);
            }
            ImGuiTreeNodeFlags tf = (default_open || filtering) ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None;
            return ImGui::TreeNodeEx(tr(ru_name, en_name), tf);
        };

        if (begin_group("Компьютер", "Computer", true, {tr("Суммарная информация", "Summary")})) {
            nav_item(tr("Суммарная информация", "Summary"), NavPage::ComputerSummary);
            ImGui::TreePop();
        }

        if (begin_group("Системная плата", "Motherboard & CPU", false, {})) {
            nav_item(tr("ЦП (Процессор)", "CPU"), NavPage::CpuDetails);
            nav_item("CPUID", NavPage::CpuidInspector);
            nav_item(tr("Системная плата и BIOS", "Motherboard & BIOS"), NavPage::MotherboardBios);
            nav_item(tr("Память и SPD", "Memory & SPD"), NavPage::MemoryAndSpd);
            nav_item(tr("ACPI и PCIe ECAM", "ACPI & PCIe ECAM"), NavPage::AcpiTables);
            ImGui::TreePop();
        }

        if (begin_group("Отображение", "Display", false, {})) {
            nav_item(tr("ГП и Мониторы (EDID)", "GPU & Monitors (EDID)"), NavPage::GpuAndDisplay);
            ImGui::TreePop();
        }

        if (begin_group("Хранение данных", "Storage", false, {})) {
            nav_item(tr("Диски и S.M.A.R.T.", "Drives & S.M.A.R.T."), NavPage::StorageSmart);
            ImGui::TreePop();
        }

        if (begin_group("Устройства и Сеть", "Devices & Network", false, {})) {
            nav_item(tr("Устройства PCI / PCIe", "PCI / PCIe Devices"), NavPage::PciDevices);
            nav_item(tr("Устройства USB", "USB Devices"), NavPage::UsbDevices);
            nav_item(tr("Сеть", "Network Adapters"), NavPage::NetworkAdapters);
            ImGui::TreePop();
        }

        if (begin_group("Мониторинг и датчики", "Sensors & Monitoring", false, {})) {
            nav_item(tr("Датчики (Live)", "Sensors (Live)"), NavPage::SensorsLive);
            nav_item("SensorPanel & RemoteSensor", NavPage::SensorPanelDesigner);
            nav_item(tr("OSD и системный трей", "OSD & System Tray"), NavPage::OsdAndTray);
            nav_item(tr("Оповещения (Alerts)", "Sensor Alerts"), NavPage::SensorAlerts);
            ImGui::TreePop();
        }

        if (begin_group("Программы, ОС и Аудит", "Software, OS & Security", false, {})) {
            nav_item(tr("ОС и Батарея", "OS & Battery"), NavPage::AuditOsBattery);
            nav_item(tr("Процессы", "Processes"), NavPage::AuditProcesses);
            nav_item(tr("Службы и Драйверы", "Services & Drivers"), NavPage::AuditServicesDrivers);
            nav_item(tr("Автозагрузка", "Startup (Reg & Tasks)"), NavPage::AuditStartup);
            nav_item(tr("Программы и Обновления", "Programs & Updates (KB)"), NavPage::AuditProgramsUpdates);
            nav_item(tr("Среда и Сертификаты", "Env Vars & Certificates"), NavPage::AuditEnvCerts);
            nav_item(tr("Безопасность", "Security (UAC/AV/BitLocker)"), NavPage::AuditSecurity);
            ImGui::TreePop();
        }

        if (begin_group("Тесты и Стресс-тест", "Benchmarks & Stability", false, {})) {
            nav_item(tr("Кэш и Память", "Cache & Memory Benchmark"), NavPage::BenchCacheMemory);
            nav_item(tr("Тесты ЦП и FPU", "CPU & FPU Benchmarks"), NavPage::BenchCpuFpu);
            nav_item("GPGPU Benchmark", NavPage::BenchGpgpu);
            nav_item(tr("Тест дисков", "Disk Benchmark"), NavPage::BenchDisk);
            nav_item(tr("Стабильность подключения к сети", "Network Speed & Stability"), NavPage::BenchNetwork);
            nav_item(tr("Тест стабильности системы", "System Stability Test"), NavPage::StabilityStress);
            nav_item(tr("Диагностика монитора", "Monitor Diagnostics"), NavPage::MonitorDiagnostics);
            ImGui::TreePop();
        }

        if (begin_group("Отчёты и Прогресс", "Reports & Status", false, {})) {
            nav_item(tr("Мастер отчётов", "Report Wizard"), NavPage::ReportWizard);
            nav_item(tr("Этапы разработки", "Implementation Roadmap"), NavPage::Roadmap);
            ImGui::TreePop();
        }
    }
    ImGui::EndChild();

    // Compact macOS-style summary card in sidebar footer
    PageHintMeta sb_meta = get_page_hint_meta(hovered_sidebar_page_, is_ru());
    ImVec4 hint_bg = effective_light_theme_ ? ImVec4(0.95f, 0.96f, 0.99f, 1.0f) : ImVec4(0.118f, 0.133f, 0.165f, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, hint_bg);
    if (ImGui::BeginChild("SidebarHintCard", ImVec2(0.0f, card_h), ImGuiChildFlags_Borders)) {
        ImGui::TextColored(accent, "%s", sb_meta.title);
        if (font_small_) ImGui::PushFont(font_small_);
        ImGui::PushStyleColor(ImGuiCol_Text,
                              effective_light_theme_ ? ImVec4(0.28f, 0.30f, 0.36f, 1.0f)
                                                     : ImVec4(0.75f, 0.79f, 0.86f, 1.0f));
        ImGui::TextWrapped("%s %s", tr("Данные:", "Data:"), sb_meta.data_summary);
        ImGui::TextWrapped("%s %s", tr("Зачем:", "Goal:"), sb_meta.use_case);
        ImGui::PopStyleColor();
        if (font_small_) ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // Pinned bottom Settings button
    ImGui::PushStyleColor(ImGuiCol_Button, effective_light_theme_ ? ImVec4(0.86f, 0.87f, 0.90f, 1.0f) : ImVec4(0.17f, 0.19f, 0.23f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, effective_light_theme_ ? ImVec4(0.80f, 0.82f, 0.86f, 1.0f) : ImVec4(0.23f, 0.26f, 0.32f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, effective_light_theme_ ? ImVec4(0.10f, 0.12f, 0.15f, 1.0f) : ImVec4(0.92f, 0.94f, 0.98f, 1.0f));
    if (ImGui::Button(tr("Настройки...", "Settings..."), ImVec2(-1.0f, 0.0f))) {
        draft_settings_ = settings_;
        open_settings_popup_ = true;
    }
    ImGui::PopStyleColor(3);
}

void Vortex64App::render_settings_modal() {
    ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(640.0f * scale, 540.0f * scale), ImGuiCond_FirstUseEver);

    const char* title = is_ru() ? "Настройки Vortex64###Vortex64SettingsModal"
                                : "Vortex64 Settings###Vortex64SettingsModal";
    if (!ImGui::BeginPopupModal(title, &settings_modal_open_, ImGuiWindowFlags_NoCollapse)) {
        return;
    }

    ImVec4 hdr_col = effective_light_theme_ ? ImVec4(0.08f, 0.36f, 0.72f, 1.0f) : ImVec4(0.45f, 0.78f, 1.0f, 1.0f);

    float footer_h = ImGui::GetFrameHeightWithSpacing() + 14.0f;
    if (ImGui::BeginChild("SettingsBody", ImVec2(0.0f, -footer_h), ImGuiChildFlags_None)) {
        // Section: General (mirrors AIDA64 Preferences layout)
        ImGui::TextColored(hdr_col, "%s", tr("Общие", "General"));
        ImGui::Separator();
        ImGui::Indent(10.0f * scale);

        ImGui::Checkbox(tr("Загружать Vortex64 при старте Windows", "Run Vortex64 at Windows startup"),
                        &draft_settings_.run_at_windows_startup);
        ImGui::Checkbox(tr("Автоматически подключать драйвер hwaccess.sys при запуске", "Auto-load hwaccess.sys driver on startup"),
                        &draft_settings_.auto_load_driver);
        ImGui::Checkbox(tr("Показывать заставку при запуске Vortex64", "Display splash screen at startup"),
                        &draft_settings_.show_splash_on_start);
        ImGui::Checkbox(tr("Кнопка \"Свернуть\" сворачивает окно в область уведомлений", "Minimize button minimizes to notification area"),
                        &draft_settings_.minimize_to_tray);
        ImGui::Checkbox(tr("Кнопка \"Закрыть\" сворачивает окно в область уведомлений", "Close button minimizes to notification area"),
                        &draft_settings_.close_to_tray);

        ImGui::Spacing();
        ImGui::TextColored(hdr_col, "%s", tr("Обновления", "Updates"));
        ImGui::Spacing();
        {
            ImVec4 card_bg = effective_light_theme_ ? ImVec4(0.97f, 0.97f, 0.98f, 1.0f) : ImVec4(0.098f, 0.106f, 0.125f, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, card_bg);
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12.0f * scale);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * scale, 12.0f * scale));
            if (ImGui::BeginChild("SettingsUpdatesCard", ImVec2(0.0f, 0.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                bool checking = update_checking_.load();
                bool downloading = update_downloading_.load();
                UpdateCheckResult res_copy;
                std::string checked_at;
                float prog_copy = 0.0f;
                std::string stage_copy;
                {
                    std::lock_guard<std::mutex> lk(update_mutex_);
                    res_copy = update_result_;
                    checked_at = update_last_checked_str_;
                    prog_copy = update_progress_;
                    stage_copy = update_stage_;
                }

                ImGui::Text(tr("Текущая версия: %s", "Current version: %s"), VORTEX64_VERSION_STR);
                if (font_small_) ImGui::PushFont(font_small_);
                if (!checked_at.empty()) {
                    ImGui::TextDisabled(tr("Проверено: %s", "Checked: %s"), checked_at.c_str());
                } else {
                    ImGui::TextDisabled("%s", tr("Ещё не проверялось", "Not checked yet"));
                }
                if (font_small_) ImGui::PopFont();

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                // Left text + Right iOS-style toggle switch
                float avail_w = ImGui::GetContentRegionAvail().x;
                float sw_w = 42.0f * scale;
                float sw_h = 22.0f * scale;
                ImGui::BeginGroup();
                ImGui::TextUnformatted(tr("Автопроверка обновлений", "Auto-check for updates"));
                if (font_small_) ImGui::PushFont(font_small_);
                ImGui::TextDisabled("%s", tr("Проверять последний релиз на GitHub при запуске", "Check latest GitHub release on startup"));
                if (font_small_) ImGui::PopFont();
                ImGui::EndGroup();

                ImGui::SameLine(std::max(10.0f, avail_w - sw_w));
                ImVec2 p = ImGui::GetCursorScreenPos();
                p.y += 4.0f * scale;
                ImGui::SetCursorScreenPos(p);
                if (ImGui::InvisibleButton("##AutoUpdateSwitch", ImVec2(sw_w, sw_h))) {
                    draft_settings_.auto_check_updates = !draft_settings_.auto_check_updates;
                }
                ImDrawList* dl = ImGui::GetWindowDrawList();
                bool on = draft_settings_.auto_check_updates;
                ImU32 bg_col = on
                    ? (effective_light_theme_ ? IM_COL32(0, 122, 255, 255) : IM_COL32(235, 238, 245, 255))
                    : IM_COL32(72, 76, 86, 255);
                ImU32 knob_col = on
                    ? (effective_light_theme_ ? IM_COL32(255, 255, 255, 255) : IM_COL32(18, 20, 24, 255))
                    : IM_COL32(220, 224, 232, 255);
                dl->AddRectFilled(p, ImVec2(p.x + sw_w, p.y + sw_h), bg_col, sw_h * 0.5f);
                float r = (sw_h - 4.0f * scale) * 0.5f;
                float cx = on ? (p.x + sw_w - r - 2.0f * scale) : (p.x + r + 2.0f * scale);
                dl->AddCircleFilled(ImVec2(cx, p.y + sw_h * 0.5f), r, knob_col);

                ImGui::Spacing();
                ImGui::BeginDisabled(checking || downloading);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f * scale);
                if (ImGui::Button(checking ? tr("Проверка...", "Checking...") : tr("Проверить обновления", "Check for Updates"),
                                  ImVec2(-1.0f, 32.0f * scale))) {
                    start_update_check();
                }
                ImGui::PopStyleVar();
                ImGui::EndDisabled();

                if (downloading) {
                    ImGui::ProgressBar(prog_copy, ImVec2(-1.0f, 0.0f), stage_copy.c_str());
                } else if (res_copy.checked && res_copy.success && res_copy.update_available) {
                    ImGui::TextColored(ImVec4(0.24f, 0.88f, 0.45f, 1.0f), "%s %s",
                                       tr("Доступна новая версия:", "New version available:"),
                                       res_copy.latest_tag.c_str());
                    if (!res_copy.matched_asset.download_url.empty()) {
                        if (ImGui::Button(tr("Скачать и установить", "Download & Install"), ImVec2(-1.0f, 30.0f * scale))) {
                            start_update_install();
                        }
                    }
                } else if (res_copy.checked && res_copy.success) {
                    ImGui::TextDisabled("%s (%s)", tr("Установлена последняя версия", "Up to date"), res_copy.latest_tag.c_str());
                } else if (res_copy.checked && !res_copy.success) {
                    ImGui::TextColored(ImVec4(1.0f, 0.40f, 0.40f, 1.0f), "%s", res_copy.error_msg.c_str());
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();
        }

        ImGui::Spacing();
        ImGui::TextUnformatted(tr("При запуске Vortex64:", "When Vortex64 starts:"));
        ImGui::Indent(12.0f * scale);
        int win_mode = static_cast<int>(draft_settings_.startup_window_mode);
        ImGui::RadioButton(tr("Показывать главное окно", "Show main window"), &win_mode, 0);
        ImGui::RadioButton(tr("Скрывать главное окно (сворачивать в панель задач)", "Hide main window (minimize to taskbar)"), &win_mode, 1);
        ImGui::RadioButton(tr("Скрывать главное окно (прятать в область уведомлений)", "Hide main window (minimize to tray)"), &win_mode, 2);
        draft_settings_.startup_window_mode = static_cast<StartupWindowMode>(win_mode);
        ImGui::Unindent(12.0f * scale);

        ImGui::Spacing();
        int theme_idx = static_cast<int>(draft_settings_.theme_mode);
        const char* theme_items_ru[] = {"Авто (Windows)", "Тёмная (Dark)", "Светлая (Light)", "Классическая синяя (AIDA Blue)"};
        const char* theme_items_en[] = {"Auto (Windows)", "Dark", "Light", "Classic Blue (AIDA)"};
        ImGui::SetNextItemWidth(260.0f * scale);
        if (ImGui::Combo(tr("Тема", "Theme"), &theme_idx, is_ru() ? theme_items_ru : theme_items_en, 4)) {
            draft_settings_.theme_mode = static_cast<ThemeMode>(theme_idx);
        }

        int lang_idx = static_cast<int>(draft_settings_.language);
        const char* lang_items[] = {"Русский", "English"};
        ImGui::SetNextItemWidth(260.0f * scale);
        if (ImGui::Combo(tr("Язык интерфейса", "Language"), &lang_idx, lang_items, 2)) {
            draft_settings_.language = static_cast<UiLanguage>(lang_idx);
        }

        ImGui::SetNextItemWidth(260.0f * scale);
        ImGui::SliderInt(tr("Масштаб интерфейса (%)", "UI Scale (%)"),
                         &draft_settings_.ui_scale_percent, 75, 200, "%d%%");
        ImGui::SameLine();
        if (ImGui::SmallButton("100%")) draft_settings_.ui_scale_percent = 100;
        ImGui::SameLine();
        if (ImGui::SmallButton("125%")) draft_settings_.ui_scale_percent = 125;
        ImGui::SameLine();
        if (ImGui::SmallButton("150%")) draft_settings_.ui_scale_percent = 150;

        ImGui::Unindent(10.0f * scale);
        ImGui::Spacing();
        ImGui::Spacing();

        // Section: Hardware & Sensors
        ImGui::TextColored(hdr_col, "%s", tr("Аппаратный опрос и датчики", "Hardware Polling & Sensors"));
        ImGui::Separator();
        ImGui::Indent(10.0f * scale);

        ImGui::Checkbox(tr("Обновлять частоты ядер в реальном времени", "Sample CPU clocks in real time"),
                        &draft_settings_.auto_refresh_clocks);
        ImGui::Checkbox(tr("Опрос SPD модулей памяти по шине SMBus (при активном драйвере)", "Probe RAM SPD via SMBus (when driver active)"),
                        &draft_settings_.enable_smbus_spd);
        ImGui::Checkbox(tr("Использовать PCIe MMIO ECAM (из ACPI MCFG)", "Use PCIe MMIO ECAM (from ACPI MCFG)"),
                        &draft_settings_.enable_ecam_pci);

        int interval_idx = 1;
        if (draft_settings_.refresh_interval_ms <= 500) interval_idx = 0;
        else if (draft_settings_.refresh_interval_ms >= 2000) interval_idx = 2;
        const char* interval_items_ru[] = {"Быстро (500 мс)", "Стандартно (1000 мс)", "Экономно (2000 мс)"};
        const char* interval_items_en[] = {"Fast (500 ms)", "Normal (1000 ms)", "Slow (2000 ms)"};
        ImGui::SetNextItemWidth(260.0f * scale);
        if (ImGui::Combo(tr("Интервал опроса", "Polling interval"), &interval_idx,
                         is_ru() ? interval_items_ru : interval_items_en, 3)) {
            draft_settings_.refresh_interval_ms = (interval_idx == 0) ? 500 : (interval_idx == 2 ? 2000 : 1000);
        }

        ImGui::Unindent(10.0f * scale);
    }
    ImGui::EndChild();

    ImGui::Separator();
    float btn_w = 95.0f * scale;
    float total_btns = btn_w * 3.0f + ImGui::GetStyle().ItemSpacing.x * 2.0f;
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - total_btns - ImGui::GetStyle().WindowPadding.x);

    if (ImGui::Button(tr("ОК", "OK"), ImVec2(btn_w, 0.0f))) {
        apply_and_save_settings(draft_settings_);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Отмена", "Cancel"), ImVec2(btn_w, 0.0f))) {
        draft_settings_ = settings_;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    bool dirty = !(draft_settings_ == settings_);
    ImGui::BeginDisabled(!dirty);
    if (ImGui::Button(tr("Применить", "Apply"), ImVec2(btn_w, 0.0f))) {
        apply_and_save_settings(draft_settings_);
    }
    ImGui::EndDisabled();

    ImGui::EndPopup();
}

void Vortex64App::draw_kpi_card(
    const char* id,
    const char* title,
    const std::string& value,
    const std::string& subtitle,
    float width,
    float height,
    float progress_01,
    uint32_t accent_abgr
) {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImVec4 card_bg = effective_light_theme_ ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f) : ImVec4(0.114f, 0.125f, 0.153f, 1.0f);
    ImU32 accent = accent_abgr ? accent_abgr : IM_COL32(10, 132, 255, 255);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, card_bg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * scale, 11.0f * scale));
    if (ImGui::BeginChild(id, ImVec2(width, height), ImGuiChildFlags_Borders)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 wp = ImGui::GetWindowPos();
        float wh = ImGui::GetWindowHeight();
        // Subtle 3px Apple-style colored pill bar on left edge inside card
        dl->AddRectFilled(
            ImVec2(wp.x + 2.0f, wp.y + 10.0f * scale),
            ImVec2(wp.x + 5.0f, wp.y + wh - 10.0f * scale),
            accent, 2.0f);

        ImGui::Indent(6.0f * scale);
        if (font_small_) ImGui::PushFont(font_small_);
        ImGui::TextDisabled("%s", title);
        if (font_small_) ImGui::PopFont();

        if (font_metric_) ImGui::PushFont(font_metric_);
        ImGui::TextUnformatted(value.empty() ? "-" : value.c_str());
        if (font_metric_) ImGui::PopFont();

        if (progress_01 >= 0.0f) {
            float p = std::clamp(progress_01, 0.0f, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImGui::ColorConvertU32ToFloat4(accent));
            ImGui::ProgressBar(p, ImVec2(-1.0f, 6.0f * scale), "");
            ImGui::PopStyleColor();
        }

        if (!subtitle.empty()) {
            if (font_small_) ImGui::PushFont(font_small_);
            ImGui::TextDisabled("%s", subtitle.c_str());
            if (font_small_) ImGui::PopFont();
        }
        ImGui::Unindent(6.0f * scale);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void Vortex64App::render_page_hint_banner(NavPage page) {
    float scale = ImGui::GetIO().FontGlobalScale;
    PageHintMeta meta = get_page_hint_meta(page, is_ru());
    ImVec4 accent = effective_light_theme_ ? ImVec4(0.00f, 0.48f, 1.00f, 1.0f) : ImVec4(0.04f, 0.52f, 1.00f, 1.0f);
    ImVec4 box_bg = effective_light_theme_ ? ImVec4(0.95f, 0.97f, 1.00f, 1.0f) : ImVec4(0.106f, 0.129f, 0.173f, 1.0f);

    if (!show_page_hints_) {
        if (ImGui::SmallButton(tr("[?] Показать справку и подсказку по разделу", "[?] Show Section Info & Tips"))) {
            show_page_hints_ = true;
        }
        ImGui::Spacing();
        return;
    }

    ImGui::PushStyleColor(ImGuiCol_ChildBg, box_bg);
    if (ImGui::BeginChild("PageHintBanner", ImVec2(-1.0f, 0.0f),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 wp = ImGui::GetWindowPos();
        float wh = ImGui::GetWindowHeight();
        dl->AddRectFilled(ImVec2(wp.x + 2.0f, wp.y + 8.0f * scale),
                          ImVec2(wp.x + 5.0f, wp.y + std::max(16.0f * scale, wh - 8.0f * scale)),
                          effective_light_theme_ ? IM_COL32(0, 122, 255, 255) : IM_COL32(10, 132, 255, 255),
                          2.0f);

        ImGui::Indent(6.0f * scale);
        ImGui::TextColored(accent, "%s", meta.title);
        float hide_w = 82.0f * scale;
        ImGui::SameLine();
        float avail = ImGui::GetContentRegionAvail().x;
        if (avail > hide_w) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - hide_w);
        }
        ImGui::PushStyleColor(ImGuiCol_Button, effective_light_theme_ ? ImVec4(0.86f, 0.89f, 0.95f, 1.0f) : ImVec4(0.18f, 0.22f, 0.29f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, effective_light_theme_ ? ImVec4(0.15f, 0.18f, 0.24f, 1.0f) : ImVec4(0.85f, 0.90f, 0.98f, 1.0f));
        if (ImGui::SmallButton(tr("Скрыть", "Hide"))) {
            show_page_hints_ = false;
        }
        ImGui::PopStyleColor(2);

        if (font_small_) ImGui::PushFont(font_small_);
        ImGui::TextWrapped("%s %s", tr("Данные:", "Key data:"), meta.data_summary);
        ImGui::TextWrapped("%s %s", tr("Назначение:", "Purpose:"), meta.use_case);
        if (meta.page_tip && meta.page_tip[0] != '\0') {
            ImGui::TextColored(effective_light_theme_ ? ImVec4(0.08f, 0.48f, 0.24f, 1.0f)
                                                      : ImVec4(0.19f, 0.82f, 0.35f, 1.0f),
                               "%s", tr("Совет:", "Tip:"));
            ImGui::SameLine();
            ImGui::TextWrapped("%s", meta.page_tip);
        }
        if (font_small_) ImGui::PopFont();
        ImGui::Unindent(6.0f * scale);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::Spacing();
}

void Vortex64App::render_main_content() {
    render_page_hint_banner(active_page_);

    bool is_hw_page = (active_page_ <= NavPage::SensorsLive || active_page_ == NavPage::StabilityStress);
    if (is_hw_page && !hw_ready_.load(std::memory_order_acquire)) {
        ImGui::TextColored(ImVec4(0.45f, 0.78f, 1.0f, 1.0f), "%s",
                           tr("Инициализация драйвера и сканирование оборудования...",
                              "Initializing kernel driver & scanning hardware..."));
        return;
    }

    switch (active_page_) {
        case NavPage::ComputerSummary: render_summary_page(); break;
        case NavPage::CpuDetails:      render_cpu_page(); break;
        case NavPage::CpuidInspector:  render_cpuid_page(); break;
        case NavPage::MotherboardBios: render_motherboard_page(); break;
        case NavPage::MemoryAndSpd:    render_memory_page(); break;
        case NavPage::AcpiTables:      render_acpi_page(); break;
        case NavPage::GpuAndDisplay:   render_gpu_display_page(); break;
        case NavPage::StorageSmart:    render_storage_smart_page(); break;
        case NavPage::PciDevices:          render_pci_devices_page(); break;
        case NavPage::UsbDevices:          render_usb_devices_page(); break;
        case NavPage::NetworkAdapters:     render_network_page(); break;
        case NavPage::SensorsLive:         render_sensors_page(); break;
        case NavPage::SensorPanelDesigner: render_sensor_panel_page(); break;
        case NavPage::OsdAndTray:           render_osd_tray_page(); break;
        case NavPage::SensorAlerts:         render_alerts_page(); break;
        case NavPage::AuditOsBattery:       render_audit_os_battery_page(); break;
        case NavPage::AuditProcesses:       render_audit_processes_page(); break;
        case NavPage::AuditServicesDrivers: render_audit_services_drivers_page(); break;
        case NavPage::AuditStartup:         render_audit_startup_page(); break;
        case NavPage::AuditProgramsUpdates: render_audit_programs_updates_page(); break;
        case NavPage::AuditEnvCerts:        render_audit_env_certs_page(); break;
        case NavPage::AuditSecurity:        render_audit_security_page(); break;
        case NavPage::BenchCacheMemory:     render_bench_cache_mem_page(); break;
        case NavPage::BenchCpuFpu:          render_bench_cpu_fpu_page(); break;
        case NavPage::BenchGpgpu:           render_bench_gpgpu_page(); break;
        case NavPage::BenchDisk:            render_bench_disk_page(); break;
        case NavPage::StabilityStress:      render_stability_stress_page(); break;
        case NavPage::MonitorDiagnostics:   render_monitor_diag_page(); break;
        case NavPage::BenchNetwork:         render_bench_network_page(); break;
        case NavPage::ReportWizard:         render_report_wizard_page(); break;
        case NavPage::Roadmap:              render_roadmap_page(); break;
    }
}

void Vortex64App::render_summary_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    if (font_title_) ImGui::PushFont(font_title_);
    ImGui::Text("%s", tr("Обзор системы", "System Overview"));
    if (font_title_) ImGui::PopFont();
    ImGui::Spacing();

    uint64_t total_phys_bytes = 0, avail_phys_bytes = 0;
    unsigned long mem_load_pct = 0;
#ifdef _WIN32
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    GlobalMemoryStatusEx(&mem);
    total_phys_bytes = mem.ullTotalPhys;
    avail_phys_bytes = mem.ullAvailPhys;
    mem_load_pct = mem.dwMemoryLoad;
#else
    {
        std::ifstream mi("/proc/meminfo");
        std::string key;
        uint64_t val = 0;
        std::string unit;
        while (mi >> key >> val >> unit) {
            if (key == "MemTotal:") total_phys_bytes = val * 1024ULL;
            else if (key == "MemAvailable:") avail_phys_bytes = val * 1024ULL;
        }
        if (total_phys_bytes > 0) {
            mem_load_pct = static_cast<unsigned long>(((total_phys_bytes - avail_phys_bytes) * 100ULL) / total_phys_bytes);
        }
    }
#endif

    double total_gb = static_cast<double>(total_phys_bytes) / (1024.0 * 1024.0 * 1024.0);
    double used_gb = static_cast<double>(total_phys_bytes > avail_phys_bytes ? total_phys_bytes - avail_phys_bytes : 0ULL) / (1024.0 * 1024.0 * 1024.0);

    // Pull live CPU load/temp if polled
    double cpu_temp = -1.0, cpu_load = -1.0;
    for (const auto& s : ui_sensors_) {
        if (s.category == SensorCategory::Temperature && cpu_temp < 0.0 &&
            (s.id.find("cpu") != std::string::npos || s.name.find("CPU") != std::string::npos)) {
            cpu_temp = s.current;
        }
        if (s.id == "os_cpu_load") cpu_load = s.current;
    }

    // 4-card Apple Bento Dashboard
    float total_w = ImGui::GetContentRegionAvail().x;
    float gap = ImGui::GetStyle().ItemSpacing.x;
    float card_w = std::max(160.0f * scale, (total_w - gap * 3.0f) * 0.25f);
    float card_h = 112.0f * scale;

    char cpu_val[64]{};
    std::snprintf(cpu_val, sizeof(cpu_val), "%.2f GHz", cpu_.measured_tsc_mhz / 1000.0);
    char cpu_sub[128]{};
    if (cpu_temp > 0.0) {
        std::snprintf(cpu_sub, sizeof(cpu_sub), "%uC / %uT | %.0f C", cpu_.physical_cores, cpu_.logical_processors, cpu_temp);
    } else {
        std::snprintf(cpu_sub, sizeof(cpu_sub), "%uC / %uT | %s", cpu_.physical_cores, cpu_.logical_processors, cpu_.microarchitecture.c_str());
    }
    draw_kpi_card("BentoCpu", tr("ПРОЦЕССОР", "PROCESSOR"), cpu_val, cpu_sub, card_w, card_h,
                  (cpu_load >= 0.0) ? static_cast<float>(cpu_load / 100.0) : -1.0f,
                  IM_COL32(10, 132, 255, 255));

    ImGui::SameLine();
    char ram_val[64]{};
    std::snprintf(ram_val, sizeof(ram_val), "%.1f / %.0f GB", used_gb, total_gb);
    char ram_sub[64]{};
    std::snprintf(ram_sub, sizeof(ram_sub), tr("Занято %lu%% памяти", "%lu%% memory load"), mem_load_pct);
    draw_kpi_card("BentoRam", tr("ПАМЯТЬ (RAM)", "MEMORY"), ram_val, ram_sub, card_w, card_h,
                  static_cast<float>(mem_load_pct) / 100.0f,
                  IM_COL32(48, 209, 88, 255));

    ImGui::SameLine();
    std::string gpu_val = "-";
    std::string gpu_sub = tr("Экран не определён", "No monitor");
    if (!gpu_display_.gpus.empty()) {
        char gb[64]{};
        std::snprintf(gb, sizeof(gb), "%llu MB", static_cast<unsigned long long>(gpu_display_.gpus.front().dedicated_vram_mb));
        gpu_val = gb;
        gpu_sub = gpu_display_.gpus.front().name;
    }
    draw_kpi_card("BentoGpu", tr("ГРАФИКА (VRAM)", "GRAPHICS"), gpu_val, gpu_sub, card_w, card_h,
                  -1.0f, IM_COL32(191, 90, 242, 255));

    ImGui::SameLine();
    std::string drv_val = driver_connected_ ? tr("Ring-0 Активен", "Ring-0 Active") : tr("Ring-3 Режим", "Ring-3 Mode");
    std::string drv_sub = !storage_drives_.empty()
        ? (storage_drives_.front().model + " (" + format_bytes_gb(storage_drives_.front().capacity_bytes) + ")")
        : tr("Диски просканированы", "Storage ready");
    draw_kpi_card("BentoDrv", tr("ДОСТУП И ДИСКИ", "KERNEL & STORAGE"), drv_val, drv_sub, card_w, card_h,
                  -1.0f, driver_connected_ ? IM_COL32(48, 209, 88, 255) : IM_COL32(255, 159, 10, 255));

    ImGui::Spacing();

    char comp_utf8[128]{};
#ifdef _WIN32
    wchar_t comp_name[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD comp_len = MAX_COMPUTERNAME_LENGTH + 1;
    GetComputerNameW(comp_name, &comp_len);
    WideCharToMultiByte(CP_UTF8, 0, comp_name, -1, comp_utf8, sizeof(comp_utf8), nullptr, nullptr);
#else
    gethostname(comp_utf8, sizeof(comp_utf8) - 1);
#endif

    begin_kv_table("SummaryTable", scale);
    kv_row(tr("Имя компьютера", "Computer Name"), comp_utf8);
    kv_row(tr("Процессор", "CPU"), cpu_.brand);
    kv_row_fmt(tr("Архитектура ЦП", "CPU Architecture"), "%s (%s) | %uC / %uT",
               cpu_.microarchitecture.c_str(), cpu_.process_node.c_str(),
               cpu_.physical_cores, cpu_.logical_processors);
    kv_row_fmt(tr("Частота TSC", "TSC / Base Clock"), "%.2f MHz", cpu_.measured_tsc_mhz);
    kv_row(tr("Системная плата", "Motherboard"), smbios_.baseboard.manufacturer + " " + smbios_.baseboard.product);
    kv_row("BIOS", smbios_.bios.vendor + " " + smbios_.bios.version + " (" + smbios_.bios.release_date + ")");
    kv_row_fmt(tr("Оперативная память", "Physical Memory"), "%.2f GB Total / %.2f GB Free (%lu%% used)",
               total_gb,
               static_cast<double>(avail_phys_bytes) / (1024.0 * 1024.0 * 1024.0),
               mem_load_pct);

    for (size_t i = 0; i < gpu_display_.gpus.size(); ++i) {
        const auto& g = gpu_display_.gpus[i];
        kv_row_fmt(tr("Видеоадаптер", "GPU Adapter"), "%s (%llu MB VRAM)",
                   g.name.c_str(), static_cast<unsigned long long>(g.dedicated_vram_mb));
    }
    for (size_t i = 0; i < gpu_display_.monitors.size(); ++i) {
        const auto& m = gpu_display_.monitors[i];
        kv_row_fmt(tr("Монитор", "Monitor"), "%s (%ux%u @ %.1f Hz, %.1f\")",
                   m.monitor_name.c_str(), m.native_width, m.native_height,
                   m.native_refresh_hz, m.diagonal_inches);
    }
    for (size_t i = 0; i < storage_drives_.size(); ++i) {
        const auto& d = storage_drives_[i];
        kv_row_fmt(tr("Накопитель", "Storage Drive"), "[%s] %s (%s)",
                   d.bus_type.c_str(), d.model.c_str(), format_bytes_gb(d.capacity_bytes).c_str());
    }
    if (has_version_) {
        kv_row_fmt(tr("Драйвер ядра", "Kernel Driver"), "hwaccess.sys v%u.%u.%u (Caps 0x%08X)",
                   driver_ver_.major, driver_ver_.minor, driver_ver_.patch, driver_ver_.capabilities);
    } else {
        kv_row(tr("Драйвер ядра", "Kernel Driver"), tr("Не загружен", "Not loaded"));
    }
    ImGui::EndTable();
}

void Vortex64App::render_cpu_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Сведения о процессоре", "Processor Details"));
    ImGui::Separator();

    begin_kv_table("CpuInfoTable", scale);
    kv_row(tr("Процессор", "Processor Name"), cpu_.brand);
    kv_row(tr("Производитель", "Vendor"), cpu_.vendor);
    kv_row(tr("Микроархитектура", "Microarchitecture"), cpu_.microarchitecture);
    kv_row(tr("Техпроцесс", "Process Node"), cpu_.process_node);
    kv_row_fmt("CPUID", "Family 0x%X (%u), Model 0x%X (%u), Stepping %u",
               cpu_.family, cpu_.family, cpu_.model, cpu_.model, cpu_.stepping);
    kv_row_fmt(tr("Топология", "Topology"), "%u Pkg, %u Cores, %u Threads, %u NUMA",
               cpu_.physical_packages, cpu_.physical_cores, cpu_.logical_processors, cpu_.numa_nodes);
    kv_row_fmt(tr("Частота TSC", "Measured TSC Frequency"), "%.2f MHz", cpu_.measured_tsc_mhz);
    if (cpu_.cpuid_base_mhz > 0) {
        kv_row_fmt("CPUID 0x16", "Base: %u MHz | Max: %u MHz | Bus: %u MHz",
                   cpu_.cpuid_base_mhz, cpu_.cpuid_max_mhz, cpu_.cpuid_bus_mhz);
    }
    ImGui::EndTable();

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Наборы инструкций", "Instruction Sets"));
    struct FlagItem { const char* label; bool val; };
    const FlagItem flags[] = {
        {"MMX", cpu_.features.mmx}, {"SSE", cpu_.features.sse}, {"SSE2", cpu_.features.sse2},
        {"SSE3", cpu_.features.sse3}, {"SSSE3", cpu_.features.ssse3}, {"SSE4.1", cpu_.features.sse41},
        {"SSE4.2", cpu_.features.sse42}, {"AVX", cpu_.features.avx}, {"AVX2", cpu_.features.avx2},
        {"FMA3", cpu_.features.fma3}, {"F16C", cpu_.features.f16c}, {"AVX-512F", cpu_.features.avx512f},
        {"AVX-512DQ", cpu_.features.avx512dq}, {"AVX-512BW", cpu_.features.avx512bw},
        {"AVX-512VL", cpu_.features.avx512vl}, {"AVX-512VNNI", cpu_.features.avx512vnni},
        {"AES-NI", cpu_.features.aes}, {"SHA", cpu_.features.sha}, {"VAES", cpu_.features.vaes},
        {"BMI1", cpu_.features.bmi1}, {"BMI2", cpu_.features.bmi2}, {"POPCNT", cpu_.features.popcnt},
        {"RDRAND", cpu_.features.rdrand}, {"RDSEED", cpu_.features.rdseed}, {"RDTSCP", cpu_.features.rdtscp},
        {"ADX", cpu_.features.adx}, {"VMX", cpu_.features.vmx}, {"SVM", cpu_.features.svm},
        {"NX", cpu_.features.nx}, {"HYPERVISOR", cpu_.features.hypervisor}
    };
    for (size_t i = 0; i < std::size(flags); ++i) {
        feature_badge(flags[i].label, flags[i].val, effective_light_theme_);
        if ((i + 1) % 8 != 0 && i + 1 < std::size(flags)) {
            ImGui::SameLine();
        }
    }

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Иерархия кэша", "Cache Hierarchy"));
    if (ImGui::BeginTable("CacheTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Level");
        ImGui::TableSetupColumn("Type");
        ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("Associativity / Line");
        ImGui::TableSetupColumn("Shared Threads");
        ImGui::TableHeadersRow();
        for (const auto& c : cpu_.caches) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::Text("L%u", c.level);
            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(c.type.c_str());
            ImGui::TableSetColumnIndex(2); ImGui::Text("%u x %u KB", c.instance_count, c.size_kb);
            ImGui::TableSetColumnIndex(3); ImGui::Text("%u-way, %u B", c.ways, c.line_size);
            ImGui::TableSetColumnIndex(4); ImGui::Text("%u", c.shared_threads);
        }
        ImGui::EndTable();
    }

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Логические потоки", "Logical Processors"));
    if (ImGui::BeginTable("LogicalCpuTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0, 220 * scale))) {
        ImGui::TableSetupColumn("CPU #");
        ImGui::TableSetupColumn("Group:Proc");
        ImGui::TableSetupColumn("APIC ID");
        ImGui::TableSetupColumn("Core Type");
        ImGui::TableSetupColumn("Clock (MHz)");
        ImGui::TableHeadersRow();
        for (const auto& lc : cpu_.logical_cpus) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::Text("CPU %u", lc.os_index);
            ImGui::TableSetColumnIndex(1); ImGui::Text("%u:%u", lc.group, lc.processor);
            ImGui::TableSetColumnIndex(2); ImGui::Text("0x%02X", lc.apic_id);
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(lc.core_type.c_str());
            ImGui::TableSetColumnIndex(4); ImGui::Text("%.2f %s", lc.current_mhz, lc.from_aperf_mperf ? "(APERF)" : "(TSC)");
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_cpuid_page() {
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "CPUID Raw Leaf Dump");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220.0f * ImGui::GetIO().FontGlobalScale);
    ImGui::InputTextWithHint("##CpuidFilter", "Filter hex (e.g. 80000001)", cpuid_filter_, sizeof(cpuid_filter_));
    ImGui::Separator();

    if (ImGui::BeginTable("CpuidDump", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Leaf");
        ImGui::TableSetupColumn("Subleaf");
        ImGui::TableSetupColumn("EAX");
        ImGui::TableSetupColumn("EBX");
        ImGui::TableSetupColumn("ECX");
        ImGui::TableSetupColumn("EDX");
        ImGui::TableHeadersRow();

        for (const auto& r : cpu_.raw_leaves) {
            char leaf_hex[16]{};
            std::snprintf(leaf_hex, sizeof(leaf_hex), "0x%08X", r.leaf);
            if (!contains_ci(leaf_hex, cpuid_filter_)) continue;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::Text("0x%08X", r.leaf);
            ImGui::TableSetColumnIndex(1); ImGui::Text("0x%02X", r.subleaf);
            ImGui::TableSetColumnIndex(2); ImGui::Text("0x%08X", r.eax);
            ImGui::TableSetColumnIndex(3); ImGui::Text("0x%08X", r.ebx);
            ImGui::TableSetColumnIndex(4); ImGui::Text("0x%08X", r.ecx);
            ImGui::TableSetColumnIndex(5); ImGui::Text("0x%08X", r.edx);
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_motherboard_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Системная плата и BIOS (SMBIOS)", "Motherboard, System & BIOS (SMBIOS)"));
    ImGui::Separator();

    begin_kv_table("MoboTable", scale);
    kv_row_fmt("SMBIOS Revision", "%u.%u (%u bytes)", smbios_.major_version, smbios_.minor_version, smbios_.table_length);
    kv_row("BIOS Vendor", smbios_.bios.vendor);
    kv_row("BIOS Version", smbios_.bios.version);
    kv_row("BIOS Release Date", smbios_.bios.release_date);
    kv_row_fmt("BIOS ROM Size", "%u KB", smbios_.bios.rom_size_kb);
    kv_row("System Manufacturer", smbios_.system.manufacturer);
    kv_row("System Product", smbios_.system.product_name);
    kv_row("System SKU / Family", smbios_.system.sku + " / " + smbios_.system.family);
    kv_row("System UUID", smbios_.system.uuid);
    kv_row("Baseboard Manufacturer", smbios_.baseboard.manufacturer);
    kv_row("Baseboard Product", smbios_.baseboard.product);
    kv_row("Baseboard Version", smbios_.baseboard.version);
    kv_row("Baseboard Serial", smbios_.baseboard.serial_number);
    kv_row("Chassis Manufacturer", smbios_.chassis.manufacturer);
    for (const auto& p : smbios_.processors) {
        kv_row_fmt("Socket", "%s (%s, Max %u MHz, Cur %u MHz)",
                   p.socket_designation.c_str(), p.version.c_str(), p.max_speed_mhz, p.current_speed_mhz);
    }
    ImGui::EndTable();
}

void Vortex64App::render_memory_page() {
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Память, IMC и SPD (SMBIOS + SMBus)", "Memory, IMC & SPD (SMBIOS + SMBus)"));
    ImGui::TextDisabled("Max Capacity: %s | Slots: %u",
                        format_memory_size_mb(smbios_.max_memory_capacity_mb).c_str(), smbios_.memory_slots);
    ImGui::Separator();

    if (ImGui::BeginTable("DimmTable", 7, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Locator");
        ImGui::TableSetupColumn("Bank");
        ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("Type");
        ImGui::TableSetupColumn("Speed (MT/s)");
        ImGui::TableSetupColumn("Manufacturer");
        ImGui::TableSetupColumn("Part Number");
        ImGui::TableHeadersRow();

        for (const auto& d : smbios_.memory_devices) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(d.device_locator.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(d.bank_locator.c_str());
            ImGui::TableSetColumnIndex(2);
            if (d.size_mb > 0) ImGui::TextUnformatted(format_memory_size_mb(d.size_mb).c_str());
            else ImGui::TextDisabled("Empty");
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(d.memory_type.c_str());
            ImGui::TableSetColumnIndex(4); ImGui::Text("%u / %u", d.speed_mts, d.configured_speed_mts);
            ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(d.manufacturer.c_str());
            ImGui::TableSetColumnIndex(6); ImGui::TextUnformatted(d.part_number.c_str());
        }
        ImGui::EndTable();
    }

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Тайминги контроллера (IMC) и SPD EEPROM", "IMC Timings & SMBus SPD EEPROM"));
    if (mem_spd_.driver_required_note) {
        ImGui::TextDisabled("%s", tr("Загрузите драйвер hwaccess.sys (от Администратора), чтобы прочитать регистры IMC и EEPROM SPD по шине SMBus.",
                                     "Load hwaccess.sys (as Administrator) to read IMC timing registers and SMBus SPD EEPROMs."));
        return;
    }

    if (mem_spd_.smbus_detected) {
        ImGui::Text("SMBus Controller: %s (I/O 0x%04X)", mem_spd_.smbus_controller_name.c_str(), mem_spd_.smbus_io_base);
    }

    if (!mem_spd_.imc_channels.empty() &&
        ImGui::BeginTable("ImcTable", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Channel");
        ImGui::TableSetupColumn("DRAM MHz");
        ImGui::TableSetupColumn("tCL");
        ImGui::TableSetupColumn("tRCD");
        ImGui::TableSetupColumn("tRP");
        ImGui::TableSetupColumn("tRAS");
        ImGui::TableHeadersRow();
        for (const auto& ch : mem_spd_.imc_channels) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::Text("Channel %u", ch.channel_index);
            ImGui::TableSetColumnIndex(1); ImGui::Text("%u", ch.dram_freq_mhz);
            ImGui::TableSetColumnIndex(2); ImGui::Text("%u", ch.tcl);
            ImGui::TableSetColumnIndex(3); ImGui::Text("%u", ch.trcd);
            ImGui::TableSetColumnIndex(4); ImGui::Text("%u", ch.trp);
            ImGui::TableSetColumnIndex(5); ImGui::Text("%u", ch.tras);
        }
        ImGui::EndTable();
    }

    if (!mem_spd_.spd_modules.empty() &&
        ImGui::BeginTable("SpdTable", 7, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("SMBus");
        ImGui::TableSetupColumn("Type");
        ImGui::TableSetupColumn("Manufacturer");
        ImGui::TableSetupColumn("Part Number");
        ImGui::TableSetupColumn("JEDEC MT/s");
        ImGui::TableSetupColumn("Timings");
        ImGui::TableSetupColumn("XMP / EXPO");
        ImGui::TableHeadersRow();
        for (const auto& s : mem_spd_.spd_modules) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::Text("0x%02X", s.smbus_address);
            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(s.memory_type.c_str());
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(s.manufacturer.c_str());
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(s.part_number.c_str());
            ImGui::TableSetColumnIndex(4); ImGui::Text("%u", s.jedec_mts);
            ImGui::TableSetColumnIndex(5); ImGui::Text("%u-%u-%u-%u", s.cl, s.rcd, s.rp, s.ras);
            ImGui::TableSetColumnIndex(6);
            if (s.has_xmp) ImGui::Text("XMP %u MT/s (%.2fV)", s.xmp_mts, s.xmp_voltage);
            else if (s.has_expo) ImGui::TextUnformatted("EXPO");
            else ImGui::TextDisabled("-");
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_acpi_page() {
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "ACPI Firmware Tables & PCIe ECAM (MCFG)");
    ImGui::TextDisabled("MADT Local APICs: %u | IOAPICs: %u | FADT PM Timer: 0x%X",
                        acpi_.madt_local_apics, acpi_.madt_io_apics, acpi_.fadt_pm_timer_port);
    ImGui::Separator();

    if (!acpi_.ecam_segments.empty()) {
        if (ImGui::BeginTable("McfgTable", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("Segment");
            ImGui::TableSetupColumn("ECAM Physical Base");
            ImGui::TableSetupColumn("Start Bus");
            ImGui::TableSetupColumn("End Bus");
            ImGui::TableHeadersRow();
            for (const auto& seg : acpi_.ecam_segments) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("0x%04X", seg.pci_segment);
                ImGui::TableSetColumnIndex(1); ImGui::Text("0x%016llX", static_cast<unsigned long long>(seg.base_address));
                ImGui::TableSetColumnIndex(2); ImGui::Text("%u", seg.start_bus);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%u", seg.end_bus);
            }
            ImGui::EndTable();
        }
        ImGui::Spacing();
    }

    if (ImGui::BeginTable("AcpiTableList", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Signature");
        ImGui::TableSetupColumn("Revision");
        ImGui::TableSetupColumn("Length");
        ImGui::TableSetupColumn("OEM ID");
        ImGui::TableSetupColumn("OEM Table ID");
        ImGui::TableHeadersRow();
        for (const auto& t : acpi_.tables) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(t.signature.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::Text("%u", t.revision);
            ImGui::TableSetColumnIndex(2); ImGui::Text("%u bytes", t.length);
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(t.oem_id.c_str());
            ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(t.oem_table_id.c_str());
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_gpu_display_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Видеоадаптеры и Мониторы (DXGI / Vendor API / EDID)", "GPU & Display Monitors (DXGI / Vendor API / EDID)"));
    ImGui::Separator();

    for (size_t i = 0; i < gpu_display_.gpus.size(); ++i) {
        const auto& g = gpu_display_.gpus[i];
        std::string hdr = "GPU #" + std::to_string(i) + ": " + g.name;
        if (ImGui::TreeNodeEx(hdr.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
            begin_kv_table(("GpuTable" + std::to_string(i)).c_str(), scale);
            kv_row("Adapter Name", g.name);
            kv_row_fmt("PCI IDs", "VID 0x%04X (%s) | DID 0x%04X | SubSys 0x%08X | Rev %u",
                       g.vendor_id, g.vendor_name.c_str(), g.device_id, g.subsys_id, g.revision);
            kv_row("Dedicated VRAM", format_memory_size_mb(g.dedicated_vram_mb));
            kv_row("Shared System Memory", format_memory_size_mb(g.shared_mem_mb));
            kv_row("Vendor Telemetry API", g.vendor_api_active ? "Active (NVAPI/ADL)" : "DXGI Baseline");
            if (!g.vbios_version.empty()) kv_row("VBIOS Version", g.vbios_version);
            if (g.temperature_c > 0) kv_row_fmt("Core Temperature", "%d C", g.temperature_c);
            ImGui::EndTable();
            ImGui::TreePop();
        }
    }

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Мониторы (EDID)", "Connected Monitors (EDID)"));
    if (ImGui::BeginTable("MonitorTable", 7, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Monitor");
        ImGui::TableSetupColumn("PNP ID");
        ImGui::TableSetupColumn("Native Mode");
        ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("Color Depth");
        ImGui::TableSetupColumn("HDR");
        ImGui::TableSetupColumn("Mfg Date");
        ImGui::TableHeadersRow();
        for (const auto& m : gpu_display_.monitors) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(m.monitor_name.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::Text("%s-%04X", m.manufacturer_id.c_str(), m.product_code);
            ImGui::TableSetColumnIndex(2); ImGui::Text("%ux%u @ %.2f Hz", m.native_width, m.native_height, m.native_refresh_hz);
            ImGui::TableSetColumnIndex(3); ImGui::Text("%.1f\" (%ux%u cm)", m.diagonal_inches, m.width_cm, m.height_cm);
            ImGui::TableSetColumnIndex(4); ImGui::Text("%u bpc", m.bits_per_color);
            ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(m.hdr_supported ? "Yes" : "No");
            ImGui::TableSetColumnIndex(6); ImGui::Text("W%02u / %u", m.manufacture_week, m.manufacture_year);
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_storage_smart_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Накопители и S.M.A.R.T. / NVMe Health", "Storage Drives & S.M.A.R.T. / NVMe Health"));
    ImGui::Separator();

    for (size_t i = 0; i < storage_drives_.size(); ++i) {
        const auto& d = storage_drives_[i];
        std::string hdr = d.device_path + " - " + d.model + " [" + d.bus_type + "]";
        if (ImGui::TreeNodeEx(hdr.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
            begin_kv_table(("DriveInfo" + std::to_string(i)).c_str(), scale);
            kv_row("Model", d.model);
            kv_row("Bus / Media", d.bus_type + (d.is_ssd ? " (SSD)" : " (HDD)"));
            kv_row("Capacity", format_bytes_gb(d.capacity_bytes));
            kv_row("Firmware", d.firmware_revision);
            kv_row("Serial Number", d.serial_number);
            kv_row("TRIM", d.trim_enabled ? "Supported" : "No");
            if (d.has_temperature) kv_row_fmt("Temperature", "%d C", d.temperature_c);

            if (d.nvme_health.valid) {
                kv_row_fmt("NVMe Spare / Used", "%u%% Spare (Thresh %u%%) | %u%% Wear Used",
                           d.nvme_health.available_spare_pct,
                           d.nvme_health.available_spare_threshold_pct,
                           d.nvme_health.percentage_used);
                kv_row_fmt("NVMe TB Read / Written", "%.2f TB Read | %.2f TB Written",
                           d.nvme_health.tb_read, d.nvme_health.tb_written);
                kv_row_fmt("NVMe Power-On / Cycles", "%llu hrs | %llu cycles | %llu media errors",
                           static_cast<unsigned long long>(d.nvme_health.power_on_hours),
                           static_cast<unsigned long long>(d.nvme_health.power_cycles),
                           static_cast<unsigned long long>(d.nvme_health.media_errors));
            } else if (!d.health_note.empty()) {
                kv_row("Health Note", d.health_note);
            }
            ImGui::EndTable();

            if (!d.ata_attributes.empty() &&
                ImGui::BeginTable(("AtaSmart" + std::to_string(i)).c_str(), 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
                ImGui::TableSetupColumn("ID");
                ImGui::TableSetupColumn("Attribute");
                ImGui::TableSetupColumn("Current");
                ImGui::TableSetupColumn("Worst");
                ImGui::TableSetupColumn("Threshold");
                ImGui::TableSetupColumn("Raw Value");
                ImGui::TableHeadersRow();
                for (const auto& a : d.ata_attributes) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::Text("0x%02X", a.id);
                    ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(a.name.c_str());
                    ImGui::TableSetColumnIndex(2); ImGui::Text("%u", a.current);
                    ImGui::TableSetColumnIndex(3); ImGui::Text("%u", a.worst);
                    ImGui::TableSetColumnIndex(4); ImGui::Text("%u", a.threshold);
                    ImGui::TableSetColumnIndex(5); ImGui::Text("%llu (0x%llX)",
                                                              static_cast<unsigned long long>(a.raw_value),
                                                              static_cast<unsigned long long>(a.raw_value));
                }
                ImGui::EndTable();
            }
            ImGui::TreePop();
        }
    }
}

void Vortex64App::render_pci_devices_page() {
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s (%zu)",
                       tr("Устройства PCI / PCIe", "PCI / PCIe Devices"), devices_net_.pci_devices.size());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(240.0f * ImGui::GetIO().FontGlobalScale);
    ImGui::InputTextWithHint("##PciFilter", tr("Фильтр...", "Filter..."), device_filter_, sizeof(device_filter_));
    ImGui::Separator();

    if (ImGui::BeginTable("PciTable", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("VID:DID");
        ImGui::TableSetupColumn("Description");
        ImGui::TableSetupColumn("Manufacturer");
        ImGui::TableSetupColumn("Location");
        ImGui::TableSetupColumn("IRQ");
        ImGui::TableSetupColumn("Memory Ranges");
        ImGui::TableHeadersRow();
        for (const auto& p : devices_net_.pci_devices) {
            if (!contains_ci(p.description, device_filter_) &&
                !contains_ci(p.manufacturer, device_filter_) &&
                !contains_ci(p.hardware_id, device_filter_)) {
                continue;
            }
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::Text("%04X:%04X", p.vendor_id, p.device_id);
            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(p.description.c_str());
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(p.manufacturer.c_str());
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(p.location.c_str());
            ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(p.irq_summary.c_str());
            ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(p.mem_summary.c_str());
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_usb_devices_page() {
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s (%zu)",
                       tr("Подключённые USB устройства", "Connected USB Devices"), devices_net_.usb_devices.size());
    ImGui::Separator();

    if (ImGui::BeginTable("UsbTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Hub / Controller");
        ImGui::TableSetupColumn("Port");
        ImGui::TableSetupColumn("VID:PID");
        ImGui::TableSetupColumn("Class");
        ImGui::TableSetupColumn("Speed");
        ImGui::TableHeadersRow();
        for (const auto& u : devices_net_.usb_devices) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(u.controller_or_hub.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::Text("Port %u", u.port_number);
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(u.description.c_str());
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(u.device_class.c_str());
            ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(u.speed.c_str());
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_network_page() {
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s (%zu)",
                       tr("Сетевые адаптеры", "Network Adapters"), devices_net_.network_adapters.size());
    ImGui::Separator();

    if (ImGui::BeginTable("NetTable", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Adapter");
        ImGui::TableSetupColumn("Type");
        ImGui::TableSetupColumn("Status");
        ImGui::TableSetupColumn("Speed");
        ImGui::TableSetupColumn("MAC");
        ImGui::TableSetupColumn("IP Addresses");
        ImGui::TableHeadersRow();
        for (const auto& n : devices_net_.network_adapters) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::Text("%s (%s)", n.friendly_name.c_str(), n.description.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(n.type.c_str());
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(n.status.c_str());
            ImGui::TableSetColumnIndex(3);
            if (n.tx_speed_bps >= 1'000'000'000ULL) {
                ImGui::Text("%.1f Gbps", static_cast<double>(n.tx_speed_bps) / 1e9);
            } else {
                ImGui::Text("%.0f Mbps", static_cast<double>(n.tx_speed_bps) / 1e6);
            }
            ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(n.mac_address.c_str());
            ImGui::TableSetColumnIndex(5);
            std::string ips;
            for (size_t i = 0; i < n.ip_addresses.size(); ++i) {
                if (i > 0) ips += ", ";
                ips += n.ip_addresses[i];
            }
            ImGui::TextUnformatted(ips.c_str());
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_sensors_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    if (font_title_) ImGui::PushFont(font_title_);
    ImGui::Text("%s (%zu)", tr("Датчики оборудования", "Hardware Sensors"), ui_sensors_.size());
    if (font_title_) ImGui::PopFont();

    if (ui_superio_detected_) {
        ImGui::SameLine();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4.0f * scale);
        ImGui::TextColored(ImVec4(0.19f, 0.82f, 0.35f, 1.0f), "| Super I/O: %s (0x%04X)",
                           ui_superio_info_.chip_name.c_str(),
                           ui_superio_info_.hwm_base);
    } else if (!driver_connected_) {
        ImGui::SameLine();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4.0f * scale);
        ImGui::TextDisabled("| %s", tr("Для MSR DTS/RAPL и Super I/O нужен hwaccess.sys",
                                        "Load hwaccess.sys for MSR DTS/RAPL & Super I/O"));
    }
    ImGui::Spacing();

    // Top 4 telemetry KPI cards
    {
        double cpu_temp = -1.0, cpu_load = -1.0, ram_load = -1.0, pkg_pwr = -1.0;
        for (const auto& s : ui_sensors_) {
            if (cpu_temp < 0.0 && s.category == SensorCategory::Temperature &&
                (s.id.find("cpu") != std::string::npos || s.name.find("CPU") != std::string::npos)) {
                cpu_temp = s.current;
            }
            if (s.id == "os_cpu_load") cpu_load = s.current;
            if (s.id == "os_ram_load") ram_load = s.current;
            if (pkg_pwr < 0.0 && s.category == SensorCategory::Power &&
                (s.id.find("pkg") != std::string::npos || s.id.find("gpu") != std::string::npos)) {
                pkg_pwr = s.current;
            }
        }
        float total_w = ImGui::GetContentRegionAvail().x;
        float gap = ImGui::GetStyle().ItemSpacing.x;
        float cw = std::max(140.0f * scale, (total_w - gap * 3.0f) * 0.25f);
        float ch = 96.0f * scale;

        char b1[32]{}; std::snprintf(b1, sizeof(b1), (cpu_temp >= 0.0) ? "%.1f C" : "-", cpu_temp);
        char b2[32]{}; std::snprintf(b2, sizeof(b2), (cpu_load >= 0.0) ? "%.1f%%" : "-", cpu_load);
        char b3[32]{}; std::snprintf(b3, sizeof(b3), (ram_load >= 0.0) ? "%.0f%%" : "-", ram_load);
        char b4[32]{}; std::snprintf(b4, sizeof(b4), (pkg_pwr >= 0.0) ? "%.1f W" : "-", pkg_pwr);

        ImU32 tcol = (cpu_temp >= 85.0) ? IM_COL32(255, 69, 58, 255)
                   : (cpu_temp >= 70.0) ? IM_COL32(255, 159, 10, 255)
                                        : IM_COL32(48, 209, 88, 255);
        draw_kpi_card("SenCpuT", tr("ТЕМПЕРАТУРА ЦП", "CPU TEMP"), b1, "", cw, ch,
                      (cpu_temp >= 0.0) ? static_cast<float>(cpu_temp / 100.0) : -1.0f, tcol);
        ImGui::SameLine();
        draw_kpi_card("SenCpuL", tr("НАГРУЗКА ЦП", "CPU LOAD"), b2, "", cw, ch,
                      (cpu_load >= 0.0) ? static_cast<float>(cpu_load / 100.0) : -1.0f, IM_COL32(10, 132, 255, 255));
        ImGui::SameLine();
        draw_kpi_card("SenRamL", tr("ЗАГРУЗКА ОЗУ", "RAM LOAD"), b3, "", cw, ch,
                      (ram_load >= 0.0) ? static_cast<float>(ram_load / 100.0) : -1.0f, IM_COL32(191, 90, 242, 255));
        ImGui::SameLine();
        draw_kpi_card("SenPwr", tr("МОЩНОСТЬ", "PACKAGE POWER"), b4, "", cw, ch,
                      -1.0f, IM_COL32(255, 159, 10, 255));
        ImGui::Spacing();
    }

    // Controls Bar: Reset, SHM, RTSS, CSV/HTML Logger, Filter
    if (ImGui::Button(tr("Сбросить Min/Max", "Reset Min/Max"))) {
        std::lock_guard<std::mutex> lk(sensor_mutex_);
        sensor_mgr_.reset_statistics();
    }
    ImGui::SameLine();
    {
        std::lock_guard<std::mutex> lk(sensor_mutex_);
        ImGui::Checkbox("SharedMem", &sensor_mgr_.shm_export_enabled);
        ImGui::SameLine();
        ImGui::Checkbox("RTSS OSD", &sensor_mgr_.rtss_osd_enabled);
        ImGui::SameLine();

        auto& logger = sensor_mgr_.logger();
        if (!logger.is_logging()) {
            if (ImGui::Button(tr("Лог CSV", "Log CSV"))) {
                logger.start(SettingsManager::default_config_path().parent_path() / L"vortex64_sensors.csv",
                             LogFormat::Csv, ui_sensors_);
            }
            ImGui::SameLine();
            if (ImGui::Button(tr("Лог HTML", "Log HTML"))) {
                logger.start(SettingsManager::default_config_path().parent_path() / L"vortex64_sensors.html",
                             LogFormat::Html, ui_sensors_);
            }
        } else {
            if (ImGui::Button(tr("Остановить лог", "Stop Log"))) {
                logger.stop();
            }
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.45f, 1.0f), "(%llu rows)",
                               static_cast<unsigned long long>(logger.rows_written()));
        }
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(180.0f * scale);
    ImGui::InputTextWithHint("##SensorFilter", tr("Фильтр...", "Filter..."), sensor_filter_, sizeof(sensor_filter_));

    ImGui::Spacing();
    if (ImGui::BeginChild("SensorsGroupedScroll", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
        struct CategoryGroup {
            SensorCategory cat;
            const char* ru_title;
            const char* en_title;
            const char* id;
            const char* fmt;
        };
        const CategoryGroup groups[] = {
            {SensorCategory::Temperature, "Температуры", "Temperatures", "TblTemps", "%.1f %s"},
            {SensorCategory::FanSpeed,    "Вентиляторы", "Cooling Fans", "TblFans",  "%.0f %s"},
            {SensorCategory::Voltage,     "Напряжения",  "Voltages",     "TblVolts", "%.3f %s"},
            {SensorCategory::Current,     "Токи",        "Currents",     "TblCurr",  "%.2f %s"},
            {SensorCategory::Power,       "Мощности",    "Power Values", "TblPower", "%.2f %s"},
            {SensorCategory::Clock,       "Частоты",     "Clocks",       "TblClk",   "%.1f %s"},
            {SensorCategory::Utilization, "Нагрузка и батарея", "Utilization & Battery", "TblUtil", "%.1f %s"}
        };

        ImVec4 grp_col = effective_light_theme_ ? ImVec4(0.08f, 0.36f, 0.72f, 1.0f) : ImVec4(0.45f, 0.78f, 1.0f, 1.0f);

        for (const auto& grp : groups) {
            std::vector<const SensorReading*> items;
            for (const auto& s : ui_sensors_) {
                if (s.category != grp.cat) continue;
                if (!contains_ci(s.name, sensor_filter_) && !contains_ci(s.source, sensor_filter_)) continue;
                items.push_back(&s);
            }
            if (items.empty()) continue;

            if (ImGui::CollapsingHeader((std::string(tr(grp.ru_title, grp.en_title)) + " (" + std::to_string(items.size()) + ")##" + grp.id).c_str(),
                                        ImGuiTreeNodeFlags_DefaultOpen)) {
                if (ImGui::BeginTable(grp.id, 8,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn(tr("Поле", "Sensor"));
                    ImGui::TableSetupColumn(tr("Источник", "Source"));
                    ImGui::TableSetupColumn(tr("Значение", "Value"));
                    ImGui::TableSetupColumn("Min");
                    ImGui::TableSetupColumn("Max");
                    ImGui::TableSetupColumn("Avg");
                    ImGui::TableSetupColumn(tr("График", "Trend"), ImGuiTableColumnFlags_WidthFixed, 120.0f * scale);
                    ImGui::TableSetupColumn(tr("Статус", "Status"));
                    ImGui::TableHeadersRow();

                    for (const SensorReading* s : items) {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextColored(grp_col, "%s", s->name.c_str());
                        ImGui::TableSetColumnIndex(1); ImGui::TextDisabled("%s", s->source.c_str());
                        ImGui::TableSetColumnIndex(2);
                        if (!s->display_text.empty()) {
                            ImGui::TextUnformatted(s->display_text == "AC Power" ? tr("Электросеть", "AC Power") : s->display_text.c_str());
                        } else {
                            ImGui::Text(grp.fmt, s->current, s->unit.c_str());
                        }
                        ImGui::TableSetColumnIndex(3); ImGui::Text("%.2f", s->min_val);
                        ImGui::TableSetColumnIndex(4); ImGui::Text("%.2f", s->max_val);
                        ImGui::TableSetColumnIndex(5); ImGui::Text("%.2f", s->avg_val);
                        ImGui::TableSetColumnIndex(6);
                        if (!s->history.empty()) {
                            std::vector<float> pts(s->history.begin(), s->history.end());
                            ImGui::PlotLines(("##sp_" + s->id).c_str(), pts.data(), static_cast<int>(pts.size()),
                                             0, nullptr, FLT_MAX, FLT_MAX, ImVec2(110.0f * scale, 18.0f * scale));
                        }
                        ImGui::TableSetColumnIndex(7);
                        if (s->throttling_active) {
                            ImGui::TextColored(ImVec4(1.0f, 0.30f, 0.25f, 1.0f), "THROTTLE");
                        } else {
                            ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.45f, 1.0f), "OK");
                        }
                    }
                    ImGui::EndTable();
                }
                ImGui::Spacing();
            }
        }
    }
    ImGui::EndChild();
}

void Vortex64App::render_sensor_panel_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    std::lock_guard<std::mutex> lk(sensor_mutex_);
    auto& widgets = sensor_mgr_.panel_widgets();
    auto& http = sensor_mgr_.http_server();

    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "SensorPanel Designer & RemoteSensor HTTP");
    ImGui::Separator();

    // Top controls: RemoteSensor HTTP + Edit Mode + Save/Add
    ImGui::SetNextItemWidth(90.0f * scale);
    ImGui::InputInt("HTTP Port", &http_port_input_, 0, 0);
    http_port_input_ = std::clamp(http_port_input_, 1024, 65535);
    ImGui::SameLine();
    if (!http.is_running()) {
        if (ImGui::Button(tr("Запустить RemoteSensor", "Start RemoteSensor"))) {
            http.update_snapshot(ui_sensors_, widgets);
            http.start(static_cast<uint16_t>(http_port_input_));
        }
        if (!http.last_error().empty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "%s", http.last_error().c_str());
        }
    } else {
        if (ImGui::Button(tr("Остановить HTTP", "Stop HTTP"))) {
            http.stop();
        }
        ImGui::SameLine();
        std::string url = http.local_url();
        ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.45f, 1.0f), "RemoteSensor: %s", url.c_str());
    }

    ImGui::Checkbox(tr("Режим редактирования (перетаскивание)", "Edit Mode (drag widgets)"), &panel_edit_mode_);
    ImGui::SameLine();
    if (ImGui::Button(tr("+ Добавить виджет", "+ Add Widget"))) {
        SensorPanelWidget nw;
        nw.id = static_cast<int>(widgets.size() + 100);
        nw.sensor_id = ui_sensors_.empty() ? "os_cpu_load" : ui_sensors_.front().id;
        nw.label_override = ui_sensors_.empty() ? "CPU Load" : ui_sensors_.front().name;
        nw.x = 30.0f + static_cast<float>((widgets.size() % 4) * 40);
        nw.y = 30.0f + static_cast<float>((widgets.size() % 4) * 30);
        widgets.push_back(std::move(nw));
        selected_widget_idx_ = static_cast<int>(widgets.size()) - 1;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Сохранить панель", "Save Layout"))) {
        sensor_mgr_.save_panel_layout();
    }

    ImGui::Spacing();
    float avail_h = ImGui::GetContentRegionAvail().y;
    float inspector_w = 280.0f * scale;

    // Left: Live Canvas
    if (ImGui::BeginChild("SensorPanelCanvas", ImVec2(ImGui::GetContentRegionAvail().x - inspector_w - 8.0f, avail_h),
                          ImGuiChildFlags_Borders)) {
        ImVec2 origin = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();

        for (size_t i = 0; i < widgets.size(); ++i) {
            auto& w = widgets[i];
            const SensorReading* sr = nullptr;
            for (const auto& s : ui_sensors_) {
                if (s.id == w.sensor_id) { sr = &s; break; }
            }

            ImVec2 p0(origin.x + w.x * scale, origin.y + w.y * scale);
            ImVec2 p1(p0.x + w.w * scale, p0.y + w.h * scale);

            ImU32 col_accent = ImGui::ColorConvertFloat4ToU32(ImVec4(w.color[0], w.color[1], w.color[2], w.color[3]));
            ImU32 col_bg = effective_light_theme_ ? IM_COL32(235, 240, 246, 255) : IM_COL32(24, 29, 38, 255);
            ImU32 col_border = (static_cast<int>(i) == selected_widget_idx_)
                ? IM_COL32(90, 190, 255, 255)
                : IM_COL32(60, 72, 90, 255);

            dl->AddRectFilled(p0, p1, col_bg, 6.0f);
            dl->AddRect(p0, p1, col_border, 6.0f, 0, (static_cast<int>(i) == selected_widget_idx_) ? 2.0f : 1.0f);

            ImGui::SetCursorScreenPos(p0);
            ImGui::InvisibleButton(("##wdrag_" + std::to_string(i)).c_str(), ImVec2(w.w * scale, w.h * scale));
            if (ImGui::IsItemClicked()) {
                selected_widget_idx_ = static_cast<int>(i);
            }
            if (panel_edit_mode_ && ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                ImVec2 delta = ImGui::GetIO().MouseDelta;
                w.x = std::max(0.0f, w.x + delta.x / scale);
                w.y = std::max(0.0f, w.y + delta.y / scale);
            }

            std::string title = !w.label_override.empty() ? w.label_override : (sr ? sr->name : w.sensor_id);
            double cur = sr ? sr->current : 0.0;
            std::string unit = sr ? sr->unit : "";
            float frac = (w.max_scale > w.min_scale)
                ? std::clamp(static_cast<float>((cur - w.min_scale) / (w.max_scale - w.min_scale)), 0.0f, 1.0f)
                : 0.0f;

            ImGui::SetCursorScreenPos(ImVec2(p0.x + 10.0f * scale, p0.y + 8.0f * scale));
            ImGui::TextUnformatted(title.c_str());

            char val_str[48]{};
            std::snprintf(val_str, sizeof(val_str), "%.1f %s", cur, unit.c_str());

            if (w.type == PanelWidgetType::TextValue) {
                ImGui::SetCursorScreenPos(ImVec2(p0.x + 10.0f * scale, p0.y + 32.0f * scale));
                ImGui::TextColored(ImVec4(w.color[0], w.color[1], w.color[2], 1.0f), "%s", val_str);
            } else if (w.type == PanelWidgetType::ProgressBar) {
                ImGui::SetCursorScreenPos(ImVec2(p0.x + 10.0f * scale, p0.y + 28.0f * scale));
                ImGui::TextUnformatted(val_str);
                ImVec2 b0(p0.x + 10.0f * scale, p1.y - 18.0f * scale);
                ImVec2 b1(p1.x - 10.0f * scale, p1.y - 8.0f * scale);
                dl->AddRectFilled(b0, b1, IM_COL32(45, 52, 66, 255), 3.0f);
                dl->AddRectFilled(b0, ImVec2(b0.x + (b1.x - b0.x) * frac, b1.y), col_accent, 3.0f);
            } else if (w.type == PanelWidgetType::Sparkline) {
                ImGui::SetCursorScreenPos(ImVec2(p0.x + 10.0f * scale, p0.y + 26.0f * scale));
                ImGui::TextUnformatted(val_str);
                if (sr && !sr->history.empty()) {
                    std::vector<float> pts(sr->history.begin(), sr->history.end());
                    ImGui::SetCursorScreenPos(ImVec2(p0.x + 10.0f * scale, p0.y + 48.0f * scale));
                    ImGui::PlotLines(("##pw_" + std::to_string(i)).c_str(), pts.data(), static_cast<int>(pts.size()),
                                     0, nullptr, w.min_scale, w.max_scale,
                                     ImVec2((w.w - 20.0f) * scale, std::max(24.0f, (w.h - 58.0f) * scale)));
                }
            } else if (w.type == PanelWidgetType::RadialGauge) {
                float r = std::min(w.w, w.h - 24.0f) * 0.34f * scale;
                ImVec2 c((p0.x + p1.x) * 0.5f, p0.y + (w.h * 0.58f) * scale);
                float a_start = 3.1415926f * 0.75f;
                float a_span = 3.1415926f * 1.50f;
                dl->PathArcTo(c, r, a_start, a_start + a_span, 28);
                dl->PathStroke(IM_COL32(50, 58, 72, 255), 0, 8.0f * scale);
                if (frac > 0.005f) {
                    dl->PathArcTo(c, r, a_start, a_start + a_span * frac, 28);
                    dl->PathStroke(col_accent, 0, 8.0f * scale);
                }
                ImGui::SetCursorScreenPos(ImVec2(c.x - 28.0f * scale, c.y - 8.0f * scale));
                ImGui::TextUnformatted(val_str);
            }
        }
    }
    ImGui::EndChild();

    ImGui::SameLine();

    // Right: Widget Inspector
    if (ImGui::BeginChild("WidgetInspector", ImVec2(inspector_w, avail_h), ImGuiChildFlags_Borders)) {
        ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Свойства виджета", "Widget Inspector"));
        ImGui::Separator();

        if (selected_widget_idx_ >= 0 && selected_widget_idx_ < static_cast<int>(widgets.size())) {
            auto& w = widgets[static_cast<size_t>(selected_widget_idx_)];
            const auto& sensors = ui_sensors_;
            if (!sensors.empty() && ImGui::BeginCombo(tr("Датчик", "Sensor"), w.sensor_id.c_str())) {
                for (const auto& s : sensors) {
                    bool sel = (w.sensor_id == s.id);
                    if (ImGui::Selectable((s.name + "##" + s.id).c_str(), sel)) {
                        w.sensor_id = s.id;
                        w.label_override = s.name;
                    }
                }
                ImGui::EndCombo();
            }

            char lbl_buf[128]{};
            std::snprintf(lbl_buf, sizeof(lbl_buf), "%s", w.label_override.c_str());
            if (ImGui::InputText(tr("Подпись", "Label"), lbl_buf, sizeof(lbl_buf))) {
                w.label_override = lbl_buf;
            }

            int wt = static_cast<int>(w.type);
            const char* types[] = {"Text", "Progress Bar", "Sparkline", "Radial Gauge"};
            if (ImGui::Combo(tr("Тип", "Type"), &wt, types, 4)) {
                w.type = static_cast<PanelWidgetType>(wt);
            }

            ImGui::DragFloat("Width", &w.w, 2.0f, 90.0f, 600.0f, "%.0f");
            ImGui::DragFloat("Height", &w.h, 2.0f, 50.0f, 400.0f, "%.0f");
            ImGui::DragFloat("Min Scale", &w.min_scale, 1.0f, -50.0f, 10000.0f, "%.0f");
            ImGui::DragFloat("Max Scale", &w.max_scale, 1.0f, 1.0f, 20000.0f, "%.0f");
            ImGui::ColorEdit3(tr("Цвет", "Color"), w.color);

            ImGui::Spacing();
            if (ImGui::Button(tr("Удалить виджет", "Delete Widget"), ImVec2(-1.0f, 0.0f))) {
                widgets.erase(widgets.begin() + selected_widget_idx_);
                selected_widget_idx_ = std::max(0, selected_widget_idx_ - 1);
            }
        } else {
            ImGui::TextDisabled("%s", tr("Выберите виджет на холсте", "Select a widget on canvas"));
        }
    }
    ImGui::EndChild();
}

void Vortex64App::render_osd_tray_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Системный трей и OSD-оверлей", "System Tray & Desktop OSD Overlay"));
    ImGui::Separator();

    // System Tray section
    ImGui::TextUnformatted(tr("Значок в системном трее:", "System Tray Icon:"));
    ImGui::SameLine();
    if (!tray_.is_attached()) {
        if (ImGui::Button(tr("Показать в трее", "Attach Tray Icon"))) {
            tray_.attach(main_hwnd_);
            tray_.update_tooltip(ui_sensors_);
        }
    } else {
        if (ImGui::Button(tr("Убрать из трея", "Detach Tray Icon"))) {
            tray_.detach();
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // OSD Overlay section
    std::lock_guard<std::mutex> lk(sensor_mutex_);
    auto& cfg = sensor_mgr_.osd_config();
    bool en = cfg.enabled;
    if (ImGui::Checkbox(tr("Включить OSD-оверлей поверх окон", "Enable On-Screen Display (OSD) Overlay"), &en)) {
        cfg.enabled = en;
        osd_win_.set_enabled(cfg.enabled, hinst_);
        if (cfg.enabled) {
            osd_win_.update(ui_sensors_, cfg);
        }
    }

    ImGui::SetNextItemWidth(220.0f * scale);
    ImGui::SliderInt("OSD X", &cfg.pos_x, 0, 2560);
    ImGui::SetNextItemWidth(220.0f * scale);
    ImGui::SliderInt("OSD Y", &cfg.pos_y, 0, 1440);
    ImGui::SetNextItemWidth(220.0f * scale);
    ImGui::SliderInt(tr("Размер шрифта", "Font Size"), &cfg.font_size, 10, 36);

    float col[3] = {
        static_cast<float>(cfg.text_color & 0xFFU) / 255.0f,
        static_cast<float>((cfg.text_color >> 8) & 0xFFU) / 255.0f,
        static_cast<float>((cfg.text_color >> 16) & 0xFFU) / 255.0f
    };
    ImGui::SetNextItemWidth(220.0f * scale);
    if (ImGui::ColorEdit3(tr("Цвет текста OSD", "OSD Text Color"), col)) {
        cfg.text_color = static_cast<v64_color_t>(col[0] * 255.0f) |
                         (static_cast<v64_color_t>(col[1] * 255.0f) << 8) |
                         (static_cast<v64_color_t>(col[2] * 255.0f) << 16);
    }

    if (cfg.enabled && ImGui::Button(tr("Применить к OSD сейчас", "Update OSD Now"))) {
        osd_win_.update(ui_sensors_, cfg);
    }

    ImGui::Spacing();
    ImGui::TextUnformatted(tr("Датчики в OSD (пусто = авто выбор температур/нагрузки):",
                              "Sensors in OSD (none selected = auto Temps/Load/Power):"));
    if (ImGui::BeginChild("OsdSensorPick", ImVec2(0, 220 * scale), ImGuiChildFlags_Borders)) {
        for (const auto& s : ui_sensors_) {
            auto it = std::find(cfg.selected_sensor_ids.begin(), cfg.selected_sensor_ids.end(), s.id);
            bool checked = (it != cfg.selected_sensor_ids.end());
            if (ImGui::Checkbox((s.name + " (" + s.unit + ")##osd_" + s.id).c_str(), &checked)) {
                if (checked && it == cfg.selected_sensor_ids.end()) {
                    cfg.selected_sensor_ids.push_back(s.id);
                } else if (!checked && it != cfg.selected_sensor_ids.end()) {
                    cfg.selected_sensor_ids.erase(it);
                }
            }
        }
    }
    ImGui::EndChild();
}

void Vortex64App::render_alerts_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Система оповещений по порогам (Alerts)", "Sensor Threshold Alerts"));
    ImGui::Separator();

    std::lock_guard<std::mutex> lk(sensor_mutex_);
    const auto& sensors = ui_sensors_;
    if (!sensors.empty()) {
        new_alert_sensor_idx_ = std::clamp(new_alert_sensor_idx_, 0, static_cast<int>(sensors.size()) - 1);
        ImGui::SetNextItemWidth(240.0f * scale);
        if (ImGui::BeginCombo(tr("Датчик", "Sensor"), sensors[static_cast<size_t>(new_alert_sensor_idx_)].name.c_str())) {
            for (int i = 0; i < static_cast<int>(sensors.size()); ++i) {
                if (ImGui::Selectable((sensors[static_cast<size_t>(i)].name + "##al_" + std::to_string(i)).c_str(),
                                      new_alert_sensor_idx_ == i)) {
                    new_alert_sensor_idx_ = i;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        const char* conds[] = {">", "<"};
        ImGui::SetNextItemWidth(65.0f * scale);
        ImGui::Combo("##AlertCond", &new_alert_cond_idx_, conds, 2);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100.0f * scale);
        ImGui::InputFloat(tr("Порог", "Threshold"), &new_alert_thresh_, 1.0f, 5.0f, "%.1f");

        ImGui::Checkbox(tr("Звук", "Sound"), &new_alert_sound_);
        ImGui::SameLine();
        ImGui::Checkbox(tr("Уведомление в трее", "Tray Notification"), &new_alert_notify_);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(260.0f * scale);
        ImGui::InputTextWithHint("##AlertCmd", tr("Команда/скрипт (необязательно)", "Optional script/command"),
                                 new_alert_cmd_, sizeof(new_alert_cmd_));
        ImGui::SameLine();
        if (ImGui::Button(tr("+ Добавить правило", "+ Add Rule"))) {
            AlertRule r;
            r.sensor_id = sensors[static_cast<size_t>(new_alert_sensor_idx_)].id;
            r.trigger_above = (new_alert_cond_idx_ == 0);
            r.threshold = static_cast<double>(new_alert_thresh_);
            r.play_sound = new_alert_sound_;
            r.show_notification = new_alert_notify_;
            r.command_line = new_alert_cmd_;
            sensor_mgr_.alert_rules().push_back(std::move(r));
        }
    }

    ImGui::Spacing();
    auto& rules = sensor_mgr_.alert_rules();
    if (ImGui::BeginTable("AlertRulesTable", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Enabled");
        ImGui::TableSetupColumn("Sensor ID");
        ImGui::TableSetupColumn("Condition");
        ImGui::TableSetupColumn("Actions");
        ImGui::TableSetupColumn("State");
        ImGui::TableSetupColumn("Manage");
        ImGui::TableHeadersRow();

        for (int i = 0; i < static_cast<int>(rules.size()); ++i) {
            auto& r = rules[static_cast<size_t>(i)];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Checkbox(("##en_" + std::to_string(i)).c_str(), &r.enabled);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(r.sensor_id.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%s %.1f", r.trigger_above ? ">" : "<", r.threshold);
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%s%s%s", r.play_sound ? "Sound " : "",
                        r.show_notification ? "Notify " : "",
                        !r.command_line.empty() ? "Cmd" : "");
            ImGui::TableSetColumnIndex(4);
            if (r.currently_tripped) {
                ImGui::TextColored(ImVec4(1.0f, 0.30f, 0.25f, 1.0f), "TRIGGERED");
            } else {
                ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.45f, 1.0f), "OK");
            }
            ImGui::TableSetColumnIndex(5);
            if (ImGui::SmallButton(("Test##" + std::to_string(i)).c_str())) {
                sensor_mgr_.alerts().test_fire(r, [this](const std::string& t, const std::string& b) {
                    if (!tray_.is_attached() && main_hwnd_ != nullptr) tray_.attach(main_hwnd_);
                    tray_.show_balloon(t, b);
                });
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(("Del##" + std::to_string(i)).c_str())) {
                rules.erase(rules.begin() + i);
                break;
            }
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_audit_os_battery_page() {
    if (!render_audit_loading_guard()) return;
    std::lock_guard<std::mutex> lk(audit_mutex_);
    float scale = ImGui::GetIO().FontGlobalScale;

    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Операционная система и Батарея", "Operating System & Battery Health"));
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Обновить аудит", "Refresh Audit"))) ensure_audit_loaded(true);
    ImGui::Separator();

    begin_kv_table("OsTable", scale);
    kv_row(tr("ОС", "Product Name"), audit_.os.product_name);
    kv_row(tr("Версия", "Display Version"), audit_.os.display_version);
    kv_row(tr("Сборка", "Build Number"), audit_.os.build_number);
    kv_row(tr("Архитектура", "Architecture"), audit_.os.architecture);
    kv_row(tr("Компьютер / Пользователь", "Computer / User"), audit_.os.computer_name + " / " + audit_.os.user_name);
    kv_row(tr("Дата установки", "Install Date"), audit_.os.install_date);
    uint64_t up = 0;
#ifdef _WIN32
    up = GetTickCount64() / 1000ULL;
#else
    struct sysinfo si{};
    if (sysinfo(&si) == 0 && si.uptime > 0) up = static_cast<uint64_t>(si.uptime);
#endif
    kv_row_fmt(tr("Время работы", "Uptime"), "%llud %02lluh %02llum %02llus",
               static_cast<unsigned long long>(up / 86400ULL),
               static_cast<unsigned long long>((up % 86400ULL) / 3600ULL),
               static_cast<unsigned long long>((up % 3600ULL) / 60ULL),
               static_cast<unsigned long long>(up % 60ULL));
    ImGui::EndTable();

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s (%zu)", tr("Параметры батареи", "Battery Diagnostics"), audit_.batteries.size());
    if (audit_.batteries.empty()) {
        ImGui::TextDisabled("%s", tr("Батарея не обнаружена (настольный ПК).", "No battery detected (desktop system)."));
    } else {
        for (size_t i = 0; i < audit_.batteries.size(); ++i) {
            const auto& b = audit_.batteries[i];
            begin_kv_table(("BatTable" + std::to_string(i)).c_str(), scale);
            kv_row(tr("Устройство", "Device Name"), b.device_name);
            kv_row(tr("Производитель", "Manufacturer"), b.manufacturer);
            kv_row(tr("Серийный номер / Химия", "Serial / Chemistry"), b.serial_number + " / " + b.chemistry);
            kv_row_fmt(tr("Паспортная ёмкость", "Designed Capacity"), "%u mWh", b.designed_capacity_mwh);
            kv_row_fmt(tr("Текущая полная ёмкость", "Full Charged Capacity"), "%u mWh", b.full_charged_capacity_mwh);
            kv_row_fmt(tr("Степень износа (Wear)", "Wear Level"), "%.1f%%", b.wear_level_pct);
            kv_row_fmt(tr("Циклы заряда", "Cycle Count"), "%u", b.cycle_count);
            kv_row_fmt(tr("Заряд / Напряжение / Мощность", "Charge / Voltage / Rate"),
                       "%.1f%% (%u mWh) | %.3f V | %.2f W (%s)",
                       b.charge_pct, b.current_capacity_mwh, b.voltage_v, b.rate_w, b.power_state.c_str());
            if (b.estimated_runtime_min > 0) {
                kv_row_fmt(tr("Оценка времени работы", "Est. Runtime"), "%u min", b.estimated_runtime_min);
            }
            ImGui::EndTable();
        }
    }
}

void Vortex64App::render_audit_processes_page() {
    if (!render_audit_loading_guard()) return;
    std::lock_guard<std::mutex> lk(audit_mutex_);
    float scale = ImGui::GetIO().FontGlobalScale;

    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s (%zu)", tr("Запущенные процессы", "Running Processes"), audit_.processes.size());
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Обновить", "Refresh"))) {
        ensure_audit_loaded(true);
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220.0f * scale);
    ImGui::InputTextWithHint("##ProcFilter", tr("Фильтр...", "Filter..."), audit_filter_, sizeof(audit_filter_));
    ImGui::Separator();

    if (ImGui::BeginTable("ProcTable", 7, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("PID");
        ImGui::TableSetupColumn("PPID");
        ImGui::TableSetupColumn("Name");
        ImGui::TableSetupColumn("RAM (MB)");
        ImGui::TableSetupColumn("Threads");
        ImGui::TableSetupColumn("Arch");
        ImGui::TableSetupColumn("Executable Path");
        ImGui::TableHeadersRow();
        for (const auto& p : audit_.processes) {
            if (!contains_ci(p.name, audit_filter_) && !contains_ci(p.image_path, audit_filter_)) continue;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::Text("%u", p.pid);
            ImGui::TableSetColumnIndex(1); ImGui::Text("%u", p.parent_pid);
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(p.name.c_str());
            ImGui::TableSetColumnIndex(3); ImGui::Text("%.1f", p.working_set_mb);
            ImGui::TableSetColumnIndex(4); ImGui::Text("%u", p.thread_count);
            ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(p.arch.c_str());
            ImGui::TableSetColumnIndex(6); ImGui::TextUnformatted(p.image_path.c_str());
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_audit_services_drivers_page() {
    if (!render_audit_loading_guard()) return;
    std::lock_guard<std::mutex> lk(audit_mutex_);
    float scale = ImGui::GetIO().FontGlobalScale;

    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Службы Windows и системные драйверы", "Windows Services & Kernel Drivers"));
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Обновить", "Refresh"))) {
        ensure_audit_loaded(true);
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220.0f * scale);
    ImGui::InputTextWithHint("##SvcFilter", tr("Фильтр...", "Filter..."), audit_filter_, sizeof(audit_filter_));
    ImGui::Separator();

    if (ImGui::BeginTabBar("SvcDrvTabs")) {
        auto draw_list = [&](const char* tbl_id, const std::vector<ServiceOrDriverEntry>& list) {
            if (ImGui::BeginTable(tbl_id, 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Name");
                ImGui::TableSetupColumn("Display Name");
                ImGui::TableSetupColumn("State");
                ImGui::TableSetupColumn("Start Type");
                ImGui::TableSetupColumn("Binary Path");
                ImGui::TableHeadersRow();
                for (const auto& s : list) {
                    if (!contains_ci(s.name, audit_filter_) && !contains_ci(s.display_name, audit_filter_)) continue;
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(s.name.c_str());
                    ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(s.display_name.c_str());
                    ImGui::TableSetColumnIndex(2);
                    if (s.state == "Running") ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.45f, 1.0f), "Running");
                    else ImGui::TextUnformatted(s.state.c_str());
                    ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(s.start_type.c_str());
                    ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(s.binary_path.c_str());
                }
                ImGui::EndTable();
            }
        };

        if (ImGui::BeginTabItem((std::string(tr("Службы", "Services")) + " (" + std::to_string(audit_.services.size()) + ")").c_str())) {
            draw_list("ServicesTbl", audit_.services);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem((std::string(tr("Драйверы ядра", "System Drivers")) + " (" + std::to_string(audit_.drivers.size()) + ")").c_str())) {
            draw_list("DriversTbl", audit_.drivers);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

void Vortex64App::render_audit_startup_page() {
    if (!render_audit_loading_guard()) return;
    std::lock_guard<std::mutex> lk(audit_mutex_);
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s (%zu)",
                       tr("Автозагрузка (Реестр и Планировщик задач)", "Startup (Registry & Task Scheduler)"),
                       audit_.startup_items.size());
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Обновить", "Refresh"))) {
        ensure_audit_loaded(true);
    }
    ImGui::Separator();

    if (ImGui::BeginTable("StartupTbl", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Source");
        ImGui::TableSetupColumn("Name / Task");
        ImGui::TableSetupColumn("Enabled");
        ImGui::TableSetupColumn("Command / Action");
        ImGui::TableHeadersRow();
        for (const auto& st : audit_.startup_items) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(st.source.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(st.name.c_str());
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(st.enabled ? "Yes" : "No");
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(st.command.c_str());
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_audit_programs_updates_page() {
    if (!render_audit_loading_guard()) return;
    std::lock_guard<std::mutex> lk(audit_mutex_);
    float scale = ImGui::GetIO().FontGlobalScale;

    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Установленные программы и обновления Windows", "Installed Software & Windows Updates (KB)"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220.0f * scale);
    ImGui::InputTextWithHint("##ProgFilter", tr("Фильтр...", "Filter..."), audit_filter_, sizeof(audit_filter_));
    ImGui::Separator();

    if (ImGui::BeginTabBar("ProgUpdTabs")) {
        if (ImGui::BeginTabItem((std::string(tr("Программы", "Installed Programs")) + " (" + std::to_string(audit_.programs.size()) + ")").c_str())) {
            if (ImGui::BeginTable("ProgTbl", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Name");
                ImGui::TableSetupColumn("Version");
                ImGui::TableSetupColumn("Publisher");
                ImGui::TableSetupColumn("Install Date");
                ImGui::TableHeadersRow();
                for (const auto& pr : audit_.programs) {
                    if (!contains_ci(pr.name, audit_filter_) && !contains_ci(pr.publisher, audit_filter_)) continue;
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(pr.name.c_str());
                    ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(pr.version.c_str());
                    ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(pr.publisher.c_str());
                    ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(pr.install_date.c_str());
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem((std::string(tr("Обновления KB", "Windows Updates (KB)")) + " (" + std::to_string(audit_.updates.size()) + ")").c_str())) {
            if (ImGui::BeginTable("UpdTbl", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("HotFix ID");
                ImGui::TableSetupColumn("Description");
                ImGui::TableSetupColumn("Installed On");
                ImGui::TableSetupColumn("Installed By");
                ImGui::TableHeadersRow();
                for (const auto& u : audit_.updates) {
                    if (!contains_ci(u.hotfix_id, audit_filter_) && !contains_ci(u.description, audit_filter_)) continue;
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(u.hotfix_id.c_str());
                    ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(u.description.c_str());
                    ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(u.installed_on.c_str());
                    ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(u.installed_by.c_str());
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

void Vortex64App::render_audit_env_certs_page() {
    if (!render_audit_loading_guard()) return;
    std::lock_guard<std::mutex> lk(audit_mutex_);
    float scale = ImGui::GetIO().FontGlobalScale;

    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Переменные среды и Сертификаты", "Environment Variables & Certificates"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220.0f * scale);
    ImGui::InputTextWithHint("##EnvFilter", tr("Фильтр...", "Filter..."), audit_filter_, sizeof(audit_filter_));
    ImGui::Separator();

    if (ImGui::BeginTabBar("EnvCertTabs")) {
        if (ImGui::BeginTabItem((std::string(tr("Переменные среды", "Environment Vars")) + " (" + std::to_string(audit_.env_vars.size()) + ")").c_str())) {
            if (ImGui::BeginTable("EnvTbl", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Scope");
                ImGui::TableSetupColumn("Name");
                ImGui::TableSetupColumn("Value");
                ImGui::TableHeadersRow();
                for (const auto& e : audit_.env_vars) {
                    if (!contains_ci(e.name, audit_filter_) && !contains_ci(e.value, audit_filter_)) continue;
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(e.scope.c_str());
                    ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(e.name.c_str());
                    ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(e.value.c_str());
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem((std::string(tr("Сертификаты", "Certificates")) + " (" + std::to_string(audit_.certificates.size()) + ")").c_str())) {
            if (ImGui::BeginTable("CertTbl", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Location");
                ImGui::TableSetupColumn("Store");
                ImGui::TableSetupColumn("Subject");
                ImGui::TableSetupColumn("Issuer");
                ImGui::TableSetupColumn("Valid Until");
                ImGui::TableSetupColumn("Thumbprint");
                ImGui::TableHeadersRow();
                for (const auto& c : audit_.certificates) {
                    if (!contains_ci(c.subject, audit_filter_) && !contains_ci(c.issuer, audit_filter_)) continue;
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(c.location.c_str());
                    ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(c.store.c_str());
                    ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(c.subject.c_str());
                    ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(c.issuer.c_str());
                    ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(c.valid_until.c_str());
                    ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(c.thumbprint.c_str());
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

void Vortex64App::render_audit_security_page() {
    if (!render_audit_loading_guard()) return;
    std::lock_guard<std::mutex> lk(audit_mutex_);
    float scale = ImGui::GetIO().FontGlobalScale;

    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Аудит безопасности Windows", "Windows Security Audit"));
    ImGui::SameLine();
    if (ImGui::SmallButton(tr("Обновить", "Refresh"))) {
        ensure_audit_loaded(true);
    }
    ImGui::Separator();

    const auto& sec = audit_.security;
    begin_kv_table("SecAuditTbl", scale);
    kv_row("UAC (User Account Control)", sec.uac_summary);
    kv_row("Windows Defender", sec.defender_summary);
    kv_row_fmt("Windows Firewall", "Domain: %s | Private: %s | Public: %s",
               sec.firewall_domain ? "On" : "Off",
               sec.firewall_private ? "On" : "Off",
               sec.firewall_public ? "On" : "Off");
    kv_row("UEFI Secure Boot", sec.secure_boot_enabled ? "Enabled" : "Disabled");
    kv_row("Driver Test Signing Mode", sec.test_signing_enabled ? "Active (testsigning on)" : "Disabled (Standard)");
    ImGui::EndTable();

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "BitLocker Drive Encryption");
    if (sec.bitlocker_volumes.empty()) {
        ImGui::TextDisabled("%s", tr("Нет томов BitLocker (или требуются права Администратора).",
                                     "No BitLocker volumes reported (or Administrator privileges required)."));
    } else if (ImGui::BeginTable("BitLockerTbl", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Drive");
        ImGui::TableSetupColumn("Protection Status");
        ImGui::TableSetupColumn("Conversion Status");
        ImGui::TableHeadersRow();
        for (const auto& bv : sec.bitlocker_volumes) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(bv.drive_letter.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(bv.protection_status.c_str());
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(bv.conversion_status.c_str());
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_bench_cache_mem_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Тест Кэша и Оперативной Памяти", "Cache & Memory Benchmark"));
    ImGui::Separator();

    bool running = bench_running_.load();
    ImGui::BeginDisabled(running);
    if (ImGui::Button(tr("Запустить тест Кэш / Память", "Start Cache & Memory Benchmark"))) {
        if (bench_thread_.joinable()) bench_thread_.join();
        bench_cancel_.store(false);
        bench_running_.store(true);
        {
            std::lock_guard<std::mutex> lk(bench_mutex_);
            bench_progress_ = 0.0f;
            bench_stage_ = "Initializing...";
        }
        bench_thread_ = std::thread([this]() {
            auto r = CacheMemoryBenchmark::run(bench_cancel_, [this](float p, const std::string& st) {
                std::lock_guard<std::mutex> lk(bench_mutex_);
                bench_progress_ = p;
                bench_stage_ = st;
            });
            std::lock_guard<std::mutex> lk(bench_mutex_);
            mem_bench_res_ = std::move(r);
            bench_running_.store(false);
        });
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!running);
    if (ImGui::Button(tr("Отмена", "Cancel"))) {
        bench_cancel_.store(true);
    }
    ImGui::EndDisabled();

    {
        std::lock_guard<std::mutex> lk(bench_mutex_);
        if (running) {
            ImGui::ProgressBar(bench_progress_, ImVec2(320.0f * scale, 0.0f), bench_stage_.c_str());
        }
        if (mem_bench_res_.completed) {
            ImGui::Text("SIMD Path: %s | Threads: %u", mem_bench_res_.simd_path.c_str(), mem_bench_res_.threads_used);
            if (ImGui::BeginTable("CacheMemTbl", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Memory Tier");
                ImGui::TableSetupColumn("Read (MB/s)");
                ImGui::TableSetupColumn("Write (MB/s)");
                ImGui::TableSetupColumn("Copy (MB/s)");
                ImGui::TableSetupColumn("Latency (ns)");
                ImGui::TableHeadersRow();
                for (const auto& t : mem_bench_res_.tiers) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(t.tier_name.c_str());
                    ImGui::TableSetColumnIndex(1); ImGui::Text("%.0f", t.read_mb_s);
                    ImGui::TableSetColumnIndex(2); ImGui::Text("%.0f", t.write_mb_s);
                    ImGui::TableSetColumnIndex(3); ImGui::Text("%.0f", t.copy_mb_s);
                    ImGui::TableSetColumnIndex(4); ImGui::Text("%.1f ns", t.latency_ns);
                }
                ImGui::EndTable();
            }
        }
    }
}

void Vortex64App::render_bench_cpu_fpu_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Тесты производительности ЦП и FPU", "CPU & FPU Benchmarks"));
    ImGui::Separator();

    bool running = bench_running_.load();
    ImGui::BeginDisabled(running);
    if (ImGui::Button(tr("Запустить все тесты ЦП + FPU", "Run Full CPU + FPU Suite"))) {
        if (bench_thread_.joinable()) bench_thread_.join();
        bench_cancel_.store(false);
        bench_running_.store(true);
        {
            std::lock_guard<std::mutex> lk(bench_mutex_);
            bench_progress_ = 0.0f;
            bench_stage_ = "Starting CPU/FPU suite...";
        }
        bench_thread_ = std::thread([this]() {
            auto r = CpuFpuBenchmark::run_suite(bench_cancel_, [this](float p, const std::string& st) {
                std::lock_guard<std::mutex> lk(bench_mutex_);
                bench_progress_ = p;
                bench_stage_ = st;
            });
            std::lock_guard<std::mutex> lk(bench_mutex_);
            cpu_bench_res_ = std::move(r);
            bench_running_.store(false);
        });
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!running);
    if (ImGui::Button(tr("Остановить", "Stop"))) bench_cancel_.store(true);
    ImGui::EndDisabled();

    {
        std::lock_guard<std::mutex> lk(bench_mutex_);
        if (running) {
            ImGui::ProgressBar(bench_progress_, ImVec2(320.0f * scale, 0.0f), bench_stage_.c_str());
        }
        if (!cpu_bench_res_.empty() &&
            ImGui::BeginTable("CpuFpuBenchTbl", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Benchmark");
            ImGui::TableSetupColumn("Score");
            ImGui::TableSetupColumn("Time (s)");
            ImGui::TableSetupColumn("Engine / Precision");
            ImGui::TableHeadersRow();
            for (const auto& item : cpu_bench_res_) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(item.name.c_str());
                ImGui::TableSetColumnIndex(1); ImGui::Text("%.1f %s", item.score, item.unit.c_str());
                ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f", item.duration_sec);
                ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(item.detail.c_str());
            }
            ImGui::EndTable();
        }
    }
}

void Vortex64App::render_bench_gpgpu_page() {
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "GPGPU Benchmark (OpenCL / Direct3D 11 Compute)");
    ImGui::Separator();

    bool running = bench_running_.load();
    ImGui::BeginDisabled(running);
    if (ImGui::Button(tr("Запустить GPGPU Benchmark", "Run GPGPU Benchmark"))) {
        if (bench_thread_.joinable()) bench_thread_.join();
        bench_cancel_.store(false);
        bench_running_.store(true);
        bench_thread_ = std::thread([this]() {
            auto r = GpgpuBenchmark::run(bench_cancel_);
            std::lock_guard<std::mutex> lk(bench_mutex_);
            gpgpu_bench_res_ = std::move(r);
            bench_running_.store(false);
        });
    }
    ImGui::EndDisabled();

    if (running) ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.25f, 1.0f), "Running GPU compute kernels...");

    std::lock_guard<std::mutex> lk(bench_mutex_);
    if (!gpgpu_bench_res_.empty() &&
        ImGui::BeginTable("GpgpuTbl", 8, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Device");
        ImGui::TableSetupColumn("Backend");
        ImGui::TableSetupColumn("VRAM (MB)");
        ImGui::TableSetupColumn("H2D (GB/s)");
        ImGui::TableSetupColumn("D2H (GB/s)");
        ImGui::TableSetupColumn("Copy (GB/s)");
        ImGui::TableSetupColumn("FP32 GFLOPS");
        ImGui::TableSetupColumn("FP64 / INT32");
        ImGui::TableHeadersRow();
        for (const auto& g : gpgpu_bench_res_) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(g.device_name.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(g.backend.c_str());
            ImGui::TableSetColumnIndex(2); ImGui::Text("%llu", static_cast<unsigned long long>(g.global_mem_mb));
            ImGui::TableSetColumnIndex(3); ImGui::Text("%.2f", g.host_to_dev_gb_s);
            ImGui::TableSetColumnIndex(4); ImGui::Text("%.2f", g.dev_to_host_gb_s);
            ImGui::TableSetColumnIndex(5); ImGui::Text("%.2f", g.mem_copy_gb_s);
            ImGui::TableSetColumnIndex(6); ImGui::Text("%.1f", g.fp32_gflops);
            ImGui::TableSetColumnIndex(7); ImGui::Text("%.1f FP64 / %.1f GIOPS", g.fp64_gflops, g.int32_giops);
        }
        ImGui::EndTable();
    }
}

void Vortex64App::render_bench_disk_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Тест производительности дисков (Unbuffered)", "Disk Benchmark (FILE_FLAG_NO_BUFFERING)"));
    ImGui::Separator();

    if (!disk_drives_.empty()) {
        selected_disk_idx_ = std::clamp(selected_disk_idx_, 0, static_cast<int>(disk_drives_.size()) - 1);
        ImGui::SetNextItemWidth(140.0f * scale);
        if (ImGui::BeginCombo(tr("Диск", "Drive"), disk_drives_[static_cast<size_t>(selected_disk_idx_)].c_str())) {
            for (int i = 0; i < static_cast<int>(disk_drives_.size()); ++i) {
                if (ImGui::Selectable(disk_drives_[static_cast<size_t>(i)].c_str(), selected_disk_idx_ == i)) {
                    selected_disk_idx_ = i;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160.0f * scale);
        ImGui::SliderInt("Size (MB)", &disk_size_mb_, 16, 256);

        bool running = bench_running_.load();
        ImGui::SameLine();
        ImGui::BeginDisabled(running);
        if (ImGui::Button(tr("Запустить Disk Benchmark", "Start Disk Benchmark"))) {
            if (bench_thread_.joinable()) bench_thread_.join();
            bench_cancel_.store(false);
            bench_running_.store(true);
            std::string root = disk_drives_[static_cast<size_t>(selected_disk_idx_)];
            uint32_t sz = static_cast<uint32_t>(disk_size_mb_);
            bench_thread_ = std::thread([this, root, sz]() {
                auto r = DiskBenchmark::run(root, sz, bench_cancel_, [this](float p, const std::string& st) {
                    std::lock_guard<std::mutex> lk(bench_mutex_);
                    bench_progress_ = p;
                    bench_stage_ = st;
                });
                std::lock_guard<std::mutex> lk(bench_mutex_);
                disk_bench_res_ = std::move(r);
                bench_running_.store(false);
            });
        }
        ImGui::EndDisabled();
    }

    std::lock_guard<std::mutex> lk(bench_mutex_);
    if (bench_running_.load()) {
        ImGui::ProgressBar(bench_progress_, ImVec2(320.0f * scale, 0.0f), bench_stage_.c_str());
    }
    if (!disk_bench_res_.error_msg.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "%s", disk_bench_res_.error_msg.c_str());
    }
    if (disk_bench_res_.completed) {
        begin_kv_table("DiskBenchTbl", scale);
        kv_row("Target Drive", disk_bench_res_.target_root);
        kv_row_fmt("Linear Read", "%.1f MB/s", disk_bench_res_.linear_read_mb_s);
        kv_row_fmt("Linear Write", "%.1f MB/s", disk_bench_res_.linear_write_mb_s);
        kv_row_fmt("Random Read (4K)", "%.1f MB/s (%.0f IOPS)", disk_bench_res_.random_read_4k_mb_s, disk_bench_res_.random_read_iops);
        kv_row_fmt("Random Write (4K)", "%.1f MB/s (%.0f IOPS)", disk_bench_res_.random_write_4k_mb_s, disk_bench_res_.random_write_iops);
        kv_row_fmt("Average Access Time", "%.3f ms", disk_bench_res_.avg_access_time_ms);
        ImGui::EndTable();
    }
}

void Vortex64App::render_stability_stress_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Тест стабильности системы (Стресс-тест)", "System Stability Test (Stress Test)"));
    ImGui::Separator();

    bool active = stress_engine_.is_running();
    ImGui::BeginDisabled(active);
    ImGui::Checkbox("Stress CPU", &stress_opts_.stress_cpu); ImGui::SameLine();
    ImGui::Checkbox("Stress FPU / AVX", &stress_opts_.stress_fpu); ImGui::SameLine();
    ImGui::Checkbox("Stress Cache", &stress_opts_.stress_cache); ImGui::SameLine();
    ImGui::Checkbox("Stress System Memory", &stress_opts_.stress_memory); ImGui::SameLine();
    ImGui::Checkbox("Stress Local Disks", &stress_opts_.stress_disk); ImGui::SameLine();
    ImGui::Checkbox("Stress GPU", &stress_opts_.stress_gpu);
    ImGui::EndDisabled();

    if (!active) {
        if (ImGui::Button(tr("Старт (Start Stress Test)", "Start Stress Test"))) {
            stress_throttled_ever_ = false;
            stress_engine_.start(stress_opts_);
        }
    } else {
        if (ImGui::Button(tr("Стоп (Stop)", "Stop Stress Test"))) {
            stress_engine_.stop();
        }
        ImGui::SameLine();
        double elapsed = stress_engine_.elapsed_seconds();
        int mins = static_cast<int>(elapsed) / 60;
        int secs = static_cast<int>(elapsed) % 60;
        ImGui::Text("Elapsed: %02d:%02d | Ops: %llu", mins, secs,
                    static_cast<unsigned long long>(stress_engine_.total_operations()));
    }

    bool throttling_now = false;
    for (const auto& s : ui_sensors_) {
        if (s.throttling_active) {
            throttling_now = true;
            stress_throttled_ever_ = true;
        }
    }
    ImGui::SameLine();
    if (throttling_now) {
        ImGui::TextColored(ImVec4(1.0f, 0.25f, 0.25f, 1.0f), "[!] THERMAL THROTTLING ACTIVE");
    } else if (stress_throttled_ever_) {
        ImGui::TextColored(ImVec4(1.0f, 0.70f, 0.20f, 1.0f), "[!] Throttling occurred during run");
    } else {
        ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.45f, 1.0f), "Throttling: None Detected");
    }

    ImGui::Spacing();
    for (const auto& s : ui_sensors_) {
        if (s.category == SensorCategory::Temperature || s.id == "cpu_avg_clock" || s.id == "cpu_pkg_power") {
            if (s.history.empty()) continue;
            std::vector<float> pts(s.history.begin(), s.history.end());
            char overlay[64]{};
            std::snprintf(overlay, sizeof(overlay), "%s: %.1f %s (Max %.1f)",
                          s.name.c_str(), s.current, s.unit.c_str(), s.max_val);
            ImGui::PlotLines(("##st_" + s.id).c_str(), pts.data(), static_cast<int>(pts.size()),
                             0, overlay, FLT_MAX, FLT_MAX, ImVec2(-1.0f, 52.0f * scale));
        }
    }
}

void Vortex64App::render_monitor_diag_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Диагностика монитора", "Monitor Diagnostics"));
    ImGui::TextDisabled("%s", tr("Полноэкранные тестовые паттерны (ESC / ПКМ - выход, Space / ЛКМ / Стрелки - переключение)",
                                 "Fullscreen test patterns (ESC / Right-Click to exit, Space / Left-Click / Arrows to cycle)"));
    ImGui::Separator();

    for (int i = 0; i < static_cast<int>(MonitorPattern::Count); ++i) {
        auto pat = static_cast<MonitorPattern>(i);
        if (ImGui::Button(MonitorDiagnosticsOverlay::pattern_name(pat), ImVec2(480.0f * scale, 0.0f))) {
            monitor_diag_.open(main_hwnd_, pat);
        }
    }
}

void Vortex64App::render_bench_network_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s",
                       tr("Стабильность подключения к сети и скорость интернета",
                          "Network Connection Stability & Internet Speed Test"));
    ImGui::Separator();

    ImGui::SetNextItemWidth(220.0f * scale);
    ImGui::InputText(tr("Узел для Ping", "Ping Target"), net_ping_host_, sizeof(net_ping_host_));
    ImGui::SameLine();
    if (ImGui::SmallButton("1.1.1.1")) std::snprintf(net_ping_host_, sizeof(net_ping_host_), "1.1.1.1");
    ImGui::SameLine();
    if (ImGui::SmallButton("8.8.8.8")) std::snprintf(net_ping_host_, sizeof(net_ping_host_), "8.8.8.8");
    ImGui::SameLine();
    if (ImGui::SmallButton("9.9.9.9")) std::snprintf(net_ping_host_, sizeof(net_ping_host_), "9.9.9.9");

    const char* size_labels[] = {
        "Quick (10 MB Down / 5 MB Up)",
        "Standard (25 MB Down / 10 MB Up)",
        "Heavy (50 MB Down / 20 MB Up)"
    };
    static int size_preset = 1;
    ImGui::SetNextItemWidth(300.0f * scale);
    if (ImGui::Combo(tr("Объём теста", "Payload Preset"), &size_preset, size_labels, 3)) {
        if (size_preset == 0) { net_dl_mb_ = 10; net_ul_mb_ = 5; }
        else if (size_preset == 1) { net_dl_mb_ = 25; net_ul_mb_ = 10; }
        else { net_dl_mb_ = 50; net_ul_mb_ = 20; }
    }

    ImGui::Spacing();
    bool running = bench_running_.load();
    ImGui::BeginDisabled(running);
    if (ImGui::Button(tr("Запустить тест скорости (Download / Upload / Ping)",
                         "Start Internet Speed Test (Download / Upload / Ping)"))) {
        if (bench_thread_.joinable()) bench_thread_.join();
        bench_cancel_.store(false);
        bench_running_.store(true);
        std::string target(net_ping_host_);
        int dl = net_dl_mb_;
        int ul = net_ul_mb_;
        {
            std::lock_guard<std::mutex> lk(bench_mutex_);
            bench_progress_ = 0.0f;
            bench_stage_ = "Starting network benchmark...";
        }
        bench_thread_ = std::thread([this, target, dl, ul]() {
            auto r = NetworkBenchmark::run_speed_test(
                target, static_cast<uint32_t>(dl), static_cast<uint32_t>(ul),
                bench_cancel_,
                [this](float p, const std::string& st) {
                    std::lock_guard<std::mutex> lk(bench_mutex_);
                    bench_progress_ = p;
                    bench_stage_ = st;
                });
            std::lock_guard<std::mutex> lk(bench_mutex_);
            net_bench_res_ = std::move(r);
            bench_running_.store(false);
        });
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!running);
    if (ImGui::Button(tr("Отмена", "Cancel"))) {
        bench_cancel_.store(true);
    }
    ImGui::EndDisabled();

    {
        std::lock_guard<std::mutex> lk(bench_mutex_);
        if (running) {
            ImGui::ProgressBar(bench_progress_, ImVec2(380.0f * scale, 0.0f), bench_stage_.c_str());
        }
        if (net_bench_res_.completed) {
            if (!net_bench_res_.error_msg.empty()) {
                ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f), "%s", net_bench_res_.error_msg.c_str());
            }

            float total_w = ImGui::GetContentRegionAvail().x;
            float gap = ImGui::GetStyle().ItemSpacing.x;
            float cw = std::max(180.0f * scale, (total_w - gap * 2.0f) / 3.0f);
            float ch = 104.0f * scale;

            char dl_v[64]{}, dl_s[64]{};
            std::snprintf(dl_v, sizeof(dl_v), "%.1f Mbps", net_bench_res_.download_mbps);
            std::snprintf(dl_s, sizeof(dl_s), "%.2f MB/s (%llu MB)", net_bench_res_.download_mbps / 8.0,
                          static_cast<unsigned long long>(net_bench_res_.downloaded_bytes / (1024ULL * 1024ULL)));
            draw_kpi_card("NetKpiDl", tr("СКАЧИВАНИЕ (DOWNLOAD)", "DOWNLOAD"), dl_v, dl_s, cw, ch, -1.0f,
                          IM_COL32(48, 209, 88, 255));

            ImGui::SameLine();
            char ul_v[64]{}, ul_s[64]{};
            std::snprintf(ul_v, sizeof(ul_v), "%.1f Mbps", net_bench_res_.upload_mbps);
            std::snprintf(ul_s, sizeof(ul_s), "%.2f MB/s (%llu MB)", net_bench_res_.upload_mbps / 8.0,
                          static_cast<unsigned long long>(net_bench_res_.uploaded_bytes / (1024ULL * 1024ULL)));
            draw_kpi_card("NetKpiUl", tr("ВЫГРУЗКА (UPLOAD)", "UPLOAD"), ul_v, ul_s, cw, ch, -1.0f,
                          IM_COL32(10, 132, 255, 255));

            ImGui::SameLine();
            char pg_v[64]{}, pg_s[96]{};
            std::snprintf(pg_v, sizeof(pg_v), "%.1f ms", net_bench_res_.ping_avg_ms);
            std::snprintf(pg_s, sizeof(pg_s), "Jitter: %.2f ms | Loss: %.1f%%",
                          net_bench_res_.jitter_ms, net_bench_res_.packet_loss_pct);
            draw_kpi_card("NetKpiPg", tr("ПИНГ И СТАБИЛЬНОСТЬ", "PING & JITTER"), pg_v, pg_s, cw, ch, -1.0f,
                          (net_bench_res_.packet_loss_pct > 0.0) ? IM_COL32(255, 69, 58, 255) : IM_COL32(191, 90, 242, 255));

            ImGui::Spacing();
            begin_kv_table("NetSpeedTbl", scale);
            kv_row_fmt(tr("Скорость скачивания (Download)", "Download Speed"), "%.2f Mbps  (%.2f MB/s)  [%llu MB]",
                       net_bench_res_.download_mbps, net_bench_res_.download_mbps / 8.0,
                       static_cast<unsigned long long>(net_bench_res_.downloaded_bytes / (1024ULL * 1024ULL)));
            kv_row_fmt(tr("Скорость выгрузки (Upload)", "Upload Speed"), "%.2f Mbps  (%.2f MB/s)  [%llu MB]",
                       net_bench_res_.upload_mbps, net_bench_res_.upload_mbps / 8.0,
                       static_cast<unsigned long long>(net_bench_res_.uploaded_bytes / (1024ULL * 1024ULL)));
            kv_row_fmt(tr("Пинг (Min / Avg / Max)", "ICMP Ping (Min / Avg / Max)"), "%.2f / %.2f / %.2f ms  (%s)",
                       net_bench_res_.ping_min_ms, net_bench_res_.ping_avg_ms, net_bench_res_.ping_max_ms,
                       net_bench_res_.ping_target.c_str());
            kv_row_fmt(tr("Джиттер (Jitter)", "Jitter"), "%.2f ms", net_bench_res_.jitter_ms);
            kv_row_fmt(tr("Потери пакетов (Packet Loss)", "Packet Loss"), "%.1f%%", net_bench_res_.packet_loss_pct);
            if (net_bench_res_.gateway_ping_ms > 0.0) {
                kv_row_fmt(tr("Пинг до шлюза (Gateway)", "Gateway Ping"), "%.2f ms (%s)",
                           net_bench_res_.gateway_ping_ms, net_bench_res_.default_gateway.c_str());
            }
            kv_row_fmt(tr("Отклик DNS", "DNS Resolution Time"), "%.2f ms", net_bench_res_.dns_resolve_ms);
            kv_row_fmt(tr("Отклик HTTPS (TTFB)", "HTTPS TTFB Latency"), "%.1f ms", net_bench_res_.http_ttfb_ms);
            kv_row(tr("Тестовый сервер", "Test Server"), net_bench_res_.server_info);
            kv_row(tr("Внешний IP", "External IP"), net_bench_res_.external_ip);
            kv_row(tr("Сетевой адаптер", "Active Adapter"), net_bench_res_.adapter_name);
            ImGui::EndTable();
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s",
                       tr("Непрерывный мониторинг стабильности (Ping & Jitter Live)",
                          "Continuous Connection Stability Monitor (Ping & Jitter Live)"));

    bool mon_running = net_stability_.is_running();
    ImGui::SetNextItemWidth(160.0f * scale);
    ImGui::SliderInt(tr("Интервал (мс)", "Interval (ms)"), &net_monitor_interval_ms_, 250, 2000);
    ImGui::SameLine();
    if (!mon_running) {
        if (ImGui::Button(tr("Запустить мониторинг", "Start Stability Monitor"))) {
            net_stability_.start(net_ping_host_, static_cast<uint32_t>(net_monitor_interval_ms_));
        }
    } else {
        if (ImGui::Button(tr("Остановить мониторинг", "Stop Monitor"))) {
            net_stability_.stop();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Сбросить график", "Clear"))) {
        net_stability_.clear();
    }

    auto snap = net_stability_.snapshot();
    ImGui::Text(tr("Узел: %s  |  Отправлено: %llu  |  Потери: %llu (%.1f%%)",
                   "Target: %s  |  Sent: %llu  |  Lost: %llu (%.1f%%)"),
                snap.target.c_str(),
                static_cast<unsigned long long>(snap.sent),
                static_cast<unsigned long long>(snap.lost),
                snap.loss_pct);
    ImGui::Text(tr("Последний: %.2f ms  |  Мин: %.2f ms  |  Средний: %.2f ms  |  Макс: %.2f ms  |  Джиттер: %.2f ms",
                   "Last: %.2f ms  |  Min: %.2f ms  |  Avg: %.2f ms  |  Max: %.2f ms  |  Jitter: %.2f ms"),
                snap.last_ms, snap.min_ms, snap.avg_ms, snap.max_ms, snap.jitter_ms);

    if (!snap.rtt_history.empty()) {
        char overlay[96]{};
        std::snprintf(overlay, sizeof(overlay), "Ping: %.2f ms (Avg %.2f ms | Jitter %.2f ms)",
                      snap.last_ms, snap.avg_ms, snap.jitter_ms);
        ImGui::PlotLines("##NetPingPlot", snap.rtt_history.data(), static_cast<int>(snap.rtt_history.size()),
                         0, overlay, 0.0f, FLT_MAX, ImVec2(-1.0f, 110.0f * scale));
    }

    if (!snap.recent_events.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s",
                           tr("События обрывов / таймаутов:", "Timeout / Drop Events:"));
        for (const auto& ev : snap.recent_events) {
            ImGui::BulletText("%s", ev.c_str());
        }
    }
}

ReportDataset Vortex64App::build_report_dataset() {
    if (!hw_ready_.load(std::memory_order_acquire) && hw_thread_.joinable()) {
        hw_thread_.join();
    }
    if (!audit_loaded_.load(std::memory_order_acquire)) {
        if (audit_thread_.joinable()) {
            audit_thread_.join();
        } else {
            auto snap = SoftwareAuditDetector::detect_all();
            std::lock_guard<std::mutex> lk(audit_mutex_);
            audit_ = std::move(snap);
            audit_loaded_.store(true, std::memory_order_release);
        }
    }

    ReportDataset ds;
    ds.generated_local = ReportEngine::current_timestamp_string();
    ds.driver_connected = driver_connected_;
    if (driver_connected_ && has_version_) {
        char vbuf[64]{};
        std::snprintf(vbuf, sizeof(vbuf), "v%u.%u.%u", driver_ver_.major, driver_ver_.minor, driver_ver_.patch);
        ds.driver_version = vbuf;
    }

    {
        std::lock_guard<std::mutex> lk(hw_mutex_);
        ds.cpu = cpu_;
        ds.smbios = smbios_;
        ds.acpi = acpi_;
        ds.mem_spd = mem_spd_;
        ds.gpu_display = gpu_display_;
        ds.storage_drives = storage_drives_;
        ds.devices_net = devices_net_;
    }
    {
        std::lock_guard<std::mutex> lk(audit_mutex_);
        ds.audit = audit_;
    }

    auto cat_name = [](SensorCategory c) -> const char* {
        switch (c) {
            case SensorCategory::Temperature: return "Temperature";
            case SensorCategory::Voltage:     return "Voltage";
            case SensorCategory::FanSpeed:    return "Cooling Fan";
            case SensorCategory::Power:       return "Power";
            case SensorCategory::Clock:       return "Clock";
            case SensorCategory::Utilization: return "Utilization";
            case SensorCategory::Current:     return "Current";
        }
        return "Other";
    };
    for (const auto& s : ui_sensors_) {
        ReportSensorItem rs;
        rs.category = cat_name(s.category);
        rs.name = s.name;
        rs.unit = s.unit;
        rs.source = s.source;
        rs.current = s.current;
        rs.min_val = s.min_val;
        rs.max_val = s.max_val;
        rs.avg_val = s.avg_val;
        rs.display_text = s.display_text;
        ds.sensors.push_back(std::move(rs));
    }

    {
        std::lock_guard<std::mutex> lk(bench_mutex_);
        if (mem_bench_res_.completed) {
            for (const auto& t : mem_bench_res_.tiers) {
                char buf[128]{};
                std::snprintf(buf, sizeof(buf), "R: %.0f / W: %.0f / C: %.0f MB/s | %.1f ns",
                              t.read_mb_s, t.write_mb_s, t.copy_mb_s, t.latency_ns);
                ds.benchmarks.push_back({"Cache & Memory (" + mem_bench_res_.simd_path + ")", t.tier_name, buf, ""});
            }
        }
        for (const auto& c : cpu_bench_res_) {
            char buf[64]{};
            std::snprintf(buf, sizeof(buf), "%.0f %s", c.score, c.unit.c_str());
            ds.benchmarks.push_back({"CPU / FPU", c.name, buf, c.detail});
        }
        for (const auto& g : gpgpu_bench_res_) {
            char buf[128]{};
            std::snprintf(buf, sizeof(buf), "%.1f GFLOPS (FP32) / %.1f GFLOPS (FP64)", g.fp32_gflops, g.fp64_gflops);
            ds.benchmarks.push_back({"GPGPU (" + g.backend + ")", g.device_name, buf, g.note});
        }
        if (disk_bench_res_.completed) {
            char buf[160]{};
            std::snprintf(buf, sizeof(buf), "Seq R: %.1f / W: %.1f MB/s | 4K R: %.0f / W: %.0f IOPS | %.3f ms",
                          disk_bench_res_.linear_read_mb_s, disk_bench_res_.linear_write_mb_s,
                          disk_bench_res_.random_read_iops, disk_bench_res_.random_write_iops,
                          disk_bench_res_.avg_access_time_ms);
            ds.benchmarks.push_back({"Disk Benchmark", disk_bench_res_.target_root, buf, ""});
        }
        if (net_bench_res_.completed) {
            char buf[192]{};
            std::snprintf(buf, sizeof(buf),
                          "Down: %.2f Mbps (%.2f MB/s) | Up: %.2f Mbps (%.2f MB/s) | Ping: %.1f ms (Jitter %.1f ms, Loss %.1f%%)",
                          net_bench_res_.download_mbps, net_bench_res_.download_mbps / 8.0,
                          net_bench_res_.upload_mbps, net_bench_res_.upload_mbps / 8.0,
                          net_bench_res_.ping_avg_ms, net_bench_res_.jitter_ms, net_bench_res_.packet_loss_pct);
            ds.benchmarks.push_back({"Network Speed & Stability", net_bench_res_.server_info, buf, net_bench_res_.external_ip});
        }
    }
    return ds;
}

void Vortex64App::render_report_wizard_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImGui::TextColored(ImVec4(0.40f, 0.78f, 1.0f, 1.0f), "%s", tr("Мастер отчётов", "Report Wizard"));
    ImGui::TextDisabled("%s", tr("Экспорт полной диагностики системы в TXT, HTML, XML, CSV или INI (как AIDA64 Report Wizard)",
                                 "Export complete system diagnostics to TXT, HTML, XML, CSV, or INI (AIDA64 Report Wizard)"));
    ImGui::Separator();

    if (report_path_buf_[0] == '\0') {
        auto def = ReportEngine::default_output_path(static_cast<ReportFormat>(report_format_idx_));
        std::snprintf(report_path_buf_, sizeof(report_path_buf_), "%s", def.string().c_str());
        report_russian_labels_ = is_ru();
    }

    const char* profiles_ru[] = {
        "Краткая сводка (System Summary)",
        "Только аппаратная часть и датчики (Hardware)",
        "Только ПО, ОС и безопасность (Software)",
        "Полный отчёт (Все разделы)",
        "Выборочный профиль (Custom)"
    };
    const char* profiles_en[] = {
        "System Summary",
        "Hardware & Sensors Only",
        "Software, OS & Security Only",
        "All Pages (Full Complete Report)",
        "Custom Selection"
    };
    const char** profiles = is_ru() ? profiles_ru : profiles_en;

    ImGui::SetNextItemWidth(380.0f * scale);
    if (ImGui::Combo(tr("Профиль отчёта", "Report Profile"), &report_profile_idx_, profiles, 5)) {
        auto prof = static_cast<ReportProfile>(report_profile_idx_);
        if (prof != ReportProfile::Custom) {
            report_sections_ = ReportSections::from_profile(prof);
        }
    }

    const char* formats[] = {
        "Plain Text (.txt)",
        "HTML Web Page (.html)",
        "Structured XML (.xml)",
        "Spreadsheet CSV (.csv)",
        "Configuration INI (.ini)"
    };
    ImGui::SetNextItemWidth(260.0f * scale);
    if (ImGui::Combo(tr("Формат файла", "Output Format"), &report_format_idx_, formats, 5)) {
        auto fmt = static_cast<ReportFormat>(report_format_idx_);
        std::filesystem::path cur_p(report_path_buf_);
        if (!cur_p.empty()) {
            cur_p.replace_extension(ReportEngine::format_extension(fmt));
            std::snprintf(report_path_buf_, sizeof(report_path_buf_), "%s", cur_p.string().c_str());
        }
    }
    ImGui::SameLine();
    ImGui::Checkbox(tr("Заголовки на русском", "Russian Section Titles"), &report_russian_labels_);

    ImGui::Spacing();
    if (ImGui::CollapsingHeader(tr("Включаемые разделы", "Included Report Sections"), ImGuiTreeNodeFlags_DefaultOpen)) {
        auto chk = [&](const char* label, bool& flag) {
            if (ImGui::Checkbox(label, &flag)) {
                report_profile_idx_ = static_cast<int>(ReportProfile::Custom);
            }
        };
        if (ImGui::BeginTable("RepSecTbl", 3, ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            chk(tr("Суммарная информация", "System Summary"), report_sections_.summary);
            chk(tr("Процессор / CPUID", "CPU & Topology"), report_sections_.cpu);
            chk(tr("Плата / BIOS / ACPI", "Motherboard / BIOS / ACPI"), report_sections_.motherboard_bios_acpi);
            chk(tr("Память / SPD / IMC", "Memory / SPD / IMC"), report_sections_.memory_spd);
            chk(tr("ГП и Мониторы (EDID)", "GPUs & Monitors (EDID)"), report_sections_.gpu_display);

            ImGui::TableSetColumnIndex(1);
            chk(tr("Накопители и S.M.A.R.T.", "Storage & S.M.A.R.T."), report_sections_.storage_smart);
            chk(tr("PCI / USB / Сеть", "PCI / USB / Network"), report_sections_.devices_network);
            chk(tr("Датчики (Live)", "Hardware Sensors"), report_sections_.sensors);
            chk(tr("ОС и Батарея", "OS & Battery"), report_sections_.os_battery);
            chk(tr("Процессы / Службы / Драйверы", "Processes / Services / Drivers"), report_sections_.processes_services_drivers);

            ImGui::TableSetColumnIndex(2);
            chk(tr("Автозагрузка / ПО / KB", "Startup / Programs / Updates"), report_sections_.startup_programs_updates);
            chk(tr("Среда и Сертификаты", "Env Vars & Certificates"), report_sections_.env_certs);
            chk(tr("Безопасность и BitLocker", "Security & BitLocker"), report_sections_.security);
            chk(tr("Результаты бенчмарков", "Benchmark Results"), report_sections_.benchmarks);
            ImGui::EndTable();
        }
    }

    ImGui::Spacing();
    ImGui::SetNextItemWidth(520.0f * scale);
    ImGui::InputText(tr("Путь сохранения", "Output Path"), report_path_buf_, sizeof(report_path_buf_));
    ImGui::SameLine();
    if (ImGui::Button(tr("Обзор...", "Browse..."))) {
#ifdef _WIN32
        wchar_t wpath[MAX_PATH]{};
        std::filesystem::path init_p(report_path_buf_);
        std::wstring winit = init_p.wstring();
        std::wcsncpy(wpath, winit.c_str(), MAX_PATH - 1);

        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = main_hwnd_;
        ofn.lpstrFilter =
            L"HTML Report (*.html)\0*.html\0"
            L"Plain Text (*.txt)\0*.txt\0"
            L"XML Report (*.xml)\0*.xml\0"
            L"CSV Table (*.csv)\0*.csv\0"
            L"INI Config (*.ini)\0*.ini\0"
            L"All Files (*.*)\0*.*\0";
        ofn.nFilterIndex = static_cast<DWORD>(
            (report_format_idx_ == 1) ? 1 :
            (report_format_idx_ == 0) ? 2 :
            (report_format_idx_ == 2) ? 3 :
            (report_format_idx_ == 3) ? 4 : 5);
        ofn.lpstrFile = wpath;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
        if (GetSaveFileNameW(&ofn)) {
            std::filesystem::path chosen(wpath);
            auto det_fmt = ReportEngine::detect_format_from_path(chosen);
            report_format_idx_ = static_cast<int>(det_fmt);
            std::snprintf(report_path_buf_, sizeof(report_path_buf_), "%s", chosen.string().c_str());
        }
#else
        std::string cmd = "zenity --file-selection --save --confirm-overwrite --filename=\""
            + std::string(report_path_buf_) + "\" 2>/dev/null";
        FILE* fp = popen(cmd.c_str(), "r");
        if (fp) {
            char buf[512]{};
            if (std::fgets(buf, sizeof(buf), fp)) {
                std::string s(buf);
                while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
                if (!s.empty()) {
                    std::filesystem::path chosen(s);
                    report_format_idx_ = static_cast<int>(ReportEngine::detect_format_from_path(chosen));
                    std::snprintf(report_path_buf_, sizeof(report_path_buf_), "%s", chosen.string().c_str());
                }
            }
            pclose(fp);
        }
#endif
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Сбросить имя", "Default Name"))) {
        auto def = ReportEngine::default_output_path(static_cast<ReportFormat>(report_format_idx_));
        std::snprintf(report_path_buf_, sizeof(report_path_buf_), "%s", def.string().c_str());
    }

    auto make_opts = [&]() {
        ReportOptions opts;
        opts.format = static_cast<ReportFormat>(report_format_idx_);
        opts.profile = static_cast<ReportProfile>(report_profile_idx_);
        opts.sections = report_sections_;
        opts.russian_labels = report_russian_labels_;
        opts.profile_label = profiles[report_profile_idx_];
        return opts;
    };

    ImGui::Spacing();
    if (ImGui::Button(tr("Сгенерировать и сохранить отчёт", "Generate & Save Report"), ImVec2(260.0f * scale, 0.0f))) {
        auto ds = build_report_dataset();
        auto opts = make_opts();
        std::filesystem::path out_p(report_path_buf_);
        std::string err;
        if (ReportEngine::write_to_file(out_p, ds, opts, err)) {
            report_last_ok_ = true;
            report_last_path_ = out_p.string();
            report_status_msg_ = std::string(tr("Отчёт сохранён: ", "Report saved: ")) + report_last_path_;
            report_preview_ = ReportEngine::generate(ds, opts);
        } else {
            report_last_ok_ = false;
            report_status_msg_ = err;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Предпросмотр", "Generate Preview"))) {
        auto ds = build_report_dataset();
        report_preview_ = ReportEngine::generate(ds, make_opts());
        report_status_msg_ = tr("Предпросмотр сформирован.", "Preview generated.");
        report_last_ok_ = true;
    }

    if (!report_last_path_.empty()) {
        ImGui::SameLine();
        if (ImGui::Button(tr("Открыть файл", "Open File"))) {
#ifdef _WIN32
            std::wstring wp = std::filesystem::path(report_last_path_).wstring();
            ShellExecuteW(main_hwnd_, L"open", wp.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
            std::string cmd = "xdg-open \"" + report_last_path_ + "\" >/dev/null 2>&1 &";
            (void)std::system(cmd.c_str());
#endif
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Открыть папку", "Open Folder"))) {
#ifdef _WIN32
            std::wstring wp = L"/select,\"" + std::filesystem::path(report_last_path_).wstring() + L"\"";
            ShellExecuteW(main_hwnd_, L"open", L"explorer.exe", wp.c_str(), nullptr, SW_SHOWNORMAL);
#else
            std::string dir = std::filesystem::path(report_last_path_).parent_path().string();
            std::string cmd = "xdg-open \"" + dir + "\" >/dev/null 2>&1 &";
            (void)std::system(cmd.c_str());
#endif
        }
    }

    if (!report_status_msg_.empty()) {
        ImVec4 col = report_last_ok_ ? ImVec4(0.35f, 0.90f, 0.50f, 1.0f) : ImVec4(1.0f, 0.35f, 0.35f, 1.0f);
        ImGui::TextColored(col, "%s", report_status_msg_.c_str());
    }

    ImGui::Spacing();
    ImGui::TextDisabled("%s", tr("Подсказка по CLI: vortex64-cli.exe --report C:\\report.html --profile full --silent",
                                 "Silent CLI Tip: vortex64-cli.exe --report C:\\report.html --profile full --silent"));

    if (!report_preview_.empty()) {
        ImGui::Separator();
        ImGui::Text("%s (%zu KB):", tr("Предпросмотр содержимого", "Report Preview"),
                    (report_preview_.size() + 1023) / 1024);
        ImGui::BeginChild("ReportPreviewBox", ImVec2(-1.0f, -1.0f), true, ImGuiWindowFlags_HorizontalScrollbar);
        constexpr size_t kPreviewLimit = 16384;
        if (report_preview_.size() > kPreviewLimit) {
            std::string head = report_preview_.substr(0, kPreviewLimit);
            head += "\n\n... [Preview truncated cleanly at 16 KB; full report is written to file] ...";
            ImGui::TextUnformatted(head.c_str());
        } else {
            ImGui::TextUnformatted(report_preview_.c_str());
        }
        ImGui::EndChild();
    }
}

void Vortex64App::start_update_check() {
    if (update_checking_.load() || update_downloading_.load()) return;
    if (update_thread_.joinable()) update_thread_.join();
    update_checking_.store(true);
    {
        std::lock_guard<std::mutex> lk(update_mutex_);
        update_stage_ = tr("Проверка обновлений на GitHub...", "Checking GitHub Releases...");
        update_install_msg_.clear();
    }
    update_thread_ = std::thread([this]() {
        auto res = AutoUpdater::check_for_updates();
        std::time_t now_t = std::time(nullptr);
        std::tm local_tm{};
#ifdef _WIN32
        localtime_s(&local_tm, &now_t);
#else
        localtime_r(&now_t, &local_tm);
#endif
        char tbuf[32]{};
        std::snprintf(tbuf, sizeof(tbuf), "%02d.%02d %02d:%02d",
                      local_tm.tm_mday, local_tm.tm_mon + 1, local_tm.tm_hour, local_tm.tm_min);
        {
            std::lock_guard<std::mutex> lk(update_mutex_);
            update_result_ = std::move(res);
            update_last_checked_str_ = tbuf;
            update_stage_.clear();
        }
        update_checking_.store(false);
    });
}

void Vortex64App::start_update_install() {
    if (update_checking_.load() || update_downloading_.load()) return;
    ReleaseAssetInfo asset;
    {
        std::lock_guard<std::mutex> lk(update_mutex_);
        asset = update_result_.matched_asset;
    }
    if (asset.download_url.empty()) return;

    if (update_thread_.joinable()) update_thread_.join();
    update_cancel_.store(false);
    update_downloading_.store(true);
    {
        std::lock_guard<std::mutex> lk(update_mutex_);
        update_progress_ = 0.0f;
        update_stage_ = tr("Загрузка пакета обновления...", "Downloading update package...");
        update_install_msg_.clear();
    }
    update_thread_ = std::thread([this, asset]() {
        std::string msg;
        bool should_exit = false;
        bool ok = AutoUpdater::download_and_install(
            asset,
            update_cancel_,
            [this](float p, const std::string& st) {
                std::lock_guard<std::mutex> lk(update_mutex_);
                update_progress_ = p;
                update_stage_ = st;
            },
            msg,
            should_exit
        );
        {
            std::lock_guard<std::mutex> lk(update_mutex_);
            update_install_msg_ = msg.empty() ? (ok ? "Update staged." : "Update failed.") : msg;
            update_stage_.clear();
        }
        update_downloading_.store(false);
        if (ok && should_exit) {
            exit_requested_.store(true);
        }
    });
}

void Vortex64App::render_roadmap_page() {
    float scale = ImGui::GetIO().FontGlobalScale;
    ImVec4 hdr_col = effective_light_theme_ ? ImVec4(0.08f, 0.36f, 0.72f, 1.0f) : ImVec4(0.45f, 0.78f, 1.0f, 1.0f);

    ImGui::TextColored(hdr_col, "%s", tr("Обновления с GitHub и версия", "GitHub Auto-Updater & Version"));
    ImGui::Separator();
    ImGui::Text("Vortex64 v%s  |  GitHub: %s/%s",
                VORTEX64_VERSION_STR, VORTEX64_GITHUB_OWNER, VORTEX64_GITHUB_REPO);

    bool checking = update_checking_.load();
    bool downloading = update_downloading_.load();
    UpdateCheckResult res_copy;
    float prog_copy = 0.0f;
    std::string stage_copy;
    std::string msg_copy;
    {
        std::lock_guard<std::mutex> lk(update_mutex_);
        res_copy = update_result_;
        prog_copy = update_progress_;
        stage_copy = update_stage_;
        msg_copy = update_install_msg_;
    }

    ImGui::Spacing();
    ImGui::BeginDisabled(checking || downloading);
    if (ImGui::Button(tr("Проверить обновления (GitHub)", "Check for Updates (GitHub)"))) {
        start_update_check();
    }
    ImGui::EndDisabled();

    if (res_copy.update_available && !res_copy.matched_asset.download_url.empty()) {
        ImGui::SameLine();
        ImGui::BeginDisabled(checking || downloading);
        if (ImGui::Button(tr("Скачать и установить обновление", "Download & Install Update"))) {
            start_update_install();
        }
        ImGui::EndDisabled();
    }

    if (downloading) {
        ImGui::SameLine();
        if (ImGui::Button(tr("Отмена", "Cancel"))) {
            update_cancel_.store(true);
        }
        ImGui::ProgressBar(prog_copy, ImVec2(320.0f * scale, 0.0f), stage_copy.c_str());
    } else if (checking) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", stage_copy.c_str());
    }

    if (res_copy.checked) {
        if (!res_copy.success) {
            ImGui::TextColored(ImVec4(1.0f, 0.40f, 0.40f, 1.0f), "%s: %s",
                               tr("Ошибка проверки", "Check failed"), res_copy.error_msg.c_str());
        } else if (res_copy.update_available) {
            ImGui::TextColored(ImVec4(0.24f, 0.88f, 0.45f, 1.0f), "%s %s (%s: %s)",
                               tr("Доступна новая версия:", "New version available:"),
                               res_copy.latest_tag.c_str(),
                               tr("пакет", "package"),
                               res_copy.matched_asset.name.empty() ? "source/release" : res_copy.matched_asset.name.c_str());
            if (!res_copy.release_notes.empty()) {
                ImGui::TextWrapped("%s", res_copy.release_notes.c_str());
            }
        } else {
            ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1.0f), "%s (%s)",
                               tr("Установлена актуальная версия.", "You are running the latest version."),
                               res_copy.latest_tag.c_str());
        }
    }
    if (!msg_copy.empty()) {
        ImGui::TextWrapped("%s", msg_copy.c_str());
    }

    ImGui::Spacing();
    ImGui::Spacing();
    ImGui::TextColored(hdr_col, "%s", tr("Прогресс разработки Vortex64", "Vortex64 Implementation Progress"));
    ImGui::Separator();
    ImGui::BulletText("Phase 1: Ring-0 Driver (hwaccess.sys) / Linux /dev/cpu/msr & /dev/port [DONE]");
    ImGui::BulletText("Phase 2: CPUID, SMBIOS/ACPI, Memory/SPD, GPU/EDID, S.M.A.R.T., PCI/USB/Network [DONE]");
    ImGui::BulletText("Phase 3: Real-Time Sensors, Super I/O, hwmon, SHM/RTSS, CSV/HTML, Alerts, SensorPanel, HTTP, OSD [DONE]");
    ImGui::BulletText("Phase 4: Software, OS, Services, Drivers, Startup, Pacman/Updates, Certs, Security & Battery [DONE]");
    ImGui::BulletText("Phase 5: Cache/Memory, CPU/FPU, GPGPU, Disk, Network Speed/Stability, Stress & Monitor Diag [DONE]");
    ImGui::BulletText("Phase 6: Report Wizard (TXT/HTML/XML/CSV/INI), Silent CLI, Arch Linux Port & GitHub Auto-Updater [DONE]");
}

} // namespace vortex64
