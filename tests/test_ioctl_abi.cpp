#include "vortex64/auto_updater.hpp"
#include "vortex64/cpu_detect.hpp"
#include "vortex64/cpu_fpu_bench.hpp"
#include "vortex64/devices_network.hpp"
#include "vortex64/disk_bench.hpp"
#include "vortex64/driver_interface.hpp"
#include "vortex64/gpgpu_bench.hpp"
#include "vortex64/gpu_display.hpp"
#include "vortex64/ioctl.h"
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

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <thread>

#undef assert
#define assert(expr)                                                                 \
    do {                                                                             \
        if (!(expr)) {                                                               \
            std::fprintf(stderr, "Test check failed: %s (%s:%d)\n", #expr, __FILE__, \
                         __LINE__);                                                  \
            std::abort();                                                            \
        }                                                                            \
    } while (0)

// Compile-time ABI layout verification (Ring-0 <-> Ring-3 binary contract)
static_assert(sizeof(HWACCESS_VERSION_INFO) == 16, "HWACCESS_VERSION_INFO size mismatch");
static_assert(sizeof(HWACCESS_MSR_READ_REQ) == 8, "HWACCESS_MSR_READ_REQ size mismatch");
static_assert(sizeof(HWACCESS_MSR_VALUE) == 8, "HWACCESS_MSR_VALUE size mismatch");
static_assert(sizeof(HWACCESS_MSR_WRITE_REQ) == 16, "HWACCESS_MSR_WRITE_REQ size mismatch");
static_assert(sizeof(HWACCESS_IO_PORT_READ_REQ) == 4, "HWACCESS_IO_PORT_READ_REQ size mismatch");
static_assert(sizeof(HWACCESS_IO_PORT_VALUE) == 4, "HWACCESS_IO_PORT_VALUE size mismatch");
static_assert(sizeof(HWACCESS_IO_PORT_WRITE_REQ) == 8, "HWACCESS_IO_PORT_WRITE_REQ size mismatch");
static_assert(sizeof(HWACCESS_IO_INDEXED_REQ) == 8, "HWACCESS_IO_INDEXED_REQ size mismatch");
static_assert(sizeof(HWACCESS_PCI_CONFIG_REQ) == 20, "HWACCESS_PCI_CONFIG_REQ size mismatch");
static_assert(sizeof(HWACCESS_PCI_WRITE_REQ) == 20, "HWACCESS_PCI_WRITE_REQ size mismatch");
static_assert(sizeof(HWACCESS_PHYS_MEM_REQ) == 16, "HWACCESS_PHYS_MEM_REQ size mismatch");
static_assert(sizeof(HWACCESS_PHYS_MEM_WRITE_REQ) == 16, "HWACCESS_PHYS_MEM_WRITE_REQ size mismatch");
static_assert(sizeof(HWACCESS_PHYS_MAP_REQ) == 16, "HWACCESS_PHYS_MAP_REQ size mismatch");
static_assert(sizeof(HWACCESS_PHYS_MAP_RESP) == 16, "HWACCESS_PHYS_MAP_RESP size mismatch");
static_assert(sizeof(HWACCESS_PHYS_UNMAP_REQ) == 8, "HWACCESS_PHYS_UNMAP_REQ size mismatch");

static_assert(offsetof(HWACCESS_MSR_WRITE_REQ, value) == 8, "MSR write value offset mismatch");
static_assert(offsetof(HWACCESS_PCI_CONFIG_REQ, size) == 16, "PCI config size offset mismatch");

namespace {

void test_ioctl_codes_unique() {
    const uint32_t codes[] = {
        IOCTL_HWACCESS_GET_VERSION,
        IOCTL_HWACCESS_READ_MSR,
        IOCTL_HWACCESS_WRITE_MSR,
        IOCTL_HWACCESS_READ_IO_PORT,
        IOCTL_HWACCESS_WRITE_IO_PORT,
        IOCTL_HWACCESS_READ_IO_INDEXED,
        IOCTL_HWACCESS_WRITE_IO_INDEXED,
        IOCTL_HWACCESS_READ_PCI_CONFIG,
        IOCTL_HWACCESS_WRITE_PCI_CONFIG,
        IOCTL_HWACCESS_READ_PHYS_MEM,
        IOCTL_HWACCESS_WRITE_PHYS_MEM,
        IOCTL_HWACCESS_MAP_PHYS_MEM,
        IOCTL_HWACCESS_UNMAP_PHYS_MEM,
    };

    std::set<uint32_t> unique_codes(std::begin(codes), std::end(codes));
    assert(unique_codes.size() == std::size(codes));
}

void test_closed_driver_guards() {
    vortex64::DriverInterface drv;
    assert(!drv.is_open());
    assert(!drv.get_version().has_value());
#ifdef _WIN32
    assert(drv.last_error_code() == ERROR_INVALID_HANDLE);
#endif

    assert(!drv.read_msr(0x10).has_value());
    assert(!drv.write_msr(0x10, 0));
    assert(!drv.read_io_u8(0x80).has_value());
    assert(!drv.write_io_u8(0x80, 0));
    assert(!drv.read_io_indexed(0x2E, 0x2F, 0x20).has_value());
    assert(!drv.write_io_indexed(0x2E, 0x2F, 0x20, 0));
#ifdef _WIN32
    assert(!drv.read_pci_u32(0, 0, 0, 0, 0).has_value());
#endif

    uint8_t buf[16]{};
    assert(!drv.read_phys_mem(0xF0000, buf, sizeof(buf)));
    assert(!drv.map_phys_mem(0xF0000, 4096).has_value());
}

void test_missing_driver_file_error() {
    vortex64::DriverInterface drv;
    bool ok = drv.open_or_install("C:\\nonexistent_vortex64_path\\missing_hwaccess.sys");
    assert(!ok);
    assert(!drv.is_open());
    assert(drv.last_error_code() != 0);
}

void test_local_mutex_guard_semantics() {
#ifdef _WIN32
    // Test NamedMutexGuard move semantics using a local-session mutex (works unprivileged too)
    HANDLE h1 = CreateMutexW(nullptr, FALSE, L"Local\\Vortex64_UnitTest_Mutex");
    assert(h1 != nullptr);
    DWORD w = WaitForSingleObject(h1, 1000);
    assert(w == WAIT_OBJECT_0 || w == WAIT_ABANDONED);

    vortex64::NamedMutexGuard g1(h1);
    assert(g1.is_locked());

    vortex64::NamedMutexGuard g2(std::move(g1));
    assert(!g1.is_locked());
    assert(g2.is_locked());

    g2.unlock();
    assert(!g2.is_locked());
#else
    vortex64::NamedMutexGuard g1(true);
    assert(g1.is_locked());
    vortex64::NamedMutexGuard g2(std::move(g1));
    assert(!g1.is_locked());
    assert(g2.is_locked());
    g2.unlock();
    assert(!g2.is_locked());
#endif
}

void test_cpu_and_firmware_detection() {
    auto cpu = vortex64::CpuDetector::detect();
    assert(!cpu.vendor.empty());
    assert(!cpu.brand.empty());
    assert(cpu.physical_cores >= 1);
    assert(cpu.logical_processors >= cpu.physical_cores);
    assert(!cpu.caches.empty());
    assert(!cpu.logical_cpus.empty());
    assert(!cpu.raw_leaves.empty());
    assert(cpu.measured_tsc_mhz > 100.0);

    auto smbios = vortex64::FirmwareDetector::detect_smbios();
    auto acpi = vortex64::FirmwareDetector::detect_acpi();
#ifdef _WIN32
    assert(smbios.major_version >= 2);
    assert(!smbios.bios.vendor.empty());
    assert(!acpi.tables.empty());
#else
    (void)smbios;
    (void)acpi;
#endif
}

void test_spd_edid_and_phase2b_detectors() {
    // 1. DDR4 SPD decode check (3200 MT/s CL22 Samsung)
    std::vector<uint8_t> ddr4(512, 0);
    ddr4[2] = 0x0C; // DDR4
    ddr4[4] = 0x05; // 8 Gb die
    ddr4[12] = 0x09; // 2 ranks, x8
    ddr4[13] = 0x03; // 64-bit bus
    ddr4[18] = 5;    // 5 * 0.125ns = 0.625ns => 3200 MT/s
    ddr4[24] = 110;  // 13.75ns => CL22
    ddr4[25] = 110;
    ddr4[26] = 110;
    ddr4[28] = 256 & 0xFF;
    ddr4[27] = (256 >> 8) & 0x0F; // 32ns => tRAS 52
    ddr4[320] = 0x80; // bank 0 (parity)
    ddr4[321] = 0xCE; // Samsung
    ddr4[323] = 0x24; // 2024
    ddr4[324] = 0x15; // week 15
    std::memcpy(&ddr4[329], "M378A2K43CB1-CWE    ", 20);
    auto spd = vortex64::MemorySpdDetector::decode_spd_bytes(0x50, ddr4);
    assert(spd.present);
    assert(spd.memory_type == "DDR4");
    assert(spd.jedec_mts == 3200);
    assert(spd.cl == 22);
    assert(spd.capacity_mb == 16384);
    assert(spd.manufacturer == "Samsung");
    assert(spd.part_number == "M378A2K43CB1-CWE");

    // 2. EDID decode check (1920x1080 @ 60Hz)
    std::vector<uint8_t> edid(128, 0);
    const uint8_t hdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    std::memcpy(edid.data(), hdr, 8);
    edid[8] = 0x1E; edid[9] = 0x6D; // 'GSM' (LG)
    edid[16] = 10; edid[17] = 34;   // Week 10, 2024
    edid[18] = 1; edid[19] = 4;     // EDID 1.4
    edid[20] = 0xB5;                // Digital, 10bpc (bits 6:4 = 0b011)
    edid[21] = 60; edid[22] = 34;   // 60x34 cm
    // DTD 1: 148.50 MHz (14850 * 10kHz), 1920x1080 + blank 280x45
    edid[54] = 0x02; edid[55] = 0x3A;
    edid[56] = 1920 & 0xFF; edid[57] = 280 & 0xFF; edid[58] = ((1920 >> 8) << 4) | (280 >> 8);
    edid[59] = 1080 & 0xFF; edid[60] = 45 & 0xFF;  edid[61] = ((1080 >> 8) << 4) | (45 >> 8);
    auto mon = vortex64::GpuDisplayDetector::parse_edid_bytes(edid);
    assert(mon.manufacturer_id == "GSM");
    assert(mon.native_width == 1920);
    assert(mon.native_height == 1080);
    assert(mon.bits_per_color == 10);

    // 3. Live host probes (DXGI, Storage, Devices/Network)
    auto gpu_disp = vortex64::GpuDisplayDetector::detect();
    auto drives = vortex64::StorageSmartDetector::detect();
    auto devs = vortex64::DevicesNetworkDetector::detect();
#ifdef _WIN32
    assert(!gpu_disp.gpus.empty());
    assert(!drives.empty());
    assert(!devs.pci_devices.empty());
    assert(!devs.network_adapters.empty());
#else
    (void)gpu_disp;
    (void)drives;
    (void)devs;
#endif

    // 4. Settings roundtrip
    auto tmp_ini = std::filesystem::temp_directory_path() / "vortex64_unit_test.ini";
    vortex64::AppSettings s;
    s.theme_mode = vortex64::ThemeMode::ClassicBlue;
    s.ui_scale_percent = 125;
    s.language = vortex64::UiLanguage::English;
    s.refresh_interval_ms = 500;
    assert(vortex64::SettingsManager::save(s, tmp_ini));
    auto loaded = vortex64::SettingsManager::load(tmp_ini);
    assert(loaded == s);
    std::error_code ec;
    std::filesystem::remove(tmp_ini, ec);
}

void test_phase3_sensors_shm_logger_alerts_http() {
    auto cpu = vortex64::CpuDetector::detect();
    vortex64::SensorManager mgr;
    mgr.initialize(nullptr);
    mgr.poll_once(cpu, nullptr);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    mgr.poll_once(cpu, nullptr);

    assert(!mgr.sensors().empty());
    assert(mgr.shared_memory().is_active());

#ifdef _WIN32
    // Verify Shared Memory contents readable by external consumer
    HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\Vortex64_SharedMemory");
    assert(h != nullptr);
    auto* hdr = static_cast<const vortex64::Vortex64ShmHeader*>(MapViewOfFile(h, FILE_MAP_READ, 0, 0, 0));
    assert(hdr != nullptr);
    assert(hdr->magic == vortex64::VORTEX64_SHM_MAGIC);
    assert(hdr->entry_count >= 1);
    UnmapViewOfFile(hdr);
    CloseHandle(h);
#endif

    // Verify CSV & HTML logger
    auto csv_path = std::filesystem::temp_directory_path() / "vortex64_test_log.csv";
    assert(mgr.logger().start(csv_path, vortex64::LogFormat::Csv, mgr.sensors()));
    mgr.logger().log_row(mgr.sensors());
    assert(mgr.logger().rows_written() == 2);
    mgr.logger().stop();
    assert(std::filesystem::exists(csv_path));
    std::error_code ec;
    std::filesystem::remove(csv_path, ec);

    // Verify Alert rule evaluation (silent, no sound/cmd)
    vortex64::AlertRule rule;
    rule.sensor_id = mgr.sensors().front().id;
    rule.threshold = -1000.0;
    rule.trigger_above = true;
    rule.play_sound = false;
    rule.show_notification = true;
    bool notified = false;
    std::vector<vortex64::AlertRule> rules{rule};
    mgr.alerts().evaluate(rules, mgr.sensors(), [&](const std::string&, const std::string&) {
        notified = true;
    });
    assert(rules[0].currently_tripped);
    assert(notified);

    // Verify RemoteSensor HTTP Server start/snapshot/stop
    mgr.http_server().update_snapshot(mgr.sensors(), mgr.panel_widgets());
    if (mgr.http_server().start(18089)) {
        assert(mgr.http_server().is_running());
        mgr.http_server().stop();
        assert(!mgr.http_server().is_running());
    }
}

void test_phase4_software_and_security_audit() {
    auto os = vortex64::SoftwareAuditDetector::detect_os_summary();
    assert(!os.product_name.empty());
    assert(!os.build_number.empty());
    assert(os.uptime_seconds > 0);

    auto procs = vortex64::SoftwareAuditDetector::detect_processes();
    assert(!procs.empty());

    std::vector<vortex64::ServiceOrDriverEntry> svcs, drvs;
    vortex64::SoftwareAuditDetector::detect_services_and_drivers(svcs, drvs);
#ifdef _WIN32
    assert(!svcs.empty());
    assert(!drvs.empty());
#else
    (void)svcs;
    (void)drvs;
#endif

    auto env = vortex64::SoftwareAuditDetector::detect_environment_vars();
    assert(!env.empty());

    auto certs = vortex64::SoftwareAuditDetector::detect_certificates();
    assert(!certs.empty());

    auto sec = vortex64::SoftwareAuditDetector::detect_security_audit();
    assert(!sec.uac_summary.empty());
    assert(!sec.defender_summary.empty());
}

void test_phase5_benchmarks_and_stress() {
    std::atomic<bool> cancel{false};

    auto queen = vortex64::CpuFpuBenchmark::run_single(vortex64::CpuBenchKind::CpuQueen, cancel);
    assert(queen.score > 0.0);
    assert(queen.duration_sec > 0.0);

    auto sha3 = vortex64::CpuFpuBenchmark::run_single(vortex64::CpuBenchKind::CpuSha3, cancel);
    assert(sha3.score > 0.0);

    auto julia = vortex64::CpuFpuBenchmark::run_single(vortex64::CpuBenchKind::FpuJulia, cancel);
    assert(julia.score > 0.0);

    auto drives = vortex64::DiskBenchmark::enumerate_fixed_drives();
    assert(!drives.empty());

    auto mem_res = vortex64::CacheMemoryBenchmark::run(cancel);
    assert(mem_res.completed);
    assert(mem_res.tiers.size() == 4);
    for (const auto& t : mem_res.tiers) {
        assert(t.read_mb_s > 0.0);
        assert(t.write_mb_s > 0.0);
        assert(t.copy_mb_s > 0.0);
        assert(t.latency_ns > 0.0);
    }

    auto gpgpu = vortex64::GpgpuBenchmark::run(cancel);
#ifdef _WIN32
    assert(!gpgpu.empty());
#else
    (void)gpgpu;
#endif

    vortex64::StabilityStressEngine stress;
    vortex64::StabilityTestOptions opts{};
    opts.stress_cpu = true;
    opts.stress_fpu = true;
    opts.stress_cache = false;
    opts.stress_memory = false;
    opts.stress_disk = false;
    opts.stress_gpu = false;
    stress.start(opts);
    assert(stress.is_running());
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    stress.stop();
    assert(!stress.is_running());
    assert(stress.total_operations() > 0);
}

void test_phase6_report_engine() {
    using namespace vortex64;

    ReportFormat fmt{};
    assert(ReportEngine::parse_format("html", fmt) && fmt == ReportFormat::Html);
    assert(ReportEngine::parse_format("TXT", fmt) && fmt == ReportFormat::Txt);
    assert(ReportEngine::parse_format("xml", fmt) && fmt == ReportFormat::Xml);
    assert(ReportEngine::parse_format("csv", fmt) && fmt == ReportFormat::Csv);
    assert(ReportEngine::parse_format("ini", fmt) && fmt == ReportFormat::Ini);
    assert(ReportEngine::detect_format_from_path("out.csv") == ReportFormat::Csv);
    assert(ReportEngine::detect_format_from_path("out.xml") == ReportFormat::Xml);

    ReportProfile prof{};
    assert(ReportEngine::parse_profile("summary", prof) && prof == ReportProfile::SystemSummary);
    assert(ReportEngine::parse_profile("full", prof) && prof == ReportProfile::FullComplete);

    ReportDataset ds;
    ds.generated_local = "2026-11-29 22:50:00";
    ds.cpu = CpuDetector::detect();
    ds.smbios = FirmwareDetector::detect_smbios();
    ds.audit.os = SoftwareAuditDetector::detect_os_summary();
    ds.audit.os.computer_name = "TEST&PC<01>";
    ds.sensors.push_back({"Temperature", "CPU Package", "C", "MSR", 48.5, 42.0, 55.0, 47.0, ""});
    ds.benchmarks.push_back({"CPU", "CPU Queen", "50000 pts", "16 threads"});

    ReportOptions opts;
    opts.profile = ReportProfile::SystemSummary;
    opts.sections = ReportSections::from_profile(ReportProfile::SystemSummary);
    opts.profile_label = "System Summary";

    opts.format = ReportFormat::Txt;
    std::string txt = ReportEngine::generate(ds, opts);
    assert(txt.find("System Summary") != std::string::npos);
    assert(txt.find("CPU Package") != std::string::npos);

    opts.format = ReportFormat::Html;
    std::string html = ReportEngine::generate(ds, opts);
    assert(html.find("<!DOCTYPE html>") != std::string::npos);
    assert(html.find("TEST&amp;PC&lt;01&gt;") != std::string::npos);

    opts.format = ReportFormat::Xml;
    std::string xml = ReportEngine::generate(ds, opts);
    assert(xml.find("<?xml version=\"1.0\"") != std::string::npos);
    assert(xml.find("TEST&amp;PC&lt;01&gt;") != std::string::npos);

    opts.format = ReportFormat::Csv;
    std::string csv = ReportEngine::generate(ds, opts);
    assert(csv.find("Section,SubSection,Key,Value") != std::string::npos);
    assert(csv.find("CPU Queen") != std::string::npos);

    opts.format = ReportFormat::Ini;
    std::string ini = ReportEngine::generate(ds, opts);
    assert(ini.find("[System Summary]") != std::string::npos);
    assert(ini.find("Generator=") != std::string::npos);

    std::filesystem::path tmp = std::filesystem::temp_directory_path() / "vortex64_phase6_test_report.xml";
    opts.format = ReportFormat::Xml;
    std::string err;
    assert(ReportEngine::write_to_file(tmp, ds, opts, err));
    assert(std::filesystem::exists(tmp) && std::filesystem::file_size(tmp) > 200);
    std::error_code ec;
    std::filesystem::remove(tmp, ec);

    // Phase 6+ Network Ping & Stability Monitor loopback verification
    double rtt = 0.0;
    assert(NetworkBenchmark::ping_once("127.0.0.1", 1000, rtt));
    assert(rtt >= 0.0);

    NetworkStabilityMonitor mon;
    mon.start("127.0.0.1", 200);
    assert(mon.is_running());
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    mon.stop();
    assert(!mon.is_running());
    auto snap = mon.snapshot();
    assert(snap.sent >= 1);
    assert(snap.received >= 1);
}

void test_phase6_auto_updater() {
    using namespace vortex64;
    assert(AutoUpdater::compare_versions("1.0.0", "v1.0.1") < 0);
    assert(AutoUpdater::compare_versions("v1.2.0", "1.2.0") == 0);
    assert(AutoUpdater::compare_versions("2.0.0", "1.9.9") > 0);

    const std::string sample_json = R"({
        "tag_name": "v1.1.0",
        "name": "Vortex64 v1.1.0",
        "html_url": "https://github.com/PlasmaXY11533/Vortex64/releases/tag/v1.1.0",
        "published_at": "2026-11-30T00:00:00Z",
        "body": "Arch Linux port & Auto-Updater",
        "assets": [
            {
                "name": "vortex64-win64.zip",
                "browser_download_url": "https://github.com/PlasmaXY11533/Vortex64/releases/download/v1.1.0/vortex64-win64.zip",
                "size": 1048576
            },
            {
                "name": "vortex64-linux-x86_64.tar.gz",
                "browser_download_url": "https://github.com/PlasmaXY11533/Vortex64/releases/download/v1.1.0/vortex64-linux-x86_64.tar.gz",
                "size": 900000
            }
        ]
    })";
    auto parsed_win = AutoUpdater::parse_github_release_json(sample_json, "1.0.0", true);
    assert(parsed_win.success);
    assert(parsed_win.update_available);
    assert(parsed_win.latest_tag == "v1.1.0");
    assert(parsed_win.assets.size() == 2);
    assert(parsed_win.matched_asset.name == "vortex64-win64.zip");

    auto parsed_lin = AutoUpdater::parse_github_release_json(sample_json, "1.0.0", false);
    assert(parsed_lin.success);
    assert(parsed_lin.matched_asset.name == "vortex64-linux-x86_64.tar.gz");
}

} // namespace

#ifdef _WIN32
int wmain() {
#else
int main() {
#endif
    test_ioctl_codes_unique();
    test_closed_driver_guards();
    test_missing_driver_file_error();
    test_local_mutex_guard_semantics();
    test_cpu_and_firmware_detection();
    test_spd_edid_and_phase2b_detectors();
    test_phase3_sensors_shm_logger_alerts_http();
    test_phase4_software_and_security_audit();
    test_phase5_benchmarks_and_stress();
    test_phase6_report_engine();
    test_phase6_auto_updater();

    std::printf("[PASS] All Vortex64 Phase 1, 2, 3, 4, 5 & 6 tests passed.\n");
    return 0;
}
