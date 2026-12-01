#pragma once

#include "monitor_diag.hpp"
#include "vortex64/auto_updater.hpp"
#include "vortex64/cpu_detect.hpp"
#include "vortex64/cpu_fpu_bench.hpp"
#include "vortex64/devices_network.hpp"
#include "vortex64/disk_bench.hpp"
#include "vortex64/driver_interface.hpp"
#include "vortex64/gpgpu_bench.hpp"
#include "vortex64/gpu_display.hpp"
#include "vortex64/mem_cache_bench.hpp"
#include "vortex64/memory_spd.hpp"
#include "vortex64/network_bench.hpp"
#include "vortex64/report_engine.hpp"
#include "vortex64/sensor_manager.hpp"
#include "vortex64/settings.hpp"
#include "vortex64/smbios_acpi.hpp"
#include "vortex64/software_audit.hpp"
#include "vortex64/stability_test.hpp"
#include "vortex64/storage_smart.hpp"
#include "vortex64/tray_osd.hpp"
#include "vortex64/version.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>

struct ImFont;

namespace vortex64 {

enum class NavPage {
    ComputerSummary = 0,
    CpuDetails,
    CpuidInspector,
    MotherboardBios,
    MemoryAndSpd,
    AcpiTables,
    GpuAndDisplay,
    StorageSmart,
    PciDevices,
    UsbDevices,
    NetworkAdapters,
    SensorsLive,
    SensorPanelDesigner,
    OsdAndTray,
    SensorAlerts,
    AuditOsBattery,
    AuditProcesses,
    AuditServicesDrivers,
    AuditStartup,
    AuditProgramsUpdates,
    AuditEnvCerts,
    AuditSecurity,
    BenchCacheMemory,
    BenchCpuFpu,
    BenchGpgpu,
    BenchDisk,
    StabilityStress,
    MonitorDiagnostics,
    BenchNetwork,
    ReportWizard,
    Roadmap
};

class Vortex64App final {
public:
    void initialize(v64_wnd_t main_hwnd, v64_inst_t hinst, bool force_load_driver = false, bool smoke_test = false);
    void shutdown();
    void render_frame();

#ifdef _WIN32
    void handle_tray_message(LPARAM lparam);
#endif
    void toggle_osd_from_tray();
    [[nodiscard]] bool consume_exit_request() { return exit_requested_.exchange(false); }

    [[nodiscard]] const std::string& status_banner() const noexcept { return status_banner_; }
    [[nodiscard]] std::array<float, 4> clear_color() const noexcept;
    [[nodiscard]] const AppSettings& settings() const noexcept { return settings_; }
    [[nodiscard]] bool osd_enabled() const noexcept { return sensor_mgr_.osd_config().enabled; }
    [[nodiscard]] bool tray_attached() const noexcept { return tray_.is_attached(); }

private:
    void try_connect_driver(bool install_if_needed);
    void start_async_hardware_init(bool install_if_needed);
    void start_telemetry_worker();
    void stop_telemetry_worker();
    void sync_ui_snapshots();
    void ensure_audit_loaded(bool force_refresh = false);
    bool render_audit_loading_guard();
    void apply_theme_and_scale();
    void apply_and_save_settings(const AppSettings& next);

    [[nodiscard]] bool is_ru() const noexcept { return settings_.language == UiLanguage::Russian; }
    [[nodiscard]] const char* tr(const char* ru, const char* en) const noexcept { return is_ru() ? ru : en; }

    void render_top_toolbar();
    void render_sidebar();
    void render_main_content();
    void render_settings_modal();

    void render_summary_page();
    void render_cpu_page();
    void render_cpuid_page();
    void render_motherboard_page();
    void render_memory_page();
    void render_acpi_page();
    void render_gpu_display_page();
    void render_storage_smart_page();
    void render_pci_devices_page();
    void render_usb_devices_page();
    void render_network_page();
    void render_sensors_page();
    void render_sensor_panel_page();
    void render_osd_tray_page();
    void render_alerts_page();
    void render_audit_os_battery_page();
    void render_audit_processes_page();
    void render_audit_services_drivers_page();
    void render_audit_startup_page();
    void render_audit_programs_updates_page();
    void render_audit_env_certs_page();
    void render_audit_security_page();
    void render_bench_cache_mem_page();
    void render_bench_cpu_fpu_page();
    void render_bench_gpgpu_page();
    void render_bench_disk_page();
    void render_stability_stress_page();
    void render_monitor_diag_page();
    void render_bench_network_page();
    void render_report_wizard_page();
    void render_roadmap_page();
    void render_page_hint_banner(NavPage page);
    void draw_kpi_card(const char* id, const char* title, const std::string& value,
                       const std::string& subtitle, float width, float height,
                       float progress_01 = -1.0f, uint32_t accent_abgr = 0);
    void start_update_check();
    void start_update_install();
    [[nodiscard]] ReportDataset build_report_dataset();

    v64_wnd_t main_hwnd_ = nullptr;
    v64_inst_t hinst_ = nullptr;

    DriverInterface driver_;
    bool is_elevated_ = false;
    bool driver_connected_ = false;
    bool has_version_ = false;
    HWACCESS_VERSION_INFO driver_ver_{};
    std::string status_banner_;

    AppSettings settings_;
    AppSettings draft_settings_;
    bool open_settings_popup_ = false;
    bool settings_modal_open_ = false;
    bool show_driver_setup_prompt_ = false;
    bool driver_setup_prompt_shown_ = false;
    bool effective_light_theme_ = false;

    CpuTopologyAndInfo cpu_;
    SmbiosInfo smbios_;
    AcpiInfo acpi_;
    MemoryAndSpdInfo mem_spd_;
    GpuAndDisplayInfo gpu_display_;
    std::vector<StorageDriveInfo> storage_drives_;
    DevicesAndNetworkInfo devices_net_;
    SoftwareAuditSnapshot audit_;
    std::atomic<bool> audit_loaded_{false};
    std::atomic<bool> audit_loading_{false};
    std::thread audit_thread_;
    std::mutex audit_mutex_;
    char audit_filter_[64] = {};

    std::atomic<bool> hw_loading_{false};
    std::atomic<bool> hw_ready_{false};
    std::atomic<bool> hw_cancel_{false};
    std::thread hw_thread_;
    std::mutex hw_mutex_;

    std::atomic<bool> telemetry_running_{false};
    std::thread telemetry_thread_;
    std::mutex sensor_mutex_;
    std::mutex snapshot_mutex_;
    std::atomic<uint64_t> telemetry_gen_{0};
    uint64_t last_ui_telemetry_gen_ = 0;

    std::vector<SensorReading> ui_sensors_;
    std::vector<LogicalCpuInfo> ui_clocks_;
    double ui_tsc_mhz_ = 0.0;
    bool ui_superio_detected_ = false;
    SuperIoDeviceInfo ui_superio_info_;
    std::vector<std::pair<std::string, std::string>> pending_balloons_;

    SensorManager sensor_mgr_;
    TrayIconManager tray_;
    OsdOverlayWindow osd_win_;

    NavPage active_page_ = NavPage::ComputerSummary;
    NavPage hovered_sidebar_page_ = NavPage::ComputerSummary;
    bool show_page_hints_ = true;
    char sidebar_filter_[64] = {};
    ImFont* font_title_ = nullptr;
    ImFont* font_metric_ = nullptr;
    ImFont* font_small_ = nullptr;
    std::chrono::steady_clock::time_point last_sample_time_;
    char cpuid_filter_[32] = {};
    char device_filter_[64] = {};
    char sensor_filter_[64] = {};

    // SensorPanel & RemoteSensor UI state
    int selected_widget_idx_ = 0;
    bool panel_edit_mode_ = true;
    int http_port_input_ = 8080;

    // Alert creation UI state
    int new_alert_sensor_idx_ = 0;
    int new_alert_cond_idx_ = 0; // 0: >, 1: <
    float new_alert_thresh_ = 85.0f;
    bool new_alert_sound_ = true;
    bool new_alert_notify_ = true;
    char new_alert_cmd_[256] = {};

    // Phase 5: Benchmarks, Stress Test & Monitor Diagnostics state
    std::atomic<bool> bench_running_{false};
    std::atomic<bool> bench_cancel_{false};
    std::thread bench_thread_;
    std::mutex bench_mutex_;
    float bench_progress_ = 0.0f;
    std::string bench_stage_;

    CacheMemoryBenchResult mem_bench_res_;
    std::vector<CpuBenchItemResult> cpu_bench_res_;
    std::vector<GpgpuDeviceResult> gpgpu_bench_res_;
    std::vector<std::string> disk_drives_;
    int selected_disk_idx_ = 0;
    int disk_size_mb_ = 64;
    DiskBenchResult disk_bench_res_;

    StabilityStressEngine stress_engine_;
    StabilityTestOptions stress_opts_;
    bool stress_throttled_ever_ = false;
    MonitorDiagnosticsOverlay monitor_diag_;

    // Network Speed & Connection Stability state
    char net_ping_host_[128] = "1.1.1.1";
    int net_dl_mb_ = 25;
    int net_ul_mb_ = 10;
    int net_monitor_interval_ms_ = 500;
    NetworkSpeedResult net_bench_res_;
    NetworkStabilityMonitor net_stability_;

    // Phase 6: Report Wizard state
    int report_profile_idx_ = 3; // FullComplete
    int report_format_idx_ = 1;  // Html
    ReportSections report_sections_ = ReportSections::from_profile(ReportProfile::FullComplete);
    char report_path_buf_[512] = {};
    bool report_russian_labels_ = false;
    std::string report_preview_;
    std::string report_status_msg_;
    std::string report_last_path_;
    bool report_last_ok_ = false;

    // GitHub Auto-Updater state
    std::atomic<bool> update_checking_{false};
    std::atomic<bool> update_downloading_{false};
    std::atomic<bool> update_cancel_{false};
    std::atomic<bool> exit_requested_{false};
    std::thread update_thread_;
    std::mutex update_mutex_;
    float update_progress_ = 0.0f;
    std::string update_stage_;
    UpdateCheckResult update_result_;
    std::string update_install_msg_;
    std::string update_last_checked_str_;
};

} // namespace vortex64
