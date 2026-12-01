#include "vortex64/auto_updater.hpp"
#include "vortex64/cpu_detect.hpp"
#include "vortex64/cpu_fpu_bench.hpp"
#include "vortex64/devices_network.hpp"
#include "vortex64/driver_interface.hpp"
#include "vortex64/gpu_display.hpp"
#include "vortex64/mem_cache_bench.hpp"
#include "vortex64/memory_spd.hpp"
#include "vortex64/report_engine.hpp"
#include "vortex64/sensor_manager.hpp"
#include "vortex64/smbios_acpi.hpp"
#include "vortex64/software_audit.hpp"
#include "vortex64/storage_smart.hpp"
#include "vortex64/version.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <string>
#include <vector>

namespace {

#ifdef _WIN32
std::string wide_to_utf8(const wchar_t* ws) {
    if (!ws || !*ws) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), len, nullptr, nullptr);
    return out;
}
#endif

std::string to_lower_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

const char* sensor_cat_label(vortex64::SensorCategory c) {
    switch (c) {
        case vortex64::SensorCategory::Temperature: return "Temperature";
        case vortex64::SensorCategory::Voltage:     return "Voltage";
        case vortex64::SensorCategory::FanSpeed:    return "Cooling Fan";
        case vortex64::SensorCategory::Power:       return "Power";
        case vortex64::SensorCategory::Clock:       return "Clock";
        case vortex64::SensorCategory::Utilization: return "Utilization";
        case vortex64::SensorCategory::Current:     return "Current";
    }
    return "Other";
}

void print_usage() {
    std::printf(
        "Vortex64 CLI v" VORTEX64_VERSION_STR " - Hardware Diagnostics & Silent Reporting\n"
        "Usage:\n"
        "  vortex64-cli --probe [path/to/hwaccess.sys]   Install/open driver & run read-only probe\n"
        "  vortex64-cli --uninstall                      Stop and remove HwAccessDriver service\n"
        "  vortex64-cli --report [output_path] [options] Generate diagnostics report\n"
        "  vortex64-cli --check-update                   Check GitHub Releases for updates\n"
        "  vortex64-cli --version                        Print version and exit\n"
        "\nReport Options:\n"
        "  --out <path>            Explicit output file path\n"
        "  --format <fmt>          txt | html | xml | csv | ini (auto-detected from extension if omitted)\n"
        "  --profile <name>        summary | hardware | software | full (default: full)\n"
        "  --bench                 Run quick CPU/Cache benchmarks and include in report\n"
        "  --no-driver             Skip connecting to Ring-0 hwaccess.sys\n"
        "  --silent (/SILENT)      Suppress non-error stdout messages\n"
        "  --ru                    Use Russian section headers in report\n"
        "  /R <path>               AIDA64-compatible alias for --report <path>\n"
        "  /HTML /TXT /XML /CSV /INI   AIDA64-compatible format switches\n"
        "  --help                  Show this help\n"
    );
}

int run_probe(const std::filesystem::path& drv_path) {
    if (!vortex64::DriverInterface::is_process_elevated()) {
        std::fprintf(stderr, "[!] Warning: Process is not elevated. Administrator privileges are required to load/open HwAccessDriver.\n");
    }

    vortex64::DriverInterface drv;
    if (!drv.open_or_install(drv_path)) {
        std::fprintf(stderr, "[ERR] Failed to open/install driver (%lu): %s\n",
                     static_cast<unsigned long>(drv.last_error_code()), drv.last_error_message().c_str());
        return 1;
    }

    auto ver = drv.get_version();
    if (!ver) {
        std::fprintf(stderr, "[ERR] Failed to query driver version: %s\n", drv.last_error_message().c_str());
        return 1;
    }

    std::printf("[OK] Connected to HwAccessDriver v%u.%u.%u (ABI 0x%08X, Caps 0x%08X)\n",
                ver->major, ver->minor, ver->patch, ver->abi_version, ver->capabilities);

    if (auto tsc = drv.read_msr(0x10, 0, 0)) {
        std::printf("[OK] MSR 0x10 (IA32_TIME_STAMP_COUNTER, CPU 0:0) = 0x%016llX\n",
                    static_cast<unsigned long long>(*tsc));
    } else {
        std::fprintf(stderr, "[WARN] MSR 0x10 read failed: %s\n", drv.last_error_message().c_str());
    }

    {
        auto pci_lock = drv.acquire_pci_lock();
        if (pci_lock.is_locked()) {
            if (auto host_id = drv.read_pci_u32(0, 0, 0, 0, 0x00)) {
                uint16_t vid = static_cast<uint16_t>(*host_id & 0xFFFFU);
                uint16_t did = static_cast<uint16_t>((*host_id >> 16) & 0xFFFFU);
                std::printf("[OK] PCI 00:00.0 Host Bridge VID=0x%04X DID=0x%04X\n", vid, did);
            } else {
                std::fprintf(stderr, "[WARN] PCI 00:00.0 read failed: %s\n", drv.last_error_message().c_str());
            }
        }
    }

    return 0;
}

struct CliReportArgs {
    bool run_report = false;
    bool silent = false;
    bool no_driver = false;
    bool include_bench = false;
    bool russian_labels = false;
    bool has_explicit_format = false;
    vortex64::ReportFormat format = vortex64::ReportFormat::Html;
    vortex64::ReportProfile profile = vortex64::ReportProfile::FullComplete;
    std::filesystem::path output_path;
};

int run_report_command(const CliReportArgs& args) {
    vortex64::ReportFormat fmt = args.format;
    if (!args.has_explicit_format && !args.output_path.empty()) {
        fmt = vortex64::ReportEngine::detect_format_from_path(args.output_path);
    }
    std::filesystem::path out_path = args.output_path.empty()
        ? vortex64::ReportEngine::default_output_path(fmt)
        : args.output_path;

    vortex64::ReportOptions opts;
    opts.format = fmt;
    opts.profile = args.profile;
    opts.sections = vortex64::ReportSections::from_profile(args.profile);
    opts.russian_labels = args.russian_labels;
    switch (args.profile) {
        case vortex64::ReportProfile::SystemSummary:       opts.profile_label = "System Summary"; break;
        case vortex64::ReportProfile::HardwareOnly:        opts.profile_label = "Hardware & Sensors"; break;
        case vortex64::ReportProfile::SoftwareAndSecurity: opts.profile_label = "Software & Security"; break;
        case vortex64::ReportProfile::FullComplete:        opts.profile_label = "All Pages (Full)"; break;
        case vortex64::ReportProfile::Custom:              opts.profile_label = "Custom"; break;
    }

    if (!args.silent) {
        std::printf("[*] Collecting diagnostics for %s (%s)...\n",
                    vortex64::ReportEngine::format_name(fmt), opts.profile_label.c_str());
    }

    vortex64::DriverInterface drv;
    vortex64::DriverInterface* drv_ptr = nullptr;
    vortex64::ReportDataset ds;
    ds.generated_local = vortex64::ReportEngine::current_timestamp_string();

    if (!args.no_driver) {
        if (drv.open_existing() || (vortex64::DriverInterface::is_process_elevated() && drv.open_or_install())) {
            if (auto ver = drv.get_version()) {
                drv_ptr = &drv;
                ds.driver_connected = true;
                char vbuf[64]{};
                std::snprintf(vbuf, sizeof(vbuf), "v%u.%u.%u", ver->major, ver->minor, ver->patch);
                ds.driver_version = vbuf;
            }
        }
    }

    const auto& sec = opts.sections;
    if (sec.summary || sec.cpu || sec.sensors) {
        ds.cpu = vortex64::CpuDetector::detect();
        vortex64::CpuDetector::sample_clocks(ds.cpu, drv_ptr);
    }
    if (sec.summary || sec.motherboard_bios_acpi || sec.memory_spd) {
        ds.smbios = vortex64::FirmwareDetector::detect_smbios();
    }
    if (sec.motherboard_bios_acpi) {
        ds.acpi = vortex64::FirmwareDetector::detect_acpi();
    }
    if (sec.memory_spd) {
        ds.mem_spd = vortex64::MemorySpdDetector::detect(drv_ptr, ds.smbios);
    }
    if (sec.summary || sec.gpu_display) {
        ds.gpu_display = vortex64::GpuDisplayDetector::detect();
    }
    if (sec.summary || sec.storage_smart) {
        ds.storage_drives = vortex64::StorageSmartDetector::detect();
    }
    if (sec.devices_network) {
        ds.devices_net = vortex64::DevicesNetworkDetector::detect();
    }

    // OS summary is always light and populates report header metadata
    ds.audit.os = vortex64::SoftwareAuditDetector::detect_os_summary();
    if (sec.os_battery) {
        ds.audit.batteries = vortex64::SoftwareAuditDetector::detect_batteries();
    }
    if (sec.processes_services_drivers) {
        ds.audit.processes = vortex64::SoftwareAuditDetector::detect_processes();
        vortex64::SoftwareAuditDetector::detect_services_and_drivers(ds.audit.services, ds.audit.drivers);
    }
    if (sec.startup_programs_updates) {
        ds.audit.startup_items = vortex64::SoftwareAuditDetector::detect_startup_items();
        ds.audit.programs = vortex64::SoftwareAuditDetector::detect_installed_programs();
        ds.audit.updates = vortex64::SoftwareAuditDetector::detect_windows_updates();
    }
    if (sec.env_certs) {
        ds.audit.env_vars = vortex64::SoftwareAuditDetector::detect_environment_vars();
        ds.audit.certificates = vortex64::SoftwareAuditDetector::detect_certificates();
    }
    if (sec.security) {
        ds.audit.security = vortex64::SoftwareAuditDetector::detect_security_audit();
    }

    if (sec.sensors) {
        vortex64::SensorManager sm;
        sm.shm_export_enabled = false;
        sm.initialize(drv_ptr);
        sm.poll_once(ds.cpu, drv_ptr);
        for (const auto& s : sm.sensors()) {
            vortex64::ReportSensorItem item;
            item.category = sensor_cat_label(s.category);
            item.name = s.name;
            item.unit = s.unit;
            item.source = s.source;
            item.current = s.current;
            item.min_val = s.min_val;
            item.max_val = s.max_val;
            item.avg_val = s.avg_val;
            item.display_text = s.display_text;
            ds.sensors.push_back(std::move(item));
        }
    }

    if (args.include_bench && sec.benchmarks) {
        std::atomic<bool> cancel{false};
        if (!args.silent) std::printf("[*] Running quick CPU & Cache/Memory benchmarks...\n");
        auto q = vortex64::CpuFpuBenchmark::run_single(vortex64::CpuBenchKind::CpuQueen, cancel);
        char sbuf[64]{};
        std::snprintf(sbuf, sizeof(sbuf), "%.0f %s", q.score, q.unit.c_str());
        ds.benchmarks.push_back({"CPU", q.name, sbuf, q.detail});

        auto mem = vortex64::CacheMemoryBenchmark::run(cancel);
        for (const auto& t : mem.tiers) {
            char vbuf[128]{};
            std::snprintf(vbuf, sizeof(vbuf), "R: %.0f / W: %.0f / C: %.0f MB/s | %.1f ns",
                          t.read_mb_s, t.write_mb_s, t.copy_mb_s, t.latency_ns);
            ds.benchmarks.push_back({"Cache & Memory (" + mem.simd_path + ")", t.tier_name, vbuf, ""});
        }
    }

    std::string err;
    if (!vortex64::ReportEngine::write_to_file(out_path, ds, opts, err)) {
        std::fprintf(stderr, "[ERR] %s\n", err.c_str());
        return 1;
    }

    if (!args.silent) {
        std::printf("[OK] Report written to: %s\n", out_path.string().c_str());
    }
    return 0;
}

int run_cli_args(const std::vector<std::string>& raw_args) {
    if (raw_args.size() < 2) {
        print_usage();
        return 0;
    }

    CliReportArgs rargs;

    for (size_t i = 1; i < raw_args.size(); ++i) {
        std::string arg = to_lower_ascii(raw_args[i]);
        if (arg == "--help" || arg == "-h" || arg == "/?") {
            print_usage();
            return 0;
        }
        if (arg == "--version" || arg == "-v") {
            std::printf("Vortex64 %s\n", VORTEX64_VERSION_STR);
            return 0;
        }
        if (arg == "--check-update") {
            auto chk = vortex64::AutoUpdater::check_for_updates();
            if (!chk.success) {
                std::fprintf(stderr, "[ERR] Update check failed: %s\n", chk.error_msg.c_str());
                return 1;
            }
            if (chk.update_available) {
                std::printf("[UPDATE] New version available: %s (current: %s)\n",
                            chk.latest_tag.c_str(), chk.current_version.c_str());
                if (!chk.matched_asset.name.empty()) {
                    std::printf("  Package: %s (%s)\n",
                                chk.matched_asset.name.c_str(), chk.matched_asset.download_url.c_str());
                }
                std::printf("  Release page: %s\n", chk.html_url.c_str());
            } else {
                std::printf("[OK] Up to date (current: %s, latest: %s)\n",
                            chk.current_version.c_str(), chk.latest_tag.c_str());
            }
            return 0;
        }
        if (arg == "--uninstall") {
            vortex64::DriverInterface drv;
            drv.close(true);
            std::printf("[OK] Service uninstall requested.\n");
            return 0;
        }
        if (arg == "--probe") {
            std::filesystem::path drv_path = (i + 1 < raw_args.size())
                ? std::filesystem::path(raw_args[i + 1])
                : vortex64::DriverInterface::default_driver_path();
            return run_probe(drv_path);
        }

        if (arg == "--report" || arg == "/r") {
            rargs.run_report = true;
            if (i + 1 < raw_args.size()) {
                const std::string& nxt = raw_args[i + 1];
                if (!nxt.empty() && nxt[0] != '-' && nxt[0] != '/') {
                    rargs.output_path = std::filesystem::path(nxt);
                    ++i;
                }
            }
        } else if ((arg == "--out" || arg == "-o") && i + 1 < raw_args.size()) {
            rargs.run_report = true;
            rargs.output_path = std::filesystem::path(raw_args[++i]);
        } else if ((arg == "--format" || arg == "-f") && i + 1 < raw_args.size()) {
            if (!vortex64::ReportEngine::parse_format(raw_args[++i], rargs.format)) {
                std::fprintf(stderr, "[ERR] Unknown format. Expected: txt, html, xml, csv, ini.\n");
                return 1;
            }
            rargs.has_explicit_format = true;
        } else if ((arg == "--profile" || arg == "-p") && i + 1 < raw_args.size()) {
            if (!vortex64::ReportEngine::parse_profile(raw_args[++i], rargs.profile)) {
                std::fprintf(stderr, "[ERR] Unknown profile. Expected: summary, hardware, software, full.\n");
                return 1;
            }
        } else if (arg == "--silent" || arg == "/silent") {
            rargs.silent = true;
        } else if (arg == "--no-driver") {
            rargs.no_driver = true;
        } else if (arg == "--bench") {
            rargs.include_bench = true;
        } else if (arg == "--ru") {
            rargs.russian_labels = true;
        } else if (arg == "/html") {
            rargs.format = vortex64::ReportFormat::Html; rargs.has_explicit_format = true;
        } else if (arg == "/txt" || arg == "/text") {
            rargs.format = vortex64::ReportFormat::Txt; rargs.has_explicit_format = true;
        } else if (arg == "/xml") {
            rargs.format = vortex64::ReportFormat::Xml; rargs.has_explicit_format = true;
        } else if (arg == "/csv") {
            rargs.format = vortex64::ReportFormat::Csv; rargs.has_explicit_format = true;
        } else if (arg == "/ini") {
            rargs.format = vortex64::ReportFormat::Ini; rargs.has_explicit_format = true;
        } else if (arg == "/sum") {
            rargs.profile = vortex64::ReportProfile::SystemSummary;
        } else if (arg == "/hw") {
            rargs.profile = vortex64::ReportProfile::HardwareOnly;
        } else if (arg == "/sw") {
            rargs.profile = vortex64::ReportProfile::SoftwareAndSecurity;
        } else if (arg == "/all") {
            rargs.profile = vortex64::ReportProfile::FullComplete;
        } else {
            std::fprintf(stderr, "[ERR] Unknown option: %s\n", arg.c_str());
            return 1;
        }
    }

    if (rargs.run_report) {
        return run_report_command(rargs);
    }

    print_usage();
    return 1;
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t* argv[]) {
    std::vector<std::string> args;
    args.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        args.push_back(wide_to_utf8(argv[i]));
    }
    return run_cli_args(args);
}
#else
int main(int argc, char* argv[]) {
    std::vector<std::string> args;
    args.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        args.emplace_back(argv[i] ? argv[i] : "");
    }
    return run_cli_args(args);
}
#endif
