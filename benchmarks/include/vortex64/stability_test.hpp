#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace vortex64 {

struct StabilityTestOptions {
    bool stress_cpu = true;
    bool stress_fpu = true;
    bool stress_cache = false;
    bool stress_memory = false;
    bool stress_disk = false;
    bool stress_gpu = false;
};

class StabilityStressEngine final {
public:
    StabilityStressEngine() = default;
    ~StabilityStressEngine();

    StabilityStressEngine(const StabilityStressEngine&) = delete;
    StabilityStressEngine& operator=(const StabilityStressEngine&) = delete;

    void start(const StabilityTestOptions& opts);
    void stop();

    [[nodiscard]] bool is_running() const noexcept { return running_.load(); }
    [[nodiscard]] double elapsed_seconds() const;
    [[nodiscard]] uint64_t total_operations() const noexcept { return ops_counter_.load(); }
    [[nodiscard]] const StabilityTestOptions& active_options() const noexcept { return opts_; }

private:
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> ops_counter_{0};
    StabilityTestOptions opts_{};
    std::chrono::steady_clock::time_point start_time_{};
    std::vector<std::thread> workers_;
};

} // namespace vortex64
