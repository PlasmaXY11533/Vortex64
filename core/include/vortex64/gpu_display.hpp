#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vortex64 {

struct GpuAdapterInfo {
    std::string name;
    std::string vendor_name;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    uint32_t subsys_id = 0;
    uint32_t revision = 0;
    uint64_t dedicated_vram_mb = 0;
    uint64_t shared_mem_mb = 0;
    uint64_t luid = 0;

    // Optional live telemetry via NVAPI / ADL
    bool vendor_api_active = false;
    std::string vbios_version;
    std::string driver_version;
    uint32_t core_clock_mhz = 0;
    uint32_t mem_clock_mhz = 0;
    int32_t temperature_c = 0;
    uint32_t bus_width_bits = 0;
    uint32_t shader_cores = 0;
};

struct MonitorEdidInfo {
    std::string manufacturer_id;
    std::string monitor_name;
    std::string serial_number;
    uint16_t product_code = 0;
    uint16_t manufacture_year = 0;
    uint8_t manufacture_week = 0;
    uint8_t edid_major = 0;
    uint8_t edid_minor = 0;
    uint32_t width_cm = 0;
    uint32_t height_cm = 0;
    double diagonal_inches = 0.0;
    uint32_t native_width = 0;
    uint32_t native_height = 0;
    double native_refresh_hz = 0.0;
    uint32_t bits_per_color = 0;
    bool hdr_supported = false;
    std::string pnp_device_id;
};

struct GpuAndDisplayInfo {
    std::vector<GpuAdapterInfo> gpus;
    std::vector<MonitorEdidInfo> monitors;
};

class GpuDisplayDetector final {
public:
    [[nodiscard]] static GpuAndDisplayInfo detect();
    [[nodiscard]] static MonitorEdidInfo parse_edid_bytes(const std::vector<uint8_t>& edid, const std::string& pnp_id = {});
};

} // namespace vortex64
