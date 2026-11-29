#pragma once

#include "vortex64/cpu_detect.hpp"
#include "vortex64/sensor_types.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace vortex64 {

class DriverInterface;

struct SensorSample {
    std::string id;
    std::string name;
    std::string source;
    SensorCategory category;
    std::string unit;
    double value = 0.0;
    bool throttling = false;
    std::string display_text{};

    SensorSample(std::string i, std::string n, std::string s, SensorCategory c,
                 std::string u, double v, bool t = false, std::string dt = {})
        : id(std::move(i)), name(std::move(n)), source(std::move(s)),
          category(c), unit(std::move(u)), value(v), throttling(t), display_text(std::move(dt)) {}
};

class CpuGpuDriveSensorProbe final {
public:
    [[nodiscard]] std::vector<SensorSample> poll(
        const CpuTopologyAndInfo& cpu,
        DriverInterface* driver
    );

private:
    void poll_os_baseline(std::vector<SensorSample>& out);
    void poll_battery_and_thermal_zones(std::vector<SensorSample>& out);
    void poll_cpu_msr_sensors(const CpuTopologyAndInfo& cpu, DriverInterface& driver, std::vector<SensorSample>& out);
    void poll_gpu_sensors(std::vector<SensorSample>& out);
    void poll_drive_temperatures(std::vector<SensorSample>& out);

    // CPU utilization state (GetSystemTimes)
    bool has_prev_sys_times_ = false;
    uint64_t prev_idle_ = 0;
    uint64_t prev_kernel_ = 0;
    uint64_t prev_user_ = 0;

    // RAPL energy delta state
    bool has_prev_rapl_ = false;
    double rapl_energy_unit_j_ = 0.0;
    double rapl_dram_unit_j_ = 0.0;
    uint64_t prev_pkg_energy_ = 0;
    uint64_t prev_pp0_energy_ = 0;
    uint64_t prev_pp1_energy_ = 0;
    uint64_t prev_dram_energy_ = 0;
    std::chrono::steady_clock::time_point prev_rapl_time_{};

    // Cached drive temperatures (polled every 5s to avoid waking sleeping HDDs/SSDs)
    std::chrono::steady_clock::time_point last_drive_poll_{};
    std::vector<SensorSample> cached_drive_temps_;
};

} // namespace vortex64
