#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace vortex64 {

struct CacheMemoryTierResult {
    std::string tier_name; // "L1 Cache", "L2 Cache", "L3 Cache", "Memory (RAM)"
    double read_mb_s = 0.0;
    double write_mb_s = 0.0;
    double copy_mb_s = 0.0;
    double latency_ns = 0.0;
};

struct CacheMemoryBenchResult {
    bool completed = false;
    std::string simd_path; // "AVX-512", "AVX2", "SSE2"
    uint32_t threads_used = 1;
    std::vector<CacheMemoryTierResult> tiers;
};

class CacheMemoryBenchmark final {
public:
    using ProgressCallback = std::function<void(float progress, const std::string& stage)>;

    [[nodiscard]] static CacheMemoryBenchResult run(
        std::atomic<bool>& cancel_flag,
        const ProgressCallback& progress_cb = {}
    );
};

} // namespace vortex64
