#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace vortex64 {

enum class CpuBenchKind {
    CpuQueen = 0,
    CpuZlib,
    CpuAes,
    CpuSha3,
    FpuJulia,
    FpuMandel,
    FpuSinJulia,
    FpuRayTrace
};

struct CpuBenchItemResult {
    CpuBenchKind kind;
    std::string name;
    std::string unit;
    double score = 0.0;
    double duration_sec = 0.0;
    std::string detail;
};

class CpuFpuBenchmark final {
public:
    using ProgressCallback = std::function<void(float progress, const std::string& stage)>;

    [[nodiscard]] static CpuBenchItemResult run_single(
        CpuBenchKind kind,
        std::atomic<bool>& cancel_flag
    );

    [[nodiscard]] static std::vector<CpuBenchItemResult> run_suite(
        std::atomic<bool>& cancel_flag,
        const ProgressCallback& progress_cb = {}
    );
};

} // namespace vortex64
