#include "vortex64/devices_network.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <initguid.h>
#include <iphlpapi.h>
#include <winioctl.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <usbioctl.h>
#include <usbiodef.h>
#else
#include <arpa/inet.h>
#include <filesystem>
#include <fstream>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace vortex64 {

namespace {

#ifdef _WIN32
DEFINE_GUID(V64_GUID_DEVINTERFACE_USB_HUB, 0xF18A0E88, 0xC30C, 0x11D0,
            0x88, 0x15, 0x00, 0xA0, 0xC9, 0x06, 0xBE, 0xD8);

std::string wide_to_utf8(const wchar_t* ws) {
    if (ws == nullptr || ws[0] == L'\0') return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), len, nullptr, nullptr);
    return out;
}

std::string get_dev_prop_str(HDEVINFO info, PSP_DEVINFO_DATA data, DWORD prop) {
    wchar_t buf[512]{};
    if (SetupDiGetDeviceRegistryPropertyW(info, data, prop, nullptr,
                                          reinterpret_cast<PBYTE>(buf), sizeof(buf), nullptr)) {
        return wide_to_utf8(buf);
    }
    return {};
}

void parse_vid_pid_from_hwid(const std::string& hwid, uint16_t& vid, uint16_t& pid) {
    auto pos_v = hwid.find("VEN_");
    if (pos_v != std::string::npos && pos_v + 8 <= hwid.size()) {
        vid = static_cast<uint16_t>(std::strtoul(hwid.substr(pos_v + 4, 4).c_str(), nullptr, 16));
    }
    auto pos_d = hwid.find("DEV_");
    if (pos_d != std::string::npos && pos_d + 8 <= hwid.size()) {
        pid = static_cast<uint16_t>(std::strtoul(hwid.substr(pos_d + 4, 4).c_str(), nullptr, 16));
    }
}

void collect_cm_resources(DEVINST dev_inst, std::string& irq_out, std::string& mem_out) {
    LOG_CONF log_conf = 0;
    if (CM_Get_First_Log_Conf(&log_conf, dev_inst, ALLOC_LOG_CONF) != CR_SUCCESS) {
        return;
    }

    RES_DES res_des = log_conf;
    RES_DES next_res = 0;
    RESOURCEID res_id = 0;

    while (CM_Get_Next_Res_Des(&next_res, res_des, ResType_All, &res_id, 0) == CR_SUCCESS) {
        if (res_des != log_conf) {
            CM_Free_Res_Des_Handle(res_des);
        }
        res_des = next_res;

        ULONG sz = 0;
        if (CM_Get_Res_Des_Data_Size(&sz, res_des, 0) != CR_SUCCESS || sz == 0) {
            continue;
        }
        std::vector<uint8_t> buf(sz);
        if (CM_Get_Res_Des_Data(res_des, buf.data(), sz, 0) != CR_SUCCESS) {
            continue;
        }

        if (res_id == ResType_IRQ && sz >= sizeof(IRQ_RESOURCE)) {
            auto* irq = reinterpret_cast<const IRQ_RESOURCE*>(buf.data());
            char tmp[32]{};
            std::snprintf(tmp, sizeof(tmp), "IRQ %lu", irq->IRQ_Header.IRQD_Alloc_Num);
            if (!irq_out.empty()) irq_out += ", ";
            irq_out += tmp;
        } else if (res_id == ResType_Mem && sz >= sizeof(MEM_RESOURCE)) {
            auto* mem = reinterpret_cast<const MEM_RESOURCE*>(buf.data());
            if (mem_out.size() < 80) {
                char tmp[64]{};
                std::snprintf(tmp, sizeof(tmp), "0x%llX-0x%llX",
                              static_cast<unsigned long long>(mem->MEM_Header.MD_Alloc_Base),
                              static_cast<unsigned long long>(mem->MEM_Header.MD_Alloc_End));
                if (!mem_out.empty()) mem_out += ", ";
                mem_out += tmp;
            }
        }
    }

    if (res_des != log_conf) {
        CM_Free_Res_Des_Handle(res_des);
    }
    CM_Free_Log_Conf_Handle(log_conf);
}

std::vector<PciDeviceInfo> detect_pci_devices() {
    std::vector<PciDeviceInfo> list;
    HDEVINFO hdev = SetupDiGetClassDevsW(nullptr, L"PCI", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (hdev == INVALID_HANDLE_VALUE) return list;

    SP_DEVINFO_DATA data{};
    data.cbSize = sizeof(data);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(hdev, i, &data); ++i) {
        PciDeviceInfo dev;
        dev.description = get_dev_prop_str(hdev, &data, SPDRP_DEVICEDESC);
        dev.manufacturer = get_dev_prop_str(hdev, &data, SPDRP_MFG);
        dev.location = get_dev_prop_str(hdev, &data, SPDRP_LOCATION_INFORMATION);
        dev.hardware_id = get_dev_prop_str(hdev, &data, SPDRP_HARDWAREID);
        parse_vid_pid_from_hwid(dev.hardware_id, dev.vendor_id, dev.device_id);
        collect_cm_resources(data.DevInst, dev.irq_summary, dev.mem_summary);
        list.push_back(std::move(dev));
    }

    SetupDiDestroyDeviceInfoList(hdev);
    return list;
}

std::string usb_speed_name(UCHAR speed) {
    switch (speed) {
        case UsbLowSpeed:   return "USB 1.0 Low (1.5 Mbps)";
        case UsbFullSpeed:  return "USB 1.1 Full (12 Mbps)";
        case UsbHighSpeed:  return "USB 2.0 High (480 Mbps)";
        case UsbSuperSpeed: return "USB 3.x SuperSpeed (5+ Gbps)";
        default:            return "Unknown";
    }
}

std::string usb_class_name(uint8_t cls) {
    switch (cls) {
        case 0x00: return "Composite / Per-Interface";
        case 0x01: return "Audio";
        case 0x02: return "CDC Communications";
        case 0x03: return "HID (Mouse/Keyboard)";
        case 0x08: return "Mass Storage";
        case 0x09: return "USB Hub";
        case 0x0E: return "Video (Webcam)";
        case 0xE0: return "Wireless (Bluetooth/Wi-Fi)";
        default: {
            char buf[16]{};
            std::snprintf(buf, sizeof(buf), "Class 0x%02X", cls);
            return buf;
        }
    }
}

std::vector<UsbDeviceInfo> detect_usb_devices() {
    std::vector<UsbDeviceInfo> list;
    HDEVINFO hdev = SetupDiGetClassDevsW(
        &V64_GUID_DEVINTERFACE_USB_HUB, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hdev == INVALID_HANDLE_VALUE) return list;

    SP_DEVICE_INTERFACE_DATA if_data{};
    if_data.cbSize = sizeof(if_data);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(hdev, nullptr, &V64_GUID_DEVINTERFACE_USB_HUB, i, &if_data); ++i) {
        DWORD req_size = 0;
        SetupDiGetDeviceInterfaceDetailW(hdev, &if_data, nullptr, 0, &req_size, nullptr);
        if (req_size == 0) continue;

        std::vector<uint8_t> detail_buf(req_size, 0);
        auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(detail_buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        SP_DEVINFO_DATA dev_info{};
        dev_info.cbSize = sizeof(dev_info);
        if (!SetupDiGetDeviceInterfaceDetailW(hdev, &if_data, detail, req_size, nullptr, &dev_info)) {
            continue;
        }

        std::string hub_name = get_dev_prop_str(hdev, &dev_info, SPDRP_DEVICEDESC);
        HANDLE hub = CreateFileW(detail->DevicePath, GENERIC_WRITE, FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING, 0, nullptr);
        if (hub == INVALID_HANDLE_VALUE) {
            hub = CreateFileW(detail->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
        }
        if (hub == INVALID_HANDLE_VALUE) continue;

        USB_NODE_INFORMATION node_info;
        ZeroMemory(&node_info, sizeof(node_info));
        node_info.NodeType = UsbHub;
        DWORD bytes = 0;
        if (DeviceIoControl(hub, IOCTL_USB_GET_NODE_INFORMATION, &node_info, sizeof(node_info),
                            &node_info, sizeof(node_info), &bytes, nullptr)) {
            ULONG num_ports = node_info.u.HubInformation.HubDescriptor.bNumberOfPorts;
            for (ULONG p = 1; p <= num_ports; ++p) {
#pragma warning(push)
#pragma warning(disable : 4815)
                USB_NODE_CONNECTION_INFORMATION_EX conn;
#pragma warning(pop)
                ZeroMemory(&conn, sizeof(conn));
                conn.ConnectionIndex = p;
                if (DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX,
                                    &conn, sizeof(conn), &conn, sizeof(conn), &bytes, nullptr) &&
                    conn.ConnectionStatus == DeviceConnected) {
                    UsbDeviceInfo u;
                    u.controller_or_hub = hub_name;
                    u.port_number = p;
                    u.vendor_id = conn.DeviceDescriptor.idVendor;
                    u.product_id = conn.DeviceDescriptor.idProduct;
                    u.speed = usb_speed_name(conn.Speed);
                    u.device_class = usb_class_name(conn.DeviceDescriptor.bDeviceClass);
                    char desc[64]{};
                    std::snprintf(desc, sizeof(desc), "VID_%04X&PID_%04X (USB %x.%02x)",
                                  u.vendor_id, u.product_id,
                                  conn.DeviceDescriptor.bcdUSB >> 8,
                                  conn.DeviceDescriptor.bcdUSB & 0xFF);
                    u.description = desc;
                    list.push_back(std::move(u));
                }
            }
        }
        CloseHandle(hub);
    }

    SetupDiDestroyDeviceInfoList(hdev);
    return list;
}

std::string if_type_name(IFTYPE t) {
    switch (t) {
        case IF_TYPE_ETHERNET_CSMACD:   return "Ethernet";
        case IF_TYPE_IEEE80211:         return "Wi-Fi (802.11)";
        case IF_TYPE_SOFTWARE_LOOPBACK: return "Loopback";
        case IF_TYPE_TUNNEL:            return "Tunnel / VPN";
        default:                        return "Other";
    }
}

std::string op_status_name(IF_OPER_STATUS st) {
    switch (st) {
        case IfOperStatusUp:         return "Up";
        case IfOperStatusDown:       return "Down";
        case IfOperStatusDormant:    return "Dormant";
        case IfOperStatusNotPresent: return "Not Present";
        default:                     return "Unknown";
    }
}

std::vector<NetworkAdapterInfo> detect_network_adapters() {
    std::vector<NetworkAdapterInfo> list;
    ULONG buf_len = 16384;
    std::vector<uint8_t> buf(buf_len);

    ULONG res = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, nullptr,
                                     reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()), &buf_len);
    if (res == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        res = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, nullptr,
                                   reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()), &buf_len);
    }
    if (res != NO_ERROR) return list;

    for (auto* cur = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()); cur != nullptr; cur = cur->Next) {
        NetworkAdapterInfo na;
        na.friendly_name = wide_to_utf8(cur->FriendlyName);
        na.description = wide_to_utf8(cur->Description);
        na.type = if_type_name(cur->IfType);
        na.status = op_status_name(cur->OperStatus);
        na.tx_speed_bps = cur->TransmitLinkSpeed;
        na.rx_speed_bps = cur->ReceiveLinkSpeed;

        if (cur->PhysicalAddressLength > 0) {
            std::string mac;
            for (ULONG i = 0; i < cur->PhysicalAddressLength; ++i) {
                char b[4]{};
                std::snprintf(b, sizeof(b), i + 1 < cur->PhysicalAddressLength ? "%02X:" : "%02X",
                              cur->PhysicalAddress[i]);
                mac += b;
            }
            na.mac_address = mac;
        }

        for (auto* ua = cur->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
            char ip_buf[INET6_ADDRSTRLEN]{};
            if (ua->Address.lpSockaddr->sa_family == AF_INET) {
                auto* sin = reinterpret_cast<sockaddr_in*>(ua->Address.lpSockaddr);
                inet_ntop(AF_INET, &sin->sin_addr, ip_buf, sizeof(ip_buf));
                na.ip_addresses.emplace_back(ip_buf);
            } else if (ua->Address.lpSockaddr->sa_family == AF_INET6) {
                auto* sin6 = reinterpret_cast<sockaddr_in6*>(ua->Address.lpSockaddr);
                inet_ntop(AF_INET6, &sin6->sin6_addr, ip_buf, sizeof(ip_buf));
                na.ip_addresses.emplace_back(ip_buf);
            }
        }
        list.push_back(std::move(na));
    }
    return list;
}

#else // Linux sysfs PCI/USB + getifaddrs Network enumeration

std::string read_line_trim(const std::filesystem::path& p) {
    std::ifstream f(p);
    std::string s;
    if (std::getline(f, s)) {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    }
    return s;
}

std::vector<PciDeviceInfo> detect_pci_devices() {
    std::vector<PciDeviceInfo> list;
    std::error_code ec;
    std::filesystem::path pci("/sys/bus/pci/devices");
    if (!std::filesystem::exists(pci, ec)) return list;

    for (const auto& entry : std::filesystem::directory_iterator(pci, ec)) {
        PciDeviceInfo d;
        d.location = entry.path().filename().string();
        std::string vstr = read_line_trim(entry.path() / "vendor");
        std::string dstr = read_line_trim(entry.path() / "device");
        d.vendor_id = static_cast<uint16_t>(std::strtoul(vstr.c_str(), nullptr, 0));
        d.device_id = static_cast<uint16_t>(std::strtoul(dstr.c_str(), nullptr, 0));
        d.irq_summary = "IRQ " + read_line_trim(entry.path() / "irq");

        std::ifstream uf(entry.path() / "uevent");
        std::string line, driver_name, pci_cls;
        while (std::getline(uf, line)) {
            if (line.rfind("DRIVER=", 0) == 0) driver_name = line.substr(7);
            else if (line.rfind("PCI_CLASS=", 0) == 0) pci_cls = line.substr(10);
        }
        d.description = driver_name.empty() ? ("PCI Class " + pci_cls) : ("Driver: " + driver_name);
        d.manufacturer = (d.vendor_id == 0x8086) ? "Intel"
                       : (d.vendor_id == 0x1022) ? "AMD"
                       : (d.vendor_id == 0x10DE) ? "NVIDIA" : "";
        list.push_back(std::move(d));
    }
    return list;
}

std::vector<UsbDeviceInfo> detect_usb_devices() {
    std::vector<UsbDeviceInfo> list;
    std::error_code ec;
    std::filesystem::path usb("/sys/bus/usb/devices");
    if (!std::filesystem::exists(usb, ec)) return list;

    for (const auto& entry : std::filesystem::directory_iterator(usb, ec)) {
        std::filesystem::path vp = entry.path() / "idVendor";
        if (!std::filesystem::exists(vp, ec)) continue;
        UsbDeviceInfo u;
        u.controller_or_hub = entry.path().filename().string();
        u.vendor_id = static_cast<uint16_t>(std::strtoul(read_line_trim(vp).c_str(), nullptr, 16));
        u.product_id = static_cast<uint16_t>(std::strtoul(read_line_trim(entry.path() / "idProduct").c_str(), nullptr, 16));
        u.speed = read_line_trim(entry.path() / "speed") + " Mbps";
        u.device_class = read_line_trim(entry.path() / "bDeviceClass");
        std::string mfg = read_line_trim(entry.path() / "manufacturer");
        std::string prod = read_line_trim(entry.path() / "product");
        u.description = mfg.empty() ? prod : (mfg + " " + prod);
        list.push_back(std::move(u));
    }
    return list;
}

std::vector<NetworkAdapterInfo> detect_network_adapters() {
    std::vector<NetworkAdapterInfo> list;
    std::error_code ec;
    std::filesystem::path net("/sys/class/net");
    if (!std::filesystem::exists(net, ec)) return list;

    struct ifaddrs* ifa_list = nullptr;
    getifaddrs(&ifa_list);

    for (const auto& entry : std::filesystem::directory_iterator(net, ec)) {
        std::string ifname = entry.path().filename().string();
        if (ifname == "lo") continue;

        NetworkAdapterInfo na;
        na.friendly_name = ifname;
        na.description = ifname;
        na.status = (read_line_trim(entry.path() / "operstate") == "up") ? "Up" : "Down";
        na.mac_address = read_line_trim(entry.path() / "address");
        na.type = std::filesystem::exists(entry.path() / "wireless", ec) ? "Wi-Fi (IEEE 802.11)" : "Ethernet";
        long spd_mbps = std::atol(read_line_trim(entry.path() / "speed").c_str());
        if (spd_mbps > 0) {
            na.tx_speed_bps = static_cast<uint64_t>(spd_mbps) * 1'000'000ULL;
            na.rx_speed_bps = na.tx_speed_bps;
        }
        for (struct ifaddrs* ifa = ifa_list; ifa != nullptr; ifa = ifa->ifa_next) {
            if (!ifa->ifa_addr || !ifa->ifa_name || ifname != ifa->ifa_name) continue;
            char ip_buf[INET6_ADDRSTRLEN]{};
            if (ifa->ifa_addr->sa_family == AF_INET) {
                auto* sin = reinterpret_cast<sockaddr_in*>(ifa->ifa_addr);
                inet_ntop(AF_INET, &sin->sin_addr, ip_buf, sizeof(ip_buf));
                na.ip_addresses.emplace_back(ip_buf);
            } else if (ifa->ifa_addr->sa_family == AF_INET6) {
                auto* sin6 = reinterpret_cast<sockaddr_in6*>(ifa->ifa_addr);
                inet_ntop(AF_INET6, &sin6->sin6_addr, ip_buf, sizeof(ip_buf));
                na.ip_addresses.emplace_back(ip_buf);
            }
        }
        list.push_back(std::move(na));
    }
    if (ifa_list) freeifaddrs(ifa_list);
    return list;
}

#endif // _WIN32

} // namespace

DevicesAndNetworkInfo DevicesNetworkDetector::detect() {
    DevicesAndNetworkInfo out;
    out.pci_devices = detect_pci_devices();
    out.usb_devices = detect_usb_devices();
    out.network_adapters = detect_network_adapters();
    return out;
}

} // namespace vortex64