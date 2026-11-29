#include "vortex64/superio_probe.hpp"
#include "vortex64/driver_interface.hpp"

#include <cstdio>

namespace vortex64 {

namespace {

uint8_t sio_read(DriverInterface& drv, uint16_t port, uint8_t reg) {
    return drv.read_io_indexed(port, static_cast<uint16_t>(port + 1U), reg).value_or(0xFFU);
}

void sio_write(DriverInterface& drv, uint16_t port, uint8_t reg, uint8_t val) {
    drv.write_io_indexed(port, static_cast<uint16_t>(port + 1U), reg, val);
}

void enter_ite(DriverInterface& drv, uint16_t port) {
    drv.write_io_u8(port, 0x87);
    drv.write_io_u8(port, 0x01);
    drv.write_io_u8(port, 0x55);
    drv.write_io_u8(port, port == 0x2E ? 0x55 : 0xAA);
}

void exit_ite(DriverInterface& drv, uint16_t port) {
    sio_write(drv, port, 0x02, 0x02);
}

void enter_winbond_nuvoton_fintek(DriverInterface& drv, uint16_t port) {
    drv.write_io_u8(port, 0x87);
    drv.write_io_u8(port, 0x87);
}

void exit_winbond_nuvoton_fintek(DriverInterface& drv, uint16_t port) {
    drv.write_io_u8(port, 0xAA);
}

std::string ite_chip_name(uint16_t id) {
    switch (id) {
        case 0x8620: return "ITE IT8620E";
        case 0x8625: return "ITE IT8625E";
        case 0x8628: return "ITE IT8628E";
        case 0x8655: return "ITE IT8655E";
        case 0x8665: return "ITE IT8665E";
        case 0x8686: return "ITE IT8686E";
        case 0x8688: return "ITE IT8688E";
        case 0x8689: return "ITE IT8689E";
        case 0x8728: return "ITE IT8728F";
        case 0x8771: return "ITE IT8771E";
        case 0x8772: return "ITE IT8772E";
        case 0x8792: return "ITE IT8792E";
        case 0x8795: return "ITE IT8795E";
        default: {
            char buf[32]{};
            std::snprintf(buf, sizeof(buf), "ITE IT%04X", id);
            return buf;
        }
    }
}

std::string nuvoton_winbond_name(uint16_t id, SuperIoVendor& out_vendor) {
    uint8_t hi = static_cast<uint8_t>(id >> 8);
    if (hi == 0xC3 || hi == 0xC5 || hi == 0xC8 || hi == 0xC9 || hi == 0xD1 || hi == 0xD3 || hi == 0xD4 || hi == 0xD5) {
        out_vendor = SuperIoVendor::Nuvoton;
        switch (id & 0xFFF0U) {
            case 0xC560: return "Nuvoton NCT6779D";
            case 0xC800: return "Nuvoton NCT6791D";
            case 0xC910: return "Nuvoton NCT6792D";
            case 0xD120: return "Nuvoton NCT6793D";
            case 0xD350: return "Nuvoton NCT6795D";
            case 0xD420: return "Nuvoton NCT6797D";
            case 0xD450: return "Nuvoton NCT6798D";
            case 0xD590: return "Nuvoton NCT6796D";
            default: {
                char buf[32]{};
                std::snprintf(buf, sizeof(buf), "Nuvoton NCT (0x%04X)", id);
                return buf;
            }
        }
    }
    out_vendor = SuperIoVendor::Winbond;
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "Winbond W836xx (0x%04X)", id);
    return buf;
}

} // namespace

bool SuperIoProbe::detect(DriverInterface& driver) {
    info_ = {};
    if (!driver.is_open()) return false;

    auto isa_lock = driver.acquire_isabus_lock(1500);
    const uint16_t ports[] = {0x2E, 0x4E};

    for (uint16_t port : ports) {
        // 1. Probe ITE
        enter_ite(driver, port);
        uint16_t id = static_cast<uint16_t>((sio_read(driver, port, 0x20) << 8) | sio_read(driver, port, 0x21));
        if ((id >> 8) == 0x86 || (id >> 8) == 0x87) {
            sio_write(driver, port, 0x07, 0x04); // LDN 4: Environment Controller
            uint16_t base = static_cast<uint16_t>((sio_read(driver, port, 0x60) << 8) | sio_read(driver, port, 0x61));
            exit_ite(driver, port);
            if (base >= 0x0100 && base != 0xFFFF) {
                info_.vendor = SuperIoVendor::ITE;
                info_.chip_id = id;
                info_.chip_name = ite_chip_name(id);
                info_.config_port = port;
                info_.hwm_base = base;
                return true;
            }
        } else {
            exit_ite(driver, port);
        }

        // 2. Probe Fintek / Nuvoton / Winbond
        enter_winbond_nuvoton_fintek(driver, port);
        uint16_t fid = static_cast<uint16_t>((sio_read(driver, port, 0x23) << 8) | sio_read(driver, port, 0x24));
        if (fid == 0x1934) {
            uint16_t cid = static_cast<uint16_t>((sio_read(driver, port, 0x20) << 8) | sio_read(driver, port, 0x21));
            sio_write(driver, port, 0x07, 0x04); // LDN 4: HWM
            uint16_t base = static_cast<uint16_t>((sio_read(driver, port, 0x60) << 8) | sio_read(driver, port, 0x61));
            exit_winbond_nuvoton_fintek(driver, port);
            if (base >= 0x0100 && base != 0xFFFF) {
                info_.vendor = SuperIoVendor::Fintek;
                info_.chip_id = cid;
                char buf[32]{};
                std::snprintf(buf, sizeof(buf), "Fintek F718xx (0x%04X)", cid);
                info_.chip_name = buf;
                info_.config_port = port;
                info_.hwm_base = base;
                return true;
            }
        } else {
            uint16_t nid = static_cast<uint16_t>((sio_read(driver, port, 0x20) << 8) | sio_read(driver, port, 0x21));
            uint8_t hi = static_cast<uint8_t>(nid >> 8);
            if (nid != 0xFFFF && nid != 0x0000 &&
                (hi == 0xC3 || hi == 0xC5 || hi == 0xC8 || hi == 0xC9 ||
                 hi == 0xD1 || hi == 0xD3 || hi == 0xD4 || hi == 0xD5 ||
                 hi == 0xB0 || hi == 0xA0 || hi == 0x88)) {
                sio_write(driver, port, 0x07, 0x0B); // LDN 0x0B: HWM
                uint16_t base = static_cast<uint16_t>((sio_read(driver, port, 0x60) << 8) | sio_read(driver, port, 0x61));
                exit_winbond_nuvoton_fintek(driver, port);
                if (base >= 0x0100 && base != 0xFFFF) {
                    info_.chip_id = nid;
                    info_.chip_name = nuvoton_winbond_name(nid, info_.vendor);
                    info_.config_port = port;
                    info_.hwm_base = base;
                    return true;
                }
            }
            exit_winbond_nuvoton_fintek(driver, port);
        }
    }

    return false;
}

std::vector<SuperIoSample> SuperIoProbe::poll(DriverInterface& driver) {
    std::vector<SuperIoSample> samples;
    if (!detected() || !driver.is_open() || info_.hwm_base == 0) {
        return samples;
    }

    auto isa_lock = driver.acquire_isabus_lock(1000);
    if (!isa_lock.is_locked()) {
        return samples;
    }

    if (info_.vendor == SuperIoVendor::ITE) {
        uint16_t idx_port = static_cast<uint16_t>(info_.hwm_base + 5U);
        uint16_t dat_port = static_cast<uint16_t>(info_.hwm_base + 6U);

        // Voltages (IN0..IN4): 11mV or 10.9mV LSB depending on IT86xx/IT87xx
        double v_lsb = ((info_.chip_id >> 8) == 0x86) ? 0.0109 : 0.012;
        if (auto v0 = driver.read_io_indexed(idx_port, dat_port, 0x20)) {
            if (*v0 != 0xFF) {
                samples.push_back({"sio_vcore", "Vcore (SIO)", SensorCategory::Voltage, "V", *v0 * v_lsb});
            }
        }
        if (auto v1 = driver.read_io_indexed(idx_port, dat_port, 0x21)) {
            if (*v1 != 0xFF) {
                samples.push_back({"sio_3v3", "+3.3V (SIO)", SensorCategory::Voltage, "V", *v1 * v_lsb * 2.0});
            }
        }
        if (auto v2 = driver.read_io_indexed(idx_port, dat_port, 0x22)) {
            if (*v2 != 0xFF) {
                samples.push_back({"sio_5v", "+5V (SIO)", SensorCategory::Voltage, "V", *v2 * v_lsb * 2.5});
            }
        }
        if (auto v3 = driver.read_io_indexed(idx_port, dat_port, 0x23)) {
            if (*v3 != 0xFF) {
                samples.push_back({"sio_12v", "+12V (SIO)", SensorCategory::Voltage, "V", *v3 * v_lsb * 6.0});
            }
        }

        // Temperatures (TMPIN1..3 at 0x29..0x2B)
        for (uint8_t t = 0; t < 3; ++t) {
            if (auto tv = driver.read_io_indexed(idx_port, dat_port, static_cast<uint8_t>(0x29 + t))) {
                int8_t signed_t = static_cast<int8_t>(*tv);
                if (signed_t > 0 && signed_t < 120) {
                    char id[24]{}, name[32]{};
                    std::snprintf(id, sizeof(id), "sio_temp%u", t + 1U);
                    std::snprintf(name, sizeof(name), t == 0 ? "Motherboard (SIO)" : "Aux Temp #%u (SIO)", t + 1U);
                    samples.push_back({id, name, SensorCategory::Temperature, "C", static_cast<double>(signed_t)});
                }
            }
        }

        // Fans (16-bit tachometers: 0x0D/0x18, 0x0E/0x19, 0x0F/0x1A)
        for (uint8_t f = 0; f < 3; ++f) {
            auto lo = driver.read_io_indexed(idx_port, dat_port, static_cast<uint8_t>(0x0D + f));
            auto hi = driver.read_io_indexed(idx_port, dat_port, static_cast<uint8_t>(0x18 + f));
            if (lo && hi) {
                uint16_t cnt = static_cast<uint16_t>((*hi << 8) | *lo);
                if (cnt > 0 && cnt < 0xFFFFU) {
                    double rpm = 1350000.0 / (2.0 * static_cast<double>(cnt));
                    if (rpm >= 100.0 && rpm <= 10000.0) {
                        char id[24]{}, name[32]{};
                        std::snprintf(id, sizeof(id), "sio_fan%u", f + 1U);
                        std::snprintf(name, sizeof(name), "Fan #%u (SIO)", f + 1U);
                        samples.push_back({id, name, SensorCategory::FanSpeed, "RPM", rpm});
                    }
                }
            }
        }
    } else if (info_.vendor == SuperIoVendor::Nuvoton || info_.vendor == SuperIoVendor::Winbond) {
        uint16_t idx_port = static_cast<uint16_t>(info_.hwm_base + 5U);
        uint16_t dat_port = static_cast<uint16_t>(info_.hwm_base + 6U);

        // Bank 0: Vcore (0x20), +3.3V (0x23)
        driver.write_io_indexed(idx_port, dat_port, 0x4E, 0x00);
        if (auto v0 = driver.read_io_indexed(idx_port, dat_port, 0x20)) {
            if (*v0 != 0xFF) {
                samples.push_back({"sio_vcore", "Vcore (SIO)", SensorCategory::Voltage, "V", *v0 * 0.008});
            }
        }
        if (auto v3 = driver.read_io_indexed(idx_port, dat_port, 0x23)) {
            if (*v3 != 0xFF) {
                samples.push_back({"sio_3v3", "+3.3V (SIO)", SensorCategory::Voltage, "V", *v3 * 0.016});
            }
        }
        if (auto t0 = driver.read_io_indexed(idx_port, dat_port, 0x27)) {
            int8_t st = static_cast<int8_t>(*t0);
            if (st > 0 && st < 120) {
                samples.push_back({"sio_temp1", "Motherboard (SIO)", SensorCategory::Temperature, "C", static_cast<double>(st)});
            }
        }

        // Nuvoton NCT67xx Bank 4 Fans (0x4C0..0x4C9 -> Bank 4 reg 0xC0..)
        if (info_.vendor == SuperIoVendor::Nuvoton) {
            driver.write_io_indexed(idx_port, dat_port, 0x4E, 0x04);
            for (uint8_t f = 0; f < 4; ++f) {
                auto hi = driver.read_io_indexed(idx_port, dat_port, static_cast<uint8_t>(0xC0 + f * 2));
                auto lo = driver.read_io_indexed(idx_port, dat_port, static_cast<uint8_t>(0xC1 + f * 2));
                if (hi && lo) {
                    uint16_t rpm = static_cast<uint16_t>((*hi << 8) | *lo);
                    if (rpm >= 100 && rpm <= 10000 && rpm != 0xFFFF) {
                        char id[24]{}, name[32]{};
                        std::snprintf(id, sizeof(id), "sio_fan%u", f + 1U);
                        std::snprintf(name, sizeof(name), "Fan #%u (SIO)", f + 1U);
                        samples.push_back({id, name, SensorCategory::FanSpeed, "RPM", static_cast<double>(rpm)});
                    }
                }
            }
            driver.write_io_indexed(idx_port, dat_port, 0x4E, 0x00);
        }
    } else if (info_.vendor == SuperIoVendor::Fintek) {
        uint16_t idx_port = static_cast<uint16_t>(info_.hwm_base + 5U);
        uint16_t dat_port = static_cast<uint16_t>(info_.hwm_base + 6U);
        if (auto v0 = driver.read_io_indexed(idx_port, dat_port, 0x21)) {
            if (*v0 != 0xFF) {
                samples.push_back({"sio_vcore", "Vcore (Fintek)", SensorCategory::Voltage, "V", *v0 * 0.008});
            }
        }
        if (auto t0 = driver.read_io_indexed(idx_port, dat_port, 0x72)) {
            int8_t st = static_cast<int8_t>(*t0);
            if (st > 0 && st < 120) {
                samples.push_back({"sio_temp1", "Motherboard (Fintek)", SensorCategory::Temperature, "C", static_cast<double>(st)});
            }
        }
    }

    return samples;
}

} // namespace vortex64
