#pragma once

#include "vortex64/sensor_types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace vortex64 {

class DriverInterface;

enum class SuperIoVendor : uint8_t {
    None = 0,
    ITE,
    Nuvoton,
    Winbond,
    Fintek
};

struct SuperIoSample {
    std::string id;
    std::string name;
    SensorCategory category;
    std::string unit;
    double value = 0.0;
};

struct SuperIoDeviceInfo {
    SuperIoVendor vendor = SuperIoVendor::None;
    std::string chip_name;
    uint16_t chip_id = 0;
    uint16_t config_port = 0;
    uint16_t hwm_base = 0;
};

class SuperIoProbe final {
public:
    bool detect(DriverInterface& driver);
    [[nodiscard]] bool detected() const noexcept { return info_.vendor != SuperIoVendor::None; }
    [[nodiscard]] const SuperIoDeviceInfo& device_info() const noexcept { return info_; }
    [[nodiscard]] std::vector<SuperIoSample> poll(DriverInterface& driver);

private:
    SuperIoDeviceInfo info_{};
};

} // namespace vortex64
