#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vortex64 {

struct SmbiosBiosInfo {
    std::string vendor;
    std::string version;
    std::string release_date;
    uint32_t rom_size_kb = 0;
};

struct SmbiosSystemInfo {
    std::string manufacturer;
    std::string product_name;
    std::string version;
    std::string serial_number;
    std::string sku;
    std::string family;
    std::string uuid;
};

struct SmbiosBaseboardInfo {
    std::string manufacturer;
    std::string product;
    std::string version;
    std::string serial_number;
    std::string asset_tag;
};

struct SmbiosChassisInfo {
    std::string manufacturer;
    std::string version;
    std::string serial_number;
    uint8_t chassis_type = 0;
};

struct SmbiosProcessorInfo {
    std::string socket_designation;
    std::string manufacturer;
    std::string version;
    uint16_t max_speed_mhz = 0;
    uint16_t current_speed_mhz = 0;
    uint16_t external_clock_mhz = 0;
    uint16_t core_count = 0;
    uint16_t thread_count = 0;
};

struct SmbiosMemoryDevice {
    std::string device_locator;
    std::string bank_locator;
    std::string memory_type;
    std::string manufacturer;
    std::string serial_number;
    std::string part_number;
    uint64_t size_mb = 0;
    uint32_t speed_mts = 0;
    uint32_t configured_speed_mts = 0;
    uint16_t configured_voltage_mv = 0;
    uint16_t data_width_bits = 0;
    uint16_t total_width_bits = 0;
};

struct SmbiosInfo {
    uint8_t major_version = 0;
    uint8_t minor_version = 0;
    uint32_t table_length = 0;
    SmbiosBiosInfo bios;
    SmbiosSystemInfo system;
    SmbiosBaseboardInfo baseboard;
    SmbiosChassisInfo chassis;
    std::vector<SmbiosProcessorInfo> processors;
    uint64_t max_memory_capacity_mb = 0;
    uint16_t memory_slots = 0;
    std::vector<SmbiosMemoryDevice> memory_devices;
};

struct AcpiTableSummary {
    std::string signature;
    uint32_t length = 0;
    uint8_t revision = 0;
    std::string oem_id;
    std::string oem_table_id;
    uint32_t oem_revision = 0;
};

struct PcieEcamSegment {
    uint64_t base_address = 0;
    uint16_t pci_segment = 0;
    uint8_t start_bus = 0;
    uint8_t end_bus = 0;
};

struct AcpiInfo {
    std::vector<AcpiTableSummary> tables;
    std::vector<PcieEcamSegment> ecam_segments;
    uint32_t madt_local_apics = 0;
    uint32_t madt_io_apics = 0;
    uint8_t fadt_pm_profile = 0;
    uint32_t fadt_pm_timer_port = 0;
};

class FirmwareDetector final {
public:
    [[nodiscard]] static SmbiosInfo detect_smbios();
    [[nodiscard]] static AcpiInfo detect_acpi();
};

} // namespace vortex64
