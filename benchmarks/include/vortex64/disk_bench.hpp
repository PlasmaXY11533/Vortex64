#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace vortex64 {

struct DiskBenchResult {
    bool completed = false;
    std::string target_root; // e.g. "C:\\"
    double linear_read_mb_s = 0.0;
    double linear_write_mb_s = 0.0;
    double random_read_4k_mb_s = 0.0;
    double random_read_iops = 0.0;
    double random_write_4k_mb_s = 0.0;
    double random_write_iops = 0.0;
    double avg_access_time_ms = 0.0;
    std::string error_msg;
};

class DiskBenchmark final {
public:
    using ProgressCallback = std::function<void(float progress, const std::string& stage)>;

    [[nodiscard]] static std::vector<std::string> enumerate_fixed_drives();

    /// Runs unbuffered (FILE_FLAG_NO_BUFFERING) linear & random read/write tests using a safe temp file.
    [[nodiscard]] static DiskBenchResult run(
        const std::string& drive_root,
        uint32_t test_file_mb,
        std::atomic<bool>& cancel_flag,
        const ProgressCallback& progress_cb = {}
    );
};

} // namespace vortex64
