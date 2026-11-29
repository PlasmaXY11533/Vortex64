#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace vortex64 {

struct GpgpuDeviceResult {
    std::string device_name;
    std::string backend; // "OpenCL" or "Direct3D 11 Compute"
    uint64_t global_mem_mb = 0;
    uint32_t compute_units = 0;
    double host_to_dev_gb_s = 0.0;
    double dev_to_host_gb_s = 0.0;
    double mem_copy_gb_s = 0.0;
    double fp32_gflops = 0.0;
    double fp64_gflops = 0.0;
    double int32_giops = 0.0;
    std::string note;
};

class GpgpuBenchmark final {
public:
    [[nodiscard]] static std::vector<GpgpuDeviceResult> run(std::atomic<bool>& cancel_flag);
};

} // namespace vortex64
