#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vortex64 {

class DriverInterface;

struct CpuidLeaf {
    uint32_t leaf = 0;
    uint32_t subleaf = 0;
    uint32_t eax = 0;
    uint32_t ebx = 0;
    uint32_t ecx = 0;
    uint32_t edx = 0;
};

struct CpuCacheInfo {
    uint32_t level = 0;          // 1, 2, 3, 4
    std::string type;            // "Data", "Instruction", "Unified"
    uint32_t size_kb = 0;        // Per instance size in KiB
    uint32_t instance_count = 0; // Total instances across package
    uint32_t ways = 0;
    uint32_t line_size = 0;
    uint32_t shared_threads = 0;
};

struct CpuFeatures {
    bool mmx = false;
    bool sse = false;
    bool sse2 = false;
    bool sse3 = false;
    bool ssse3 = false;
    bool sse41 = false;
    bool sse42 = false;
    bool avx = false;
    bool avx2 = false;
    bool fma3 = false;
    bool f16c = false;
    bool avx512f = false;
    bool avx512dq = false;
    bool avx512bw = false;
    bool avx512vl = false;
    bool avx512vnni = false;
    bool aes = false;
    bool sha = false;
    bool vaes = false;
    bool bmi1 = false;
    bool bmi2 = false;
    bool popcnt = false;
    bool rdrand = false;
    bool rdseed = false;
    bool rdtscp = false;
    bool adx = false;
    bool vmx = false;
    bool svm = false;
    bool nx = false;
    bool hypervisor = false;
};

struct LogicalCpuInfo {
    uint16_t group = 0;
    uint16_t processor = 0;
    uint32_t os_index = 0;
    uint32_t apic_id = 0;
    std::string core_type; // "P-Core", "E-Core", "Unified"
    double current_mhz = 0.0;
    bool from_aperf_mperf = false;
};

struct CpuTopologyAndInfo {
    std::string vendor;
    std::string brand;
    std::string microarchitecture;
    std::string process_node;

    uint32_t family = 0;
    uint32_t model = 0;
    uint32_t stepping = 0;
    uint32_t max_basic_leaf = 0;
    uint32_t max_ext_leaf = 0;

    uint32_t physical_packages = 0;
    uint32_t physical_cores = 0;
    uint32_t logical_processors = 0;
    uint32_t numa_nodes = 0;

    uint32_t cpuid_base_mhz = 0;
    uint32_t cpuid_max_mhz = 0;
    uint32_t cpuid_bus_mhz = 0;
    double measured_tsc_mhz = 0.0;

    CpuFeatures features{};
    std::vector<CpuCacheInfo> caches;
    std::vector<LogicalCpuInfo> logical_cpus;
    std::vector<CpuidLeaf> raw_leaves;
};

class CpuDetector final {
public:
    /// Performs full CPUID, cache, topology, and calibrated TSC frequency detection.
    [[nodiscard]] static CpuTopologyAndInfo detect();

    /// Updates live per-thread clock speed (using IA32_APERF/MPERF if driver is open, else RDTSC+QPC).
    static void sample_clocks(CpuTopologyAndInfo& info, DriverInterface* driver = nullptr);

    /// Measures invariant TSC frequency in MHz using QueryPerformanceCounter.
    [[nodiscard]] static double measure_tsc_mhz(uint32_t sample_ms = 15);
};

} // namespace vortex64
