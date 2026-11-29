#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vortex64 {

struct NetworkSpeedResult {
    bool completed = false;
    std::string adapter_name;
    std::string default_gateway;
    std::string ping_target;
    std::string external_ip;
    std::string server_info;

    double dns_resolve_ms = 0.0;
    double gateway_ping_ms = 0.0;
    double ping_min_ms = 0.0;
    double ping_avg_ms = 0.0;
    double ping_max_ms = 0.0;
    double jitter_ms = 0.0;
    double packet_loss_pct = 0.0;

    double http_ttfb_ms = 0.0;
    double download_mbps = 0.0;
    double upload_mbps = 0.0;
    uint64_t downloaded_bytes = 0;
    uint64_t uploaded_bytes = 0;
    std::string error_msg;
};

struct PingSample {
    bool ok = false;
    double rtt_ms = 0.0;
};

struct NetworkStabilitySnapshot {
    bool running = false;
    std::string target;
    uint64_t sent = 0;
    uint64_t received = 0;
    uint64_t lost = 0;
    double last_ms = 0.0;
    double min_ms = 0.0;
    double avg_ms = 0.0;
    double max_ms = 0.0;
    double jitter_ms = 0.0;
    double loss_pct = 0.0;
    std::vector<float> rtt_history;
    std::vector<std::string> recent_events;
};

class NetworkBenchmark final {
public:
    using ProgressCallback = std::function<void(float progress, const std::string& stage)>;

    static void detect_gateway_and_adapter(std::string& out_adapter, std::string& out_gateway);

    /// Sends a single ICMP echo request (supports IPv4 address or hostname).
    [[nodiscard]] static bool ping_once(
        const std::string& host_or_ip,
        uint32_t timeout_ms,
        double& out_rtt_ms
    );

    /// Runs DNS, ICMP ping/jitter/loss, external trace, HTTPS download & upload speed test.
    [[nodiscard]] static NetworkSpeedResult run_speed_test(
        const std::string& ping_host,
        uint32_t download_mb,
        uint32_t upload_mb,
        std::atomic<bool>& cancel_flag,
        const ProgressCallback& progress_cb = {}
    );
};

class NetworkStabilityMonitor final {
public:
    NetworkStabilityMonitor() = default;
    ~NetworkStabilityMonitor();

    NetworkStabilityMonitor(const NetworkStabilityMonitor&) = delete;
    NetworkStabilityMonitor& operator=(const NetworkStabilityMonitor&) = delete;

    void start(const std::string& target, uint32_t interval_ms = 500);
    void stop();
    void clear();

    [[nodiscard]] bool is_running() const noexcept { return running_.load(); }
    [[nodiscard]] NetworkStabilitySnapshot snapshot() const;

private:
    std::atomic<bool> running_{false};
    std::thread worker_;

    mutable std::mutex mutex_;
    std::string target_ = "1.1.1.1";
    uint64_t sent_ = 0;
    uint64_t received_ = 0;
    uint64_t lost_ = 0;
    bool has_prev_rtt_ = false;
    double prev_rtt_ms_ = 0.0;
    double last_ms_ = 0.0;
    double min_ms_ = 0.0;
    double max_ms_ = 0.0;
    double sum_ms_ = 0.0;
    double jitter_sum_ = 0.0;
    uint64_t jitter_count_ = 0;
    std::deque<float> rtt_history_;
    std::deque<std::string> events_;
};

} // namespace vortex64
