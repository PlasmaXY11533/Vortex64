#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vortex64 {

struct PciDeviceInfo {
    uint16_t vendor_id = 0;
    uint16_t device_id = 0;
    std::string description;
    std::string manufacturer;
    std::string location;
    std::string hardware_id;
    std::string irq_summary;
    std::string mem_summary;
};

struct UsbDeviceInfo {
    std::string controller_or_hub;
    uint32_t port_number = 0;
    uint16_t vendor_id = 0;
    uint16_t product_id = 0;
    std::string speed;
    std::string device_class;
    std::string description;
};

struct NetworkAdapterInfo {
    std::string friendly_name;
    std::string description;
    std::string type;
    std::string status;
    std::string mac_address;
    uint64_t tx_speed_bps = 0;
    uint64_t rx_speed_bps = 0;
    std::vector<std::string> ip_addresses;
};

struct DevicesAndNetworkInfo {
    std::vector<PciDeviceInfo> pci_devices;
    std::vector<UsbDeviceInfo> usb_devices;
    std::vector<NetworkAdapterInfo> network_adapters;
};

class DevicesNetworkDetector final {
public:
    [[nodiscard]] static DevicesAndNetworkInfo detect();
};

} // namespace vortex64
