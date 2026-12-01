#include "vortex64/auto_updater.hpp"
#include "vortex64/version.h"

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#include <shellapi.h>
#else
#include <cstdio>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>

namespace vortex64 {

namespace {

std::string to_lower_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::tuple<int, int, int> parse_semver_tuple(const std::string& s) noexcept {
    size_t i = 0;
    while (i < s.size() && !std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
    int parts[3] = {0, 0, 0};
    for (int p = 0; p < 3 && i < s.size(); ++p) {
        int val = 0;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
            val = val * 10 + (s[i] - '0');
            ++i;
        }
        parts[p] = val;
        if (i < s.size() && s[i] == '.') ++i;
        else break;
    }
    return {parts[0], parts[1], parts[2]};
}

// Minimal unescaper for JSON string literals
std::string parse_json_string_at(const std::string& json, size_t quote_pos, size_t& out_end) {
    std::string out;
    size_t i = quote_pos + 1;
    while (i < json.size()) {
        char ch = json[i++];
        if (ch == '"') {
            out_end = i;
            return out;
        }
        if (ch == '\\' && i < json.size()) {
            char esc = json[i++];
            switch (esc) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  break;
                case 't':  out.push_back('\t'); break;
                default:   out.push_back(esc); break;
            }
        } else {
            out.push_back(ch);
        }
    }
    out_end = json.size();
    return out;
}

bool extract_json_string_field(const std::string& json, const std::string& key, size_t start_pos, size_t limit_pos, std::string& out_val) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle, start_pos);
    if (pos == std::string::npos || pos >= limit_pos) return false;
    pos += needle.size();
    while (pos < limit_pos && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n' || json[pos] == ':')) {
        ++pos;
    }
    if (pos >= limit_pos || json[pos] != '"') return false;
    size_t dummy_end = 0;
    out_val = parse_json_string_at(json, pos, dummy_end);
    return true;
}

uint64_t extract_json_uint_field(const std::string& json, const std::string& key, size_t start_pos, size_t limit_pos) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle, start_pos);
    if (pos == std::string::npos || pos >= limit_pos) return 0;
    pos += needle.size();
    while (pos < limit_pos && (json[pos] == ' ' || json[pos] == ':')) ++pos;
    uint64_t val = 0;
    while (pos < limit_pos && std::isdigit(static_cast<unsigned char>(json[pos]))) {
        val = val * 10ULL + static_cast<uint64_t>(json[pos] - '0');
        ++pos;
    }
    return val;
}

#ifdef _WIN32

bool winhttp_get_text(const wchar_t* host, const wchar_t* path, std::string& out_body, std::string& out_err) {
    HINTERNET ses = WinHttpOpen(L"Vortex64-Updater/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { out_err = "WinHttpOpen failed"; return false; }
    WinHttpSetTimeouts(ses, 5000, 6000, 8000, 10000);

    HINTERNET conn = WinHttpConnect(ses, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!conn) { WinHttpCloseHandle(ses); out_err = "WinHttpConnect failed"; return false; }

    HINTERNET req = WinHttpOpenRequest(conn, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!req) { WinHttpCloseHandle(conn); WinHttpCloseHandle(ses); out_err = "WinHttpOpenRequest failed"; return false; }

    const wchar_t* hdrs = L"Accept: application/vnd.github+json\r\n";
    BOOL ok = WinHttpSendRequest(req, hdrs, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
              WinHttpReceiveResponse(req, nullptr);
    DWORD status = 0, ssz = sizeof(status);
    if (ok) {
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &ssz, nullptr);
    }

    if (!ok || status >= 400) {
        out_err = (status == 404)
            ? "No GitHub Releases published yet (HTTP 404)"
            : ("GitHub API returned HTTP " + std::to_string(status));
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        WinHttpCloseHandle(ses);
        return false;
    }

    out_body.clear();
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
        std::string chunk(avail, '\0');
        DWORD rd = 0;
        if (WinHttpReadData(req, chunk.data(), avail, &rd) && rd > 0) {
            chunk.resize(rd);
            out_body += chunk;
            if (out_body.size() > 2 * 1024 * 1024) break;
        } else {
            break;
        }
    }

    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(ses);
    return !out_body.empty();
}

bool winhttp_download_url(
    const std::string& url,
    const std::filesystem::path& dest,
    uint64_t expected_size,
    std::atomic<bool>& cancel_flag,
    const AutoUpdater::ProgressCallback& progress_cb,
    std::string& out_err
) {
    std::wstring wurl(url.begin(), url.end());
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[2048]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;

    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
        out_err = "Invalid download URL";
        return false;
    }

    HINTERNET ses = WinHttpOpen(L"Vortex64-Updater/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { out_err = "WinHttpOpen failed"; return false; }
    WinHttpSetTimeouts(ses, 5000, 10000, 15000, 60000);

    HINTERNET conn = WinHttpConnect(ses, host, uc.nPort ? uc.nPort : INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!conn) { WinHttpCloseHandle(ses); out_err = "WinHttpConnect failed"; return false; }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET req = WinHttpOpenRequest(conn, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!req) { WinHttpCloseHandle(conn); WinHttpCloseHandle(ses); out_err = "WinHttpOpenRequest failed"; return false; }

    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(ses);
        out_err = "Failed to download release asset";
        return false;
    }

    std::ofstream ofs(dest, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        WinHttpCloseHandle(req); WinHttpCloseHandle(conn); WinHttpCloseHandle(ses);
        out_err = "Cannot create temporary file: " + dest.string();
        return false;
    }

    uint64_t total_dl = 0;
    std::vector<char> buf(65536);
    DWORD avail = 0;
    while (!cancel_flag.load() && WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
        DWORD rd = 0;
        DWORD to_read = static_cast<DWORD>(std::min<size_t>(avail, buf.size()));
        if (!WinHttpReadData(req, buf.data(), to_read, &rd) || rd == 0) break;
        ofs.write(buf.data(), static_cast<std::streamsize>(rd));
        total_dl += rd;
        if (progress_cb) {
            float p = (expected_size > 0) ? std::clamp(static_cast<float>(total_dl) / static_cast<float>(expected_size), 0.0f, 1.0f) : 0.5f;
            progress_cb(p, "Downloading " + std::to_string(total_dl / 1024) + " KB...");
        }
    }
    ofs.close();

    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(ses);
    if (cancel_flag.load()) {
        std::error_code ec;
        std::filesystem::remove(dest, ec);
        out_err = "Download cancelled";
        return false;
    }
    return total_dl > 0;
}

#endif // _WIN32

} // namespace

int AutoUpdater::compare_versions(const std::string& a, const std::string& b) noexcept {
    auto ta = parse_semver_tuple(a);
    auto tb = parse_semver_tuple(b);
    if (ta < tb) return -1;
    if (ta > tb) return 1;
    return 0;
}

UpdateCheckResult AutoUpdater::parse_github_release_json(
    const std::string& json_body,
    const std::string& current_ver,
    bool target_windows
) {
    UpdateCheckResult res;
    res.checked = true;
    res.current_version = current_ver;

    size_t assets_pos = json_body.find("\"assets\"");
    size_t top_limit = (assets_pos != std::string::npos) ? assets_pos : json_body.size();

    if (!extract_json_string_field(json_body, "tag_name", 0, top_limit, res.latest_tag)) {
        res.error_msg = "Invalid GitHub Releases JSON (missing tag_name)";
        return res;
    }
    extract_json_string_field(json_body, "name", 0, top_limit, res.release_name);
    extract_json_string_field(json_body, "body", 0, top_limit, res.release_notes);
    extract_json_string_field(json_body, "html_url", 0, top_limit, res.html_url);
    extract_json_string_field(json_body, "published_at", 0, top_limit, res.published_at);

    if (assets_pos != std::string::npos) {
        size_t pos = assets_pos;
        while (true) {
            size_t url_pos = json_body.find("\"browser_download_url\"", pos);
            if (url_pos == std::string::npos) break;

            // Find bounds of this asset object cleanly
            size_t obj_start = json_body.rfind('{', url_pos);
            if (obj_start == std::string::npos || obj_start < assets_pos) obj_start = assets_pos;
            size_t obj_end = json_body.find('}', url_pos);
            if (obj_end == std::string::npos) obj_end = json_body.size();

            ReleaseAssetInfo a;
            extract_json_string_field(json_body, "name", obj_start, obj_end, a.name);
            extract_json_string_field(json_body, "browser_download_url", obj_start, obj_end, a.download_url);
            a.size_bytes = extract_json_uint_field(json_body, "size", obj_start, obj_end);
            if (!a.name.empty() && !a.download_url.empty()) {
                res.assets.push_back(std::move(a));
            }
            pos = obj_end + 1;
        }
    }

    // Pick best matching platform binary asset
    for (const auto& a : res.assets) {
        std::string n = to_lower_ascii(a.name);
        if (target_windows) {
            if (n.find("win") != std::string::npos || n.find(".exe") != std::string::npos ||
                (n.find(".zip") != std::string::npos && n.find("linux") == std::string::npos)) {
                res.matched_asset = a;
                break;
            }
        } else {
            if (n.find("arch") != std::string::npos || n.find(".pkg.tar.zst") != std::string::npos ||
                n.find("linux") != std::string::npos || n.find(".tar.gz") != std::string::npos) {
                res.matched_asset = a;
                break;
            }
        }
    }

    res.success = true;
    int cmp = compare_versions(current_ver, res.latest_tag);
    res.update_available = (cmp < 0);
    if (cmp == 0 && res.published_at.size() >= 10) {
        // Compare YYYY-MM-DD of release against binary compile date (__DATE__)
        static const char* kMonths[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
        const char* d = __DATE__; // e.g. "Dec  2 2026"
        int m = 1;
        for (int i = 0; i < 12; ++i) {
            if (std::strncmp(d, kMonths[i], 3) == 0) { m = i + 1; break; }
        }
        int day = std::atoi(d + 4);
        int year = std::atoi(d + 7);
        char iso[16]{};
        std::snprintf(iso, sizeof(iso), "%04d-%02d-%02d", year, m, day);
        if (res.published_at.substr(0, 10) > std::string(iso)) {
            res.update_available = true;
        }
    }
    return res;
}

UpdateCheckResult AutoUpdater::check_for_updates() {
    UpdateCheckResult res;
    res.checked = true;
    res.current_version = VORTEX64_VERSION_STR;

    std::string body, err;
#ifdef _WIN32
    std::wstring path = L"/repos/" L"" VORTEX64_GITHUB_OWNER L"/" VORTEX64_GITHUB_REPO L"/releases/latest";
    if (!winhttp_get_text(L"api.github.com", path.c_str(), body, err)) {
        res.error_msg = err;
        return res;
    }
    return parse_github_release_json(body, VORTEX64_VERSION_STR, true);
#else
    std::string cmd = "curl -fsSL -m 10 -H 'Accept: application/vnd.github+json' "
                      "-A 'Vortex64-Updater/1.0' '" VORTEX64_RELEASES_API "' 2>/dev/null";
    FILE* fp = popen(cmd.c_str(), "r");
    if (!fp) {
        res.error_msg = "Failed to invoke curl";
        return res;
    }
    char buf[4096]{};
    while (size_t n = std::fread(buf, 1, sizeof(buf), fp)) {
        body.append(buf, n);
    }
    int rc = pclose(fp);
    if (rc != 0 || body.empty()) {
        res.error_msg = "GitHub Releases check failed or no releases published yet";
        return res;
    }
    return parse_github_release_json(body, VORTEX64_VERSION_STR, false);
#endif
}

bool AutoUpdater::download_and_install(
    const ReleaseAssetInfo& asset,
    std::atomic<bool>& cancel_flag,
    const ProgressCallback& progress_cb,
    std::string& out_message,
    bool& out_should_exit_for_update
) {
    out_should_exit_for_update = false;
    if (asset.download_url.empty()) {
        out_message = "No matching release binary found for this OS.";
        return false;
    }

    std::filesystem::path tmp_dir = std::filesystem::temp_directory_path() / "vortex64_update";
    std::error_code ec;
    std::filesystem::create_directories(tmp_dir, ec);
    std::filesystem::path dl_file = tmp_dir / asset.name;

#ifdef _WIN32
    std::string err;
    if (!winhttp_download_url(asset.download_url, dl_file, asset.size_bytes, cancel_flag, progress_cb, err)) {
        out_message = err;
        return false;
    }

    wchar_t exe_buf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        out_message = "Downloaded to " + dl_file.string() + ", manual extract required.";
        return true;
    }
    std::filesystem::path exe_path(exe_buf);
    std::filesystem::path app_dir = exe_path.parent_path();

    std::filesystem::path bat = tmp_dir / "apply_update.cmd";
    std::ofstream bofs(bat, std::ios::trunc);
    std::string lower_name = to_lower_ascii(asset.name);
    bofs << "@echo off\r\n"
         << "timeout /t 2 /nobreak >nul\r\n";
    if (lower_name.find(".zip") != std::string::npos) {
        bofs << "powershell -NoProfile -Command \"Expand-Archive -LiteralPath '" << dl_file.string()
             << "' -DestinationPath '" << app_dir.string() << "' -Force\"\r\n";
    } else {
        bofs << "copy /Y \"" << dl_file.string() << "\" \"" << exe_path.string() << "\" >nul\r\n";
    }
    bofs << "start \"\" \"" << exe_path.string() << "\"\r\n"
         << "del \"%~f0\" >nul 2>&1\r\n";
    bofs.close();

    ShellExecuteW(nullptr, L"open", bat.wstring().c_str(), nullptr, app_dir.wstring().c_str(), SW_HIDE);
    out_should_exit_for_update = true;
    out_message = "Update downloaded! Restarting Vortex64...";
    return true;
#else
    if (progress_cb) progress_cb(0.2f, "Downloading " + asset.name + " via curl...");
    std::string cmd = "curl -fSL --connect-timeout 10 -o '" + dl_file.string() + "' '" + asset.download_url + "'";
    int rc = std::system(cmd.c_str());
    if (rc != 0 || !std::filesystem::exists(dl_file) || cancel_flag.load()) {
        out_message = "Failed to download Linux release package.";
        return false;
    }

    std::string lower_name = to_lower_ascii(asset.name);
    std::filesystem::path sh = tmp_dir / "apply_update.sh";
    {
        std::ofstream sofs(sh, std::ios::trunc);
        sofs << "#!/bin/sh\n"
             << "sleep 1\n";
        if (lower_name.find(".pkg.tar") != std::string::npos) {
            sofs << "if command -v pkexec >/dev/null 2>&1; then\n"
                 << "  pkexec pacman -U --noconfirm '" << dl_file.string() << "'\n"
                 << "else\n"
                 << "  sudo pacman -U --noconfirm '" << dl_file.string() << "'\n"
                 << "fi\n"
                 << "nohup vortex64 >/dev/null 2>&1 &\n";
        } else {
            char self_exe[1024]{};
            ssize_t rlen = readlink("/proc/self/exe", self_exe, sizeof(self_exe) - 1);
            std::filesystem::path app_dir = (rlen > 0)
                ? std::filesystem::path(std::string(self_exe, static_cast<size_t>(rlen))).parent_path()
                : std::filesystem::path("/usr/local/bin");
            sofs << "tar -xf '" << dl_file.string() << "' -C '" << app_dir.string() << "'\n"
                 << "nohup '" << (app_dir / "vortex64").string() << "' >/dev/null 2>&1 &\n";
        }
    }
    chmod(sh.c_str(), 0755);
    std::string run_cmd = "nohup '" + sh.string() + "' >/dev/null 2>&1 &";
    std::system(run_cmd.c_str());
    out_should_exit_for_update = true;
    out_message = "Update downloaded! Applying Arch/Linux update and restarting...";
    return true;
#endif
}

} // namespace vortex64
