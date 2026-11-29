#include "vortex64/cpu_gpu_drive_sensors.hpp"
#include "vortex64/driver_interface.hpp"
#include "vortex64/storage_smart.hpp"

#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <batclass.h>
#include <poclass.h>
#include <initguid.h>
#else
#include <filesystem>
#include <fstream>
#include <sstream>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace vortex64 {

#ifdef _WIN32

namespace {

DEFINE_GUID(V64_GUID_DEVICE_BATTERY, 0x72631e54, 0x78A4, 0x11d0,
            0xbc, 0xf7, 0x00, 0xaa, 0x00, 0xb7, 0xb3, 0x2a);
DEFINE_GUID(V64_GUID_DEVICE_THERMAL_ZONE, 0x4AFA3D51, 0x74A7, 0x11d0,
            0xbe, 0x5e, 0x00, 0xA0, 0xC9, 0x06, 0x28, 0x57);

uint64_t filetime_to_u64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

uint64_t delta_wrap32(uint64_t cur, uint64_t prev) {
    return (cur >= prev) ? (cur - prev) : ((0x100000000ULL - prev) + cur);
}

} // namespace

void CpuGpuDriveSensorProbe::poll_os_baseline(std::vector<SensorSample>& out) {
    // 1. CPU Utilization via GetSystemTimes
    FILETIME idle_ft{}, kernel_ft{}, user_ft{};
    if (GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) {
        uint64_t idle = filetime_to_u64(idle_ft);
        uint64_t kernel = filetime_to_u64(kernel_ft);
        uint64_t user = filetime_to_u64(user_ft);
        if (has_prev_sys_times_) {
            uint64_t d_idle = idle - prev_idle_;
            uint64_t d_total = (kernel - prev_kernel_) + (user - prev_user_);
            if (d_total > 0 && d_total >= d_idle) {
                double util = (static_cast<double>(d_total - d_idle) / static_cast<double>(d_total)) * 100.0;
                out.push_back({"os_cpu_load", "CPU Utilization", "OS Kernel",
                               SensorCategory::Utilization, "%", std::clamp(util, 0.0, 100.0)});
            }
        }
        prev_idle_ = idle;
        prev_kernel_ = kernel;
        prev_user_ = user;
        has_prev_sys_times_ = true;
    }

    // 2. Physical Memory Load
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem)) {
        out.push_back({"os_ram_load", "Memory Utilization", "OS Memory",
                       SensorCategory::Utilization, "%", static_cast<double>(mem.dwMemoryLoad)});
    }
}

void CpuGpuDriveSensorProbe::poll_battery_and_thermal_zones(std::vector<SensorSample>& out) {
    // 1. Battery Status (Voltage V, Charge/Discharge Rate W, Current A, Level %)
    HDEVINFO bdev = SetupDiGetClassDevsW(
        &V64_GUID_DEVICE_BATTERY, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (bdev != INVALID_HANDLE_VALUE) {
        SP_DEVICE_INTERFACE_DATA did{};
        did.cbSize = sizeof(did);
        for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(bdev, nullptr, &V64_GUID_DEVICE_BATTERY, idx, &did); ++idx) {
            DWORD req = 0;
            SetupDiGetDeviceInterfaceDetailW(bdev, &did, nullptr, 0, &req, nullptr);
            if (req == 0) continue;

            std::vector<uint8_t> buf(req, 0);
            auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(buf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (!SetupDiGetDeviceInterfaceDetailW(bdev, &did, detail, req, nullptr, nullptr)) continue;

            HANDLE hbat = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (hbat == INVALID_HANDLE_VALUE) {
                hbat = CreateFileW(detail->DevicePath, GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            }
            if (hbat == INVALID_HANDLE_VALUE) continue;

            ULONG wait_ms = 0;
            ULONG tag = 0;
            DWORD bytes = 0;
            if (DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_TAG, &wait_ms, sizeof(wait_ms),
                                &tag, sizeof(tag), &bytes, nullptr) && tag != 0) {
                BATTERY_WAIT_STATUS bws{};
                bws.BatteryTag = tag;
                BATTERY_STATUS bs{};
                if (DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_STATUS, &bws, sizeof(bws),
                                    &bs, sizeof(bs), &bytes, nullptr)) {
                    if (bs.Voltage != BATTERY_UNKNOWN_VOLTAGE && bs.Voltage > 0) {
                        double volts = static_cast<double>(bs.Voltage) / 1000.0;
                        out.push_back({"bat_voltage", "Battery", "ACPI Battery",
                                       SensorCategory::Voltage, "V", volts});

                        if (bs.Rate != static_cast<LONG>(BATTERY_UNKNOWN_RATE)) {
                            double watts = static_cast<double>(std::abs(bs.Rate)) / 1000.0;
                            std::string disp;
                            if (bs.Rate == 0 && (bs.PowerState & BATTERY_POWER_ON_LINE)) {
                                disp = "AC Power";
                            }
                            out.push_back({"bat_power", "Battery Charge Rate", "ACPI Battery",
                                           SensorCategory::Power, "W", watts, false, disp});
                            if (watts > 0.05 && volts > 1.0) {
                                out.push_back({"bat_current", "Battery Current", "ACPI Battery",
                                               SensorCategory::Current, "A", watts / volts});
                            }
                        }
                    }

                    BATTERY_QUERY_INFORMATION bqi{};
                    bqi.BatteryTag = tag;
                    bqi.InformationLevel = BatteryInformation;
                    BATTERY_INFORMATION bi{};
                    if (DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi),
                                        &bi, sizeof(bi), &bytes, nullptr) &&
                        bi.FullChargedCapacity > 0 && bs.Capacity != BATTERY_UNKNOWN_CAPACITY) {
                        double pct = (static_cast<double>(bs.Capacity) / static_cast<double>(bi.FullChargedCapacity)) * 100.0;
                        out.push_back({"os_battery_pct", "Battery Charge", "ACPI Battery",
                                       SensorCategory::Utilization, "%", std::clamp(pct, 0.0, 100.0)});
                    }
                }
            }
            CloseHandle(hbat);
            break;
        }
        SetupDiDestroyDeviceInfoList(bdev);
    }

    // 2. ACPI Thermal Zones (Ring-3 fallback for CPU/System thermal zone)
    HDEVINFO tdev = SetupDiGetClassDevsW(
        &V64_GUID_DEVICE_THERMAL_ZONE, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (tdev != INVALID_HANDLE_VALUE) {
        SP_DEVICE_INTERFACE_DATA did{};
        did.cbSize = sizeof(did);
        for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(tdev, nullptr, &V64_GUID_DEVICE_THERMAL_ZONE, idx, &did); ++idx) {
            DWORD req = 0;
            SetupDiGetDeviceInterfaceDetailW(tdev, &did, nullptr, 0, &req, nullptr);
            if (req == 0) continue;

            std::vector<uint8_t> buf(req, 0);
            auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(buf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (!SetupDiGetDeviceInterfaceDetailW(tdev, &did, detail, req, nullptr, nullptr)) continue;

            HANDLE htz = CreateFileW(detail->DevicePath, GENERIC_READ,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (htz == INVALID_HANDLE_VALUE) continue;

            ULONG temp_dk = 0;
            DWORD bytes = 0;
            if (DeviceIoControl(htz, IOCTL_THERMAL_READ_TEMPERATURE, nullptr, 0,
                                &temp_dk, sizeof(temp_dk), &bytes, nullptr) && temp_dk > 2000) {
                double celsius = (static_cast<double>(temp_dk) / 10.0) - 273.15;
                if (celsius > 0.0 && celsius < 130.0) {
                    char id[32]{}, name[48]{};
                    std::snprintf(id, sizeof(id), "acpi_tz%lu", idx);
                    std::snprintf(name, sizeof(name), idx == 0 ? "CPU / ACPI TZ0" : "ACPI Thermal Zone #%lu", idx);
                    out.push_back({id, name, "ACPI Thermal", SensorCategory::Temperature, "C", celsius});
                }
            }
            CloseHandle(htz);
        }
        SetupDiDestroyDeviceInfoList(tdev);
    }
}

void CpuGpuDriveSensorProbe::poll_cpu_msr_sensors(
    const CpuTopologyAndInfo& cpu,
    DriverInterface& driver,
    std::vector<SensorSample>& out
) {
    auto now = std::chrono::steady_clock::now();

    if (cpu.vendor == "GenuineIntel") {
        constexpr uint32_t MSR_IA32_PERF_STATUS          = 0x198U;
        constexpr uint32_t MSR_IA32_THERM_STATUS         = 0x19CU;
        constexpr uint32_t MSR_IA32_TEMPERATURE_TARGET   = 0x1A2U;
        constexpr uint32_t MSR_IA32_PACKAGE_THERM_STATUS = 0x1B1U;
        constexpr uint32_t MSR_RAPL_POWER_UNIT           = 0x606U;
        constexpr uint32_t MSR_PKG_ENERGY_STATUS         = 0x611U;
        constexpr uint32_t MSR_DRAM_ENERGY_STATUS        = 0x619U;
        constexpr uint32_t MSR_PP0_ENERGY_STATUS         = 0x639U;
        constexpr uint32_t MSR_PP1_ENERGY_STATUS         = 0x641U;

        uint32_t tjmax = 100;
        if (auto target = driver.read_msr(MSR_IA32_TEMPERATURE_TARGET, 0, 0)) {
            uint32_t t = static_cast<uint32_t>((*target >> 16) & 0xFFU);
            if (t >= 70 && t <= 130) tjmax = t;
        }

        if (auto pkg = driver.read_msr(MSR_IA32_PACKAGE_THERM_STATUS, 0, 0)) {
            if (*pkg & (1ULL << 31)) {
                uint32_t readout = static_cast<uint32_t>((*pkg >> 16) & 0x7FU);
                bool throttle = ((*pkg & 0x05ULL) != 0);
                out.push_back({"cpu_pkg_temp", "CPU Package", "Intel DTS MSR",
                               SensorCategory::Temperature, "C",
                               static_cast<double>(static_cast<int32_t>(tjmax) - static_cast<int32_t>(readout)),
                               throttle});
            }
        }

        // Per-core DTS + compute IA Cores max temperature
        uint32_t step = (cpu.logical_processors > cpu.physical_cores && cpu.physical_cores > 0)
            ? (cpu.logical_processors / cpu.physical_cores)
            : 1U;
        uint32_t core_idx = 0;
        double max_ia_temp = -1.0;
        bool any_ia_throttle = false;

        for (size_t i = 0; i < cpu.logical_cpus.size(); i += step) {
            const auto& lc = cpu.logical_cpus[i];
            if (auto therm = driver.read_msr(MSR_IA32_THERM_STATUS, lc.group, lc.processor)) {
                if (*therm & (1ULL << 31)) {
                    uint32_t readout = static_cast<uint32_t>((*therm >> 16) & 0x7FU);
                    bool throttle = ((*therm & 0x05ULL) != 0);
                    double ctemp = static_cast<double>(static_cast<int32_t>(tjmax) - static_cast<int32_t>(readout));
                    if (ctemp > max_ia_temp) max_ia_temp = ctemp;
                    if (throttle) any_ia_throttle = true;

                    char id[32]{}, name[48]{};
                    std::snprintf(id, sizeof(id), "cpu_core%u_temp", core_idx);
                    std::snprintf(name, sizeof(name), "CPU 1 / Core %u (%s)", core_idx + 1U, lc.core_type.c_str());
                    out.push_back({id, name, "Intel DTS MSR",
                                   SensorCategory::Temperature, "C", ctemp, throttle});
                }
            }
            ++core_idx;
        }
        if (max_ia_temp > 0.0) {
            out.push_back({"cpu_ia_temp", "CPU IA Cores", "Intel DTS MSR",
                           SensorCategory::Temperature, "C", max_ia_temp, any_ia_throttle});
        }

        // CPU Core VID / Voltage from MSR_IA32_PERF_STATUS bits [47:32]
        if (auto perf = driver.read_msr(MSR_IA32_PERF_STATUS, 0, 0)) {
            uint32_t vid_raw = static_cast<uint32_t>((*perf >> 32) & 0xFFFFU);
            double vcore = static_cast<double>(vid_raw) / 8192.0;
            if (vcore >= 0.40 && vcore <= 1.85) {
                out.push_back({"cpu_vid", "CPU VID", "Intel MSR 0x198", SensorCategory::Voltage, "V", vcore});
                out.push_back({"cpu_vcore", "CPU Core", "Intel MSR 0x198", SensorCategory::Voltage, "V", vcore});
            }
        }

        // Intel PCH Thermal Diode (PCI Class 0x11/0x80 e.g. 00:12.0 or 00:1F.5)
        {
            auto pci_lock = driver.acquire_pci_lock(500);
            if (pci_lock.is_locked()) {
                for (uint8_t dev = 0; dev < 32; ++dev) {
                    auto id = driver.read_pci_u32(0, 0, dev, 0, 0x00);
                    auto cls = driver.read_pci_u32(0, 0, dev, 0, 0x08);
                    if (!id || !cls || (*id & 0xFFFFU) != 0x8086U) continue;
                    if (((*cls >> 24) & 0xFFU) == 0x11 && ((*cls >> 16) & 0xFFU) == 0x80) {
                        auto bar0_lo = driver.read_pci_u32(0, 0, dev, 0, 0x10);
                        auto bar0_hi = driver.read_pci_u32(0, 0, dev, 0, 0x14);
                        if (bar0_lo && (*bar0_lo & 0xFFFFFFF0U) != 0) {
                            uint64_t tbar = (static_cast<uint64_t>(bar0_hi.value_or(0)) << 32)
                                          | (*bar0_lo & 0xFFFFFFF0ULL);
                            uint32_t temp_reg = 0;
                            if (driver.read_phys_mem(tbar, &temp_reg, sizeof(temp_reg))) {
                                double pch_c = static_cast<double>(temp_reg & 0x1FFU) * 0.5 - 50.0;
                                if (pch_c > 15.0 && pch_c < 115.0) {
                                    out.push_back({"pch_temp", "PCH Diode", "Intel PCH MMIO",
                                                   SensorCategory::Temperature, "C", pch_c});
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }

        // Intel RAPL Energy -> Package, IA Cores, GT Cores, Uncore, DRAM Power (Watts)
        auto unit_msr = driver.read_msr(MSR_RAPL_POWER_UNIT, 0, 0);
        auto pkg_e  = driver.read_msr(MSR_PKG_ENERGY_STATUS, 0, 0);
        auto pp0_e  = driver.read_msr(MSR_PP0_ENERGY_STATUS, 0, 0);
        auto pp1_e  = driver.read_msr(MSR_PP1_ENERGY_STATUS, 0, 0);
        auto dram_e = driver.read_msr(MSR_DRAM_ENERGY_STATUS, 0, 0);

        if (unit_msr && pkg_e) {
            uint32_t esu = static_cast<uint32_t>((*unit_msr >> 8) & 0x1FU);
            rapl_energy_unit_j_ = std::pow(0.5, static_cast<double>(esu));
            rapl_dram_unit_j_   = std::pow(0.5, 16.0); // Intel DRAM RAPL fixed 15.3 uJ unit (2^-16 J)

            uint64_t pkg_val  = *pkg_e & 0xFFFFFFFFULL;
            uint64_t pp0_val  = pp0_e ? (*pp0_e & 0xFFFFFFFFULL) : 0ULL;
            uint64_t pp1_val  = pp1_e ? (*pp1_e & 0xFFFFFFFFULL) : 0ULL;
            uint64_t dram_val = dram_e ? (*dram_e & 0xFFFFFFFFULL) : 0ULL;

            if (has_prev_rapl_) {
                double dt = std::chrono::duration<double>(now - prev_rapl_time_).count();
                if (dt > 0.05) {
                    double pkg_w = (static_cast<double>(delta_wrap32(pkg_val, prev_pkg_energy_)) * rapl_energy_unit_j_) / dt;
                    double pp0_w = pp0_e ? ((static_cast<double>(delta_wrap32(pp0_val, prev_pp0_energy_)) * rapl_energy_unit_j_) / dt) : 0.0;
                    double pp1_w = pp1_e ? ((static_cast<double>(delta_wrap32(pp1_val, prev_pp1_energy_)) * rapl_energy_unit_j_) / dt) : 0.0;
                    double dram_w = dram_e ? ((static_cast<double>(delta_wrap32(dram_val, prev_dram_energy_)) * rapl_dram_unit_j_) / dt) : 0.0;

                    if (pkg_w >= 0.0 && pkg_w < 1000.0) {
                        out.push_back({"cpu_pkg_power", "CPU Package", "Intel RAPL", SensorCategory::Power, "W", pkg_w});
                    }
                    if (pp0_e && pp0_w >= 0.0 && pp0_w < 1000.0) {
                        out.push_back({"cpu_cores_power", "CPU IA Cores", "Intel RAPL", SensorCategory::Power, "W", pp0_w});
                    }
                    if (pp1_e && pp1_w >= 0.0 && pp1_w < 500.0) {
                        out.push_back({"cpu_gt_power", "CPU GT Cores", "Intel RAPL", SensorCategory::Power, "W", pp1_w});
                    }
                    if (pkg_w > 0.0 && (pp0_e || pp1_e)) {
                        double uncore_w = std::max(0.0, pkg_w - pp0_w - pp1_w);
                        out.push_back({"cpu_uncore_power", "CPU Uncore", "Intel RAPL", SensorCategory::Power, "W", uncore_w});
                    }
                    if (dram_e && dram_w >= 0.0 && dram_w < 200.0) {
                        out.push_back({"dram_power", "DIMM / DRAM", "Intel RAPL", SensorCategory::Power, "W", dram_w});
                    }
                }
            }
            prev_pkg_energy_  = pkg_val;
            prev_pp0_energy_  = pp0_val;
            prev_pp1_energy_  = pp1_val;
            prev_dram_energy_ = dram_val;
            prev_rapl_time_   = now;
            has_prev_rapl_    = true;
        }
    } else if (cpu.vendor == "AuthenticAMD") {
        // AMD Zen SMU THM_TCON_CUR_TMP via PCI 00:00.0 SMN index 0x60/0x64
        {
            auto pci_lock = driver.acquire_pci_lock(1000);
            if (pci_lock.is_locked()) {
                uint32_t smn_addr = 0x00059800U;
                if (driver.write_pci_config(0, 0, 0, 0, 0x60, &smn_addr, 4)) {
                    if (auto cur_tmp = driver.read_pci_u32(0, 0, 0, 0, 0x64)) {
                        double tctl = static_cast<double>((*cur_tmp >> 21) & 0x7FFU) * 0.125;
                        if (*cur_tmp & (1U << 19)) {
                            tctl -= 49.0;
                        }
                        if (tctl > 0.0 && tctl < 130.0) {
                            out.push_back({"cpu_pkg_temp", "CPU (Tctl/Tdie)", "AMD SMU",
                                           SensorCategory::Temperature, "C", tctl});
                        }
                    }
                }
            }
        }

        // AMD Core VID from COFVID_STATUS (0xC0010071) bits [21:14]
        if (auto cofvid = driver.read_msr(0xC0010071U, 0, 0)) {
            uint32_t vid = static_cast<uint32_t>((*cofvid >> 14) & 0xFFU);
            double vcore = (cpu.family >= 0x1A)
                ? (0.245 + 0.005 * static_cast<double>(vid))
                : (1.55 - 0.00625 * static_cast<double>(vid));
            if (vcore >= 0.40 && vcore <= 1.85) {
                out.push_back({"cpu_vid", "CPU VID", "AMD MSR 0xC0010071", SensorCategory::Voltage, "V", vcore});
            }
        }

        // AMD RAPL MSRs (0xC0010299 / 0xC001029B / 0xC001029A)
        constexpr uint32_t MSR_AMD_RAPL_PWR_UNIT = 0xC0010299U;
        constexpr uint32_t MSR_AMD_CORE_ENERGY   = 0xC001029AU;
        constexpr uint32_t MSR_AMD_PKG_ENERGY    = 0xC001029BU;
        auto unit_msr = driver.read_msr(MSR_AMD_RAPL_PWR_UNIT, 0, 0);
        auto pkg_e = driver.read_msr(MSR_AMD_PKG_ENERGY, 0, 0);
        auto core_e = driver.read_msr(MSR_AMD_CORE_ENERGY, 0, 0);
        if (unit_msr && pkg_e) {
            uint32_t esu = static_cast<uint32_t>((*unit_msr >> 8) & 0x1FU);
            rapl_energy_unit_j_ = std::pow(0.5, static_cast<double>(esu));
            uint64_t pkg_val = *pkg_e & 0xFFFFFFFFULL;
            uint64_t core_val = core_e ? (*core_e & 0xFFFFFFFFULL) : 0ULL;
            if (has_prev_rapl_) {
                double dt = std::chrono::duration<double>(now - prev_rapl_time_).count();
                if (dt > 0.05) {
                    double pkg_w = (static_cast<double>(delta_wrap32(pkg_val, prev_pkg_energy_)) * rapl_energy_unit_j_) / dt;
                    if (pkg_w >= 0.0 && pkg_w < 1000.0) {
                        out.push_back({"cpu_pkg_power", "CPU Package", "AMD RAPL", SensorCategory::Power, "W", pkg_w});
                    }
                    if (core_e) {
                        double core_w = (static_cast<double>(delta_wrap32(core_val, prev_pp0_energy_)) * rapl_energy_unit_j_) / dt;
                        if (core_w >= 0.0 && core_w < 1000.0) {
                            out.push_back({"cpu_cores_power", "CPU IA Cores", "AMD RAPL", SensorCategory::Power, "W", core_w});
                        }
                    }
                }
            }
            prev_pkg_energy_ = pkg_val;
            prev_pp0_energy_ = core_val;
            prev_rapl_time_ = now;
            has_prev_rapl_ = true;
        }
    }

    if (!cpu.logical_cpus.empty()) {
        double sum_mhz = 0.0;
        for (const auto& lc : cpu.logical_cpus) sum_mhz += lc.current_mhz;
        double avg_mhz = sum_mhz / static_cast<double>(cpu.logical_cpus.size());
        if (avg_mhz > 100.0) {
            out.push_back({"cpu_avg_clock", "CPU Average Clock", "APERF/TSC",
                           SensorCategory::Clock, "MHz", avg_mhz});
        }
    }
}

void CpuGpuDriveSensorProbe::poll_gpu_sensors(std::vector<SensorSample>& out) {
    // 1. NVIDIA via nvapi64.dll
    HMODULE nvapi = LoadLibraryW(L"nvapi64.dll");
    if (nvapi) {
        using NvQueryFn = void*(__cdecl*)(unsigned int);
        auto query = reinterpret_cast<NvQueryFn>(GetProcAddress(nvapi, "nvapi_QueryInterface"));
        if (query) {
            auto nv_init   = reinterpret_cast<int(__cdecl*)()>(query(0x0150E828U));
            auto nv_enum   = reinterpret_cast<int(__cdecl*)(void**, unsigned int*)>(query(0xE5AC921FU));
            auto nv_therm  = reinterpret_cast<int(__cdecl*)(void*, unsigned int, void*)>(query(0xE3640A56U));
            auto nv_tach   = reinterpret_cast<int(__cdecl*)(void*, unsigned int*)>(query(0x5F608315U));
            auto nv_cooler = reinterpret_cast<int(__cdecl*)(void*, unsigned int, void*)>(query(0xDA141340U));
            auto nv_pwr    = reinterpret_cast<int(__cdecl*)(void*, void*)>(query(0xEDCF624EU));
            auto nv_volt   = reinterpret_cast<int(__cdecl*)(void*, void*)>(query(0x465F9BCFU));

            if (nv_init && nv_init() == 0 && nv_enum) {
                void* handles[64]{};
                unsigned int cnt = 0;
                if (nv_enum(handles, &cnt) == 0) {
                    for (unsigned int i = 0; i < cnt && i < 8; ++i) {
                        if (nv_therm) {
                            struct alignas(4) {
                                unsigned int version;
                                unsigned int count;
                                struct {
                                    unsigned int controller;
                                    int defaultMinTemp;
                                    int defaultMaxTemp;
                                    int currentTemp;
                                    unsigned int target;
                                } sensor[3];
                            } ts{};
                            ts.version = (2U << 16) | sizeof(ts);
                            if (nv_therm(handles[i], 15, &ts) == 0 && ts.count > 0) {
                                char id[32]{}, name[48]{};
                                std::snprintf(id, sizeof(id), "gpu%u_core_temp", i);
                                std::snprintf(name, sizeof(name), "GPU #%u Diode", i);
                                out.push_back({id, name, "NVAPI", SensorCategory::Temperature, "C",
                                               static_cast<double>(ts.sensor[0].currentTemp)});
                            }
                        }
                        if (nv_tach) {
                            unsigned int rpm = 0;
                            if (nv_tach(handles[i], &rpm) == 0 && rpm > 0 && rpm < 10000) {
                                char id[32]{}, name[48]{};
                                std::snprintf(id, sizeof(id), "gpu%u_fan_rpm", i);
                                std::snprintf(name, sizeof(name), "GPU #%u Fan (RPM)", i);
                                out.push_back({id, name, "NVAPI", SensorCategory::FanSpeed, "RPM",
                                               static_cast<double>(rpm)});
                            }
                        }
                        if (nv_cooler) {
                            struct alignas(4) {
                                unsigned int version;
                                unsigned int count;
                                struct {
                                    int type;
                                    int controller;
                                    int defaultMin;
                                    int defaultMax;
                                    int currentMin;
                                    int currentMax;
                                    int currentLevel;
                                    int defaultPolicy;
                                    int currentPolicy;
                                    int target;
                                    int controlType;
                                    int active;
                                } cooler[20];
                            } cs{};
                            cs.version = (4U << 16) | sizeof(cs);
                            if (nv_cooler(handles[i], 7, &cs) == 0 && cs.count > 0) {
                                char id[32]{}, name[48]{};
                                std::snprintf(id, sizeof(id), "gpu%u_fan_pct", i);
                                std::snprintf(name, sizeof(name), "GPU #%u Fan (%%)", i);
                                out.push_back({id, name, "NVAPI", SensorCategory::FanSpeed, "%",
                                               static_cast<double>(cs.cooler[0].currentLevel)});
                            }
                        }
                        double gpu_w = 0.0;
                        if (nv_pwr) {
                            struct alignas(4) {
                                unsigned int version;
                                unsigned int count;
                                struct {
                                    unsigned int channel;
                                    unsigned int reserved[3];
                                    unsigned int power_mw;
                                    unsigned int normalized_pct;
                                    unsigned int flags;
                                } ch[4];
                            } ps{};
                            ps.version = (1U << 16) | sizeof(ps);
                            if (nv_pwr(handles[i], &ps) == 0 && ps.count > 0 && ps.ch[0].power_mw > 0) {
                                gpu_w = static_cast<double>(ps.ch[0].power_mw) / 1000.0;
                                char id[32]{}, name[48]{};
                                std::snprintf(id, sizeof(id), "gpu%u_power", i);
                                std::snprintf(name, sizeof(name), "GPU #%u Power", i);
                                out.push_back({id, name, "NVAPI", SensorCategory::Power, "W", gpu_w});
                            }
                        }
                        if (nv_volt) {
                            struct alignas(4) {
                                unsigned int version;
                                unsigned int flags;
                                unsigned int count;
                                struct {
                                    unsigned int domain;
                                    unsigned int flags;
                                    unsigned int voltage_uv;
                                    unsigned int reserved[4];
                                } rails[8];
                            } vs{};
                            vs.version = (1U << 16) | sizeof(vs);
                            if (nv_volt(handles[i], &vs) == 0 && vs.count > 0 && vs.rails[0].voltage_uv > 100000) {
                                double gpu_v = static_cast<double>(vs.rails[0].voltage_uv) / 1'000'000.0;
                                char id[32]{}, name[48]{};
                                std::snprintf(id, sizeof(id), "gpu%u_volt", i);
                                std::snprintf(name, sizeof(name), "GPU #%u Core", i);
                                out.push_back({id, name, "NVAPI", SensorCategory::Voltage, "V", gpu_v});
                                if (gpu_w > 0.5 && gpu_v > 0.3) {
                                    std::snprintf(id, sizeof(id), "gpu%u_curr", i);
                                    std::snprintf(name, sizeof(name), "GPU #%u VRM Current", i);
                                    out.push_back({id, name, "NVAPI", SensorCategory::Current, "A", gpu_w / gpu_v});
                                }
                            }
                        }
                    }
                }
            }
        }
        FreeLibrary(nvapi);
    }

    // 2. AMD ADL
    HMODULE adl = LoadLibraryW(L"atiadlxx.dll");
    if (!adl) adl = LoadLibraryW(L"atiadlxy.dll");
    if (adl) {
        using AdlAllocFn = void*(__stdcall*)(int);
        auto adl_malloc = [](int sz) -> void* { return std::malloc(static_cast<size_t>(sz)); };
        auto fn_init = reinterpret_cast<int(__cdecl*)(AdlAllocFn, int)>(GetProcAddress(adl, "ADL_Main_Control_Create"));
        auto fn_destroy = reinterpret_cast<int(__cdecl*)()>(GetProcAddress(adl, "ADL_Main_Control_Destroy"));
        auto fn_temp = reinterpret_cast<int(__cdecl*)(int, int, void*)>(GetProcAddress(adl, "ADL_Overdrive5_Temperature_Get"));

        if (fn_init && fn_init(+adl_malloc, 1) == 0 && fn_temp) {
            struct { int iSize; int iTemperature; } adl_temp{sizeof(adl_temp), 0};
            if (fn_temp(0, 0, &adl_temp) == 0 && adl_temp.iTemperature > 0) {
                out.push_back({"gpu0_core_temp", "GPU #0 Diode", "AMD ADL",
                               SensorCategory::Temperature, "C",
                               static_cast<double>(adl_temp.iTemperature) / 1000.0});
            }
            if (fn_destroy) fn_destroy();
        }
        FreeLibrary(adl);
    }
}

void CpuGpuDriveSensorProbe::poll_drive_temperatures(std::vector<SensorSample>& out) {
    auto now = std::chrono::steady_clock::now();
    if (last_drive_poll_.time_since_epoch().count() == 0 ||
        std::chrono::duration_cast<std::chrono::seconds>(now - last_drive_poll_).count() >= 5) {
        cached_drive_temps_.clear();
        auto drives = StorageSmartDetector::detect();
        for (const auto& d : drives) {
            if (d.has_temperature) {
                char id[32]{};
                std::snprintf(id, sizeof(id), "drive%u_temp", d.drive_index);
                cached_drive_temps_.push_back({
                    id,
                    d.model.empty() ? d.device_path : d.model,
                    d.bus_type + " SMART",
                    SensorCategory::Temperature,
                    "C",
                    static_cast<double>(d.temperature_c)
                });
            }
        }
        last_drive_poll_ = now;
    }

    out.insert(out.end(), cached_drive_temps_.begin(), cached_drive_temps_.end());
}

std::vector<SensorSample> CpuGpuDriveSensorProbe::poll(
    const CpuTopologyAndInfo& cpu,
    DriverInterface* driver
) {
    std::vector<SensorSample> out;
    poll_os_baseline(out);
    poll_battery_and_thermal_zones(out);
    if (driver != nullptr && driver->is_open()) {
        poll_cpu_msr_sensors(cpu, *driver, out);
    } else if (cpu.measured_tsc_mhz > 100.0) {
        out.push_back({"cpu_avg_clock", "CPU Base Clock", "TSC",
                       SensorCategory::Clock, "MHz", cpu.measured_tsc_mhz});
    }
    poll_gpu_sensors(out);
    poll_drive_temperatures(out);
    return out;
}

#else // Linux / Arch hwmon + thermal_zone + /proc/stat + powercap RAPL + power_supply

namespace {

std::string read_str_line(const std::filesystem::path& p) {
    std::ifstream f(p);
    std::string s;
    if (std::getline(f, s)) {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    }
    return s;
}

bool read_i64_file(const std::filesystem::path& p, int64_t& out) {
    std::ifstream f(p);
    return static_cast<bool>(f >> out);
}

} // namespace

void CpuGpuDriveSensorProbe::poll_os_baseline(std::vector<SensorSample>& out) {
    std::ifstream sf("/proc/stat");
    std::string tag;
    uint64_t user = 0, nice = 0, sys = 0, idle = 0, iow = 0, irq = 0, sirq = 0, steal = 0;
    if ((sf >> tag >> user >> nice >> sys >> idle >> iow >> irq >> sirq >> steal) && tag == "cpu") {
        uint64_t idle_all = idle + iow;
        uint64_t non_idle = user + nice + sys + irq + sirq + steal;
        uint64_t total = idle_all + non_idle;
        if (has_prev_sys_times_ && total > prev_kernel_) {
            uint64_t d_total = total - prev_kernel_;
            uint64_t d_idle = idle_all - prev_idle_;
            double util = (d_total >= d_idle) ? (100.0 * static_cast<double>(d_total - d_idle) / static_cast<double>(d_total)) : 0.0;
            out.push_back({"os_cpu_load", "CPU Utilization", "Linux /proc/stat",
                           SensorCategory::Utilization, "%", std::clamp(util, 0.0, 100.0)});
        }
        prev_idle_ = idle_all;
        prev_kernel_ = total;
        has_prev_sys_times_ = true;
    }

    std::ifstream mf("/proc/meminfo");
    std::string line;
    uint64_t mem_total = 0, mem_avail = 0;
    while (std::getline(mf, line)) {
        if (line.rfind("MemTotal:", 0) == 0) mem_total = std::strtoull(line.c_str() + 9, nullptr, 10);
        else if (line.rfind("MemAvailable:", 0) == 0) mem_avail = std::strtoull(line.c_str() + 13, nullptr, 10);
    }
    if (mem_total > 0) {
        double pct = 100.0 * static_cast<double>(mem_total - mem_avail) / static_cast<double>(mem_total);
        out.push_back({"os_ram_load", "Memory Utilization", "Linux Memory",
                       SensorCategory::Utilization, "%", std::clamp(pct, 0.0, 100.0)});
    }
}

void CpuGpuDriveSensorProbe::poll_battery_and_thermal_zones(std::vector<SensorSample>& out) {
    std::error_code ec;
    std::filesystem::path ps("/sys/class/power_supply");
    if (std::filesystem::exists(ps, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(ps, ec)) {
            if (read_str_line(entry.path() / "type") != "Battery") continue;
            int64_t v_uv = 0, p_uw = 0, cap = 0;
            if (read_i64_file(entry.path() / "voltage_now", v_uv) && v_uv > 0) {
                out.push_back({"bat_voltage", "Battery", "Linux PowerSupply",
                               SensorCategory::Voltage, "V", static_cast<double>(v_uv) / 1e6});
            }
            if (read_i64_file(entry.path() / "power_now", p_uw)) {
                out.push_back({"bat_power", "Battery Charge Rate", "Linux PowerSupply",
                               SensorCategory::Power, "W", static_cast<double>(std::abs(p_uw)) / 1e6});
            }
            if (read_i64_file(entry.path() / "capacity", cap)) {
                out.push_back({"bat_charge", "Battery Charge Level", "Linux PowerSupply",
                               SensorCategory::Utilization, "%", static_cast<double>(cap)});
            }
        }
    }

    // Linux hwmon unified sensors (coretemp, k10temp, zenpower, nct6775, amdgpu, nvme, acpitz)
    std::filesystem::path hw("/sys/class/hwmon");
    if (std::filesystem::exists(hw, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(hw, ec)) {
            std::string chip = read_str_line(entry.path() / "name");
            if (chip.empty()) chip = entry.path().filename().string();

            for (const auto& f : std::filesystem::directory_iterator(entry.path(), ec)) {
                std::string fname = f.path().filename().string();
                if (fname.rfind("temp", 0) == 0 && fname.find("_input") != std::string::npos) {
                    int64_t val = 0;
                    if (!read_i64_file(f.path(), val) || val <= -50000 || val > 200000) continue;
                    std::string prefix = fname.substr(0, fname.find("_input"));
                    std::string lbl = read_str_line(entry.path() / (prefix + "_label"));
                    if (lbl.empty()) lbl = chip + " " + prefix;
                    std::string id = "hwmon_" + entry.path().filename().string() + "_" + prefix;
                    if (chip == "coretemp" || chip == "k10temp" || chip == "zenpower") {
                        if (lbl.find("Package") != std::string::npos || lbl == "Tctl" || lbl == "Tdie") {
                            id = "cpu_pkg_temp";
                        }
                    }
                    out.push_back({id, lbl, "hwmon (" + chip + ")",
                                   SensorCategory::Temperature, "C", static_cast<double>(val) / 1000.0});
                } else if (fname.rfind("fan", 0) == 0 && fname.find("_input") != std::string::npos) {
                    int64_t rpm = 0;
                    if (!read_i64_file(f.path(), rpm) || rpm < 0 || rpm > 25000) continue;
                    std::string prefix = fname.substr(0, fname.find("_input"));
                    std::string lbl = read_str_line(entry.path() / (prefix + "_label"));
                    if (lbl.empty()) lbl = chip + " " + prefix;
                    out.push_back({"hwmon_" + entry.path().filename().string() + "_" + prefix,
                                   lbl, "hwmon (" + chip + ")",
                                   SensorCategory::FanSpeed, "RPM", static_cast<double>(rpm)});
                } else if (fname.rfind("in", 0) == 0 && fname.find("_input") != std::string::npos) {
                    int64_t mv = 0;
                    if (!read_i64_file(f.path(), mv) || mv < 0) continue;
                    std::string prefix = fname.substr(0, fname.find("_input"));
                    std::string lbl = read_str_line(entry.path() / (prefix + "_label"));
                    if (lbl.empty()) lbl = chip + " " + prefix;
                    out.push_back({"hwmon_" + entry.path().filename().string() + "_" + prefix,
                                   lbl, "hwmon (" + chip + ")",
                                   SensorCategory::Voltage, "V", static_cast<double>(mv) / 1000.0});
                } else if ((fname.rfind("power", 0) == 0 && fname.find("_average") != std::string::npos) ||
                           (fname.rfind("power", 0) == 0 && fname.find("_input") != std::string::npos)) {
                    int64_t uw = 0;
                    if (!read_i64_file(f.path(), uw) || uw < 0) continue;
                    std::string prefix = fname.substr(0, fname.find('_'));
                    std::string lbl = read_str_line(entry.path() / (prefix + "_label"));
                    if (lbl.empty()) lbl = chip + " " + prefix;
                    out.push_back({"hwmon_" + entry.path().filename().string() + "_" + prefix,
                                   lbl, "hwmon (" + chip + ")",
                                   SensorCategory::Power, "W", static_cast<double>(uw) / 1e6});
                }
            }
        }
    }
}

void CpuGpuDriveSensorProbe::poll_cpu_msr_sensors(const CpuTopologyAndInfo&, DriverInterface&, std::vector<SensorSample>&) {}
void CpuGpuDriveSensorProbe::poll_gpu_sensors(std::vector<SensorSample>&) {}
void CpuGpuDriveSensorProbe::poll_drive_temperatures(std::vector<SensorSample>&) {}

std::vector<SensorSample> CpuGpuDriveSensorProbe::poll(
    const CpuTopologyAndInfo& cpu,
    DriverInterface* driver
) {
    (void)driver;
    std::vector<SensorSample> out;
    poll_os_baseline(out);
    poll_battery_and_thermal_zones(out);

    double avg_mhz = 0.0;
    size_t cnt = 0;
    for (const auto& lc : cpu.logical_cpus) {
        if (lc.current_mhz > 100.0) { avg_mhz += lc.current_mhz; ++cnt; }
    }
    if (cnt > 0) {
        out.push_back({"cpu_avg_clock", "CPU Average Clock", "Linux cpufreq",
                       SensorCategory::Clock, "MHz", avg_mhz / static_cast<double>(cnt)});
    }
    return out;
}

#endif // _WIN32

} // namespace vortex64
