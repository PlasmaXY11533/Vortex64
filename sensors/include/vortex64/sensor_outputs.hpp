#pragma once

#include "vortex64/sensor_types.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vortex64 {

#pragma pack(push, 1)
struct Vortex64ShmEntry {
    char id[48];
    char name[64];
    char unit[12];
    uint8_t category;
    uint8_t throttling;
    uint16_t reserved;
    double current;
    double min_val;
    double max_val;
    double avg_val;
};

struct Vortex64ShmHeader {
    uint32_t magic;       // 'V64S' (0x53343656)
    uint32_t version;     // 1
    uint64_t timestamp_ms;
    uint32_t entry_count;
    uint32_t max_entries;
};
#pragma pack(pop)

constexpr uint32_t VORTEX64_SHM_MAGIC = 0x53343656U;
constexpr uint32_t VORTEX64_SHM_MAX_ENTRIES = 128U;

class SharedMemoryExporter final {
public:
    SharedMemoryExporter() = default;
    ~SharedMemoryExporter();

    SharedMemoryExporter(const SharedMemoryExporter&) = delete;
    SharedMemoryExporter& operator=(const SharedMemoryExporter&) = delete;

    bool init();
    void shutdown();
    void publish(const std::vector<SensorReading>& sensors, bool push_rtss_osd = false);

    [[nodiscard]] bool is_active() const noexcept { return view_ != nullptr; }
    [[nodiscard]] bool is_rtss_detected() const noexcept { return rtss_detected_; }

private:
    void push_to_rtss(const std::vector<SensorReading>& sensors);

    void* mapping_handle_ = nullptr;
    void* view_ = nullptr;
    bool rtss_detected_ = false;
};

enum class LogFormat {
    Csv = 0,
    Html = 1
};

class SensorLogger final {
public:
    ~SensorLogger();

    bool start(const std::filesystem::path& path, LogFormat fmt, const std::vector<SensorReading>& initial_sensors);
    void log_row(const std::vector<SensorReading>& sensors);
    void stop();

    [[nodiscard]] bool is_logging() const noexcept { return active_; }
    [[nodiscard]] std::filesystem::path file_path() const { return path_; }
    [[nodiscard]] uint64_t rows_written() const noexcept { return rows_written_; }

private:
    bool active_ = false;
    LogFormat format_ = LogFormat::Csv;
    std::filesystem::path path_;
    std::ofstream stream_;
    std::vector<std::string> column_ids_;
    uint64_t rows_written_ = 0;
};

class AlertEngine final {
public:
    using NotifyCallback = std::function<void(const std::string& title, const std::string& body)>;

    void evaluate(std::vector<AlertRule>& rules, const std::vector<SensorReading>& sensors, const NotifyCallback& notify_cb);
    void test_fire(const AlertRule& rule, const NotifyCallback& notify_cb);
};

class RemoteSensorHttpServer final {
public:
    RemoteSensorHttpServer() = default;
    ~RemoteSensorHttpServer();

    RemoteSensorHttpServer(const RemoteSensorHttpServer&) = delete;
    RemoteSensorHttpServer& operator=(const RemoteSensorHttpServer&) = delete;

    bool start(uint16_t port = 8080);
    void stop();

    [[nodiscard]] bool is_running() const noexcept { return running_.load(); }
    [[nodiscard]] uint16_t port() const noexcept { return port_; }
    [[nodiscard]] std::string local_url() const;
    [[nodiscard]] std::string last_error() const;

    void update_snapshot(const std::vector<SensorReading>& sensors, const std::vector<SensorPanelWidget>& widgets);

private:
    void server_loop();
    std::string build_sensors_json();
    std::string build_panel_json();
    static std::string build_dashboard_html();

    std::atomic<bool> running_{false};
    uint16_t port_ = 8080;
    uintptr_t listen_sock_ = ~uintptr_t(0);
    std::thread worker_;
    std::mutex data_mutex_;
    std::vector<SensorReading> snapshot_sensors_;
    std::vector<SensorPanelWidget> snapshot_widgets_;
    std::string last_error_;
};

} // namespace vortex64
