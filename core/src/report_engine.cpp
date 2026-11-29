#include "vortex64/report_engine.hpp"

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#else
#include <cstdlib>
#include <ctime>
#endif

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

namespace vortex64 {

namespace {

struct ReportKvRow {
    std::string key;
    std::string value;
};

struct ReportTable {
    std::string title;
    std::vector<std::string> columns;
    std::vector<std::vector<std::string>> rows;
};

struct ReportSectionDoc {
    std::string id;
    std::string title;
    std::vector<ReportKvRow> kv_rows;
    std::vector<ReportTable> tables;
};

std::string fmt_str(const char* fmt, ...) {
    char buf[1024]{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return std::string(buf);
}

std::string to_lower_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::string sanitize_ini_key(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
        if (ch == '=' || ch == '[' || ch == ']' || ch == '\r' || ch == '\n') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }
    if (out.empty()) out = "Item";
    return out;
}

std::string html_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char ch : s) {
        switch (ch) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out.push_back(ch); break;
        }
    }
    return out;
}

std::string xml_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char ch : s) {
        if (ch < 0x20 && ch != '\t' && ch != '\n' && ch != '\r') {
            continue; // Strip invalid XML 1.0 control chars
        }
        switch (ch) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out.push_back(static_cast<char>(ch)); break;
        }
    }
    return out;
}

std::string csv_escape(const std::string& s) {
    bool needs_quote = false;
    for (char ch : s) {
        if (ch == ',' || ch == '"' || ch == '\n' || ch == '\r') {
            needs_quote = true;
            break;
        }
    }
    if (!needs_quote) return s;
    std::string out = "\"";
    for (char ch : s) {
        if (ch == '"') out += "\"\"";
        else if (ch == '\r' || ch == '\n') out.push_back(' ');
        else out.push_back(ch);
    }
    out.push_back('"');
    return out;
}

std::string join_features(const CpuFeatures& f) {
    std::vector<const char*> list;
    if (f.mmx) list.push_back("MMX");
    if (f.sse) list.push_back("SSE");
    if (f.sse2) list.push_back("SSE2");
    if (f.sse3) list.push_back("SSE3");
    if (f.ssse3) list.push_back("SSSE3");
    if (f.sse41) list.push_back("SSE4.1");
    if (f.sse42) list.push_back("SSE4.2");
    if (f.avx) list.push_back("AVX");
    if (f.avx2) list.push_back("AVX2");
    if (f.fma3) list.push_back("FMA3");
    if (f.avx512f) list.push_back("AVX-512F");
    if (f.aes) list.push_back("AES-NI");
    if (f.sha) list.push_back("SHA");
    if (f.bmi1) list.push_back("BMI1");
    if (f.bmi2) list.push_back("BMI2");
    if (f.vmx) list.push_back("VT-x");
    if (f.svm) list.push_back("AMD-V");
    if (f.nx) list.push_back("NX");
    std::string s;
    for (size_t i = 0; i < list.size(); ++i) {
        if (i) s += ", ";
        s += list[i];
    }
    return s;
}

std::string format_uptime(uint64_t up) {
    return fmt_str("%llud %02lluh %02llum %02llus",
                   static_cast<unsigned long long>(up / 86400ULL),
                   static_cast<unsigned long long>((up % 86400ULL) / 3600ULL),
                   static_cast<unsigned long long>((up % 3600ULL) / 60ULL),
                   static_cast<unsigned long long>(up % 60ULL));
}

std::vector<ReportSectionDoc> build_sections(const ReportDataset& data, const ReportOptions& opts) {
    std::vector<ReportSectionDoc> docs;
    const auto& sec = opts.sections;
    const bool ru = opts.russian_labels;
    auto lbl = [ru](const char* r, const char* e) -> std::string { return ru ? r : e; };

    if (sec.summary) {
        ReportSectionDoc s;
        s.id = "summary";
        s.title = lbl("Суммарная информация", "System Summary");
        s.kv_rows.push_back({lbl("Генератор", "Generator"), data.generator_version});
        s.kv_rows.push_back({lbl("Время создания", "Generated At"), data.generated_local});
        s.kv_rows.push_back({lbl("Компьютер", "Computer Name"), data.audit.os.computer_name});
        s.kv_rows.push_back({lbl("Пользователь", "User Name"), data.audit.os.user_name});
        s.kv_rows.push_back({lbl("Операционная система", "Operating System"),
                             data.audit.os.product_name + " (" + data.audit.os.display_version + ", Build " + data.audit.os.build_number + ")"});
        s.kv_rows.push_back({lbl("Драйвер Ring-0", "Ring-0 Driver"),
                             data.driver_connected ? ("Connected (" + data.driver_version + ")") : "Not loaded"});
        s.kv_rows.push_back({lbl("Процессор", "Processor"),
                             data.cpu.brand + fmt_str(" (%uC / %uT, %.1f MHz)",
                                                      data.cpu.physical_cores, data.cpu.logical_processors, data.cpu.measured_tsc_mhz)});
        s.kv_rows.push_back({lbl("Материнская плата", "Motherboard"),
                             data.smbios.baseboard.manufacturer + " " + data.smbios.baseboard.product});
        s.kv_rows.push_back({lbl("BIOS", "BIOS Version"),
                             data.smbios.bios.vendor + " " + data.smbios.bios.version + " (" + data.smbios.bios.release_date + ")"});

#ifdef _WIN32
        MEMORYSTATUSEX ms{};
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms)) {
            double total_gb = static_cast<double>(ms.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
            double avail_gb = static_cast<double>(ms.ullAvailPhys) / (1024.0 * 1024.0 * 1024.0);
            s.kv_rows.push_back({lbl("Оперативная память", "System Memory"),
                                 fmt_str("%.2f GB Total / %.2f GB Free (%lu%% used)", total_gb, avail_gb, ms.dwMemoryLoad)});
        }
#else
        {
            std::ifstream mf("/proc/meminfo");
            std::string line;
            uint64_t total_kb = 0, avail_kb = 0;
            while (std::getline(mf, line)) {
                if (line.rfind("MemTotal:", 0) == 0) total_kb = std::strtoull(line.c_str() + 9, nullptr, 10);
                else if (line.rfind("MemAvailable:", 0) == 0) avail_kb = std::strtoull(line.c_str() + 13, nullptr, 10);
            }
            if (total_kb > 0) {
                double total_gb = static_cast<double>(total_kb) / (1024.0 * 1024.0);
                double avail_gb = static_cast<double>(avail_kb) / (1024.0 * 1024.0);
                int pct = static_cast<int>(((total_kb - avail_kb) * 100ULL) / total_kb);
                s.kv_rows.push_back({lbl("Оперативная память", "System Memory"),
                                     fmt_str("%.2f GB Total / %.2f GB Free (%d%% used)", total_gb, avail_gb, pct)});
            }
        }
#endif
        for (const auto& g : data.gpu_display.gpus) {
            s.kv_rows.push_back({lbl("Видеоадаптер", "Video Adapter"),
                                 g.name + fmt_str(" (%llu MB VRAM)", static_cast<unsigned long long>(g.dedicated_vram_mb))});
        }
        for (const auto& d : data.storage_drives) {
            double gb = static_cast<double>(d.capacity_bytes) / (1000.0 * 1000.0 * 1000.0);
            s.kv_rows.push_back({lbl("Накопитель", "Disk Drive"),
                                 fmt_str("[%s] %s (%.1f GB)", d.bus_type.c_str(), d.model.c_str(), gb)});
        }
        docs.push_back(std::move(s));
    }

    if (sec.cpu) {
        ReportSectionDoc s;
        s.id = "cpu";
        s.title = lbl("Процессор (ЦП)", "CPU & Topology");
        s.kv_rows.push_back({"Vendor", data.cpu.vendor});
        s.kv_rows.push_back({"Brand String", data.cpu.brand});
        s.kv_rows.push_back({"Microarchitecture", data.cpu.microarchitecture});
        s.kv_rows.push_back({"Process Node", data.cpu.process_node});
        s.kv_rows.push_back({"CPUID Signature", fmt_str("Family 0x%X, Model 0x%X, Stepping %u", data.cpu.family, data.cpu.model, data.cpu.stepping)});
        s.kv_rows.push_back({"Topology", fmt_str("%u Packages, %u Cores, %u Threads, %u NUMA",
                                                 data.cpu.physical_packages, data.cpu.physical_cores,
                                                 data.cpu.logical_processors, data.cpu.numa_nodes)});
        s.kv_rows.push_back({"Measured TSC Clock", fmt_str("%.2f MHz", data.cpu.measured_tsc_mhz)});
        s.kv_rows.push_back({"Instruction Sets", join_features(data.cpu.features)});

        if (!data.cpu.caches.empty()) {
            ReportTable t;
            t.title = lbl("Кэш-память", "Cache Hierarchy");
            t.columns = {"Level", "Type", "Size (KB)", "Instances", "Ways", "Line (B)", "Shared Threads"};
            for (const auto& c : data.cpu.caches) {
                t.rows.push_back({
                    fmt_str("L%u", c.level),
                    c.type,
                    std::to_string(c.size_kb),
                    std::to_string(c.instance_count),
                    std::to_string(c.ways),
                    std::to_string(c.line_size),
                    std::to_string(c.shared_threads)
                });
            }
            s.tables.push_back(std::move(t));
        }

        if (!data.cpu.logical_cpus.empty()) {
            ReportTable t;
            t.title = lbl("Логические ядра", "Logical Processors");
            t.columns = {"CPU", "APIC ID", "Core Type", "Clock (MHz)", "Source"};
            for (const auto& lc : data.cpu.logical_cpus) {
                t.rows.push_back({
                    std::to_string(lc.os_index),
                    fmt_str("0x%X", lc.apic_id),
                    lc.core_type,
                    fmt_str("%.1f", lc.current_mhz),
                    lc.from_aperf_mperf ? "APERF/MPERF" : "TSC/QPC"
                });
            }
            s.tables.push_back(std::move(t));
        }
        docs.push_back(std::move(s));
    }

    if (sec.motherboard_bios_acpi) {
        ReportSectionDoc s;
        s.id = "motherboard";
        s.title = lbl("Системная плата, BIOS и ACPI", "Motherboard, BIOS & ACPI");
        s.kv_rows.push_back({"SMBIOS Version", fmt_str("%u.%u (%u bytes)", data.smbios.major_version, data.smbios.minor_version, data.smbios.table_length)});
        s.kv_rows.push_back({"System Manufacturer", data.smbios.system.manufacturer});
        s.kv_rows.push_back({"System Product", data.smbios.system.product_name});
        s.kv_rows.push_back({"System UUID", data.smbios.system.uuid});
        s.kv_rows.push_back({"Baseboard Manufacturer", data.smbios.baseboard.manufacturer});
        s.kv_rows.push_back({"Baseboard Product", data.smbios.baseboard.product});
        s.kv_rows.push_back({"Baseboard Version", data.smbios.baseboard.version});
        s.kv_rows.push_back({"BIOS Vendor", data.smbios.bios.vendor});
        s.kv_rows.push_back({"BIOS Version", data.smbios.bios.version});
        s.kv_rows.push_back({"BIOS Release Date", data.smbios.bios.release_date});
        s.kv_rows.push_back({"BIOS ROM Size", fmt_str("%u KB", data.smbios.bios.rom_size_kb)});
        s.kv_rows.push_back({"ACPI MADT", fmt_str("%u Local APICs, %u I/O APICs", data.acpi.madt_local_apics, data.acpi.madt_io_apics)});
        s.kv_rows.push_back({"ACPI FADT PM Timer Port", fmt_str("0x%X", data.acpi.fadt_pm_timer_port)});

        if (!data.acpi.tables.empty()) {
            ReportTable t;
            t.title = "ACPI Tables";
            t.columns = {"Signature", "Length", "Rev", "OEM ID", "OEM Table ID"};
            for (const auto& tb : data.acpi.tables) {
                t.rows.push_back({tb.signature, std::to_string(tb.length), std::to_string(tb.revision), tb.oem_id, tb.oem_table_id});
            }
            s.tables.push_back(std::move(t));
        }
        docs.push_back(std::move(s));
    }

    if (sec.memory_spd) {
        ReportSectionDoc s;
        s.id = "memory";
        s.title = lbl("Память, SPD и контроллер IMC", "Memory, SPD & IMC");
        s.kv_rows.push_back({"Max SMBIOS Capacity", fmt_str("%llu MB (%u slots)",
                                                            static_cast<unsigned long long>(data.smbios.max_memory_capacity_mb),
                                                            data.smbios.memory_slots)});
        s.kv_rows.push_back({"SMBus Controller", data.mem_spd.smbus_detected
                                                    ? fmt_str("%s (I/O 0x%04X)", data.mem_spd.smbus_controller_name.c_str(), data.mem_spd.smbus_io_base)
                                                    : "Not probed"});

        if (!data.smbios.memory_devices.empty()) {
            ReportTable t;
            t.title = "SMBIOS Memory Devices";
            t.columns = {"Locator", "Type", "Size (MB)", "Speed (MT/s)", "Configured", "Manufacturer", "Part Number"};
            for (const auto& m : data.smbios.memory_devices) {
                t.rows.push_back({
                    m.device_locator,
                    m.memory_type,
                    std::to_string(m.size_mb),
                    std::to_string(m.speed_mts),
                    std::to_string(m.configured_speed_mts),
                    m.manufacturer,
                    m.part_number
                });
            }
            s.tables.push_back(std::move(t));
        }

        if (!data.mem_spd.spd_modules.empty()) {
            ReportTable t;
            t.title = "SMBus SPD EEPROMs";
            t.columns = {"Address", "Type", "Size (MB)", "JEDEC MT/s", "XMP MT/s", "Timings", "Part Number"};
            for (const auto& sp : data.mem_spd.spd_modules) {
                if (!sp.present) continue;
                t.rows.push_back({
                    fmt_str("0x%02X", sp.smbus_address),
                    sp.memory_type,
                    std::to_string(sp.capacity_mb),
                    std::to_string(sp.jedec_mts),
                    std::to_string(sp.xmp_mts),
                    fmt_str("%u-%u-%u-%u", sp.cl, sp.rcd, sp.rp, sp.ras),
                    sp.part_number
                });
            }
            if (!t.rows.empty()) s.tables.push_back(std::move(t));
        }

        if (!data.mem_spd.imc_channels.empty()) {
            ReportTable t;
            t.title = "IMC Live Channels";
            t.columns = {"Channel", "DRAM MHz", "tCL-tRCD-tRP-tRAS", "tRC", "tRFC", "CR"};
            for (const auto& ch : data.mem_spd.imc_channels) {
                if (!ch.active) continue;
                t.rows.push_back({
                    fmt_str("CH%u", ch.channel_index),
                    std::to_string(ch.dram_freq_mhz),
                    fmt_str("%u-%u-%u-%u", ch.tcl, ch.trcd, ch.trp, ch.tras),
                    std::to_string(ch.trc),
                    std::to_string(ch.trfc),
                    ch.command_rate
                });
            }
            if (!t.rows.empty()) s.tables.push_back(std::move(t));
        }
        docs.push_back(std::move(s));
    }

    if (sec.gpu_display) {
        ReportSectionDoc s;
        s.id = "gpu";
        s.title = lbl("Видеоадаптеры и Мониторы (EDID)", "GPUs & Displays (EDID)");
        if (!data.gpu_display.gpus.empty()) {
            ReportTable t;
            t.title = "GPU Adapters";
            t.columns = {"Adapter", "Vendor", "PCI ID", "VRAM (MB)", "Shared (MB)", "Driver", "Core/Mem MHz"};
            for (const auto& g : data.gpu_display.gpus) {
                t.rows.push_back({
                    g.name,
                    g.vendor_name,
                    fmt_str("0x%04X:0x%04X", g.vendor_id, g.device_id),
                    std::to_string(g.dedicated_vram_mb),
                    std::to_string(g.shared_mem_mb),
                    g.driver_version,
                    fmt_str("%u / %u", g.core_clock_mhz, g.mem_clock_mhz)
                });
            }
            s.tables.push_back(std::move(t));
        }
        if (!data.gpu_display.monitors.empty()) {
            ReportTable t;
            t.title = "Monitors (EDID)";
            t.columns = {"Model", "Vendor ID", "Native Mode", "Diagonal", "Bit Depth", "HDR", "Serial"};
            for (const auto& m : data.gpu_display.monitors) {
                t.rows.push_back({
                    m.monitor_name,
                    m.manufacturer_id,
                    fmt_str("%ux%u @ %.1f Hz", m.native_width, m.native_height, m.native_refresh_hz),
                    fmt_str("%.1f\"", m.diagonal_inches),
                    fmt_str("%u-bit", m.bits_per_color),
                    m.hdr_supported ? "Yes" : "No",
                    m.serial_number
                });
            }
            s.tables.push_back(std::move(t));
        }
        docs.push_back(std::move(s));
    }

    if (sec.storage_smart) {
        ReportSectionDoc s;
        s.id = "storage";
        s.title = lbl("Накопители и S.M.A.R.T.", "Storage Drives & S.M.A.R.T.");
        if (!data.storage_drives.empty()) {
            ReportTable t;
            t.title = "Physical Drives";
            t.columns = {"Index", "Model", "Bus", "Type", "Capacity (GB)", "Firmware", "Temp", "Note"};
            for (const auto& d : data.storage_drives) {
                double gb = static_cast<double>(d.capacity_bytes) / (1000.0 * 1000.0 * 1000.0);
                t.rows.push_back({
                    std::to_string(d.drive_index),
                    d.model,
                    d.bus_type,
                    d.is_ssd ? "SSD" : "HDD",
                    fmt_str("%.1f", gb),
                    d.firmware_revision,
                    d.has_temperature ? fmt_str("%d C", d.temperature_c) : "-",
                    d.health_note
                });
            }
            s.tables.push_back(std::move(t));

            for (const auto& d : data.storage_drives) {
                if (d.nvme_health.valid) {
                    s.kv_rows.push_back({
                        fmt_str("NVMe [%u] %s", d.drive_index, d.model.c_str()),
                        fmt_str("Spare %u%% | Used %u%% | Read %.2f TB | Written %.2f TB | %llu hrs | MediaErr %llu",
                                d.nvme_health.available_spare_pct,
                                d.nvme_health.percentage_used,
                                d.nvme_health.tb_read,
                                d.nvme_health.tb_written,
                                static_cast<unsigned long long>(d.nvme_health.power_on_hours),
                                static_cast<unsigned long long>(d.nvme_health.media_errors))
                    });
                }
                if (!d.ata_attributes.empty()) {
                    ReportTable at;
                    at.title = fmt_str("ATA S.M.A.R.T. [%u] %s", d.drive_index, d.model.c_str());
                    at.columns = {"ID", "Attribute", "Current", "Worst", "Threshold", "Raw"};
                    for (const auto& a : d.ata_attributes) {
                        at.rows.push_back({
                            fmt_str("0x%02X", a.id),
                            a.name,
                            std::to_string(a.current),
                            std::to_string(a.worst),
                            std::to_string(a.threshold),
                            std::to_string(a.raw_value)
                        });
                    }
                    s.tables.push_back(std::move(at));
                }
            }
        }
        docs.push_back(std::move(s));
    }

    if (sec.devices_network) {
        ReportSectionDoc s;
        s.id = "devices";
        s.title = lbl("Устройства PCI / USB и Сеть", "PCI / USB Devices & Network");
        if (!data.devices_net.network_adapters.empty()) {
            ReportTable t;
            t.title = "Network Adapters";
            t.columns = {"Name", "Type", "Status", "MAC", "IP Addresses", "Description"};
            for (const auto& n : data.devices_net.network_adapters) {
                std::string ips;
                for (size_t i = 0; i < n.ip_addresses.size(); ++i) {
                    if (i) ips += "; ";
                    ips += n.ip_addresses[i];
                }
                t.rows.push_back({n.friendly_name, n.type, n.status, n.mac_address, ips, n.description});
            }
            s.tables.push_back(std::move(t));
        }
        if (!data.devices_net.pci_devices.empty()) {
            ReportTable t;
            t.title = "PCI / PCIe Devices";
            t.columns = {"VID:DID", "Description", "Manufacturer", "Location", "IRQ"};
            for (const auto& p : data.devices_net.pci_devices) {
                t.rows.push_back({
                    fmt_str("%04X:%04X", p.vendor_id, p.device_id),
                    p.description,
                    p.manufacturer,
                    p.location,
                    p.irq_summary
                });
            }
            s.tables.push_back(std::move(t));
        }
        if (!data.devices_net.usb_devices.empty()) {
            ReportTable t;
            t.title = "USB Devices";
            t.columns = {"VID:PID", "Port", "Speed", "Class", "Description"};
            for (const auto& u : data.devices_net.usb_devices) {
                t.rows.push_back({
                    fmt_str("%04X:%04X", u.vendor_id, u.product_id),
                    std::to_string(u.port_number),
                    u.speed,
                    u.device_class,
                    u.description
                });
            }
            s.tables.push_back(std::move(t));
        }
        docs.push_back(std::move(s));
    }

    if (sec.sensors && !data.sensors.empty()) {
        ReportSectionDoc s;
        s.id = "sensors";
        s.title = lbl("Показания датчиков", "Hardware Sensors");
        ReportTable t;
        t.title = "Sensor Channels";
        t.columns = {"Category", "Sensor", "Current", "Min", "Max", "Avg", "Unit", "Source"};
        for (const auto& sn : data.sensors) {
            std::string cur_s = sn.display_text.empty() ? fmt_str("%.2f", sn.current) : sn.display_text;
            t.rows.push_back({
                sn.category,
                sn.name,
                cur_s,
                fmt_str("%.2f", sn.min_val),
                fmt_str("%.2f", sn.max_val),
                fmt_str("%.2f", sn.avg_val),
                sn.unit,
                sn.source
            });
        }
        s.tables.push_back(std::move(t));
        docs.push_back(std::move(s));
    }

    if (sec.os_battery) {
        ReportSectionDoc s;
        s.id = "os_battery";
        s.title = lbl("Операционная система и Батарея", "Operating System & Battery");
        s.kv_rows.push_back({"OS Product", data.audit.os.product_name});
        s.kv_rows.push_back({"Display Version", data.audit.os.display_version});
        s.kv_rows.push_back({"Build Number", data.audit.os.build_number});
        s.kv_rows.push_back({"Architecture", data.audit.os.architecture});
        s.kv_rows.push_back({"Computer / User", data.audit.os.computer_name + " / " + data.audit.os.user_name});
        s.kv_rows.push_back({"Install Date", data.audit.os.install_date});
#ifdef _WIN32
        s.kv_rows.push_back({"Uptime", format_uptime(GetTickCount64() / 1000ULL)});
#else
        {
            std::ifstream upf("/proc/uptime");
            double up_s = 0.0;
            if (upf >> up_s) s.kv_rows.push_back({"Uptime", format_uptime(static_cast<uint64_t>(up_s))});
        }
#endif

        if (!data.audit.batteries.empty()) {
            ReportTable t;
            t.title = "Batteries";
            t.columns = {"Device", "Manufacturer", "Chemistry", "Design mWh", "Full mWh", "Wear %", "Cycles", "Charge", "Voltage", "State"};
            for (const auto& b : data.audit.batteries) {
                t.rows.push_back({
                    b.device_name,
                    b.manufacturer,
                    b.chemistry,
                    std::to_string(b.designed_capacity_mwh),
                    std::to_string(b.full_charged_capacity_mwh),
                    fmt_str("%.1f%%", b.wear_level_pct),
                    std::to_string(b.cycle_count),
                    fmt_str("%.1f%%", b.charge_pct),
                    fmt_str("%.3f V", b.voltage_v),
                    b.power_state
                });
            }
            s.tables.push_back(std::move(t));
        }
        docs.push_back(std::move(s));
    }

    if (sec.processes_services_drivers) {
        ReportSectionDoc s;
        s.id = "proc_svc";
        s.title = lbl("Процессы, Службы и Драйверы", "Processes, Services & Drivers");
        if (!data.audit.processes.empty()) {
            ReportTable t;
            t.title = "Processes";
            t.columns = {"PID", "PPID", "Name", "Arch", "Threads", "Memory (MB)", "Path"};
            for (const auto& p : data.audit.processes) {
                t.rows.push_back({
                    std::to_string(p.pid),
                    std::to_string(p.parent_pid),
                    p.name,
                    p.arch,
                    std::to_string(p.thread_count),
                    fmt_str("%.1f", p.working_set_mb),
                    p.image_path
                });
            }
            s.tables.push_back(std::move(t));
        }
        if (!data.audit.services.empty()) {
            ReportTable t;
            t.title = "Windows Services";
            t.columns = {"Name", "Display Name", "State", "Start Type", "Path"};
            for (const auto& sv : data.audit.services) {
                t.rows.push_back({sv.name, sv.display_name, sv.state, sv.start_type, sv.binary_path});
            }
            s.tables.push_back(std::move(t));
        }
        if (!data.audit.drivers.empty()) {
            ReportTable t;
            t.title = "Kernel & FS Drivers";
            t.columns = {"Name", "Display Name", "State", "Start Type", "Path"};
            for (const auto& dr : data.audit.drivers) {
                t.rows.push_back({dr.name, dr.display_name, dr.state, dr.start_type, dr.binary_path});
            }
            s.tables.push_back(std::move(t));
        }
        docs.push_back(std::move(s));
    }

    if (sec.startup_programs_updates) {
        ReportSectionDoc s;
        s.id = "software";
        s.title = lbl("Автозагрузка, ПО и Обновления Windows", "Startup, Programs & Windows Updates");
        if (!data.audit.startup_items.empty()) {
            ReportTable t;
            t.title = "Startup Items";
            t.columns = {"Source", "Name", "Enabled", "Command"};
            for (const auto& st : data.audit.startup_items) {
                t.rows.push_back({st.source, st.name, st.enabled ? "Yes" : "No", st.command});
            }
            s.tables.push_back(std::move(t));
        }
        if (!data.audit.programs.empty()) {
            ReportTable t;
            t.title = "Installed Programs";
            t.columns = {"Name", "Version", "Publisher", "Install Date"};
            for (const auto& pr : data.audit.programs) {
                t.rows.push_back({pr.name, pr.version, pr.publisher, pr.install_date});
            }
            s.tables.push_back(std::move(t));
        }
        if (!data.audit.updates.empty()) {
            ReportTable t;
            t.title = "Windows Updates (Hotfixes)";
            t.columns = {"HotFix ID", "Description", "Installed On", "Installed By"};
            for (const auto& u : data.audit.updates) {
                t.rows.push_back({u.hotfix_id, u.description, u.installed_on, u.installed_by});
            }
            s.tables.push_back(std::move(t));
        }
        docs.push_back(std::move(s));
    }

    if (sec.env_certs) {
        ReportSectionDoc s;
        s.id = "env_certs";
        s.title = lbl("Переменные среды и Сертификаты", "Environment Variables & Certificates");
        if (!data.audit.env_vars.empty()) {
            ReportTable t;
            t.title = "Environment Variables";
            t.columns = {"Scope", "Variable", "Value"};
            for (const auto& e : data.audit.env_vars) {
                t.rows.push_back({e.scope, e.name, e.value});
            }
            s.tables.push_back(std::move(t));
        }
        if (!data.audit.certificates.empty()) {
            ReportTable t;
            t.title = "Certificates";
            t.columns = {"Location", "Store", "Subject", "Issuer", "Valid Until", "Thumbprint"};
            for (const auto& c : data.audit.certificates) {
                t.rows.push_back({c.location, c.store, c.subject, c.issuer, c.valid_until, c.thumbprint});
            }
            s.tables.push_back(std::move(t));
        }
        docs.push_back(std::move(s));
    }

    if (sec.security) {
        ReportSectionDoc s;
        s.id = "security";
        s.title = lbl("Аудит безопасности и BitLocker", "Security & BitLocker Audit");
        s.kv_rows.push_back({"UAC", data.audit.security.uac_summary});
        s.kv_rows.push_back({"Windows Defender", data.audit.security.defender_summary});
        s.kv_rows.push_back({"Firewall (Domain / Private / Public)",
                             fmt_str("%s / %s / %s",
                                     data.audit.security.firewall_domain ? "On" : "Off",
                                     data.audit.security.firewall_private ? "On" : "Off",
                                     data.audit.security.firewall_public ? "On" : "Off")});
        s.kv_rows.push_back({"UEFI Secure Boot", data.audit.security.secure_boot_enabled ? "Enabled" : "Disabled"});
        s.kv_rows.push_back({"Driver Test Signing", data.audit.security.test_signing_enabled ? "Active" : "Standard"});

        if (!data.audit.security.bitlocker_volumes.empty()) {
            ReportTable t;
            t.title = "BitLocker Volumes";
            t.columns = {"Drive", "Protection", "Conversion"};
            for (const auto& bv : data.audit.security.bitlocker_volumes) {
                t.rows.push_back({bv.drive_letter, bv.protection_status, bv.conversion_status});
            }
            s.tables.push_back(std::move(t));
        }
        docs.push_back(std::move(s));
    }

    if (sec.benchmarks && !data.benchmarks.empty()) {
        ReportSectionDoc s;
        s.id = "benchmarks";
        s.title = lbl("Результаты бенчмарков", "Benchmark Results");
        ReportTable t;
        t.title = "Recorded Benchmarks";
        t.columns = {"Group", "Benchmark", "Result", "Details"};
        for (const auto& b : data.benchmarks) {
            t.rows.push_back({b.group, b.test_name, b.result, b.detail});
        }
        s.tables.push_back(std::move(t));
        docs.push_back(std::move(s));
    }

    return docs;
}

std::string render_txt(const std::vector<ReportSectionDoc>& docs, const ReportDataset& data, const ReportOptions& opts) {
    std::ostringstream out;
    out << "================================================================================\r\n";
    out << " " << data.generator_version << " - System Diagnostics Report\r\n";
    out << " Generated: " << data.generated_local << "\r\n";
    if (!opts.profile_label.empty()) {
        out << " Profile:   " << opts.profile_label << "\r\n";
    }
    out << "================================================================================\r\n\r\n";

    for (const auto& sec : docs) {
        out << "--------[ " << sec.title << " ]--------------------------------------------------\r\n\r\n";
        for (const auto& kv : sec.kv_rows) {
            out << "  ";
            out.width(34);
            out << std::left << kv.key;
            out << " : " << kv.value << "\r\n";
        }
        if (!sec.kv_rows.empty()) out << "\r\n";

        for (const auto& tbl : sec.tables) {
            out << "  [ " << tbl.title << " ]\r\n";
            for (size_t c = 0; c < tbl.columns.size(); ++c) {
                if (c) out << " | ";
                out << tbl.columns[c];
            }
            out << "\r\n  " << std::string(70, '-') << "\r\n";
            for (const auto& r : tbl.rows) {
                out << "  ";
                for (size_t c = 0; c < r.size(); ++c) {
                    if (c) out << " | ";
                    out << r[c];
                }
                out << "\r\n";
            }
            out << "\r\n";
        }
    }
    return out.str();
}

std::string render_html(const std::vector<ReportSectionDoc>& docs, const ReportDataset& data, const ReportOptions& opts) {
    std::ostringstream out;
    out << "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
        << "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
        << "<title>" << html_escape(data.generator_version) << " Report - " << html_escape(data.audit.os.computer_name) << "</title>\n"
        << "<style>\n"
        << "body{font-family:'Segoe UI',system-ui,sans-serif;background:#0f141b;color:#e5ebf3;margin:0;padding:24px;line-height:1.45;}\n"
        << ".wrap{max-width:1280px;margin:0 auto;}\n"
        << "header{background:linear-gradient(135deg,#172334,#1d314a);border:1px solid #2b4566;border-radius:10px;padding:18px 22px;margin-bottom:18px;}\n"
        << "h1{margin:0 0 6px 0;font-size:22px;color:#5bb8ff;}\n"
        << ".meta{color:#9eb3cc;font-size:13px;}\n"
        << "nav{display:flex;flex-wrap:wrap;gap:8px;margin-bottom:18px;}\n"
        << "nav a{background:#17212e;border:1px solid #283a52;color:#b7d4f5;text-decoration:none;padding:5px 11px;border-radius:6px;font-size:13px;}\n"
        << "nav a:hover{background:#21344d;border-color:#4b83c3;}\n"
        << "section{background:#151c26;border:1px solid #253244;border-radius:10px;padding:16px 20px;margin-bottom:16px;}\n"
        << "h2{margin:0 0 12px 0;font-size:17px;color:#73c2ff;border-bottom:1px solid #263549;padding-bottom:6px;}\n"
        << "h3{margin:14px 0 8px 0;font-size:14px;color:#a8c7e8;}\n"
        << "table{width:100%;border-collapse:collapse;font-size:13px;margin-bottom:10px;}\n"
        << "th,td{padding:6px 10px;border-bottom:1px solid #222e3d;text-align:left;vertical-align:top;}\n"
        << "th{background:#1a2533;color:#93bce6;font-weight:600;}\n"
        << "tr:nth-child(even){background:#121922;}\n"
        << "td.k{width:32%;color:#9cb3cc;font-weight:500;}\n"
        << "@media print{body{background:#fff;color:#111;}section,header{border-color:#ccc;background:#fff;}th{background:#eee;color:#111;}tr:nth-child(even){background:#f8f8f8;}h1,h2{color:#0b4f8a;}nav{display:none;}}\n"
        << "</style>\n</head>\n<body>\n<div class=\"wrap\">\n";

    out << "<header><h1>" << html_escape(data.generator_version) << " Report</h1>"
        << "<div class=\"meta\">Computer: <b>" << html_escape(data.audit.os.computer_name) << "</b>"
        << " | Generated: " << html_escape(data.generated_local);
    if (!opts.profile_label.empty()) {
        out << " | Profile: " << html_escape(opts.profile_label);
    }
    out << "</div></header>\n";

    out << "<nav>";
    for (const auto& sec : docs) {
        out << "<a href=\"#" << html_escape(sec.id) << "\">" << html_escape(sec.title) << "</a>";
    }
    out << "</nav>\n";

    for (const auto& sec : docs) {
        out << "<section id=\"" << html_escape(sec.id) << "\">\n"
            << "<h2>" << html_escape(sec.title) << "</h2>\n";
        if (!sec.kv_rows.empty()) {
            out << "<table><tbody>\n";
            for (const auto& kv : sec.kv_rows) {
                out << "<tr><td class=\"k\">" << html_escape(kv.key) << "</td><td>" << html_escape(kv.value) << "</td></tr>\n";
            }
            out << "</tbody></table>\n";
        }
        for (const auto& tbl : sec.tables) {
            out << "<h3>" << html_escape(tbl.title) << " (" << tbl.rows.size() << ")</h3>\n<table><thead><tr>";
            for (const auto& col : tbl.columns) {
                out << "<th>" << html_escape(col) << "</th>";
            }
            out << "</tr></thead><tbody>\n";
            for (const auto& r : tbl.rows) {
                out << "<tr>";
                for (const auto& cell : r) {
                    out << "<td>" << html_escape(cell) << "</td>";
                }
                out << "</tr>\n";
            }
            out << "</tbody></table>\n";
        }
        out << "</section>\n";
    }
    out << "</div>\n</body>\n</html>\n";
    return out.str();
}

std::string render_xml(const std::vector<ReportSectionDoc>& docs, const ReportDataset& data, const ReportOptions& opts) {
    std::ostringstream out;
    out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out << "<Vortex64Report generator=\"" << xml_escape(data.generator_version)
        << "\" generated=\"" << xml_escape(data.generated_local)
        << "\" computer=\"" << xml_escape(data.audit.os.computer_name)
        << "\" profile=\"" << xml_escape(opts.profile_label) << "\">\n";
    for (const auto& sec : docs) {
        out << "  <Section id=\"" << xml_escape(sec.id) << "\" title=\"" << xml_escape(sec.title) << "\">\n";
        for (const auto& kv : sec.kv_rows) {
            out << "    <Property name=\"" << xml_escape(kv.key) << "\">" << xml_escape(kv.value) << "</Property>\n";
        }
        for (const auto& tbl : sec.tables) {
            out << "    <Table title=\"" << xml_escape(tbl.title) << "\">\n";
            for (const auto& r : tbl.rows) {
                out << "      <Row>\n";
                for (size_t c = 0; c < r.size(); ++c) {
                    std::string col = (c < tbl.columns.size()) ? tbl.columns[c] : ("Col" + std::to_string(c));
                    out << "        <Field name=\"" << xml_escape(col) << "\">" << xml_escape(r[c]) << "</Field>\n";
                }
                out << "      </Row>\n";
            }
            out << "    </Table>\n";
        }
        out << "  </Section>\n";
    }
    out << "</Vortex64Report>\n";
    return out.str();
}

std::string render_csv(const std::vector<ReportSectionDoc>& docs) {
    std::ostringstream out;
    out << "Section,SubSection,Key,Value\r\n";
    for (const auto& sec : docs) {
        for (const auto& kv : sec.kv_rows) {
            out << csv_escape(sec.title) << ",,"
                << csv_escape(kv.key) << ","
                << csv_escape(kv.value) << "\r\n";
        }
        for (const auto& tbl : sec.tables) {
            for (size_t ri = 0; ri < tbl.rows.size(); ++ri) {
                const auto& r = tbl.rows[ri];
                std::string row_key = r.empty() ? ("Row " + std::to_string(ri + 1)) : r[0];
                std::ostringstream joined;
                for (size_t c = 0; c < r.size(); ++c) {
                    if (c) joined << " | ";
                    if (c < tbl.columns.size()) joined << tbl.columns[c] << "=";
                    joined << r[c];
                }
                out << csv_escape(sec.title) << ","
                    << csv_escape(tbl.title) << ","
                    << csv_escape(row_key) << ","
                    << csv_escape(joined.str()) << "\r\n";
            }
        }
    }
    return out.str();
}

std::string render_ini(const std::vector<ReportSectionDoc>& docs, const ReportDataset& data) {
    std::ostringstream out;
    out << "; " << data.generator_version << " INI Report\r\n";
    out << "; Generated: " << data.generated_local << "\r\n\r\n";
    for (const auto& sec : docs) {
        out << "[" << sanitize_ini_key(sec.title) << "]\r\n";
        std::map<std::string, int> key_counts;
        for (const auto& kv : sec.kv_rows) {
            std::string k = sanitize_ini_key(kv.key);
            int& cnt = key_counts[k];
            ++cnt;
            if (cnt > 1) k += "#" + std::to_string(cnt);
            out << k << "=" << kv.value << "\r\n";
        }
        for (const auto& tbl : sec.tables) {
            for (size_t ri = 0; ri < tbl.rows.size(); ++ri) {
                const auto& r = tbl.rows[ri];
                std::ostringstream val;
                for (size_t c = 0; c < r.size(); ++c) {
                    if (c) val << " | ";
                    val << r[c];
                }
                out << sanitize_ini_key(tbl.title) << "_" << (ri + 1) << "=" << val.str() << "\r\n";
            }
        }
        out << "\r\n";
    }
    return out.str();
}

} // namespace

ReportSections ReportSections::from_profile(ReportProfile profile) {
    ReportSections s{};
    switch (profile) {
        case ReportProfile::SystemSummary:
            s.summary = true;
            s.cpu = true;
            s.motherboard_bios_acpi = false;
            s.memory_spd = false;
            s.gpu_display = true;
            s.storage_smart = true;
            s.devices_network = false;
            s.sensors = true;
            s.os_battery = true;
            s.processes_services_drivers = false;
            s.startup_programs_updates = false;
            s.env_certs = false;
            s.security = true;
            s.benchmarks = true;
            break;
        case ReportProfile::HardwareOnly:
            s.summary = true;
            s.cpu = true;
            s.motherboard_bios_acpi = true;
            s.memory_spd = true;
            s.gpu_display = true;
            s.storage_smart = true;
            s.devices_network = true;
            s.sensors = true;
            s.os_battery = false;
            s.processes_services_drivers = false;
            s.startup_programs_updates = false;
            s.env_certs = false;
            s.security = false;
            s.benchmarks = true;
            break;
        case ReportProfile::SoftwareAndSecurity:
            s.summary = true;
            s.cpu = false;
            s.motherboard_bios_acpi = false;
            s.memory_spd = false;
            s.gpu_display = false;
            s.storage_smart = false;
            s.devices_network = false;
            s.sensors = false;
            s.os_battery = true;
            s.processes_services_drivers = true;
            s.startup_programs_updates = true;
            s.env_certs = true;
            s.security = true;
            s.benchmarks = false;
            break;
        case ReportProfile::FullComplete:
        case ReportProfile::Custom:
        default:
            break;
    }
    return s;
}

const char* ReportEngine::format_extension(ReportFormat fmt) noexcept {
    switch (fmt) {
        case ReportFormat::Txt:  return ".txt";
        case ReportFormat::Html: return ".html";
        case ReportFormat::Xml:  return ".xml";
        case ReportFormat::Csv:  return ".csv";
        case ReportFormat::Ini:  return ".ini";
    }
    return ".html";
}

const char* ReportEngine::format_name(ReportFormat fmt) noexcept {
    switch (fmt) {
        case ReportFormat::Txt:  return "Plain Text (TXT)";
        case ReportFormat::Html: return "HTML Report (HTML)";
        case ReportFormat::Xml:  return "Structured XML (XML)";
        case ReportFormat::Csv:  return "Spreadsheet CSV (CSV)";
        case ReportFormat::Ini:  return "Configuration Style (INI)";
    }
    return "HTML Report (HTML)";
}

ReportFormat ReportEngine::detect_format_from_path(const std::filesystem::path& path) noexcept {
    std::string ext = to_lower_ascii(path.extension().string());
    if (ext == ".txt" || ext == ".log") return ReportFormat::Txt;
    if (ext == ".xml") return ReportFormat::Xml;
    if (ext == ".csv") return ReportFormat::Csv;
    if (ext == ".ini") return ReportFormat::Ini;
    return ReportFormat::Html;
}

bool ReportEngine::parse_format(const std::string& text, ReportFormat& out) noexcept {
    std::string k = to_lower_ascii(text);
    if (k == "txt" || k == "text") { out = ReportFormat::Txt; return true; }
    if (k == "html" || k == "htm") { out = ReportFormat::Html; return true; }
    if (k == "xml") { out = ReportFormat::Xml; return true; }
    if (k == "csv") { out = ReportFormat::Csv; return true; }
    if (k == "ini") { out = ReportFormat::Ini; return true; }
    return false;
}

bool ReportEngine::parse_profile(const std::string& text, ReportProfile& out) noexcept {
    std::string k = to_lower_ascii(text);
    if (k == "summary" || k == "system") { out = ReportProfile::SystemSummary; return true; }
    if (k == "hardware" || k == "hw") { out = ReportProfile::HardwareOnly; return true; }
    if (k == "software" || k == "sw" || k == "audit") { out = ReportProfile::SoftwareAndSecurity; return true; }
    if (k == "full" || k == "all") { out = ReportProfile::FullComplete; return true; }
    if (k == "custom") { out = ReportProfile::Custom; return true; }
    return false;
}

std::string ReportEngine::current_timestamp_string() {
#ifdef _WIN32
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return fmt_str("%04u-%02u-%02u %02u:%02u:%02u",
                   st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
#else
    std::time_t now = std::time(nullptr);
    struct tm tmv{};
    localtime_r(&now, &tmv);
    return fmt_str("%04d-%02d-%02d %02d:%02d:%02d",
                   tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                   tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
#endif
}

std::filesystem::path ReportEngine::default_output_path(ReportFormat fmt) {
    std::filesystem::path base;
#ifdef _WIN32
    PWSTR docs = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs)) && docs) {
        base = std::filesystem::path(docs) / "Vortex64";
        CoTaskMemFree(docs);
    } else {
        base = std::filesystem::current_path();
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::string fname = fmt_str("Vortex64_Report_%04u%02u%02u_%02u%02u%02u%s",
                                st.wYear, st.wMonth, st.wDay,
                                st.wHour, st.wMinute, st.wSecond,
                                format_extension(fmt));
#else
    const char* home = std::getenv("HOME");
    base = home ? (std::filesystem::path(home) / "Documents" / "Vortex64") : std::filesystem::current_path();
    std::time_t now = std::time(nullptr);
    struct tm tmv{};
    localtime_r(&now, &tmv);
    std::string fname = fmt_str("Vortex64_Report_%04d%02d%02d_%02d%02d%02d%s",
                                tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                                tmv.tm_hour, tmv.tm_min, tmv.tm_sec,
                                format_extension(fmt));
#endif
    return base / fname;
}

std::string ReportEngine::generate(const ReportDataset& data, const ReportOptions& opts) {
    auto docs = build_sections(data, opts);
    switch (opts.format) {
        case ReportFormat::Txt:  return render_txt(docs, data, opts);
        case ReportFormat::Html: return render_html(docs, data, opts);
        case ReportFormat::Xml:  return render_xml(docs, data, opts);
        case ReportFormat::Csv:  return render_csv(docs);
        case ReportFormat::Ini:  return render_ini(docs, data);
    }
    return render_html(docs, data, opts);
}

bool ReportEngine::write_to_file(
    const std::filesystem::path& path,
    const ReportDataset& data,
    const ReportOptions& opts,
    std::string& out_error
) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    std::string payload = generate(data, opts);
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        out_error = "Failed to open output file for writing: " + path.string();
        return false;
    }
    ofs.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    ofs.flush();
    if (!ofs.good()) {
        out_error = "I/O error while writing report to: " + path.string();
        return false;
    }
    out_error.clear();
    return true;
}

} // namespace vortex64
