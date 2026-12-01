#include "vortex64/sensor_outputs.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sstream>

namespace vortex64 {

namespace {

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out.push_back(c);
    }
    return out;
}

std::string current_timestamp_str() {
    auto now = std::time(nullptr);
    std::tm tm_now{};
#ifdef _WIN32
    localtime_s(&tm_now, &now);
#else
    localtime_r(&now, &tm_now);
#endif
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_now);
    return buf;
}

// Partial RTSS SharedMemory v2 layout (official RTSS SDK public contract)
#pragma pack(push, 1)
struct RtssSharedMemHeader {
    uint32_t dwSignature;      // 'RTSS' (0x52545353)
    uint32_t dwVersion;        // 0x00020000+
    uint32_t dwAppEntrySize;
    uint32_t dwAppArrOffset;
    uint32_t dwAppArrSize;
    uint32_t dwOSDEntrySize;
    uint32_t dwOSDArrOffset;
    uint32_t dwOSDArrSize;
    uint32_t dwOSDFrame;
};
#pragma pack(pop)

} // namespace

// =========================================================================
// SharedMemoryExporter
// =========================================================================

SharedMemoryExporter::~SharedMemoryExporter() {
    shutdown();
}

bool SharedMemoryExporter::init() {
    shutdown();
#ifdef _WIN32
    DWORD size = sizeof(Vortex64ShmHeader) + VORTEX64_SHM_MAX_ENTRIES * sizeof(Vortex64ShmEntry);
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, size, L"Local\\Vortex64_SharedMemory");
    if (h == nullptr) {
        return false;
    }
    void* view = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (view == nullptr) {
        CloseHandle(h);
        return false;
    }

    std::memset(view, 0, size);
    auto* hdr = static_cast<Vortex64ShmHeader*>(view);
    hdr->magic = VORTEX64_SHM_MAGIC;
    hdr->version = 1;
    hdr->max_entries = VORTEX64_SHM_MAX_ENTRIES;

    mapping_handle_ = h;
    view_ = view;
    return true;
#else
    size_t size = sizeof(Vortex64ShmHeader) + VORTEX64_SHM_MAX_ENTRIES * sizeof(Vortex64ShmEntry);
    int fd = shm_open("/vortex64_shm", O_CREAT | O_RDWR, 0644);
    if (fd < 0) return false;
    if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
        close(fd);
        return false;
    }
    void* view = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (view == MAP_FAILED) return false;
    std::memset(view, 0, size);
    auto* hdr = static_cast<Vortex64ShmHeader*>(view);
    hdr->magic = VORTEX64_SHM_MAGIC;
    hdr->version = 1;
    hdr->max_entries = VORTEX64_SHM_MAX_ENTRIES;
    view_ = view;
    return true;
#endif
}

void SharedMemoryExporter::shutdown() {
#ifdef _WIN32
    if (view_ != nullptr) {
        UnmapViewOfFile(view_);
        view_ = nullptr;
    }
    if (mapping_handle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(mapping_handle_));
        mapping_handle_ = nullptr;
    }
#else
    if (view_ != nullptr) {
        size_t size = sizeof(Vortex64ShmHeader) + VORTEX64_SHM_MAX_ENTRIES * sizeof(Vortex64ShmEntry);
        munmap(view_, size);
        view_ = nullptr;
    }
#endif
}

void SharedMemoryExporter::publish(const std::vector<SensorReading>& sensors, bool push_rtss_osd) {
    if (view_ != nullptr) {
        auto* hdr = static_cast<Vortex64ShmHeader*>(view_);
        auto* entries = reinterpret_cast<Vortex64ShmEntry*>(static_cast<uint8_t*>(view_) + sizeof(Vortex64ShmHeader));

        uint32_t count = static_cast<uint32_t>(std::min<size_t>(sensors.size(), VORTEX64_SHM_MAX_ENTRIES));
#ifdef _WIN32
        hdr->timestamp_ms = GetTickCount64();
#else
        hdr->timestamp_ms = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
        hdr->entry_count = count;

        for (uint32_t i = 0; i < count; ++i) {
            const auto& s = sensors[i];
            auto& e = entries[i];
            std::memset(&e, 0, sizeof(e));
            std::snprintf(e.id, sizeof(e.id), "%s", s.id.c_str());
            std::snprintf(e.name, sizeof(e.name), "%s", s.name.c_str());
            std::snprintf(e.unit, sizeof(e.unit), "%s", s.unit.c_str());
            e.category = static_cast<uint8_t>(s.category);
            e.throttling = s.throttling_active ? 1 : 0;
            e.current = s.current;
            e.min_val = s.min_val;
            e.max_val = s.max_val;
            e.avg_val = s.avg_val;
        }
    }

    if (push_rtss_osd) {
        push_to_rtss(sensors);
    }
}

void SharedMemoryExporter::push_to_rtss(const std::vector<SensorReading>& sensors) {
#ifdef _WIN32
    HANDLE rtss_map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"RTSSSharedMemoryV2");
    if (rtss_map == nullptr) {
        rtss_detected_ = false;
        return;
    }

    auto* hdr = static_cast<RtssSharedMemHeader*>(MapViewOfFile(rtss_map, FILE_MAP_ALL_ACCESS, 0, 0, 0));
    if (hdr == nullptr) {
        CloseHandle(rtss_map);
        rtss_detected_ = false;
        return;
    }

    if (hdr->dwSignature == 0x52545353U && hdr->dwVersion >= 0x00020000U && hdr->dwOSDArrSize > 0) {
        rtss_detected_ = true;
        std::string osd_text;
        for (const auto& s : sensors) {
            if (s.category == SensorCategory::Temperature || s.category == SensorCategory::Power) {
                char line[128]{};
                std::snprintf(line, sizeof(line), "%s: %.1f %s\n", s.name.c_str(), s.current, s.unit.c_str());
                if (osd_text.size() + std::strlen(line) < 250) {
                    osd_text += line;
                }
            }
        }

        auto* base = reinterpret_cast<uint8_t*>(hdr);
        for (DWORD slot = 1; slot < hdr->dwOSDArrSize; ++slot) {
            uint8_t* entry = base + hdr->dwOSDArrOffset + slot * hdr->dwOSDEntrySize;
            char* owner = reinterpret_cast<char*>(entry);
            if (owner[0] == '\0' || std::strcmp(owner, "Vortex64") == 0) {
                std::snprintf(owner, 256, "Vortex64");
                char* osd_buf = reinterpret_cast<char*>(entry + 256);
                std::snprintf(osd_buf, 256, "%s", osd_text.c_str());
                break;
            }
        }
    }

    UnmapViewOfFile(hdr);
    CloseHandle(rtss_map);
#else
    (void)sensors;
    rtss_detected_ = false;
#endif
}

// =========================================================================
// SensorLogger (CSV / HTML)
// =========================================================================

SensorLogger::~SensorLogger() {
    stop();
}

bool SensorLogger::start(
    const std::filesystem::path& path,
    LogFormat fmt,
    const std::vector<SensorReading>& initial_sensors
) {
    stop();
    stream_.open(path, std::ios::out | std::ios::trunc);
    if (!stream_.is_open()) {
        return false;
    }

    path_ = path;
    format_ = fmt;
    rows_written_ = 0;
    column_ids_.clear();

    for (const auto& s : initial_sensors) {
        column_ids_.push_back(s.id);
    }

    if (format_ == LogFormat::Csv) {
        stream_ << "Timestamp";
        for (const auto& s : initial_sensors) {
            stream_ << ",\"" << s.name << " (" << s.unit << ")\"";
        }
        stream_ << "\n";
    } else {
        stream_ << "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
                << "<title>Vortex64 Sensor Log</title>"
                << "<style>body{font-family:Segoe UI,sans-serif;background:#14161a;color:#e4e6eb;padding:16px}"
                << "table{border-collapse:collapse;width:100%;font-size:13px}"
                << "th,td{border:1px solid #2d323c;padding:6px 10px;text-align:right}"
                << "th{background:#1f2530;text-align:center}td:first-child{text-align:left}</style></head><body>"
                << "<h2>Vortex64 Sensor Log</h2><table><thead><tr><th>Timestamp</th>";
        for (const auto& s : initial_sensors) {
            stream_ << "<th>" << s.name << " (" << s.unit << ")</th>";
        }
        stream_ << "</tr></thead><tbody>\n";
    }

    active_ = true;
    log_row(initial_sensors);
    return true;
}

void SensorLogger::log_row(const std::vector<SensorReading>& sensors) {
    if (!active_ || !stream_.is_open()) return;

    std::string ts = current_timestamp_str();
    if (format_ == LogFormat::Csv) {
        stream_ << ts;
        for (const auto& cid : column_ids_) {
            double val = 0.0;
            bool found = false;
            for (const auto& s : sensors) {
                if (s.id == cid) {
                    val = s.current;
                    found = true;
                    break;
                }
            }
            if (found) {
                char num[32]{};
                std::snprintf(num, sizeof(num), "%.2f", val);
                stream_ << "," << num;
            } else {
                stream_ << ",";
            }
        }
        stream_ << "\n";
    } else {
        stream_ << "<tr><td>" << ts << "</td>";
        for (const auto& cid : column_ids_) {
            double val = 0.0;
            bool found = false;
            for (const auto& s : sensors) {
                if (s.id == cid) {
                    val = s.current;
                    found = true;
                    break;
                }
            }
            if (found) {
                char num[32]{};
                std::snprintf(num, sizeof(num), "%.2f", val);
                stream_ << "<td>" << num << "</td>";
            } else {
                stream_ << "<td>-</td>";
            }
        }
        stream_ << "</tr>\n";
    }
    stream_.flush();
    ++rows_written_;
}

void SensorLogger::stop() {
    if (active_ && stream_.is_open()) {
        if (format_ == LogFormat::Html) {
            stream_ << "</tbody></table></body></html>\n";
        }
        stream_.close();
    }
    active_ = false;
}

// =========================================================================
// AlertEngine
// =========================================================================

void AlertEngine::test_fire(const AlertRule& rule, const NotifyCallback& notify_cb) {
    if (rule.play_sound) {
#ifdef _WIN32
        MessageBeep(MB_ICONWARNING);
#else
        std::putchar('\a');
#endif
    }
    if (rule.show_notification && notify_cb) {
        char msg[160]{};
        std::snprintf(msg, sizeof(msg), "Alert %s threshold %.1f", rule.sensor_id.c_str(), rule.threshold);
        notify_cb("Vortex64 Sensor Alert", msg);
    }
    if (!rule.command_line.empty()) {
#ifdef _WIN32
        STARTUPINFOA si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::string cmd = rule.command_line;
        if (CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
#else
        std::string cmd = rule.command_line + " >/dev/null 2>&1 &";
        (void)std::system(cmd.c_str());
#endif
    }
}

void AlertEngine::evaluate(
    std::vector<AlertRule>& rules,
    const std::vector<SensorReading>& sensors,
    const NotifyCallback& notify_cb
) {
    auto now = std::chrono::steady_clock::now();
    for (auto& rule : rules) {
        if (!rule.enabled) {
            rule.currently_tripped = false;
            continue;
        }

        const SensorReading* target = nullptr;
        for (const auto& s : sensors) {
            if (s.id == rule.sensor_id) {
                target = &s;
                break;
            }
        }
        if (target == nullptr) continue;

        bool tripped = rule.trigger_above ? (target->current > rule.threshold) : (target->current < rule.threshold);
        rule.currently_tripped = tripped;
        if (!tripped) continue;

        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - rule.last_fired).count();
        if (rule.last_fired.time_since_epoch().count() == 0 || elapsed >= rule.cooldown_sec) {
            rule.last_fired = now;
#ifdef _WIN32
            if (rule.play_sound) {
                MessageBeep(MB_ICONWARNING);
            }
#endif
            if (rule.show_notification && notify_cb) {
                char msg[192]{};
                std::snprintf(msg, sizeof(msg), "%s = %.1f %s (Threshold %.1f %s)",
                              target->name.c_str(), target->current, target->unit.c_str(),
                              rule.threshold, target->unit.c_str());
                notify_cb("Vortex64 Sensor Alert", msg);
            }
            if (!rule.command_line.empty()) {
#ifdef _WIN32
                STARTUPINFOA si{};
                si.cb = sizeof(si);
                PROCESS_INFORMATION pi{};
                std::string cmd = rule.command_line;
                if (CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                }
#else
                std::string cmd = rule.command_line + " &";
                int rc = std::system(cmd.c_str());
                (void)rc;
#endif
            }
        }
    }
}

// =========================================================================
// RemoteSensorHttpServer
// =========================================================================

RemoteSensorHttpServer::~RemoteSensorHttpServer() {
    stop();
}

bool RemoteSensorHttpServer::start(uint16_t port) {
    stop();

#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        last_error_ = "WSAStartup failed";
        return false;
    }

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        last_error_ = "socket() failed";
        WSACleanup();
        return false;
    }

    int opt = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        last_error_ = "bind() failed (port in use?)";
        closesocket(s);
        WSACleanup();
        return false;
    }

    if (listen(s, 8) == SOCKET_ERROR) {
        last_error_ = "listen() failed";
        closesocket(s);
        WSACleanup();
        return false;
    }

    u_long nonblock = 1;
    ioctlsocket(s, FIONBIO, &nonblock);
    listen_sock_ = static_cast<uintptr_t>(s);
#else
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        last_error_ = "socket() failed";
        return false;
    }
    int opt = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        last_error_ = "bind() failed (port in use?)";
        close(s);
        return false;
    }
    if (listen(s, 8) < 0) {
        last_error_ = "listen() failed";
        close(s);
        return false;
    }
    int flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, flags | O_NONBLOCK);
    listen_sock_ = static_cast<uintptr_t>(s);
#endif

    port_ = port;
    running_.store(true);
    last_error_.clear();
    worker_ = std::thread(&RemoteSensorHttpServer::server_loop, this);
    return true;
}

void RemoteSensorHttpServer::stop() {
    running_.store(false);
    if (listen_sock_ != ~uintptr_t(0)) {
#ifdef _WIN32
        closesocket(static_cast<SOCKET>(listen_sock_));
#else
        close(static_cast<int>(listen_sock_));
#endif
        listen_sock_ = ~uintptr_t(0);
    }
    if (worker_.joinable()) {
        worker_.join();
#ifdef _WIN32
        WSACleanup();
#endif
    }
}

std::string RemoteSensorHttpServer::local_url() const {
    char host[128]{};
    std::string ip = "127.0.0.1";
    if (gethostname(host, sizeof(host)) == 0) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        addrinfo* res = nullptr;
        if (getaddrinfo(host, nullptr, &hints, &res) == 0 && res != nullptr) {
            for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
                auto* sin = reinterpret_cast<sockaddr_in*>(p->ai_addr);
                char buf[INET_ADDRSTRLEN]{};
                inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf));
                if (std::strncmp(buf, "127.", 4) != 0) {
                    ip = buf;
                    break;
                }
            }
            freeaddrinfo(res);
        }
    }
    return "http://" + ip + ":" + std::to_string(port_) + "/";
}

std::string RemoteSensorHttpServer::last_error() const {
    return last_error_;
}

void RemoteSensorHttpServer::update_snapshot(
    const std::vector<SensorReading>& sensors,
    const std::vector<SensorPanelWidget>& widgets
) {
    std::lock_guard<std::mutex> lock(data_mutex_);
    snapshot_sensors_ = sensors;
    snapshot_widgets_ = widgets;
}

std::string RemoteSensorHttpServer::build_sensors_json() {
    std::lock_guard<std::mutex> lock(data_mutex_);
    std::ostringstream oss;
    oss << "{\"sensors\":[";
    for (size_t i = 0; i < snapshot_sensors_.size(); ++i) {
        const auto& s = snapshot_sensors_[i];
        if (i > 0) oss << ",";
        oss << "{\"id\":\"" << json_escape(s.id) << "\","
            << "\"name\":\"" << json_escape(s.name) << "\","
            << "\"source\":\"" << json_escape(s.source) << "\","
            << "\"unit\":\"" << json_escape(s.unit) << "\","
            << "\"category\":" << static_cast<int>(s.category) << ","
            << "\"current\":" << s.current << ","
            << "\"min\":" << s.min_val << ","
            << "\"max\":" << s.max_val << ","
            << "\"avg\":" << s.avg_val << ","
            << "\"throttling\":" << (s.throttling_active ? "true" : "false") << "}";
    }
    oss << "]}";
    return oss.str();
}

std::string RemoteSensorHttpServer::build_panel_json() {
    std::lock_guard<std::mutex> lock(data_mutex_);
    std::ostringstream oss;
    oss << "{\"widgets\":[";
    for (size_t i = 0; i < snapshot_widgets_.size(); ++i) {
        const auto& w = snapshot_widgets_[i];
        if (i > 0) oss << ",";
        oss << "{\"id\":" << w.id << ","
            << "\"sensor_id\":\"" << json_escape(w.sensor_id) << "\","
            << "\"label\":\"" << json_escape(w.label_override) << "\","
            << "\"type\":" << static_cast<int>(w.type) << ","
            << "\"x\":" << w.x << ",\"y\":" << w.y << ",\"w\":" << w.w << ",\"h\":" << w.h << ","
            << "\"min\":" << w.min_scale << ",\"max\":" << w.max_scale << "}";
    }
    oss << "]}";
    return oss.str();
}

std::string RemoteSensorHttpServer::build_dashboard_html() {
    return R"HTML(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Vortex64 RemoteSensor</title>
<style>
body{margin:0;background:#0d1016;color:#e6ebf2;font-family:Segoe UI,system-ui,sans-serif;padding:16px}
h1{font-size:20px;margin:0 0 12px;color:#5cb8ff;display:flex;justify-content:space-between;align-items:center}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(240px,1fr));gap:12px}
.card{background:#161b24;border:1px solid #28303e;border-radius:8px;padding:12px}
.title{font-size:13px;color:#9aa7bd;margin-bottom:4px}
.val{font-size:26px;font-weight:700;color:#fff}
.meta{font-size:11px;color:#7e8ba3;margin-top:6px}
.bar{height:6px;background:#242c3a;border-radius:3px;overflow:hidden;margin-top:8px}
.fill{height:100%;background:linear-gradient(90deg,#2c82e8,#48d1ff)}
</style></head><body>
<h1><span>Vortex64 RemoteSensor</span><span id="st" style="font-size:12px;color:#6be675">LIVE</span></h1>
<div id="grid" class="grid"></div>
<script>
async function poll(){
  try{
    const r = await fetch('/api/sensors');
    const d = await r.json();
    const g = document.getElementById('grid');
    g.innerHTML = d.sensors.map(s => {
      const pct = s.unit==='%' ? Math.min(100,Math.max(0,s.current))
                : s.unit==='C' ? Math.min(100,Math.max(0,s.current))
                : Math.min(100, s.max>0 ? (s.current/s.max)*100 : 50);
      return `<div class="card">
        <div class="title">${s.name} <span style="float:right">${s.source}</span></div>
        <div class="val">${s.current.toFixed(1)} <span style="font-size:14px;color:#8ab4f8">${s.unit}</span></div>
        <div class="bar"><div class="fill" style="width:${pct.toFixed(0)}%"></div></div>
        <div class="meta">Min: ${s.min.toFixed(1)} | Avg: ${s.avg.toFixed(1)} | Max: ${s.max.toFixed(1)}</div>
      </div>`;
    }).join('');
    document.getElementById('st').textContent = 'LIVE (' + d.sensors.length + ')';
  }catch(e){
    document.getElementById('st').textContent = 'RECONNECTING...';
  }
}
poll(); setInterval(poll, 1000);
</script></body></html>)HTML";
}

void RemoteSensorHttpServer::server_loop() {
#ifdef _WIN32
    SOCKET ls = static_cast<SOCKET>(listen_sock_);
#else
    int ls = static_cast<int>(listen_sock_);
#endif
    while (running_.load()) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(ls, &rfds);
        timeval tv{0, 100'000};
#ifdef _WIN32
        int ready = select(0, &rfds, nullptr, nullptr, &tv);
        if (ready <= 0) continue;
        SOCKET client = accept(ls, nullptr, nullptr);
        if (client == INVALID_SOCKET) continue;
#else
        int ready = select(ls + 1, &rfds, nullptr, nullptr, &tv);
        if (ready <= 0) continue;
        int client = accept(ls, nullptr, nullptr);
        if (client < 0) continue;
#endif

        char req[1024]{};
        int n = static_cast<int>(recv(client, req, sizeof(req) - 1, 0));
        if (n > 0) {
            std::string body;
            std::string content_type = "text/html; charset=utf-8";
            if (std::strstr(req, "GET /api/sensors") != nullptr) {
                body = build_sensors_json();
                content_type = "application/json; charset=utf-8";
            } else if (std::strstr(req, "GET /api/panel") != nullptr) {
                body = build_panel_json();
                content_type = "application/json; charset=utf-8";
            } else {
                body = build_dashboard_html();
            }

            std::ostringstream hdr;
            hdr << "HTTP/1.1 200 OK\r\n"
                << "Content-Type: " << content_type << "\r\n"
                << "Content-Length: " << body.size() << "\r\n"
                << "Cache-Control: no-store\r\n"
                << "Connection: close\r\n\r\n";
            std::string resp = hdr.str() + body;
            send(client, resp.data(), static_cast<int>(resp.size()), 0);
        }
#ifdef _WIN32
        closesocket(client);
#else
        close(client);
#endif
    }
}

} // namespace vortex64
