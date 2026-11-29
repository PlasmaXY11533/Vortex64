#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace vortex64 {

struct ReleaseAssetInfo {
    std::string name;
    std::string download_url;
    uint64_t size_bytes = 0;
};

struct UpdateCheckResult {
    bool checked = false;
    bool success = false;
    bool update_available = false;

    std::string current_version;
    std::string latest_tag;
    std::string release_name;
    std::string release_notes;
    std::string html_url;
    std::string published_at;
    std::vector<ReleaseAssetInfo> assets;
    ReleaseAssetInfo matched_asset;
    std::string error_msg;
};

class AutoUpdater final {
public:
    using ProgressCallback = std::function<void(float progress, const std::string& status)>;

    /// Compares two SemVer tags like "v1.0.0" and "1.2.0". Returns <0 if a<b, 0 if eq, >0 if a>b.
    [[nodiscard]] static int compare_versions(const std::string& a, const std::string& b) noexcept;

    /// Parses GitHub /releases/latest JSON payload and picks matching platform asset.
    [[nodiscard]] static UpdateCheckResult parse_github_release_json(
        const std::string& json_body,
        const std::string& current_ver,
        bool target_windows
    );

    /// Queries GitHub Releases API for latest version of PlasmaXY11533/Vortex64.
    [[nodiscard]] static UpdateCheckResult check_for_updates();

    /// Downloads matched release asset and stages/executes self-update script.
    [[nodiscard]] static bool download_and_install(
        const ReleaseAssetInfo& asset,
        std::atomic<bool>& cancel_flag,
        const ProgressCallback& progress_cb,
        std::string& out_message,
        bool& out_should_exit_for_update
    );
};

} // namespace vortex64
