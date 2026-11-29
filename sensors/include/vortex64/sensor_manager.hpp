#pragma once

#include "vortex64/cpu_detect.hpp"
#include "vortex64/cpu_gpu_drive_sensors.hpp"
#include "vortex64/sensor_outputs.hpp"
#include "vortex64/sensor_types.hpp"
#include "vortex64/superio_probe.hpp"
#include "vortex64/tray_osd.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace vortex64 {

class DriverInterface;

class SensorManager final {
public:
    void initialize(DriverInterface* driver);
    void poll_once(const CpuTopologyAndInfo& cpu, DriverInterface* driver, const AlertEngine::NotifyCallback& notify_cb = {});
    void reset_statistics();

    [[nodiscard]] const std::vector<SensorReading>& sensors() const noexcept { return sensors_; }
    [[nodiscard]] const SuperIoDeviceInfo& superio_info() const noexcept { return superio_.device_info(); }
    [[nodiscard]] bool superio_detected() const noexcept { return superio_.detected(); }

    SharedMemoryExporter& shared_memory() noexcept { return shm_; }
    SensorLogger& logger() noexcept { return logger_; }
    AlertEngine& alerts() noexcept { return alerts_; }
    RemoteSensorHttpServer& http_server() noexcept { return http_; }

    std::vector<AlertRule>& alert_rules() noexcept { return alert_rules_; }
    std::vector<SensorPanelWidget>& panel_widgets() noexcept { return panel_widgets_; }
    OsdConfig& osd_config() noexcept { return osd_cfg_; }
    [[nodiscard]] const OsdConfig& osd_config() const noexcept { return osd_cfg_; }

    bool rtss_osd_enabled = false;
    bool shm_export_enabled = true;

    [[nodiscard]] static std::filesystem::path default_panel_path();
    void load_panel_layout(const std::filesystem::path& path = default_panel_path());
    bool save_panel_layout(const std::filesystem::path& path = default_panel_path()) const;

private:
    void record_sample(
        const std::string& id,
        const std::string& name,
        const std::string& source,
        SensorCategory cat,
        const std::string& unit,
        double value,
        bool throttle = false,
        const std::string& display_text = {}
    );
    void seed_default_panel_if_empty();

    SuperIoProbe superio_;
    CpuGpuDriveSensorProbe probe_;
    SharedMemoryExporter shm_;
    SensorLogger logger_;
    AlertEngine alerts_;
    RemoteSensorHttpServer http_;

    std::vector<SensorReading> sensors_;
    std::vector<AlertRule> alert_rules_;
    std::vector<SensorPanelWidget> panel_widgets_;
    OsdConfig osd_cfg_;
    int next_widget_id_ = 1;
};

} // namespace vortex64
