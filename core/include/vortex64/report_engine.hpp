#pragma once

#include "vortex64/cpu_detect.hpp"
#include "vortex64/devices_network.hpp"
#include "vortex64/gpu_display.hpp"
#include "vortex64/memory_spd.hpp"
#include "vortex64/smbios_acpi.hpp"
#include "vortex64/software_audit.hpp"
#include "vortex64/storage_smart.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace vortex64 {

enum class ReportFormat {
    Txt = 0,
    Html,
    Xml,
    Csv,
    Ini
};

enum class ReportProfile {
    SystemSummary = 0,
    HardwareOnly,
    SoftwareAndSecurity,
    FullComplete,
    Custom
};

struct ReportSections {
    bool summary = true;
    bool cpu = true;
    bool motherboard_bios_acpi = true;
    bool memory_spd = true;
    bool gpu_display = true;
    bool storage_smart = true;
    bool devices_network = true;
    bool sensors = true;
    bool os_battery = true;
    bool processes_services_drivers = true;
    bool startup_programs_updates = true;
    bool env_certs = true;
    bool security = true;
    bool benchmarks = true;

    static ReportSections from_profile(ReportProfile profile);
};

struct ReportSensorItem {
    std::string category;
    std::string name;
    std::string unit;
    std::string source;
    double current = 0.0;
    double min_val = 0.0;
    double max_val = 0.0;
    double avg_val = 0.0;
    std::string display_text;
};

struct ReportBenchmarkItem {
    std::string group;
    std::string test_name;
    std::string result;
    std::string detail;
};

struct ReportDataset {
    std::string generated_local;
    std::string generator_version = "Vortex64 Extreme v1.0";
    bool driver_connected = false;
    std::string driver_version;

    CpuTopologyAndInfo cpu;
    SmbiosInfo smbios;
    AcpiInfo acpi;
    MemoryAndSpdInfo mem_spd;
    GpuAndDisplayInfo gpu_display;
    std::vector<StorageDriveInfo> storage_drives;
    DevicesAndNetworkInfo devices_net;
    SoftwareAuditSnapshot audit;

    std::vector<ReportSensorItem> sensors;
    std::vector<ReportBenchmarkItem> benchmarks;
};

struct ReportOptions {
    ReportFormat format = ReportFormat::Html;
    ReportProfile profile = ReportProfile::FullComplete;
    ReportSections sections = ReportSections::from_profile(ReportProfile::FullComplete);
    bool russian_labels = false;
    std::string profile_label;
};

class ReportEngine final {
public:
    [[nodiscard]] static const char* format_extension(ReportFormat fmt) noexcept;
    [[nodiscard]] static const char* format_name(ReportFormat fmt) noexcept;
    [[nodiscard]] static ReportFormat detect_format_from_path(const std::filesystem::path& path) noexcept;
    [[nodiscard]] static bool parse_format(const std::string& text, ReportFormat& out) noexcept;
    [[nodiscard]] static bool parse_profile(const std::string& text, ReportProfile& out) noexcept;

    [[nodiscard]] static std::string current_timestamp_string();
    [[nodiscard]] static std::filesystem::path default_output_path(ReportFormat fmt);

    [[nodiscard]] static std::string generate(const ReportDataset& data, const ReportOptions& opts);

    [[nodiscard]] static bool write_to_file(
        const std::filesystem::path& path,
        const ReportDataset& data,
        const ReportOptions& opts,
        std::string& out_error
    );
};

} // namespace vortex64
