#include "vortex64/storage_smart.hpp"

#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#include <ntddstor.h>
#include <ntdddisk.h>
#include <nvme.h>
#else
#include <filesystem>
#include <fstream>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace vortex64 {

namespace {

std::string trim_ascii_copy(const char* s) {
    if (s == nullptr) return {};
    std::string out(s);
    while (!out.empty() && (out.back() == ' ' || out.back() == '\0' || out.back() == '\r' || out.back() == '\n')) {
        out.pop_back();
    }
    while (!out.empty() && out.front() == ' ') {
        out.erase(out.begin());
    }
    return out;
}

#ifdef _WIN32
std::string bus_type_name(STORAGE_BUS_TYPE bt) {
    switch (bt) {
        case BusTypeScsi: return "SCSI";
        case BusTypeAtapi: return "ATAPI";
        case BusTypeAta: return "ATA";
        case BusType1394: return "IEEE 1394";
        case BusTypeSsa: return "SSA";
        case BusTypeFibre: return "Fibre Channel";
        case BusTypeUsb: return "USB";
        case BusTypeRAID: return "RAID";
        case BusTypeiScsi: return "iSCSI";
        case BusTypeSas: return "SAS";
        case BusTypeSata: return "SATA";
        case BusTypeSd: return "SD";
        case BusTypeMmc: return "MMC";
        case BusTypeVirtual: return "Virtual";
        case BusTypeFileBackedVirtual: return "File-Backed Virtual";
        case BusTypeSpaces: return "Storage Spaces";
        case BusTypeNvme: return "NVMe";
        case BusTypeSCM: return "SCM";
        case BusTypeUfs: return "UFS";
        default: return "Unknown";
    }
}

uint64_t u128_to_u64_clamped(const uint8_t bytes[16]) {
    uint64_t lo = 0;
    std::memcpy(&lo, bytes, sizeof(lo));
    return lo;
}

bool query_nvme_health(HANDLE h, NvmeHealthInfo& out) {
    constexpr DWORD buf_size = FIELD_OFFSET(STORAGE_PROPERTY_QUERY, AdditionalParameters)
                             + sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA)
                             + sizeof(NVME_HEALTH_INFO_LOG);
    std::vector<uint8_t> buf(buf_size, 0);

    auto* query = reinterpret_cast<STORAGE_PROPERTY_QUERY*>(buf.data());
    query->PropertyId = StorageDeviceProtocolSpecificProperty;
    query->QueryType = PropertyStandardQuery;

    auto* proto = reinterpret_cast<STORAGE_PROTOCOL_SPECIFIC_DATA*>(query->AdditionalParameters);
    proto->ProtocolType = ProtocolTypeNvme;
    proto->DataType = NVMeDataTypeLogPage;
    proto->ProtocolDataRequestValue = NVME_LOG_PAGE_HEALTH_INFO;
    proto->ProtocolDataRequestSubValue = 0;
    proto->ProtocolDataOffset = sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA);
    proto->ProtocolDataLength = sizeof(NVME_HEALTH_INFO_LOG);

    DWORD returned = 0;
    if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY,
                         buf.data(), buf_size,
                         buf.data(), buf_size,
                         &returned, nullptr)) {
        return false;
    }

    auto* desc = reinterpret_cast<STORAGE_PROTOCOL_DATA_DESCRIPTOR*>(buf.data());
    if (desc->ProtocolSpecificData.ProtocolDataOffset < sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA) ||
        desc->ProtocolSpecificData.ProtocolDataLength < sizeof(NVME_HEALTH_INFO_LOG)) {
        return false;
    }

    const uint8_t* payload = reinterpret_cast<const uint8_t*>(&desc->ProtocolSpecificData)
                           + desc->ProtocolSpecificData.ProtocolDataOffset;
    NVME_HEALTH_INFO_LOG log{};
    std::memcpy(&log, payload, sizeof(log));

    uint16_t temp_k = static_cast<uint16_t>(log.Temperature[0] | (log.Temperature[1] << 8));
    out.valid = true;
    out.critical_warning = log.CriticalWarning.AsUchar;
    out.temperature_c = static_cast<int32_t>(temp_k) - 273;
    out.available_spare_pct = log.AvailableSpare;
    out.available_spare_threshold_pct = log.AvailableSpareThreshold;
    out.percentage_used = log.PercentageUsed;

    // 1 Data Unit = 512,000 bytes (1000 * 512 bytes)
    double du_read = static_cast<double>(u128_to_u64_clamped(log.DataUnitRead));
    double du_written = static_cast<double>(u128_to_u64_clamped(log.DataUnitWritten));
    out.tb_read = (du_read * 512000.0) / 1e12;
    out.tb_written = (du_written * 512000.0) / 1e12;

    out.power_cycles = u128_to_u64_clamped(log.PowerCycle);
    out.power_on_hours = u128_to_u64_clamped(log.PowerOnHours);
    out.unsafe_shutdowns = u128_to_u64_clamped(log.UnsafeShutdowns);
    out.media_errors = u128_to_u64_clamped(log.MediaErrors);
    return true;
}

#pragma pack(push, 1)
struct AtaSmartAttrRaw {
    uint8_t  id;
    uint16_t flags;
    uint8_t  current;
    uint8_t  worst;
    uint8_t  raw[6];
    uint8_t  reserved;
};

struct AtaSmartThreshRaw {
    uint8_t id;
    uint8_t threshold;
    uint8_t reserved[10];
};
#pragma pack(pop)

bool query_ata_smart(HANDLE h, uint32_t drive_idx, std::vector<SmartAttribute>& out_attrs, int32_t& out_temp, bool& has_temp) {
    GETVERSIONINPARAMS ver{};
    DWORD bytes = 0;
    if (!DeviceIoControl(h, SMART_GET_VERSION, nullptr, 0, &ver, sizeof(ver), &bytes, nullptr)) {
        return false;
    }

    SENDCMDINPARAMS in_cmd{};
    std::vector<uint8_t> out_attr_buf(sizeof(SENDCMDOUTPARAMS) - 1 + 512, 0);
    in_cmd.cBufferSize = READ_ATTRIBUTE_BUFFER_SIZE;
    in_cmd.irDriveRegs.bFeaturesReg = READ_ATTRIBUTES;
    in_cmd.irDriveRegs.bSectorCountReg = 1;
    in_cmd.irDriveRegs.bSectorNumberReg = 1;
    in_cmd.irDriveRegs.bCylLowReg = SMART_CYL_LOW;
    in_cmd.irDriveRegs.bCylHighReg = SMART_CYL_HI;
    in_cmd.irDriveRegs.bDriveHeadReg = static_cast<BYTE>(0xA0 | ((drive_idx & 1U) << 4));
    in_cmd.irDriveRegs.bCommandReg = SMART_CMD;
    in_cmd.bDriveNumber = static_cast<BYTE>(drive_idx);

    if (!DeviceIoControl(h, SMART_RCV_DRIVE_DATA,
                         &in_cmd, sizeof(SENDCMDINPARAMS) - 1,
                         out_attr_buf.data(), static_cast<DWORD>(out_attr_buf.size()),
                         &bytes, nullptr)) {
        return false;
    }

    uint8_t thresholds[256]{};
    in_cmd.irDriveRegs.bFeaturesReg = READ_THRESHOLDS;
    std::vector<uint8_t> out_thresh_buf(sizeof(SENDCMDOUTPARAMS) - 1 + 512, 0);
    if (DeviceIoControl(h, SMART_RCV_DRIVE_DATA,
                        &in_cmd, sizeof(SENDCMDINPARAMS) - 1,
                        out_thresh_buf.data(), static_cast<DWORD>(out_thresh_buf.size()),
                        &bytes, nullptr)) {
        const uint8_t* tdata = reinterpret_cast<const SENDCMDOUTPARAMS*>(out_thresh_buf.data())->bBuffer;
        for (int i = 0; i < 30; ++i) {
            AtaSmartThreshRaw tr{};
            std::memcpy(&tr, tdata + 2 + i * sizeof(AtaSmartThreshRaw), sizeof(tr));
            if (tr.id != 0) {
                thresholds[tr.id] = tr.threshold;
            }
        }
    }

    const uint8_t* adata = reinterpret_cast<const SENDCMDOUTPARAMS*>(out_attr_buf.data())->bBuffer;
    for (int i = 0; i < 30; ++i) {
        AtaSmartAttrRaw raw{};
        std::memcpy(&raw, adata + 2 + i * sizeof(AtaSmartAttrRaw), sizeof(raw));
        if (raw.id == 0) continue;

        SmartAttribute attr;
        attr.id = raw.id;
        attr.name = StorageSmartDetector::ata_attribute_name(raw.id);
        attr.flags = raw.flags;
        attr.current = raw.current;
        attr.worst = raw.worst;
        attr.threshold = thresholds[raw.id];
        attr.raw_value = 0;
        for (int b = 5; b >= 0; --b) {
            attr.raw_value = (attr.raw_value << 8) | raw.raw[b];
        }

        if (raw.id == 0xC2 || raw.id == 0xBE) {
            int32_t t = static_cast<int32_t>(raw.raw[0]);
            if (t > 0 && t < 120) {
                out_temp = t;
                has_temp = true;
            }
        }
        out_attrs.push_back(std::move(attr));
    }
    return !out_attrs.empty();
}
#endif // _WIN32

} // namespace

std::string StorageSmartDetector::ata_attribute_name(uint8_t id) {
    switch (id) {
        case 0x01: return "Raw Read Error Rate";
        case 0x05: return "Reallocated Sectors Count";
        case 0x09: return "Power-On Hours";
        case 0x0C: return "Power Cycle Count";
        case 0xAA: return "Available Reserved Space";
        case 0xAB: return "Program Fail Count";
        case 0xAC: return "Erase Fail Count";
        case 0xAD: return "Wear Leveling Count";
        case 0xAE: return "Unexpected Power Loss Count";
        case 0xB7: return "SATA Downshift Count";
        case 0xBB: return "Reported Uncorrectable Errors";
        case 0xBE: return "Airflow Temperature";
        case 0xC2: return "Temperature";
        case 0xC4: return "Reallocation Event Count";
        case 0xC5: return "Current Pending Sector Count";
        case 0xC6: return "Uncorrectable Sector Count";
        case 0xC7: return "UltraDMA CRC Error Count";
        case 0xE7: return "SSD Life Left";
        case 0xE9: return "Media Wearout Indicator";
        case 0xF1: return "Total LBAs Written";
        case 0xF2: return "Total LBAs Read";
        default: {
            char buf[32]{};
            std::snprintf(buf, sizeof(buf), "Attribute 0x%02X", id);
            return buf;
        }
    }
}

std::vector<StorageDriveInfo> StorageSmartDetector::detect() {
    std::vector<StorageDriveInfo> drives;

#ifdef _WIN32
    for (uint32_t idx = 0; idx < 16; ++idx) {
        wchar_t path_w[64]{};
        std::swprintf(path_w, 64, L"\\\\.\\PhysicalDrive%u", idx);

        // Try RW first for SMART/NVMe, fall back to Read/Query only for non-admin
        HANDLE h = CreateFileW(path_w, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        bool rw_access = (h != INVALID_HANDLE_VALUE);
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileW(path_w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
        }
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileW(path_w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
        }
        if (h == INVALID_HANDLE_VALUE) {
            continue;
        }

        StorageDriveInfo drv;
        drv.drive_index = idx;
        char path_a[64]{};
        std::snprintf(path_a, sizeof(path_a), "\\\\.\\PhysicalDrive%u", idx);
        drv.device_path = path_a;

        // Device Descriptor
        STORAGE_PROPERTY_QUERY q{};
        q.PropertyId = StorageDeviceProperty;
        q.QueryType = PropertyStandardQuery;
        std::vector<uint8_t> desc_buf(4096, 0);
        DWORD bytes = 0;
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q),
                            desc_buf.data(), static_cast<DWORD>(desc_buf.size()), &bytes, nullptr)) {
            auto* d = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(desc_buf.data());
            drv.bus_type = bus_type_name(d->BusType);
            drv.is_ssd = (d->BusType == BusTypeNvme);

            std::string vendor = d->VendorIdOffset ? trim_ascii_copy(reinterpret_cast<const char*>(desc_buf.data() + d->VendorIdOffset)) : "";
            std::string product = d->ProductIdOffset ? trim_ascii_copy(reinterpret_cast<const char*>(desc_buf.data() + d->ProductIdOffset)) : "";
            drv.model = (!vendor.empty() && product.find(vendor) == std::string::npos) ? (vendor + " " + product) : product;
            if (d->ProductRevisionOffset) {
                drv.firmware_revision = trim_ascii_copy(reinterpret_cast<const char*>(desc_buf.data() + d->ProductRevisionOffset));
            }
            if (d->SerialNumberOffset) {
                drv.serial_number = trim_ascii_copy(reinterpret_cast<const char*>(desc_buf.data() + d->SerialNumberOffset));
            }
        }

        // Seek Penalty -> SSD detection
        q.PropertyId = StorageDeviceSeekPenaltyProperty;
        DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q),
                            &seek, sizeof(seek), &bytes, nullptr)) {
            drv.is_ssd = !seek.IncursSeekPenalty;
        }

        // TRIM support
        q.PropertyId = StorageDeviceTrimProperty;
        DEVICE_TRIM_DESCRIPTOR trim{};
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q),
                            &trim, sizeof(trim), &bytes, nullptr)) {
            drv.trim_enabled = trim.TrimEnabled != 0;
        }

        // Capacity via IOCTL_DISK_GET_LENGTH_INFO
        GET_LENGTH_INFORMATION len_info{};
        if (DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0,
                            &len_info, sizeof(len_info), &bytes, nullptr)) {
            drv.capacity_bytes = static_cast<uint64_t>(len_info.Length.QuadPart);
        }

        // SMART / NVMe Health
        if (drv.bus_type == "NVMe") {
            if (query_nvme_health(h, drv.nvme_health)) {
                drv.temperature_c = drv.nvme_health.temperature_c;
                drv.has_temperature = true;
            } else {
                drv.health_note = rw_access ? "NVMe log query unsupported" : "Requires Administrator for NVMe Health Log";
            }
        } else {
            if (!query_ata_smart(h, idx, drv.ata_attributes, drv.temperature_c, drv.has_temperature)) {
                drv.health_note = rw_access ? "ATA SMART unavailable (USB/RAID bridge)" : "Requires Administrator for ATA SMART";
            }
        }

        CloseHandle(h);
        drives.push_back(std::move(drv));
    }
#else
    auto read_sys_str = [](const std::filesystem::path& p) -> std::string {
        std::ifstream f(p);
        std::string line;
        if (std::getline(f, line)) return trim_ascii_copy(line.c_str());
        return {};
    };
    auto read_sys_u64 = [](const std::filesystem::path& p) -> uint64_t {
        std::ifstream f(p);
        uint64_t v = 0;
        if (f >> v) return v;
        return 0;
    };

    std::error_code ec;
    std::filesystem::path blk("/sys/block");
    if (std::filesystem::exists(blk, ec)) {
        uint32_t idx = 0;
        for (const auto& entry : std::filesystem::directory_iterator(blk, ec)) {
            std::string name = entry.path().filename().string();
            if (name.rfind("nvme", 0) != 0 && name.rfind("sd", 0) != 0 && name.rfind("vd", 0) != 0) continue;

            StorageDriveInfo drv;
            drv.drive_index = idx++;
            drv.device_path = "/dev/" + name;
            std::filesystem::path dev = entry.path() / "device";
            drv.model = read_sys_str(dev / "model");
            if (drv.model.empty()) drv.model = name;
            drv.firmware_revision = read_sys_str(dev / "firmware_rev");
            if (drv.firmware_revision.empty()) drv.firmware_revision = read_sys_str(dev / "rev");
            drv.serial_number = read_sys_str(dev / "serial");
            drv.bus_type = (name.rfind("nvme", 0) == 0) ? "NVMe" : (name.rfind("vd", 0) == 0 ? "VirtIO" : "SATA/SCSI");
            uint64_t sectors = read_sys_u64(entry.path() / "size");
            drv.capacity_bytes = sectors * 512ULL;
            uint64_t rot = read_sys_u64(entry.path() / "queue/rotational");
            drv.is_ssd = (rot == 0) || (drv.bus_type == "NVMe");
            drv.trim_enabled = read_sys_u64(entry.path() / "queue/discard_granularity") > 0;

            std::filesystem::path hwmon_dir = dev / "hwmon";
            if (std::filesystem::exists(hwmon_dir, ec)) {
                for (const auto& hm : std::filesystem::directory_iterator(hwmon_dir, ec)) {
                    uint64_t mc = read_sys_u64(hm.path() / "temp1_input");
                    if (mc > 0 && mc < 200000) {
                        drv.temperature_c = static_cast<int32_t>(mc / 1000);
                        drv.has_temperature = true;
                        break;
                    }
                }
            }
            drives.push_back(std::move(drv));
        }
    }
#endif

    return drives;
}

} // namespace vortex64
