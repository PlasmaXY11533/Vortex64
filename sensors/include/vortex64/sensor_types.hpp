#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace vortex64 {

enum class SensorCategory : uint8_t {
    Temperature = 0,
    Voltage     = 1,
    FanSpeed    = 2,
    Power       = 3,
    Clock       = 4,
    Utilization = 5,
    Current     = 6
};

struct SensorReading {
    std::string id;
    std::string name;
    std::string source;
    SensorCategory category = SensorCategory::Temperature;
    std::string unit;
    std::string display_text; // Optional text override (e.g. "AC Power")

    double current = 0.0;
    double min_val = 0.0;
    double max_val = 0.0;
    double avg_val = 0.0;
    double sum_val = 0.0;
    uint64_t sample_count = 0;

    bool throttling_active = false;
    std::deque<float> history; // Up to 120 recent samples for sparklines

    void record(double val, bool throttle = false) {
        current = val;
        throttling_active = throttle;
        if (sample_count == 0) {
            min_val = val;
            max_val = val;
            avg_val = val;
            sum_val = val;
        } else {
            if (val < min_val) min_val = val;
            if (val > max_val) max_val = val;
            sum_val += val;
            avg_val = sum_val / static_cast<double>(sample_count + 1);
        }
        ++sample_count;
        history.push_back(static_cast<float>(val));
        if (history.size() > 120) {
            history.pop_front();
        }
    }

    void reset_stats() {
        min_val = current;
        max_val = current;
        avg_val = current;
        sum_val = current;
        sample_count = (sample_count > 0) ? 1 : 0;
    }
};

struct AlertRule {
    std::string sensor_id;
    double threshold = 85.0;
    bool trigger_above = true; // true: value > threshold, false: value < threshold
    bool play_sound = true;
    bool show_notification = true;
    std::string command_line;
    int cooldown_sec = 15;
    bool enabled = true;

    bool currently_tripped = false;
    std::chrono::steady_clock::time_point last_fired{};
};

enum class PanelWidgetType : int {
    TextValue = 0,
    ProgressBar = 1,
    Sparkline = 2,
    RadialGauge = 3
};

struct SensorPanelWidget {
    int id = 0;
    std::string sensor_id;
    std::string label_override;
    PanelWidgetType type = PanelWidgetType::ProgressBar;
    float x = 20.0f;
    float y = 20.0f;
    float w = 240.0f;
    float h = 80.0f;
    float min_scale = 0.0f;
    float max_scale = 100.0f;
    float color[4] = {0.25f, 0.72f, 1.0f, 1.0f};
};

} // namespace vortex64
