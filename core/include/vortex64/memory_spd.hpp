#pragma once

#include "vortex64/smbios_acpi.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace vortex64 {

class DriverInterface;

struct SpdModuleInfo {
    uint8_t smbus_address = 0; // 0x50..0x57
    bool present = false;
    std::string memory_type;   // "DDR4", "DDR5"
    std::string manufacturer;
    std::string part_number;
    std::string serial_number;
    uint16_t manufacture_year = 0;
    uint8_t manufacture_week = 0;
    uint64_t capacity_mb = 0;
    uint32_t jedec_mts = 0;
    uint32_t xmp_mts = 0;
    double xmp_voltage = 0.0;
    bool has_xmp = false;
    bool has_expo = false;
    double tcl_ns = 0.0;
    double trcd_ns = 0.0;
    double trp_ns = 0.0;
    double tras_ns = 0.0;
    uint32_t cl = 0;
    uint32_t rcd = 0;
    uint32_t rp = 0;
    uint32_t ras = 0;
    std::vector<uint8_t> raw_spd;
};

struct ImcChannelTimings {
    uint32_t channel_index = 0;
    bool active = false;
    uint32_t dram_freq_mhz = 0;
    uint32_t tcl = 0;
    uint32_t trcd = 0;
    uint32_t trp = 0;
    uint32_t tras = 0;
    uint32_t trc = 0;
    uint32_t trfc = 0;
    std::string command_rate;
};

struct MemoryAndSpdInfo {
    std::string smbus_controller_name;
    uint16_t smbus_io_base = 0;
    bool smbus_detected = false;
    bool driver_required_note = false;
    std::vector<SpdModuleInfo> spd_modules;
    std::vector<ImcChannelTimings> imc_channels;
};

class MemorySpdDetector final {
public:
    /// Probes SMBus SPD EEPROMs and IMC timing registers if Ring-0 driver is connected.
    [[nodiscard]] static MemoryAndSpdInfo detect(DriverInterface* driver, const SmbiosInfo& smbios);

    /// Pure SPD byte decoder (DDR4 / DDR5) exposed for unit testing and offline parsing.
    [[nodiscard]] static SpdModuleInfo decode_spd_bytes(uint8_t smbus_addr, const std::vector<uint8_t>& spd);
};

} // namespace vortex64
