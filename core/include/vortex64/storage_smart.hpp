#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vortex64 {

struct SmartAttribute {
    uint8_t id = 0;
    std::string name;
    uint16_t flags = 0;
    uint8_t current = 0;
    uint8_t worst = 0;
    uint8_t threshold = 0;
    uint64_t raw_value = 0;
};

struct NvmeHealthInfo {
    bool valid = false;
    uint8_t critical_warning = 0;
    int32_t temperature_c = 0;
    uint8_t available_spare_pct = 0;
    uint8_t available_spare_threshold_pct = 0;
    uint8_t percentage_used = 0;
    double tb_read = 0.0;
    double tb_written = 0.0;
    uint64_t power_cycles = 0;
    uint64_t power_on_hours = 0;
    uint64_t unsafe_shutdowns = 0;
    uint64_t media_errors = 0;
};

struct StorageDriveInfo {
    uint32_t drive_index = 0;
    std::string device_path;
    std::string model;
    std::string serial_number;
    std::string firmware_revision;
    std::string bus_type;
    bool is_ssd = false;
    bool trim_enabled = false;
    uint64_t capacity_bytes = 0;

    int32_t temperature_c = 0;
    bool has_temperature = false;
    NvmeHealthInfo nvme_health;
    std::vector<SmartAttribute> ata_attributes;
    std::string health_note;
};

class StorageSmartDetector final {
public:
    [[nodiscard]] static std::vector<StorageDriveInfo> detect();
    [[nodiscard]] static std::string ata_attribute_name(uint8_t id);
};

} // namespace vortex64
