#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vortex64 {

struct OsSummaryInfo {
    std::string product_name;
    std::string display_version;
    std::string build_number;
    std::string architecture;
    std::string computer_name;
    std::string user_name;
    std::string install_date;
    uint64_t uptime_seconds = 0;
};

struct ProcessEntry {
    uint32_t pid = 0;
    uint32_t parent_pid = 0;
    uint32_t thread_count = 0;
    uint32_t priority_class = 0;
    double working_set_mb = 0.0;
    std::string name;
    std::string arch;
    std::string image_path;
};

struct ServiceOrDriverEntry {
    std::string name;
    std::string display_name;
    std::string state;
    std::string start_type;
    std::string binary_path;
    std::string account;
    bool is_driver = false;
};

struct StartupEntry {
    std::string source;
    std::string name;
    std::string command;
    bool enabled = true;
};

struct InstalledProgramEntry {
    std::string name;
    std::string version;
    std::string publisher;
    std::string install_date;
    std::string uninstall_string;
};

struct WindowsUpdateEntry {
    std::string hotfix_id;
    std::string description;
    std::string installed_on;
    std::string installed_by;
};

struct EnvVarEntry {
    std::string scope; // "System", "User", "Process"
    std::string name;
    std::string value;
};

struct CertificateEntry {
    std::string location; // "LocalMachine" / "CurrentUser"
    std::string store;    // "My", "Root", "TrustedPublisher"
    std::string subject;
    std::string issuer;
    std::string valid_until;
    std::string thumbprint;
};

struct BitLockerVolumeStatus {
    std::string drive_letter;
    std::string protection_status; // "On", "Off", "Unknown"
    std::string conversion_status;
};

struct SecurityAuditInfo {
    bool uac_enabled = false;
    uint32_t uac_consent_admin = 0;
    std::string uac_summary;

    bool defender_service_running = false;
    bool defender_realtime_enabled = false;
    std::string defender_summary;

    bool firewall_domain = false;
    bool firewall_private = false;
    bool firewall_public = false;

    bool secure_boot_enabled = false;
    bool test_signing_enabled = false;

    std::vector<BitLockerVolumeStatus> bitlocker_volumes;
};

struct BatteryDetailInfo {
    std::string device_name;
    std::string manufacturer;
    std::string serial_number;
    std::string chemistry;
    uint32_t designed_capacity_mwh = 0;
    uint32_t full_charged_capacity_mwh = 0;
    uint32_t current_capacity_mwh = 0;
    double wear_level_pct = 0.0;
    uint32_t cycle_count = 0;
    double voltage_v = 0.0;
    double rate_w = 0.0;
    double charge_pct = 0.0;
    uint32_t estimated_runtime_min = 0;
    std::string power_state;
};

struct SoftwareAuditSnapshot {
    OsSummaryInfo os;
    std::vector<ProcessEntry> processes;
    std::vector<ServiceOrDriverEntry> services;
    std::vector<ServiceOrDriverEntry> drivers;
    std::vector<StartupEntry> startup_items;
    std::vector<InstalledProgramEntry> programs;
    std::vector<WindowsUpdateEntry> updates;
    std::vector<EnvVarEntry> env_vars;
    std::vector<CertificateEntry> certificates;
    SecurityAuditInfo security;
    std::vector<BatteryDetailInfo> batteries;
};

class SoftwareAuditDetector final {
public:
    [[nodiscard]] static SoftwareAuditSnapshot detect_all();

    [[nodiscard]] static OsSummaryInfo detect_os_summary();
    [[nodiscard]] static std::vector<ProcessEntry> detect_processes();
    static void detect_services_and_drivers(
        std::vector<ServiceOrDriverEntry>& out_services,
        std::vector<ServiceOrDriverEntry>& out_drivers
    );
    [[nodiscard]] static std::vector<StartupEntry> detect_startup_items();
    [[nodiscard]] static std::vector<InstalledProgramEntry> detect_installed_programs();
    [[nodiscard]] static std::vector<WindowsUpdateEntry> detect_windows_updates();
    [[nodiscard]] static std::vector<EnvVarEntry> detect_environment_vars();
    [[nodiscard]] static std::vector<CertificateEntry> detect_certificates();
    [[nodiscard]] static SecurityAuditInfo detect_security_audit();
    [[nodiscard]] static std::vector<BatteryDetailInfo> detect_batteries();
};

} // namespace vortex64
