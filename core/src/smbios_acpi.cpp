#include "vortex64/smbios_acpi.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <filesystem>
#include <fstream>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace vortex64 {

namespace {

#pragma pack(push, 1)
struct RawSmbiosDataHeader {
    uint8_t  Used20CallingMethod;
    uint8_t  SMBIOSMajorVersion;
    uint8_t  SMBIOSMinorVersion;
    uint8_t  DmiRevision;
    uint32_t Length;
};

struct SmbiosStructHeader {
    uint8_t  type;
    uint8_t  length;
    uint16_t handle;
};

struct AcpiSdtHeader {
    char     signature[4];
    uint32_t length;
    uint8_t  revision;
    uint8_t  checksum;
    char     oem_id[6];
    char     oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
};

struct McfgAllocation {
    uint64_t base_address;
    uint16_t pci_segment;
    uint8_t  start_bus;
    uint8_t  end_bus;
    uint32_t reserved;
};
#pragma pack(pop)

std::string trim_str(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0' || s.back() == '\r' || s.back() == '\n')) {
        s.pop_back();
    }
    while (!s.empty() && s.front() == ' ') {
        s.erase(s.begin());
    }
    return s;
}

std::string get_smbios_string(const uint8_t* str_table, size_t max_bytes, uint8_t index) {
    if (index == 0 || str_table == nullptr || max_bytes == 0) {
        return {};
    }
    size_t pos = 0;
    uint8_t current = 1;
    while (pos < max_bytes) {
        if (str_table[pos] == 0) {
            break;
        }
        size_t len = strnlen(reinterpret_cast<const char*>(str_table + pos), max_bytes - pos);
        if (current == index) {
            return trim_str(std::string(reinterpret_cast<const char*>(str_table + pos), len));
        }
        pos += len + 1;
        ++current;
    }
    return {};
}

template <typename T>
T read_le(const uint8_t* p, size_t len, size_t offset, T fallback = T{}) {
    if (offset + sizeof(T) > len) {
        return fallback;
    }
    T val{};
    std::memcpy(&val, p + offset, sizeof(T));
    return val;
}

std::string smbios_memory_type_name(uint8_t code) {
    switch (code) {
        case 0x12: return "DDR";
        case 0x13: return "DDR2";
        case 0x14: return "DDR2 FB-DIMM";
        case 0x18: return "DDR3";
        case 0x1A: return "DDR4";
        case 0x1B: return "LPDDR";
        case 0x1C: return "LPDDR2";
        case 0x1D: return "LPDDR3";
        case 0x1E: return "LPDDR4";
        case 0x22: return "DDR5";
        case 0x23: return "LPDDR5";
        default:   return "Unknown";
    }
}

std::string format_smbios_uuid(const uint8_t* u) {
    char buf[40]{};
    std::snprintf(buf, sizeof(buf),
                  "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                  u[3], u[2], u[1], u[0], u[5], u[4], u[7], u[6],
                  u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
    return buf;
}

#ifdef _WIN32
uint32_t signature_to_dw(const char* sig4) {
    uint32_t v = 0;
    std::memcpy(&v, sig4, 4);
    return v;
}
#endif

} // namespace

#ifdef _WIN32

SmbiosInfo FirmwareDetector::detect_smbios() {
    SmbiosInfo out;
    constexpr DWORD RSMB = 0x52534D42; // 'RSMB'
    UINT size = GetSystemFirmwareTable(RSMB, 0, nullptr, 0);
    if (size < sizeof(RawSmbiosDataHeader)) {
        return out;
    }

    std::vector<uint8_t> raw(size);
    if (GetSystemFirmwareTable(RSMB, 0, raw.data(), size) != size) {
        return out;
    }

    RawSmbiosDataHeader hdr{};
    std::memcpy(&hdr, raw.data(), sizeof(hdr));
    out.major_version = hdr.SMBIOSMajorVersion;
    out.minor_version = hdr.SMBIOSMinorVersion;
    out.table_length  = hdr.Length;

    size_t pos = sizeof(RawSmbiosDataHeader);
    size_t end = std::min<size_t>(raw.size(), sizeof(RawSmbiosDataHeader) + hdr.Length);

    while (pos + sizeof(SmbiosStructHeader) <= end) {
        SmbiosStructHeader sh{};
        std::memcpy(&sh, raw.data() + pos, sizeof(sh));
        if (sh.length < sizeof(SmbiosStructHeader) || pos + sh.length > end) {
            break;
        }

        const uint8_t* struct_bytes = raw.data() + pos;
        const uint8_t* str_table = struct_bytes + sh.length;
        size_t max_str_bytes = end - (pos + sh.length);

        // Find end of string table (\0\0)
        size_t str_len = 0;
        if (max_str_bytes >= 2 && str_table[0] == 0 && str_table[1] == 0) {
            str_len = 2;
        } else {
            while (str_len + 1 < max_str_bytes) {
                if (str_table[str_len] == 0 && str_table[str_len + 1] == 0) {
                    str_len += 2;
                    break;
                }
                ++str_len;
            }
            if (str_len + 1 >= max_str_bytes) {
                str_len = max_str_bytes;
            }
        }

        switch (sh.type) {
            case 0: { // BIOS Information
                out.bios.vendor       = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x04));
                out.bios.version      = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x05));
                out.bios.release_date = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x08));
                uint8_t rom_sz = read_le<uint8_t>(struct_bytes, sh.length, 0x09);
                if (rom_sz != 0xFF) {
                    out.bios.rom_size_kb = (static_cast<uint32_t>(rom_sz) + 1U) * 64U;
                } else if (sh.length >= 0x1A) {
                    uint16_t ext_rom = read_le<uint16_t>(struct_bytes, sh.length, 0x18);
                    uint16_t unit = (ext_rom >> 14) & 0x3U;
                    uint32_t val = ext_rom & 0x3FFFU;
                    out.bios.rom_size_kb = (unit == 0) ? (val * 1024U) : (val * 1024U * 1024U);
                }
                break;
            }
            case 1: { // System Information
                out.system.manufacturer  = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x04));
                out.system.product_name  = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x05));
                out.system.version       = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x06));
                out.system.serial_number = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x07));
                if (sh.length >= 0x18) {
                    out.system.uuid = format_smbios_uuid(struct_bytes + 0x08);
                }
                if (sh.length >= 0x1B) {
                    out.system.sku    = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x19));
                    out.system.family = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x1A));
                }
                break;
            }
            case 2: { // Baseboard Information
                out.baseboard.manufacturer  = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x04));
                out.baseboard.product       = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x05));
                out.baseboard.version       = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x06));
                out.baseboard.serial_number = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x07));
                out.baseboard.asset_tag     = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x08));
                break;
            }
            case 3: { // Chassis Information
                out.chassis.manufacturer  = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x04));
                out.chassis.chassis_type  = read_le<uint8_t>(struct_bytes, sh.length, 0x05);
                out.chassis.version       = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x06));
                out.chassis.serial_number = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x07));
                break;
            }
            case 4: { // Processor Information
                SmbiosProcessorInfo proc;
                proc.socket_designation = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x04));
                proc.manufacturer       = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x07));
                proc.version            = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x10));
                proc.external_clock_mhz = read_le<uint16_t>(struct_bytes, sh.length, 0x12);
                proc.max_speed_mhz      = read_le<uint16_t>(struct_bytes, sh.length, 0x14);
                proc.current_speed_mhz  = read_le<uint16_t>(struct_bytes, sh.length, 0x16);
                proc.core_count         = read_le<uint8_t>(struct_bytes, sh.length, 0x23);
                proc.thread_count       = read_le<uint8_t>(struct_bytes, sh.length, 0x25);
                if (proc.core_count == 0xFF && sh.length >= 0x2C) {
                    proc.core_count = read_le<uint16_t>(struct_bytes, sh.length, 0x2A);
                }
                if (proc.thread_count == 0xFF && sh.length >= 0x30) {
                    proc.thread_count = read_le<uint16_t>(struct_bytes, sh.length, 0x2E);
                }
                out.processors.push_back(std::move(proc));
                break;
            }
            case 16: { // Physical Memory Array
                uint32_t max_kb = read_le<uint32_t>(struct_bytes, sh.length, 0x07);
                if (max_kb != 0x80000000U) {
                    out.max_memory_capacity_mb += max_kb / 1024U;
                } else if (sh.length >= 0x17) {
                    out.max_memory_capacity_mb += read_le<uint64_t>(struct_bytes, sh.length, 0x0F) / (1024ULL * 1024ULL);
                }
                out.memory_slots += read_le<uint16_t>(struct_bytes, sh.length, 0x0D);
                break;
            }
            case 17: { // Memory Device
                SmbiosMemoryDevice mem;
                mem.total_width_bits = read_le<uint16_t>(struct_bytes, sh.length, 0x08);
                mem.data_width_bits  = read_le<uint16_t>(struct_bytes, sh.length, 0x0A);
                uint16_t size16      = read_le<uint16_t>(struct_bytes, sh.length, 0x0C);
                if (size16 == 0x7FFFU && sh.length >= 0x20) {
                    mem.size_mb = read_le<uint32_t>(struct_bytes, sh.length, 0x1C) & 0x7FFFFFFFU;
                } else if (size16 != 0 && size16 != 0xFFFFU) {
                    mem.size_mb = (size16 & 0x8000U) ? ((size16 & 0x7FFFU) / 1024U) : size16;
                }
                mem.device_locator = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x10));
                mem.bank_locator   = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x11));
                mem.memory_type    = smbios_memory_type_name(read_le<uint8_t>(struct_bytes, sh.length, 0x12));
                mem.speed_mts      = read_le<uint16_t>(struct_bytes, sh.length, 0x15);
                mem.manufacturer   = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x17));
                mem.serial_number  = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x18));
                mem.part_number    = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x1A));
                if (sh.length >= 0x22) {
                    mem.configured_speed_mts = read_le<uint16_t>(struct_bytes, sh.length, 0x20);
                }
                if (sh.length >= 0x28) {
                    mem.configured_voltage_mv = read_le<uint16_t>(struct_bytes, sh.length, 0x26);
                }
                if (sh.length >= 0x58 && mem.speed_mts == 0xFFFFU) {
                    mem.speed_mts = read_le<uint32_t>(struct_bytes, sh.length, 0x54);
                }
                if (sh.length >= 0x5C && mem.configured_speed_mts == 0xFFFFU) {
                    mem.configured_speed_mts = read_le<uint32_t>(struct_bytes, sh.length, 0x58);
                }
                out.memory_devices.push_back(std::move(mem));
                break;
            }
            case 127: // End-of-table
                return out;
            default:
                break;
        }

        pos += sh.length + str_len;
    }

    return out;
}

AcpiInfo FirmwareDetector::detect_acpi() {
    AcpiInfo out;
    constexpr DWORD ACPI = 0x41435049; // 'ACPI'

    UINT enum_bytes = EnumSystemFirmwareTables(ACPI, nullptr, 0);
    if (enum_bytes == 0) {
        return out;
    }

    std::vector<uint32_t> table_ids(enum_bytes / sizeof(uint32_t));
    UINT written = EnumSystemFirmwareTables(ACPI, table_ids.data(), enum_bytes);
    size_t count = written / sizeof(uint32_t);

    for (size_t i = 0; i < count; ++i) {
        uint32_t sig_id = table_ids[i];
        UINT tlen = GetSystemFirmwareTable(ACPI, sig_id, nullptr, 0);
        if (tlen < sizeof(AcpiSdtHeader)) {
            continue;
        }

        std::vector<uint8_t> tbuf(tlen);
        if (GetSystemFirmwareTable(ACPI, sig_id, tbuf.data(), tlen) != tlen) {
            continue;
        }

        AcpiSdtHeader sdt{};
        std::memcpy(&sdt, tbuf.data(), sizeof(sdt));

        AcpiTableSummary sum;
        sum.signature    = trim_str(std::string(sdt.signature, 4));
        sum.length       = sdt.length;
        sum.revision     = sdt.revision;
        sum.oem_id       = trim_str(std::string(sdt.oem_id, 6));
        sum.oem_table_id = trim_str(std::string(sdt.oem_table_id, 8));
        sum.oem_revision = sdt.oem_revision;
        out.tables.push_back(sum);

        if (sig_id == signature_to_dw("MCFG") && tlen >= 44) {
            size_t offset = 44;
            while (offset + sizeof(McfgAllocation) <= tlen) {
                McfgAllocation alloc{};
                std::memcpy(&alloc, tbuf.data() + offset, sizeof(alloc));
                out.ecam_segments.push_back({
                    alloc.base_address,
                    alloc.pci_segment,
                    alloc.start_bus,
                    alloc.end_bus
                });
                offset += sizeof(McfgAllocation);
            }
        } else if (sig_id == signature_to_dw("FACP") && tlen >= 80) {
            out.fadt_pm_profile    = tbuf[45];
            out.fadt_pm_timer_port = read_le<uint32_t>(tbuf.data(), tlen, 76);
        } else if (sig_id == signature_to_dw("APIC") && tlen >= 44) {
            size_t offset = 44;
            while (offset + 2 <= tlen) {
                uint8_t entry_type = tbuf[offset];
                uint8_t entry_len  = tbuf[offset + 1];
                if (entry_len < 2 || offset + entry_len > tlen) {
                    break;
                }
                if (entry_type == 0 || entry_type == 9) { // Processor Local APIC / x2APIC
                    if (entry_type == 0 && entry_len >= 8 && (tbuf[offset + 4] & 1U)) {
                        out.madt_local_apics++;
                    } else if (entry_type == 9 && entry_len >= 16 && (tbuf[offset + 8] & 1U)) {
                        out.madt_local_apics++;
                    }
                } else if (entry_type == 1) { // I/O APIC
                    out.madt_io_apics++;
                }
                offset += entry_len;
            }
        }
    }

    return out;
}

#else // Linux /sys/firmware/dmi & /sys/class/dmi/id + /sys/firmware/acpi/tables

namespace {

std::string read_dmi_id_file(const char* name) {
    std::ifstream f(std::string("/sys/class/dmi/id/") + name);
    std::string val;
    if (std::getline(f, val)) {
        while (!val.empty() && (val.back() == '\r' || val.back() == '\n' || val.back() == ' ')) val.pop_back();
    }
    return val;
}

std::vector<uint8_t> read_binary_file(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f.is_open()) return {};
    auto sz = f.tellg();
    if (sz <= 0 || sz > 16 * 1024 * 1024) return {};
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) return {};
    return buf;
}

} // namespace

SmbiosInfo FirmwareDetector::detect_smbios() {
    SmbiosInfo out;
    auto ep = read_binary_file("/sys/firmware/dmi/tables/smbios_entry_point");
    auto dmi = read_binary_file("/sys/firmware/dmi/tables/DMI");
    if (ep.size() >= 8) {
        if (std::memcmp(ep.data(), "_SM_", 4) == 0 && ep.size() >= 8) {
            out.major_version = ep[6];
            out.minor_version = ep[7];
        } else if (std::memcmp(ep.data(), "_SM3_", 5) == 0 && ep.size() >= 9) {
            out.major_version = ep[7];
            out.minor_version = ep[8];
        }
    }
    out.table_length = static_cast<uint32_t>(dmi.size());

    if (!dmi.empty()) {
        size_t pos = 0;
        size_t end = dmi.size();
        while (pos + sizeof(SmbiosStructHeader) <= end) {
            SmbiosStructHeader sh{};
            std::memcpy(&sh, dmi.data() + pos, sizeof(sh));
            if (sh.length < sizeof(SmbiosStructHeader) || pos + sh.length > end) break;
            const uint8_t* struct_bytes = dmi.data() + pos;
            const uint8_t* str_table = struct_bytes + sh.length;
            size_t max_str_bytes = end - (pos + sh.length);
            size_t str_len = 0;
            if (max_str_bytes >= 2 && str_table[0] == 0 && str_table[1] == 0) {
                str_len = 2;
            } else {
                while (str_len + 1 < max_str_bytes) {
                    if (str_table[str_len] == 0 && str_table[str_len + 1] == 0) { str_len += 2; break; }
                    ++str_len;
                }
                if (str_len + 1 >= max_str_bytes) str_len = max_str_bytes;
            }

            switch (sh.type) {
                case 0:
                    out.bios.vendor = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x04));
                    out.bios.version = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x05));
                    out.bios.release_date = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x08));
                    break;
                case 1:
                    out.system.manufacturer = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x04));
                    out.system.product_name = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x05));
                    out.system.version = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x06));
                    out.system.serial_number = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x07));
                    if (sh.length >= 0x18) out.system.uuid = format_smbios_uuid(struct_bytes + 0x08);
                    break;
                case 2:
                    out.baseboard.manufacturer = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x04));
                    out.baseboard.product = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x05));
                    out.baseboard.version = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x06));
                    out.baseboard.serial_number = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x07));
                    break;
                case 16: {
                    uint32_t max_kb = read_le<uint32_t>(struct_bytes, sh.length, 0x07);
                    out.max_memory_capacity_mb = (max_kb != 0x80000000U)
                        ? (max_kb / 1024ULL) : (read_le<uint64_t>(struct_bytes, sh.length, 0x0F) / (1024ULL * 1024ULL));
                    out.memory_slots = read_le<uint16_t>(struct_bytes, sh.length, 0x0D);
                    break;
                }
                case 17: {
                    SmbiosMemoryDevice mem;
                    uint16_t size16 = read_le<uint16_t>(struct_bytes, sh.length, 0x0C);
                    mem.size_mb = (size16 == 0x7FFFU && sh.length >= 0x20)
                        ? read_le<uint32_t>(struct_bytes, sh.length, 0x1C)
                        : ((size16 == 0 || size16 == 0xFFFFU) ? 0ULL : ((size16 & 0x8000U) ? ((size16 & 0x7FFFU) / 1024U) : size16));
                    mem.device_locator = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x10));
                    mem.bank_locator = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x11));
                    mem.memory_type = smbios_memory_type_name(read_le<uint8_t>(struct_bytes, sh.length, 0x12));
                    mem.speed_mts = read_le<uint16_t>(struct_bytes, sh.length, 0x15);
                    mem.manufacturer = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x17));
                    mem.part_number = get_smbios_string(str_table, str_len, read_le<uint8_t>(struct_bytes, sh.length, 0x1A));
                    if (sh.length >= 0x22) mem.configured_speed_mts = read_le<uint16_t>(struct_bytes, sh.length, 0x20);
                    out.memory_devices.push_back(std::move(mem));
                    break;
                }
                case 127: return out;
                default: break;
            }
            pos += sh.length + str_len;
        }
        return out;
    }

    // Non-root fallback via world-readable /sys/class/dmi/id/*
    out.bios.vendor = read_dmi_id_file("bios_vendor");
    out.bios.version = read_dmi_id_file("bios_version");
    out.bios.release_date = read_dmi_id_file("bios_date");
    out.system.manufacturer = read_dmi_id_file("sys_vendor");
    out.system.product_name = read_dmi_id_file("product_name");
    out.system.version = read_dmi_id_file("product_version");
    out.baseboard.manufacturer = read_dmi_id_file("board_vendor");
    out.baseboard.product = read_dmi_id_file("board_name");
    out.baseboard.version = read_dmi_id_file("board_version");
    return out;
}

AcpiInfo FirmwareDetector::detect_acpi() {
    AcpiInfo out;
    std::error_code ec;
    std::filesystem::path acpi_dir("/sys/firmware/acpi/tables");
    if (!std::filesystem::exists(acpi_dir, ec)) return out;

    for (const auto& entry : std::filesystem::directory_iterator(acpi_dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        auto tbuf = read_binary_file(entry.path());
        if (tbuf.size() < sizeof(AcpiSdtHeader)) continue;
        AcpiSdtHeader sdt{};
        std::memcpy(&sdt, tbuf.data(), sizeof(sdt));

        AcpiTableSummary sum;
        sum.signature = trim_str(std::string(sdt.signature, 4));
        sum.length = sdt.length;
        sum.revision = sdt.revision;
        sum.oem_id = trim_str(std::string(sdt.oem_id, 6));
        sum.oem_table_id = trim_str(std::string(sdt.oem_table_id, 8));
        sum.oem_revision = sdt.oem_revision;
        out.tables.push_back(sum);

        if (sum.signature == "MCFG" && tbuf.size() >= 44) {
            size_t offset = 44;
            while (offset + sizeof(McfgAllocation) <= tbuf.size()) {
                McfgAllocation alloc{};
                std::memcpy(&alloc, tbuf.data() + offset, sizeof(alloc));
                out.ecam_segments.push_back({alloc.base_address, alloc.pci_segment, alloc.start_bus, alloc.end_bus});
                offset += sizeof(McfgAllocation);
            }
        } else if (sum.signature == "FACP" && tbuf.size() >= 80) {
            out.fadt_pm_profile = tbuf[45];
            out.fadt_pm_timer_port = read_le<uint32_t>(tbuf.data(), tbuf.size(), 76);
        } else if (sum.signature == "APIC" && tbuf.size() >= 44) {
            size_t offset = 44;
            while (offset + 2 <= tbuf.size()) {
                uint8_t et = tbuf[offset], el = tbuf[offset + 1];
                if (el < 2 || offset + el > tbuf.size()) break;
                if ((et == 0 && el >= 8 && (tbuf[offset + 4] & 1U)) || (et == 9 && el >= 16 && (tbuf[offset + 8] & 1U))) {
                    out.madt_local_apics++;
                } else if (et == 1) {
                    out.madt_io_apics++;
                }
                offset += el;
            }
        }
    }
    return out;
}

#endif

} // namespace vortex64
