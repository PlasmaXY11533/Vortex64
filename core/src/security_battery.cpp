#include "vortex64/software_audit.hpp"

#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <batclass.h>
#include <poclass.h>
#include <wbemidl.h>
#include <netfw.h>
#include <initguid.h>
#else
#include <filesystem>
#include <fstream>
#include <unistd.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace vortex64 {

#ifdef _WIN32

namespace {

DEFINE_GUID(V64_AUDIT_GUID_DEVICE_BATTERY, 0x72631e54, 0x78A4, 0x11d0,
            0xbc, 0xf7, 0x00, 0xaa, 0x00, 0xb7, 0xb3, 0x2a);

std::string wide_to_utf8(const wchar_t* ws) {
    if (ws == nullptr || ws[0] == L'\0') return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), len, nullptr, nullptr);
    return out;
}

DWORD reg_dword(HKEY root, const wchar_t* subkey, const wchar_t* val, DWORD fallback = 0) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS) return fallback;
    DWORD out = fallback;
    DWORD sz = sizeof(out);
    DWORD type = 0;
    if (RegQueryValueExW(hk, val, nullptr, &type, reinterpret_cast<LPBYTE>(&out), &sz) != ERROR_SUCCESS ||
        type != REG_DWORD) {
        out = fallback;
    }
    RegCloseKey(hk);
    return out;
}

bool is_service_running(const wchar_t* svc_name) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, svc_name, SERVICE_QUERY_STATUS);
    bool running = false;
    if (svc) {
        SERVICE_STATUS_PROCESS ssp{};
        DWORD bytes = 0;
        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp),
                                 sizeof(ssp), &bytes)) {
            running = (ssp.dwCurrentState == SERVICE_RUNNING);
        }
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return running;
}

bool query_test_signing_active() {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return false;

    using NtQuerySysInfoFn = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
    auto fn = reinterpret_cast<NtQuerySysInfoFn>(GetProcAddress(ntdll, "NtQuerySystemInformation"));
    if (!fn) return false;

    struct {
        ULONG Length;
        ULONG CodeIntegrityOptions;
    } sci{sizeof(sci), 0};

    constexpr ULONG SystemCodeIntegrityInformation = 103;
    constexpr ULONG CODEINTEGRITY_OPTION_TESTSIGN = 0x00000002;
    if (fn(SystemCodeIntegrityInformation, &sci, sizeof(sci), nullptr) == 0) {
        return (sci.CodeIntegrityOptions & CODEINTEGRITY_OPTION_TESTSIGN) != 0;
    }
    return false;
}

void query_bitlocker_volumes(std::vector<BitLockerVolumeStatus>& out) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool uninit = SUCCEEDED(hr);

    IWbemLocator* loc = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IWbemLocator, reinterpret_cast<void**>(&loc))) && loc != nullptr) {
        IWbemServices* svc = nullptr;
        BSTR ns = SysAllocString(L"ROOT\\CIMV2\\Security\\MicrosoftVolumeEncryption");
        if (SUCCEEDED(loc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc)) && svc != nullptr) {
            CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                              RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);

            BSTR wql = SysAllocString(L"WQL");
            BSTR q = SysAllocString(L"SELECT DriveLetter, ProtectionStatus, ConversionStatus FROM Win32_EncryptableVolume");
            IEnumWbemClassObject* en = nullptr;
            if (SUCCEEDED(svc->ExecQuery(wql, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                         nullptr, &en)) && en != nullptr) {
                IWbemClassObject* obj = nullptr;
                ULONG ret = 0;
                while (en->Next(WBEM_INFINITE, 1, &obj, &ret) == S_OK && obj != nullptr) {
                    BitLockerVolumeStatus bv;
                    VARIANT v{};
                    VariantInit(&v);
                    if (SUCCEEDED(obj->Get(L"DriveLetter", 0, &v, nullptr, nullptr)) && v.vt == VT_BSTR && v.bstrVal) {
                        bv.drive_letter = wide_to_utf8(v.bstrVal);
                    }
                    VariantClear(&v);

                    if (SUCCEEDED(obj->Get(L"ProtectionStatus", 0, &v, nullptr, nullptr)) &&
                        (v.vt == VT_I4 || v.vt == VT_UI4)) {
                        ULONG ps = (v.vt == VT_I4) ? static_cast<ULONG>(v.lVal) : v.ulVal;
                        bv.protection_status = (ps == 1) ? "Protected (On)" : (ps == 0 ? "Unprotected (Off)" : "Unknown");
                    } else {
                        bv.protection_status = "Unknown";
                    }
                    VariantClear(&v);

                    if (SUCCEEDED(obj->Get(L"ConversionStatus", 0, &v, nullptr, nullptr)) &&
                        (v.vt == VT_I4 || v.vt == VT_UI4)) {
                        ULONG cs = (v.vt == VT_I4) ? static_cast<ULONG>(v.lVal) : v.ulVal;
                        switch (cs) {
                            case 0: bv.conversion_status = "Fully Decrypted"; break;
                            case 1: bv.conversion_status = "Fully Encrypted"; break;
                            case 2: bv.conversion_status = "Encryption In Progress"; break;
                            case 3: bv.conversion_status = "Decryption In Progress"; break;
                            default: bv.conversion_status = "Status " + std::to_string(cs); break;
                        }
                    }
                    VariantClear(&v);
                    if (!bv.drive_letter.empty()) {
                        out.push_back(std::move(bv));
                    }
                    obj->Release();
                }
                en->Release();
            }
            SysFreeString(wql);
            SysFreeString(q);
            svc->Release();
        }
        SysFreeString(ns);
        loc->Release();
    }

    if (uninit) CoUninitialize();
}

} // namespace

SecurityAuditInfo SoftwareAuditDetector::detect_security_audit() {
    SecurityAuditInfo sec;

    // 1. UAC
    const wchar_t* uac_key = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System";
    sec.uac_enabled = reg_dword(HKEY_LOCAL_MACHINE, uac_key, L"EnableLUA", 0) != 0;
    sec.uac_consent_admin = reg_dword(HKEY_LOCAL_MACHINE, uac_key, L"ConsentPromptBehaviorAdmin", 5);
    if (!sec.uac_enabled) {
        sec.uac_summary = "Disabled";
    } else if (sec.uac_consent_admin == 2) {
        sec.uac_summary = "Always Notify (High)";
    } else if (sec.uac_consent_admin == 5) {
        sec.uac_summary = "Default (Notify on app changes)";
    } else if (sec.uac_consent_admin == 0) {
        sec.uac_summary = "Elevate without prompting";
    } else {
        sec.uac_summary = "Enabled (Level " + std::to_string(sec.uac_consent_admin) + ")";
    }

    // 2. Windows Defender
    sec.defender_service_running = is_service_running(L"WinDefend");
    DWORD rt_disabled = reg_dword(
        HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows Defender\\Real-Time Protection",
        L"DisableRealtimeMonitoring",
        0
    );
    sec.defender_realtime_enabled = sec.defender_service_running && (rt_disabled == 0);
    if (sec.defender_realtime_enabled) {
        sec.defender_summary = "Active (Real-Time Protection On)";
    } else if (sec.defender_service_running) {
        sec.defender_summary = "Service Running (Real-Time Monitoring Off)";
    } else {
        sec.defender_summary = "Inactive / Third-party AV active";
    }

    // 3. Windows Firewall
    sec.firewall_domain = reg_dword(
        HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Services\\SharedAccess\\Parameters\\FirewallPolicy\\DomainProfile",
        L"EnableFirewall", 1) != 0;
    sec.firewall_private = reg_dword(
        HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Services\\SharedAccess\\Parameters\\FirewallPolicy\\StandardProfile",
        L"EnableFirewall", 1) != 0;
    sec.firewall_public = reg_dword(
        HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Services\\SharedAccess\\Parameters\\FirewallPolicy\\PublicProfile",
        L"EnableFirewall", 1) != 0;

    // 4. Secure Boot & Test Signing
    sec.secure_boot_enabled = reg_dword(
        HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State",
        L"UEFISecureBootEnabled", 0) != 0;
    sec.test_signing_enabled = query_test_signing_active();

    // 5. BitLocker (may require Admin to read full protection status; returns Unknown/Empty gracefully if restricted)
    query_bitlocker_volumes(sec.bitlocker_volumes);

    return sec;
}

std::vector<BatteryDetailInfo> SoftwareAuditDetector::detect_batteries() {
    std::vector<BatteryDetailInfo> list;
    HDEVINFO bdev = SetupDiGetClassDevsW(
        &V64_AUDIT_GUID_DEVICE_BATTERY, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (bdev == INVALID_HANDLE_VALUE) return list;

    SP_DEVICE_INTERFACE_DATA did{};
    did.cbSize = sizeof(did);
    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(bdev, nullptr, &V64_AUDIT_GUID_DEVICE_BATTERY, idx, &did); ++idx) {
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
            BatteryDetailInfo info;

            auto query_str = [&](BATTERY_QUERY_INFORMATION_LEVEL lvl) -> std::string {
                BATTERY_QUERY_INFORMATION bqi{};
                bqi.BatteryTag = tag;
                bqi.InformationLevel = lvl;
                wchar_t wbuf[256]{};
                DWORD b = 0;
                if (DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi),
                                    wbuf, sizeof(wbuf), &b, nullptr)) {
                    return wide_to_utf8(wbuf);
                }
                return {};
            };

            info.device_name = query_str(BatteryDeviceName);
            info.manufacturer = query_str(BatteryManufactureName);
            info.serial_number = query_str(BatterySerialNumber);

            BATTERY_QUERY_INFORMATION bqi{};
            bqi.BatteryTag = tag;
            bqi.InformationLevel = BatteryInformation;
            BATTERY_INFORMATION bi{};
            if (DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi),
                                &bi, sizeof(bi), &bytes, nullptr)) {
                char chem[5]{};
                std::memcpy(chem, bi.Chemistry, 4);
                info.chemistry = chem;
                info.designed_capacity_mwh = bi.DesignedCapacity;
                info.full_charged_capacity_mwh = bi.FullChargedCapacity;
                info.cycle_count = bi.CycleCount;
                if (bi.DesignedCapacity > 0 && bi.FullChargedCapacity <= bi.DesignedCapacity) {
                    info.wear_level_pct = 100.0 * (1.0 - static_cast<double>(bi.FullChargedCapacity) /
                                                         static_cast<double>(bi.DesignedCapacity));
                }
            }

            bqi.InformationLevel = BatteryEstimatedTime;
            ULONG est_sec = 0;
            if (DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi),
                                &est_sec, sizeof(est_sec), &bytes, nullptr) &&
                est_sec != BATTERY_UNKNOWN_TIME) {
                info.estimated_runtime_min = est_sec / 60U;
            }

            BATTERY_WAIT_STATUS bws{};
            bws.BatteryTag = tag;
            BATTERY_STATUS bs{};
            if (DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_STATUS, &bws, sizeof(bws),
                                &bs, sizeof(bs), &bytes, nullptr)) {
                if (bs.Capacity != BATTERY_UNKNOWN_CAPACITY) {
                    info.current_capacity_mwh = bs.Capacity;
                    if (info.full_charged_capacity_mwh > 0) {
                        info.charge_pct = std::clamp(
                            (static_cast<double>(bs.Capacity) / static_cast<double>(info.full_charged_capacity_mwh)) * 100.0,
                            0.0, 100.0);
                    }
                }
                if (bs.Voltage != BATTERY_UNKNOWN_VOLTAGE) {
                    info.voltage_v = static_cast<double>(bs.Voltage) / 1000.0;
                }
                if (bs.Rate != static_cast<LONG>(BATTERY_UNKNOWN_RATE)) {
                    info.rate_w = static_cast<double>(bs.Rate) / 1000.0;
                }

                std::string st;
                if (bs.PowerState & BATTERY_POWER_ON_LINE) st += "AC Online";
                if (bs.PowerState & BATTERY_CHARGING) {
                    if (!st.empty()) st += ", ";
                    st += "Charging";
                }
                if (bs.PowerState & BATTERY_DISCHARGING) {
                    if (!st.empty()) st += ", ";
                    st += "Discharging";
                }
                if (st.empty()) st = "Idle";
                info.power_state = std::move(st);
            }

            list.push_back(std::move(info));
        }

        CloseHandle(hbat);
    }

    SetupDiDestroyDeviceInfoList(bdev);
    return list;
}

#else // Linux / Arch security & /sys/class/power_supply battery health

namespace {

std::string read_str_trim(const std::filesystem::path& p) {
    std::ifstream f(p);
    std::string s;
    if (std::getline(f, s)) {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    }
    return s;
}

uint64_t read_u64_val(const std::filesystem::path& p) {
    std::ifstream f(p);
    uint64_t v = 0;
    if (f >> v) return v;
    return 0;
}

} // namespace

SecurityAuditInfo SoftwareAuditDetector::detect_security_audit() {
    SecurityAuditInfo sec;
    sec.uac_enabled = (geteuid() != 0);
    sec.uac_summary = (geteuid() == 0) ? "Running as root (UID 0)" : "Standard user (sudo/polkit gated)";

    std::string lsm = read_str_trim("/sys/kernel/security/lsm");
    sec.defender_summary = lsm.empty() ? "No LSM active" : ("Linux LSM: " + lsm);
    sec.defender_service_running = !lsm.empty();
    sec.defender_realtime_enabled = (lsm.find("apparmor") != std::string::npos || lsm.find("selinux") != std::string::npos);

    auto fw_active = [](const char* unit) -> bool {
        std::string cmd = std::string("systemctl is-active --quiet ") + unit + " 2>/dev/null";
        return std::system(cmd.c_str()) == 0;
    };
    bool fw = fw_active("ufw") || fw_active("nftables") || fw_active("firewalld");
    sec.firewall_domain = fw;
    sec.firewall_private = fw;
    sec.firewall_public = fw;

    std::error_code ec;
    std::filesystem::path efivars("/sys/firmware/efi/efivars");
    if (std::filesystem::exists(efivars, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(efivars, ec)) {
            if (entry.path().filename().string().rfind("SecureBoot-", 0) == 0) {
                std::ifstream f(entry.path(), std::ios::binary);
                uint8_t buf[5]{};
                if (f.read(reinterpret_cast<char*>(buf), 5) && buf[4] == 1) {
                    sec.secure_boot_enabled = true;
                }
                break;
            }
        }
    }

    std::filesystem::path blk("/sys/block");
    if (std::filesystem::exists(blk, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(blk, ec)) {
            if (entry.path().filename().string().rfind("dm-", 0) == 0) {
                std::string dm_name = read_str_trim(entry.path() / "dm/name");
                std::string uuid = read_str_trim(entry.path() / "dm/uuid");
                if (uuid.rfind("CRYPT-", 0) == 0) {
                    sec.bitlocker_volumes.push_back({"/dev/mapper/" + dm_name, "LUKS Encrypted", "Active"});
                }
            }
        }
    }
    return sec;
}

std::vector<BatteryDetailInfo> SoftwareAuditDetector::detect_batteries() {
    std::vector<BatteryDetailInfo> list;
    std::error_code ec;
    std::filesystem::path ps("/sys/class/power_supply");
    if (!std::filesystem::exists(ps, ec)) return list;

    for (const auto& entry : std::filesystem::directory_iterator(ps, ec)) {
        if (read_str_trim(entry.path() / "type") != "Battery") continue;
        BatteryDetailInfo info;
        info.device_name = read_str_trim(entry.path() / "model_name");
        if (info.device_name.empty()) info.device_name = entry.path().filename().string();
        info.manufacturer = read_str_trim(entry.path() / "manufacturer");
        info.serial_number = read_str_trim(entry.path() / "serial_number");
        info.chemistry = read_str_trim(entry.path() / "technology");
        info.power_state = read_str_trim(entry.path() / "status");

        uint64_t efd = read_u64_val(entry.path() / "energy_full_design");
        uint64_t ef = read_u64_val(entry.path() / "energy_full");
        uint64_t en = read_u64_val(entry.path() / "energy_now");
        info.designed_capacity_mwh = static_cast<uint32_t>(efd / 1000ULL);
        info.full_charged_capacity_mwh = static_cast<uint32_t>(ef / 1000ULL);
        info.current_capacity_mwh = static_cast<uint32_t>(en / 1000ULL);
        if (efd > 0 && ef <= efd) {
            info.wear_level_pct = 100.0 * static_cast<double>(efd - ef) / static_cast<double>(efd);
        }
        info.cycle_count = static_cast<uint32_t>(read_u64_val(entry.path() / "cycle_count"));
        info.voltage_v = static_cast<double>(read_u64_val(entry.path() / "voltage_now")) / 1e6;
        info.rate_w = static_cast<double>(read_u64_val(entry.path() / "power_now")) / 1e6;
        info.charge_pct = static_cast<double>(read_u64_val(entry.path() / "capacity"));
        list.push_back(std::move(info));
    }
    return list;
}

#endif // _WIN32

} // namespace vortex64
