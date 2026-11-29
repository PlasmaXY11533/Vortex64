#include "vortex64/memory_spd.hpp"
#include "vortex64/driver_interface.hpp"

#ifndef _WIN32
#include <filesystem>
#include <fstream>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

namespace vortex64 {

namespace {

// Intel/AMD SMBus host controller register offsets
constexpr uint16_t SMBHSTSTS = 0x00;
constexpr uint16_t SMBHSTCNT = 0x02;
constexpr uint16_t SMBHSTCMD = 0x03;
constexpr uint16_t SMBXMITADD = 0x04;
constexpr uint16_t SMBHSTDAT0 = 0x05;

std::string lookup_jedec_vendor(uint8_t cont_bank, uint8_t id_byte) {
    uint16_t key = static_cast<uint16_t>(((cont_bank & 0x7FU) << 8) | id_byte);
    switch (key) {
        case 0x002C: return "Micron Technology";
        case 0x00AD: return "SK Hynix";
        case 0x00CE: return "Samsung";
        case 0x00C1: return "Infineon";
        case 0x009B: return "Crucial";
        case 0x0198: return "Kingston";
        case 0x029E: return "Corsair";
        case 0x030B: return "Nanya Technology";
        case 0x04CB: return "ADATA";
        case 0x04CD: return "G.Skill";
        case 0x04EF: return "Team Group";
        case 0x059B: return "Crucial / Micron";
        case 0x0691: return "CXMT";
        default: {
            char buf[32]{};
            std::snprintf(buf, sizeof(buf), "JEDEC %02X:%02X", cont_bank & 0x7FU, id_byte);
            return buf;
        }
    }
}

std::string decode_ascii_field(const std::vector<uint8_t>& spd, size_t offset, size_t len) {
    if (offset + len > spd.size()) return {};
    std::string s;
    for (size_t i = 0; i < len; ++i) {
        uint8_t c = spd[offset + i];
        if (c >= 0x20 && c <= 0x7E) {
            s.push_back(static_cast<char>(c));
        }
    }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    return s;
}

bool smbus_wait_ready(DriverInterface& drv, uint16_t io_base) {
    for (int i = 0; i < 25; ++i) {
        auto st = drv.read_io_u8(static_cast<uint16_t>(io_base + SMBHSTSTS));
        if (!st) return false;
        if ((*st & 0x01U) == 0) { // HOST_BUSY cleared
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

std::optional<uint8_t> smbus_read_byte_data(DriverInterface& drv, uint16_t io_base, uint8_t i2c_addr, uint8_t reg) {
    // Clear previous status bits (0xFF or 0x1E)
    drv.write_io_u8(static_cast<uint16_t>(io_base + SMBHSTSTS), 0xFF);
    if (!smbus_wait_ready(drv, io_base)) {
        return std::nullopt;
    }

    drv.write_io_u8(static_cast<uint16_t>(io_base + SMBXMITADD), static_cast<uint8_t>((i2c_addr << 1) | 0x01U));
    drv.write_io_u8(static_cast<uint16_t>(io_base + SMBHSTCMD), reg);
    // Byte Data protocol (0x08) + Start (0x40) = 0x48
    drv.write_io_u8(static_cast<uint16_t>(io_base + SMBHSTCNT), 0x48);

    for (int i = 0; i < 30; ++i) {
        auto st = drv.read_io_u8(static_cast<uint16_t>(io_base + SMBHSTSTS));
        if (!st) return std::nullopt;
        if (*st & 0x1CU) { // DEV_ERR / BUS_ERR / FAILED
            drv.write_io_u8(static_cast<uint16_t>(io_base + SMBHSTSTS), 0xFF);
            return std::nullopt;
        }
        if ((*st & 0x02U) || ((*st & 0x01U) == 0 && i > 0)) { // INTR or completed
            auto data = drv.read_io_u8(static_cast<uint16_t>(io_base + SMBHSTDAT0));
            drv.write_io_u8(static_cast<uint16_t>(io_base + SMBHSTSTS), 0xFF);
            return data;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return std::nullopt;
}

bool smbus_write_byte_data(DriverInterface& drv, uint16_t io_base, uint8_t i2c_addr, uint8_t reg, uint8_t val) {
    drv.write_io_u8(static_cast<uint16_t>(io_base + SMBHSTSTS), 0xFF);
    if (!smbus_wait_ready(drv, io_base)) {
        return false;
    }

    drv.write_io_u8(static_cast<uint16_t>(io_base + SMBXMITADD), static_cast<uint8_t>(i2c_addr << 1));
    drv.write_io_u8(static_cast<uint16_t>(io_base + SMBHSTCMD), reg);
    drv.write_io_u8(static_cast<uint16_t>(io_base + SMBHSTDAT0), val);
    drv.write_io_u8(static_cast<uint16_t>(io_base + SMBHSTCNT), 0x48);

    for (int i = 0; i < 30; ++i) {
        auto st = drv.read_io_u8(static_cast<uint16_t>(io_base + SMBHSTSTS));
        if (!st) return false;
        if (*st & 0x1CU) {
            drv.write_io_u8(static_cast<uint16_t>(io_base + SMBHSTSTS), 0xFF);
            return false;
        }
        if ((*st & 0x02U) || ((*st & 0x01U) == 0 && i > 0)) {
            drv.write_io_u8(static_cast<uint16_t>(io_base + SMBHSTSTS), 0xFF);
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

bool find_smbus_controller(DriverInterface& drv, std::string& out_name, uint16_t& out_io_base) {
    // Scan PCI Bus 0 for Class 0x0C, Subclass 0x05 (SMBus)
    for (uint8_t dev = 0; dev < 32; ++dev) {
        for (uint8_t fn = 0; fn < 8; ++fn) {
            auto id = drv.read_pci_u32(0, 0, dev, fn, 0x00);
            if (!id || *id == 0xFFFFFFFFU) {
                if (fn == 0) break;
                continue;
            }
            uint16_t vid = static_cast<uint16_t>(*id & 0xFFFFU);
            uint16_t did = static_cast<uint16_t>((*id >> 16) & 0xFFFFU);

            auto class_reg = drv.read_pci_u32(0, 0, dev, fn, 0x08);
            if (!class_reg) continue;
            uint8_t base_cls = static_cast<uint8_t>((*class_reg >> 24) & 0xFFU);
            uint8_t sub_cls  = static_cast<uint8_t>((*class_reg >> 16) & 0xFFU);

            if (base_cls == 0x0C && sub_cls == 0x05) {
                if (vid == 0x8086) { // Intel PCH SMBus
                    auto bar4 = drv.read_pci_u32(0, 0, dev, fn, 0x20);
                    auto hostc = drv.read_pci_u32(0, 0, dev, fn, 0x40);
                    if (bar4 && (*bar4 & 0x01U)) {
                        uint16_t io = static_cast<uint16_t>(*bar4 & 0xFFE0U);
                        if (io != 0 && hostc && (*hostc & 0x01U)) {
                            char buf[64]{};
                            std::snprintf(buf, sizeof(buf), "Intel PCH SMBus (DID 0x%04X)", did);
                            out_name = buf;
                            out_io_base = io;
                            return true;
                        }
                    }
                } else if (vid == 0x1022) { // AMD FCH SMBus
                    // Read PMIO SMBus base from 0xCD6/0xCD7 index 0x00..0x01 or standard 0x0B00
                    auto lo = drv.read_io_indexed(0xCD6, 0xCD7, 0x00);
                    auto hi = drv.read_io_indexed(0xCD6, 0xCD7, 0x01);
                    uint16_t io = 0x0B00;
                    if (lo && hi) {
                        uint16_t probed = static_cast<uint16_t>((*hi << 8) | (*lo & 0xE0U));
                        if (probed >= 0x0100 && probed != 0xFFE0) {
                            io = probed;
                        }
                    }
                    char buf[64]{};
                    std::snprintf(buf, sizeof(buf), "AMD FCH SMBus (DID 0x%04X)", did);
                    out_name = buf;
                    out_io_base = io;
                    return true;
                }
            }

            if (fn == 0) {
                auto hdr = drv.read_pci_u32(0, 0, dev, 0, 0x0C);
                if (!hdr || ((*hdr >> 16) & 0x80U) == 0) {
                    break;
                }
            }
        }
    }
    return false;
}

uint32_t ns_to_clocks(double ns, uint32_t mts) {
    if (ns <= 0.0 || mts == 0) return 0;
    double tck_ns = 2000.0 / static_cast<double>(mts);
    return static_cast<uint32_t>(std::ceil((ns - 0.01) / tck_ns));
}

void probe_imc_timings(DriverInterface& drv, MemoryAndSpdInfo& out) {
    // Probe Intel Client MCHBAR (PCI 00:00.0 offset 0x48) if Intel host bridge
    auto host = drv.read_pci_u32(0, 0, 0, 0, 0x00);
    if (!host) return;
    uint16_t vid = static_cast<uint16_t>(*host & 0xFFFFU);

    if (vid == 0x8086) {
        auto mch_lo = drv.read_pci_u32(0, 0, 0, 0, 0x48);
        auto mch_hi = drv.read_pci_u32(0, 0, 0, 0, 0x4C);
        if (mch_lo && (*mch_lo & 1U)) {
            uint64_t mchbar = (static_cast<uint64_t>(mch_hi.value_or(0)) << 32) | (*mch_lo & 0xFFFF8000ULL);
            uint32_t tc0 = 0;
            if (mchbar != 0 && drv.read_phys_mem(mchbar + 0x5000 + 0x400, &tc0, sizeof(tc0))) {
                // Best-effort Skylake..Raptor Lake MC_CH0_CR_TC_PRE_0_0_0_MCHBAR
                if (tc0 != 0 && tc0 != 0xFFFFFFFFU) {
                    ImcChannelTimings ch;
                    ch.channel_index = 0;
                    ch.active = true;
                    ch.trp  = tc0 & 0x3FU;
                    ch.trcd = (tc0 >> 8) & 0x3FU;
                    ch.tras = (tc0 >> 16) & 0x7FU;
                    uint32_t tc1 = 0;
                    if (drv.read_phys_mem(mchbar + 0x5000 + 0x404, &tc1, sizeof(tc1))) {
                        ch.tcl = (tc1 >> 16) & 0x3FU;
                    }
                    if (ch.tcl > 4 && ch.tcl < 80) {
                        out.imc_channels.push_back(ch);
                    }
                }
            }
        }
    } else if (vid == 0x1022) {
        // AMD Zen SMN UMC Channel 0 (0x50200, 0x50204) via PCI 00:00.0 Reg 0x60/0x64
        auto read_smn = [&](uint32_t addr) -> std::optional<uint32_t> {
            if (!drv.write_pci_config(0, 0, 0, 0, 0x60, &addr, 4)) return std::nullopt;
            return drv.read_pci_u32(0, 0, 0, 0, 0x64);
        };
        for (uint32_t ch_idx = 0; ch_idx < 2; ++ch_idx) {
            uint32_t base = 0x50000U + ch_idx * 0x100000U;
            auto dram_cfg = read_smn(base + 0x200);
            auto tim0 = read_smn(base + 0x204);
            if (dram_cfg && tim0 && *dram_cfg != 0 && *dram_cfg != 0xFFFFFFFFU) {
                ImcChannelTimings ch;
                ch.channel_index = ch_idx;
                ch.active = true;
                uint32_t ratio = *dram_cfg & 0x7FU;
                if (ratio >= 6 && ratio <= 120) {
                    ch.dram_freq_mhz = static_cast<uint32_t>(std::lround(ratio * 33.3333));
                }
                ch.tcl  = (*tim0) & 0x3FU;
                ch.tras = (*tim0 >> 8) & 0x7FU;
                ch.trcd = (*tim0 >> 16) & 0x3FU;
                ch.trp  = (*tim0 >> 24) & 0x3FU;
                if (ch.tcl > 4 && ch.tcl < 80) {
                    out.imc_channels.push_back(ch);
                }
            }
        }
    }
}

} // namespace

SpdModuleInfo MemorySpdDetector::decode_spd_bytes(uint8_t smbus_addr, const std::vector<uint8_t>& spd) {
    SpdModuleInfo mod;
    mod.smbus_address = smbus_addr;
    mod.raw_spd = spd;
    if (spd.size() < 256) {
        return mod;
    }

    uint8_t mem_type = spd[2];
    if (mem_type == 0x0C) { // DDR4
        mod.present = true;
        mod.memory_type = "DDR4";

        double mtb_ns = 0.125; // 125 ps standard MTB
        double ftb_ns = 0.001; // 1 ps standard FTB

        double tck_min = static_cast<double>(spd[18]) * mtb_ns + static_cast<double>(static_cast<int8_t>(spd[125])) * ftb_ns;
        if (tck_min > 0.2) {
            mod.jedec_mts = static_cast<uint32_t>(std::lround(2000.0 / tck_min));
        }

        mod.tcl_ns  = static_cast<double>(spd[24]) * mtb_ns + static_cast<double>(static_cast<int8_t>(spd[123])) * ftb_ns;
        mod.trcd_ns = static_cast<double>(spd[25]) * mtb_ns + static_cast<double>(static_cast<int8_t>(spd[122])) * ftb_ns;
        mod.trp_ns  = static_cast<double>(spd[26]) * mtb_ns + static_cast<double>(static_cast<int8_t>(spd[121])) * ftb_ns;
        uint16_t tras_mtb = static_cast<uint16_t>(((spd[27] & 0x0FU) << 8) | spd[28]);
        mod.tras_ns = static_cast<double>(tras_mtb) * mtb_ns;

        mod.cl  = ns_to_clocks(mod.tcl_ns, mod.jedec_mts);
        mod.rcd = ns_to_clocks(mod.trcd_ns, mod.jedec_mts);
        mod.rp  = ns_to_clocks(mod.trp_ns, mod.jedec_mts);
        mod.ras = ns_to_clocks(mod.tras_ns, mod.jedec_mts);

        // Density calculation (JEDEC DDR4)
        uint32_t die_cap_mbits = 256U << (spd[4] & 0x0FU);
        uint32_t prim_bus_bits = 8U << (spd[13] & 0x07U);
        uint32_t dev_width_bits = 4U << (spd[12] & 0x07U);
        uint32_t ranks = ((spd[12] >> 3) & 0x07U) + 1U;
        if (dev_width_bits > 0) {
            mod.capacity_mb = (static_cast<uint64_t>(die_cap_mbits) / 8ULL) * (prim_bus_bits / dev_width_bits) * ranks;
        }

        if (spd.size() >= 384) {
            mod.manufacturer = lookup_jedec_vendor(spd[320], spd[321]);
            auto bcd = [](uint8_t v) -> uint8_t { return static_cast<uint8_t>(((v >> 4) * 10) + (v & 0x0F)); };
            mod.manufacture_year = static_cast<uint16_t>(2000 + bcd(spd[323]));
            mod.manufacture_week = bcd(spd[324]);
            char sn[16]{};
            std::snprintf(sn, sizeof(sn), "%02X%02X%02X%02X", spd[325], spd[326], spd[327], spd[328]);
            mod.serial_number = sn;
            mod.part_number = decode_ascii_field(spd, 329, 20);

            // Check XMP 2.0 signature (bytes 384..385 == 0x0C 0x4A)
            if (spd.size() >= 440 && spd[384] == 0x0C && spd[385] == 0x4A && (spd[386] & 0x01U)) {
                mod.has_xmp = true;
                double xmp_tck = static_cast<double>(spd[396]) * mtb_ns + static_cast<double>(static_cast<int8_t>(spd[431])) * ftb_ns;
                if (xmp_tck > 0.2) {
                    mod.xmp_mts = static_cast<uint32_t>(std::lround(2000.0 / xmp_tck));
                }
                uint8_t vdd = spd[393];
                mod.xmp_voltage = static_cast<double>((vdd >> 7) & 1U) + static_cast<double>(vdd & 0x7FU) * 0.01;
            }
        }
    } else if (mem_type == 0x12) { // DDR5
        mod.present = true;
        mod.memory_type = "DDR5";

        uint16_t tck_ps = static_cast<uint16_t>(spd[20] | (spd[21] << 8));
        if (tck_ps > 100) {
            mod.jedec_mts = static_cast<uint32_t>(std::lround(2'000'000.0 / static_cast<double>(tck_ps)));
        }
        uint16_t taa_ps  = static_cast<uint16_t>(spd[30] | (spd[31] << 8));
        uint16_t trcd_ps = static_cast<uint16_t>(spd[32] | (spd[33] << 8));
        uint16_t trp_ps  = static_cast<uint16_t>(spd[34] | (spd[35] << 8));
        uint16_t tras_ps = static_cast<uint16_t>(spd[36] | (spd[37] << 8));

        mod.tcl_ns  = static_cast<double>(taa_ps) / 1000.0;
        mod.trcd_ns = static_cast<double>(trcd_ps) / 1000.0;
        mod.trp_ns  = static_cast<double>(trp_ps) / 1000.0;
        mod.tras_ns = static_cast<double>(tras_ps) / 1000.0;

        mod.cl  = ns_to_clocks(mod.tcl_ns, mod.jedec_mts);
        mod.rcd = ns_to_clocks(mod.trcd_ns, mod.jedec_mts);
        mod.rp  = ns_to_clocks(mod.trp_ns, mod.jedec_mts);
        mod.ras = ns_to_clocks(mod.tras_ns, mod.jedec_mts);

        if (spd.size() >= 550) {
            mod.manufacturer = lookup_jedec_vendor(spd[512], spd[513]);
            auto bcd = [](uint8_t v) -> uint8_t { return static_cast<uint8_t>(((v >> 4) * 10) + (v & 0x0F)); };
            mod.manufacture_year = static_cast<uint16_t>(2000 + bcd(spd[515]));
            mod.manufacture_week = bcd(spd[516]);
            char sn[16]{};
            std::snprintf(sn, sizeof(sn), "%02X%02X%02X%02X", spd[517], spd[518], spd[519], spd[520]);
            mod.serial_number = sn;
            mod.part_number = decode_ascii_field(spd, 521, 30);
        }
        if (spd.size() >= 768 && spd[640] == 0x0C && spd[641] == 0x4A) {
            mod.has_xmp = true;
        }
        if (spd.size() >= 896 && spd[832] == 'E' && spd[833] == 'X' && spd[834] == 'P' && spd[835] == 'O') {
            mod.has_expo = true;
        }
    }

    return mod;
}

MemoryAndSpdInfo MemorySpdDetector::detect(DriverInterface* driver, const SmbiosInfo& smbios) {
    MemoryAndSpdInfo out;

#ifndef _WIN32
    // Linux native sysfs SPD EEPROM reader (ee1004 / spd5118 / at24 drivers)
    std::error_code ec;
    std::filesystem::path i2c_dir("/sys/bus/i2c/devices");
    if (std::filesystem::exists(i2c_dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(i2c_dir, ec)) {
            std::filesystem::path eep = entry.path() / "eeprom";
            if (!std::filesystem::exists(eep, ec)) continue;
            std::ifstream f(eep, std::ios::binary | std::ios::ate);
            if (!f.is_open()) continue;
            auto sz = f.tellg();
            if (sz < 128 || sz > 2048) continue;
            f.seekg(0, std::ios::beg);
            std::vector<uint8_t> spd(static_cast<size_t>(sz));
            if (f.read(reinterpret_cast<char*>(spd.data()), sz)) {
                auto mod = decode_spd_bytes(static_cast<uint8_t>(0x50 + out.spd_modules.size()), spd);
                if (mod.present) out.spd_modules.push_back(std::move(mod));
            }
        }
    }
    if (!out.spd_modules.empty()) {
        out.smbus_detected = true;
        out.smbus_controller_name = "Linux I2C/SMBus SPD Sysfs";
        (void)smbios;
        return out;
    }
#endif

    if (driver == nullptr || !driver->is_open()) {
        out.driver_required_note = true;
        return out;
    }

    {
        auto pci_guard = driver->acquire_pci_lock(1500);
        out.smbus_detected = find_smbus_controller(*driver, out.smbus_controller_name, out.smbus_io_base);
        probe_imc_timings(*driver, out);
    }

    if (out.smbus_detected && out.smbus_io_base != 0) {
        auto smbus_guard = driver->acquire_smbus_lock(2000);
        if (smbus_guard.is_locked()) {
            for (uint8_t addr = 0x50; addr <= 0x57; ++addr) {
                auto first = smbus_read_byte_data(*driver, out.smbus_io_base, addr, 0x00);
                auto type_b = smbus_read_byte_data(*driver, out.smbus_io_base, addr, 0x02);
                if (!first || !type_b || (*type_b != 0x0C && *type_b != 0x12)) {
                    continue;
                }

                std::vector<uint8_t> spd;
                if (*type_b == 0x0C) {
                    // DDR4: 512 bytes via SPA0 (0x36) / SPA1 (0x37) page select
                    spd.resize(512, 0);
                    smbus_write_byte_data(*driver, out.smbus_io_base, 0x36, 0x00, 0x00);
                    for (uint16_t b = 0; b < 256; ++b) {
                        spd[b] = smbus_read_byte_data(*driver, out.smbus_io_base, addr, static_cast<uint8_t>(b)).value_or(0);
                    }
                    smbus_write_byte_data(*driver, out.smbus_io_base, 0x37, 0x00, 0x00);
                    for (uint16_t b = 0; b < 256; ++b) {
                        spd[256 + b] = smbus_read_byte_data(*driver, out.smbus_io_base, addr, static_cast<uint8_t>(b)).value_or(0);
                    }
                    smbus_write_byte_data(*driver, out.smbus_io_base, 0x36, 0x00, 0x00);
                } else {
                    // DDR5: 1024 bytes via MR11 (reg 0x0B) page select (7-bit address mode)
                    spd.resize(1024, 0);
                    for (uint8_t page = 0; page < 8; ++page) {
                        smbus_write_byte_data(*driver, out.smbus_io_base, addr, 0x0B, page);
                        for (uint16_t b = 0; b < 128; ++b) {
                            spd[page * 128 + b] = smbus_read_byte_data(
                                *driver, out.smbus_io_base, addr, static_cast<uint8_t>(0x80 + b)).value_or(0);
                        }
                    }
                    smbus_write_byte_data(*driver, out.smbus_io_base, addr, 0x0B, 0x00);
                }

                auto decoded = decode_spd_bytes(addr, spd);
                if (decoded.present) {
                    out.spd_modules.push_back(std::move(decoded));
                }
            }
        }
    }

    (void)smbios;
    return out;
}

} // namespace vortex64
