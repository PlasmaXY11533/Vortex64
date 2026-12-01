#include "vortex64/network_bench.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <ipexport.h>
#include <icmpapi.h>
#include <winhttp.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

namespace vortex64 {

namespace {

#ifdef _WIN32
std::string wide_to_utf8(const wchar_t* ws) {
    if (!ws || !*ws) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), len, nullptr, nullptr);
    return out;
}

void ensure_wsa() {
    static std::once_flag once;
    std::call_once(once, []() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    });
}
#endif

bool resolve_ipv4(const std::string& host, uint32_t& out_addr_net, double* out_dns_ms = nullptr) {
#ifdef _WIN32
    ensure_wsa();
    IN_ADDR direct{};
    if (inet_pton(AF_INET, host.c_str(), &direct) == 1) {
        out_addr_net = direct.S_un.S_addr;
        if (out_dns_ms) *out_dns_ms = 0.0;
        return true;
    }
#else
    struct in_addr direct{};
    if (inet_pton(AF_INET, host.c_str(), &direct) == 1) {
        out_addr_net = direct.s_addr;
        if (out_dns_ms) *out_dns_ms = 0.0;
        return true;
    }
#endif

    auto t0 = std::chrono::steady_clock::now();
    struct addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    int rc = getaddrinfo(host.c_str(), nullptr, &hints, &res);
    auto t1 = std::chrono::steady_clock::now();

    if (out_dns_ms) {
        *out_dns_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }
    if (rc != 0 || !res) {
        if (res) freeaddrinfo(res);
        return false;
    }

    const auto* sin = reinterpret_cast<const sockaddr_in*>(res->ai_addr);
#ifdef _WIN32
    out_addr_net = sin->sin_addr.S_un.S_addr;
#else
    out_addr_net = sin->sin_addr.s_addr;
#endif
    freeaddrinfo(res);
    return true;
}

#ifdef _WIN32
double qpc_ms(LARGE_INTEGER t0, LARGE_INTEGER t1, LARGE_INTEGER freq) {
    return (freq.QuadPart > 0)
        ? (static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart))
        : 0.0;
}

class WinHttpHandle final {
public:
    explicit WinHttpHandle(HINTERNET h = nullptr) : h_(h) {}
    ~WinHttpHandle() { reset(); }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;

    void reset(HINTERNET h = nullptr) {
        if (h_) WinHttpCloseHandle(h_);
        h_ = h;
    }
    HINTERNET get() const noexcept { return h_; }
    explicit operator bool() const noexcept { return h_ != nullptr; }

private:
    HINTERNET h_ = nullptr;
};
#endif

void fetch_trace_info(std::string& out_ip, std::string& out_server) {
    std::string body;
#ifdef _WIN32
    WinHttpHandle session(WinHttpOpen(L"Vortex64-NetBench/1.0",
                                      WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return;
    WinHttpSetTimeouts(session.get(), 4000, 4000, 4000, 4000);

    WinHttpHandle conn(WinHttpConnect(session.get(), L"speed.cloudflare.com", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!conn) return;

    WinHttpHandle req(WinHttpOpenRequest(conn.get(), L"GET", L"/cdn-cgi/trace",
                                         nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!req) return;

    if (!WinHttpSendRequest(req.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.get(), nullptr)) {
        return;
    }

    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(req.get(), &avail) && avail > 0) {
        std::string chunk(avail, '\0');
        DWORD read_bytes = 0;
        if (WinHttpReadData(req.get(), chunk.data(), avail, &read_bytes) && read_bytes > 0) {
            chunk.resize(read_bytes);
            body += chunk;
            if (body.size() > 8192) break;
        } else {
            break;
        }
    }
#else
    FILE* fp = popen("curl -sS --max-time 4 https://speed.cloudflare.com/cdn-cgi/trace 2>/dev/null", "r");
    if (fp) {
        char buf[512]{};
        while (std::fgets(buf, sizeof(buf), fp)) {
            body += buf;
            if (body.size() > 8192) break;
        }
        pclose(fp);
    }
#endif

    std::istringstream iss(body);
    std::string line, ip, loc, colo;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("ip=", 0) == 0) ip = line.substr(3);
        else if (line.rfind("loc=", 0) == 0) loc = line.substr(4);
        else if (line.rfind("colo=", 0) == 0) colo = line.substr(5);
    }
    if (!ip.empty()) out_ip = ip;
    if (!colo.empty()) {
        out_server = "speed.cloudflare.com (" + colo + (loc.empty() ? "" : ", " + loc) + ")";
    }
}

bool run_https_download(
    const char* host_utf8,
    const char* path_base_utf8,
    uint64_t total_target_bytes,
    int num_streams,
    std::atomic<bool>& cancel_flag,
    double& out_mbps,
    double& out_ttfb_ms,
    uint64_t& out_bytes
) {
    out_mbps = 0.0;
    out_bytes = 0;
    out_ttfb_ms = 0.0;

    uint64_t per_stream_bytes = std::max<uint64_t>(512ULL * 1024ULL, total_target_bytes / static_cast<uint64_t>(num_streams));
    std::atomic<uint64_t> total_rx{0};
    std::atomic<bool> any_ok{false};
    std::mutex ttfb_mtx;
    double min_ttfb = 0.0;

    auto start_tp = std::chrono::steady_clock::now();
    constexpr double kMaxDownloadSecs = 10.0;

#ifdef _WIN32
    auto to_wide = [](const char* s) -> std::wstring {
        if (!s || !*s) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
        if (n <= 1) return {};
        std::wstring ws(static_cast<size_t>(n - 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s, -1, ws.data(), n);
        return ws;
    };
    std::wstring host = to_wide(host_utf8);
    std::wstring path_base = to_wide(path_base_utf8);

    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);

    std::vector<std::thread> threads;
    threads.reserve(static_cast<size_t>(num_streams));

    for (int s = 0; s < num_streams; ++s) {
        threads.emplace_back([&, s]() {
            WinHttpHandle session(WinHttpOpen(L"Vortex64-NetBench/1.0",
                                              WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                              WINHTTP_NO_PROXY_NAME,
                                              WINHTTP_NO_PROXY_BYPASS, 0));
            if (!session) return;
            WinHttpSetTimeouts(session.get(), 5000, 6000, 8000, 12000);

            WinHttpHandle conn(WinHttpConnect(session.get(), host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
            if (!conn) return;

            std::wstring query = path_base + std::to_wstring(per_stream_bytes);
            WinHttpHandle req(WinHttpOpenRequest(conn.get(), L"GET", query.c_str(),
                                                 nullptr, WINHTTP_NO_REFERER,
                                                 WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
            if (!req) return;

            LARGE_INTEGER qt0{}, qt1{};
            QueryPerformanceCounter(&qt0);
            if (!WinHttpSendRequest(req.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                    WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
                !WinHttpReceiveResponse(req.get(), nullptr)) {
                return;
            }
            QueryPerformanceCounter(&qt1);

            DWORD status = 0, status_sz = sizeof(status);
            if (!WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                     nullptr, &status, &status_sz, nullptr) ||
                status < 200 || status >= 400) {
                return;
            }

            {
                double ttfb = qpc_ms(qt0, qt1, freq);
                std::lock_guard<std::mutex> lk(ttfb_mtx);
                if (min_ttfb == 0.0 || ttfb < min_ttfb) min_ttfb = ttfb;
            }
            (void)s;

            std::vector<uint8_t> buf(65536);
            while (!cancel_flag.load(std::memory_order_relaxed)) {
                double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_tp).count();
                if (elapsed >= kMaxDownloadSecs) break;

                DWORD read_bytes = 0;
                if (!WinHttpReadData(req.get(), buf.data(), static_cast<DWORD>(buf.size()), &read_bytes)) {
                    break;
                }
                if (read_bytes == 0) break;
                total_rx.fetch_add(read_bytes, std::memory_order_relaxed);
                any_ok.store(true, std::memory_order_relaxed);
            }
        });
    }
#else
    (void)kMaxDownloadSecs;
    std::vector<std::thread> threads;
    threads.reserve(static_cast<size_t>(num_streams));
    for (int s = 0; s < num_streams; ++s) {
        threads.emplace_back([&]() {
            if (cancel_flag.load(std::memory_order_relaxed)) return;
            std::string cmd = "curl -sS --max-time 10 -o /dev/null -w \"%{size_download} %{time_starttransfer}\" \"https://"
                + std::string(host_utf8) + std::string(path_base_utf8) + std::to_string(per_stream_bytes) + "\" 2>/dev/null";
            FILE* fp = popen(cmd.c_str(), "r");
            if (!fp) return;
            double sz_dl = 0.0, ttfb_s = 0.0;
            if (std::fscanf(fp, "%lf %lf", &sz_dl, &ttfb_s) >= 1 && sz_dl > 0.0) {
                total_rx.fetch_add(static_cast<uint64_t>(sz_dl), std::memory_order_relaxed);
                any_ok.store(true, std::memory_order_relaxed);
                if (ttfb_s > 0.0) {
                    std::lock_guard<std::mutex> lk(ttfb_mtx);
                    double ms = ttfb_s * 1000.0;
                    if (min_ttfb == 0.0 || ms < min_ttfb) min_ttfb = ms;
                }
            }
            pclose(fp);
        });
    }
#endif

    for (auto& th : threads) th.join();
    double total_secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_tp).count();

    out_bytes = total_rx.load();
    out_ttfb_ms = min_ttfb;
    double transfer_secs = std::max(0.05, total_secs - (min_ttfb / 1000.0) * 0.5);
    if (out_bytes > 0) {
        out_mbps = (static_cast<double>(out_bytes) * 8.0) / (transfer_secs * 1'000'000.0);
    }
    return any_ok.load() && out_bytes > 0;
}

bool run_https_upload(
    const char* host_utf8,
    const char* path_utf8,
    uint64_t total_target_bytes,
    int num_streams,
    std::atomic<bool>& cancel_flag,
    double& out_mbps,
    uint64_t& out_bytes
) {
    out_mbps = 0.0;
    out_bytes = 0;

    uint64_t per_stream_bytes = std::max<uint64_t>(256ULL * 1024ULL, total_target_bytes / static_cast<uint64_t>(num_streams));
    std::atomic<uint64_t> total_tx{0};
    std::atomic<bool> any_ok{false};

    auto start_tp = std::chrono::steady_clock::now();
    constexpr double kMaxUploadSecs = 10.0;

#ifdef _WIN32
    auto to_wide = [](const char* s) -> std::wstring {
        if (!s || !*s) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
        if (n <= 1) return {};
        std::wstring ws(static_cast<size_t>(n - 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s, -1, ws.data(), n);
        return ws;
    };
    std::wstring host = to_wide(host_utf8);
    std::wstring path = to_wide(path_utf8);

    std::vector<std::thread> threads;
    threads.reserve(static_cast<size_t>(num_streams));

    for (int s = 0; s < num_streams; ++s) {
        threads.emplace_back([&, s]() {
            (void)s;
            WinHttpHandle session(WinHttpOpen(L"Vortex64-NetBench/1.0",
                                              WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                              WINHTTP_NO_PROXY_NAME,
                                              WINHTTP_NO_PROXY_BYPASS, 0));
            if (!session) return;
            WinHttpSetTimeouts(session.get(), 5000, 6000, 12000, 12000);

            WinHttpHandle conn(WinHttpConnect(session.get(), host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
            if (!conn) return;

            WinHttpHandle req(WinHttpOpenRequest(conn.get(), L"POST", path.c_str(),
                                                 nullptr, WINHTTP_NO_REFERER,
                                                 WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
            if (!req) return;

            const wchar_t* hdr = L"Content-Type: application/octet-stream\r\n";
            if (!WinHttpSendRequest(req.get(), hdr, static_cast<DWORD>(-1L),
                                    WINHTTP_NO_REQUEST_DATA, 0,
                                    static_cast<DWORD>(per_stream_bytes), 0)) {
                return;
            }

            std::vector<uint8_t> payload(65536, 0x5A);
            uint64_t remaining = per_stream_bytes;
            uint64_t sent_local = 0;

            while (remaining > 0 && !cancel_flag.load(std::memory_order_relaxed)) {
                double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_tp).count();
                if (elapsed >= kMaxUploadSecs) break;

                DWORD to_write = static_cast<DWORD>(std::min<uint64_t>(remaining, payload.size()));
                DWORD written = 0;
                if (!WinHttpWriteData(req.get(), payload.data(), to_write, &written) || written == 0) {
                    break;
                }
                remaining -= written;
                sent_local += written;
                total_tx.fetch_add(written, std::memory_order_relaxed);
            }

            if (remaining == 0 && !cancel_flag.load(std::memory_order_relaxed)) {
                WinHttpReceiveResponse(req.get(), nullptr);
            }
            if (sent_local > 0) {
                any_ok.store(true, std::memory_order_relaxed);
            }
        });
    }
#else
    (void)kMaxUploadSecs;
    uint64_t blocks = std::max<uint64_t>(1, per_stream_bytes / 65536ULL);
    std::vector<std::thread> threads;
    threads.reserve(static_cast<size_t>(num_streams));
    for (int s = 0; s < num_streams; ++s) {
        threads.emplace_back([&]() {
            if (cancel_flag.load(std::memory_order_relaxed)) return;
            std::string cmd = "dd if=/dev/zero bs=65536 count=" + std::to_string(blocks)
                + " 2>/dev/null | curl -sS --max-time 10 -X POST --data-binary @- "
                  "-H \"Content-Type: application/octet-stream\" -o /dev/null -w \"%{size_upload}\" \"https://"
                + std::string(host_utf8) + std::string(path_utf8) + "\" 2>/dev/null";
            FILE* fp = popen(cmd.c_str(), "r");
            if (!fp) return;
            double sz_ul = 0.0;
            if (std::fscanf(fp, "%lf", &sz_ul) == 1 && sz_ul > 0.0) {
                total_tx.fetch_add(static_cast<uint64_t>(sz_ul), std::memory_order_relaxed);
                any_ok.store(true, std::memory_order_relaxed);
            }
            pclose(fp);
        });
    }
#endif

    for (auto& th : threads) th.join();
    double total_secs = std::max(0.05, std::chrono::duration<double>(std::chrono::steady_clock::now() - start_tp).count());

    out_bytes = total_tx.load();
    if (out_bytes > 0) {
        out_mbps = (static_cast<double>(out_bytes) * 8.0) / (total_secs * 1'000'000.0);
    }
    return any_ok.load() && out_bytes > 0;
}

} // namespace

void NetworkBenchmark::detect_gateway_and_adapter(std::string& out_adapter, std::string& out_gateway) {
    out_adapter.clear();
    out_gateway.clear();

#ifdef _WIN32
    ULONG sz = 32768;
    std::vector<uint8_t> buf(sz);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST;
    ULONG rc = GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &sz);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buf.resize(sz);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        rc = GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &sz);
    }
    if (rc != ERROR_SUCCESS) return;

    for (auto* a = addrs; a != nullptr; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        if (!a->FirstGatewayAddress) continue;

        char gw_str[INET6_ADDRSTRLEN]{};
        for (auto* gw = a->FirstGatewayAddress; gw != nullptr; gw = gw->Next) {
            if (gw->Address.lpSockaddr && gw->Address.lpSockaddr->sa_family == AF_INET) {
                const auto* sin = reinterpret_cast<const sockaddr_in*>(gw->Address.lpSockaddr);
                if (InetNtopA(AF_INET, &sin->sin_addr, gw_str, sizeof(gw_str))) {
                    out_adapter = wide_to_utf8(a->FriendlyName) + " (" + wide_to_utf8(a->Description) + ")";
                    out_gateway = gw_str;
                    return;
                }
            }
        }
    }
#else
    std::ifstream rt("/proc/net/route");
    std::string line;
    std::getline(rt, line); // header
    while (std::getline(rt, line)) {
        std::istringstream iss(line);
        std::string iface, dest_hex, gw_hex;
        if (!(iss >> iface >> dest_hex >> gw_hex)) continue;
        if (dest_hex == "00000000" && gw_hex != "00000000") {
            uint32_t gw_raw = static_cast<uint32_t>(std::stoul(gw_hex, nullptr, 16));
            struct in_addr in{};
            in.s_addr = gw_raw;
            char gw_str[INET_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET, &in, gw_str, sizeof(gw_str))) {
                out_adapter = iface;
                out_gateway = gw_str;
                return;
            }
        }
    }
#endif
}

bool NetworkBenchmark::ping_once(
    const std::string& host_or_ip,
    uint32_t timeout_ms,
    double& out_rtt_ms
) {
    out_rtt_ms = 0.0;
#ifdef _WIN32
    uint32_t dest_addr = 0;
    if (!resolve_ipv4(host_or_ip, dest_addr)) {
        return false;
    }

    HANDLE icmp = IcmpCreateFile();
    if (icmp == INVALID_HANDLE_VALUE) {
        return false;
    }

    const char payload[32] = "Vortex64-ICMP-Stability-Probe!";
    alignas(8) uint8_t reply_buf[sizeof(ICMP_ECHO_REPLY) + sizeof(payload) + 32]{};

    LARGE_INTEGER freq{}, t0{}, t1{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    DWORD count = IcmpSendEcho(
        icmp,
        static_cast<IPAddr>(dest_addr),
        const_cast<char*>(payload),
        sizeof(payload),
        nullptr,
        reply_buf,
        sizeof(reply_buf),
        timeout_ms
    );

    QueryPerformanceCounter(&t1);
    IcmpCloseHandle(icmp);

    if (count == 0) {
        return false;
    }

    const auto* reply = reinterpret_cast<const ICMP_ECHO_REPLY*>(reply_buf);
    if (reply->Status != IP_SUCCESS) {
        return false;
    }

    double precise_ms = qpc_ms(t0, t1, freq);
    out_rtt_ms = (precise_ms > 0.05) ? precise_ms : static_cast<double>(reply->RoundTripTime);
    return true;
#else
    // Sanitize host_or_ip against shell metacharacters
    for (char c : host_or_ip) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-' && c != ':') {
            return false;
        }
    }
    uint32_t w_sec = std::max(1U, (timeout_ms + 999U) / 1000U);
    std::string cmd = "ping -c 1 -W " + std::to_string(w_sec) + " " + host_or_ip + " 2>/dev/null";
    auto t0 = std::chrono::steady_clock::now();
    FILE* fp = popen(cmd.c_str(), "r");
    if (!fp) return false;
    std::string out;
    char buf[256]{};
    while (std::fgets(buf, sizeof(buf), fp)) out += buf;
    int rc = pclose(fp);
    auto t1 = std::chrono::steady_clock::now();
    if (rc != 0) return false;

    auto pos = out.find("time=");
    if (pos != std::string::npos) {
        out_rtt_ms = std::atof(out.c_str() + pos + 5);
    } else {
        out_rtt_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }
    return true;
#endif
}

NetworkSpeedResult NetworkBenchmark::run_speed_test(
    const std::string& ping_host,
    uint32_t download_mb,
    uint32_t upload_mb,
    std::atomic<bool>& cancel_flag,
    const ProgressCallback& progress_cb
) {
    NetworkSpeedResult res;
    res.ping_target = ping_host.empty() ? "1.1.1.1" : ping_host;
    res.server_info = "speed.cloudflare.com";

    if (progress_cb) progress_cb(0.04f, "Detecting network adapter & gateway...");
    detect_gateway_and_adapter(res.adapter_name, res.default_gateway);

    if (cancel_flag.load()) return res;

    // 1. Gateway ping
    if (!res.default_gateway.empty()) {
        double gw_ms = 0.0;
        if (ping_once(res.default_gateway, 1000, gw_ms)) {
            res.gateway_ping_ms = gw_ms;
        }
    }

    // 2. DNS resolution latency
    if (progress_cb) progress_cb(0.10f, "Measuring DNS resolution...");
    uint32_t dummy_ip = 0;
    double dns_ms = 0.0;
    if (resolve_ipv4("speed.cloudflare.com", dummy_ip, &dns_ms)) {
        res.dns_resolve_ms = dns_ms;
    }

    // 3. Ping / Jitter / Loss burst (12 packets)
    constexpr int kPingCount = 12;
    int recv_cnt = 0;
    double sum_rtt = 0.0, min_rtt = 0.0, max_rtt = 0.0;
    double prev_rtt = 0.0, jitter_sum = 0.0;
    int jitter_cnt = 0;

    for (int i = 0; i < kPingCount; ++i) {
        if (cancel_flag.load()) return res;
        if (progress_cb) {
            progress_cb(0.12f + 0.18f * (static_cast<float>(i) / kPingCount),
                        "Pinging " + res.ping_target + "...");
        }
        double rtt = 0.0;
        if (ping_once(res.ping_target, 1200, rtt)) {
            if (recv_cnt == 0) {
                min_rtt = max_rtt = rtt;
            } else {
                min_rtt = std::min(min_rtt, rtt);
                max_rtt = std::max(max_rtt, rtt);
                jitter_sum += std::abs(rtt - prev_rtt);
                ++jitter_cnt;
            }
            prev_rtt = rtt;
            sum_rtt += rtt;
            ++recv_cnt;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
    }

    if (recv_cnt > 0) {
        res.ping_min_ms = min_rtt;
        res.ping_avg_ms = sum_rtt / static_cast<double>(recv_cnt);
        res.ping_max_ms = max_rtt;
        res.jitter_ms = (jitter_cnt > 0) ? (jitter_sum / static_cast<double>(jitter_cnt)) : 0.0;
    }
    res.packet_loss_pct = static_cast<double>(kPingCount - recv_cnt) * 100.0 / static_cast<double>(kPingCount);

    if (cancel_flag.load()) return res;

    // 4. Trace metadata
    if (progress_cb) progress_cb(0.34f, "Connecting to speedtest CDN...");
    fetch_trace_info(res.external_ip, res.server_info);

    if (cancel_flag.load()) return res;

    // 5. HTTPS Download throughput (4 parallel streams)
    if (progress_cb) progress_cb(0.42f, "Testing Download Speed (4 streams)...");
    uint64_t dl_bytes = static_cast<uint64_t>(std::max(1U, download_mb)) * 1024ULL * 1024ULL;
    bool dl_ok = run_https_download(
        "speed.cloudflare.com",
        "/__down?bytes=",
        dl_bytes,
        4,
        cancel_flag,
        res.download_mbps,
        res.http_ttfb_ms,
        res.downloaded_bytes
    );

    if (!dl_ok && !cancel_flag.load()) {
        // Fallback single-file CDN endpoint
        res.server_info = "proof.ovh.net (Fallback)";
        dl_ok = run_https_download(
            "proof.ovh.net",
            "/files/10Mb.dat?x=",
            10ULL * 1024ULL * 1024ULL,
            1,
            cancel_flag,
            res.download_mbps,
            res.http_ttfb_ms,
            res.downloaded_bytes
        );
    }

    if (cancel_flag.load()) return res;

    // 6. HTTPS Upload throughput (4 parallel streams)
    if (progress_cb) progress_cb(0.74f, "Testing Upload Speed (4 streams)...");
    uint64_t ul_bytes = static_cast<uint64_t>(std::max(1U, upload_mb)) * 1024ULL * 1024ULL;
    bool ul_ok = run_https_upload(
        "speed.cloudflare.com",
        "/__up",
        ul_bytes,
        4,
        cancel_flag,
        res.upload_mbps,
        res.uploaded_bytes
    );

    if (!dl_ok && !ul_ok) {
        res.error_msg = "Could not connect to HTTPS speedtest servers (offline, firewall, or blocked).";
    } else if (!ul_ok) {
        res.error_msg = "Download succeeded; upload endpoint unavailable.";
    }

    if (progress_cb) progress_cb(1.0f, "Completed");
    res.completed = true;
    return res;
}

NetworkStabilityMonitor::~NetworkStabilityMonitor() {
    stop();
}

void NetworkStabilityMonitor::start(const std::string& target, uint32_t interval_ms) {
    stop();
    clear();

    {
        std::lock_guard<std::mutex> lk(mutex_);
        target_ = target.empty() ? "1.1.1.1" : target;
    }

    running_.store(true);
    uint32_t step_ms = std::clamp(interval_ms, 200U, 5000U);

    worker_ = std::thread([this, step_ms]() {
        std::string host;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            host = target_;
        }

        while (running_.load(std::memory_order_relaxed)) {
            auto t_start = std::chrono::steady_clock::now();
            double rtt = 0.0;
            bool ok = NetworkBenchmark::ping_once(host, std::min<uint32_t>(1200U, step_ms + 300U), rtt);

            {
                std::lock_guard<std::mutex> lk(mutex_);
                ++sent_;
                if (ok) {
                    ++received_;
                    last_ms_ = rtt;
                    sum_ms_ += rtt;
                    if (received_ == 1) {
                        min_ms_ = max_ms_ = rtt;
                    } else {
                        min_ms_ = std::min(min_ms_, rtt);
                        max_ms_ = std::max(max_ms_, rtt);
                    }
                    if (has_prev_rtt_) {
                        jitter_sum_ += std::abs(rtt - prev_rtt_ms_);
                        ++jitter_count_;
                    }
                    prev_rtt_ms_ = rtt;
                    has_prev_rtt_ = true;
                    rtt_history_.push_back(static_cast<float>(rtt));
                } else {
                    ++lost_;
                    last_ms_ = 0.0;
                    has_prev_rtt_ = false;
                    rtt_history_.push_back(0.0f);

                    std::time_t now_t = std::time(nullptr);
                    std::tm local_tm{};
#ifdef _WIN32
                    localtime_s(&local_tm, &now_t);
#else
                    localtime_r(&now_t, &local_tm);
#endif
                    char ev[128]{};
                    std::snprintf(ev, sizeof(ev), "[%02d:%02d:%02d] Packet timeout -> %s",
                                  local_tm.tm_hour, local_tm.tm_min, local_tm.tm_sec, host.c_str());
                    events_.push_back(ev);
                    if (events_.size() > 32) events_.pop_front();
                }

                if (rtt_history_.size() > 180) {
                    rtt_history_.pop_front();
                }
            }

            // Sleep remaining interval cleanly with quick exit check
            auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t_start).count();
            int64_t rem = static_cast<int64_t>(step_ms) - elapsed_ms;
            while (rem > 0 && running_.load(std::memory_order_relaxed)) {
                int64_t chunk = std::min<int64_t>(rem, 50);
                std::this_thread::sleep_for(std::chrono::milliseconds(chunk));
                rem -= chunk;
            }
        }
    });
}

void NetworkStabilityMonitor::stop() {
    running_.store(false);
    if (worker_.joinable()) {
        worker_.join();
    }
}

void NetworkStabilityMonitor::clear() {
    std::lock_guard<std::mutex> lk(mutex_);
    sent_ = 0;
    received_ = 0;
    lost_ = 0;
    has_prev_rtt_ = false;
    prev_rtt_ms_ = 0.0;
    last_ms_ = 0.0;
    min_ms_ = 0.0;
    max_ms_ = 0.0;
    sum_ms_ = 0.0;
    jitter_sum_ = 0.0;
    jitter_count_ = 0;
    rtt_history_.clear();
    events_.clear();
}

NetworkStabilitySnapshot NetworkStabilityMonitor::snapshot() const {
    std::lock_guard<std::mutex> lk(mutex_);
    NetworkStabilitySnapshot s;
    s.running = running_.load();
    s.target = target_;
    s.sent = sent_;
    s.received = received_;
    s.lost = lost_;
    s.last_ms = last_ms_;
    s.min_ms = min_ms_;
    s.max_ms = max_ms_;
    s.avg_ms = (received_ > 0) ? (sum_ms_ / static_cast<double>(received_)) : 0.0;
    s.jitter_ms = (jitter_count_ > 0) ? (jitter_sum_ / static_cast<double>(jitter_count_)) : 0.0;
    s.loss_pct = (sent_ > 0) ? (static_cast<double>(lost_) * 100.0 / static_cast<double>(sent_)) : 0.0;
    s.rtt_history.assign(rtt_history_.begin(), rtt_history_.end());
    s.recent_events.assign(events_.begin(), events_.end());
    return s;
}

} // namespace vortex64
