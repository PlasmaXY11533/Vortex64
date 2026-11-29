#include "vortex64/disk_bench.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>

namespace vortex64 {

namespace {

double qpc_sec(LARGE_INTEGER t0, LARGE_INTEGER t1, LARGE_INTEGER freq) {
    return std::max(1e-6, static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(freq.QuadPart));
}

} // namespace

std::vector<std::string> DiskBenchmark::enumerate_fixed_drives() {
    std::vector<std::string> out;
    wchar_t buf[512]{};
    DWORD len = GetLogicalDriveStringsW(512, buf);
    for (DWORD i = 0; i < len; ) {
        wchar_t* cur = buf + i;
        size_t slen = std::wcslen(cur);
        if (slen == 0) break;
        UINT dtype = GetDriveTypeW(cur);
        if (dtype == DRIVE_FIXED || dtype == DRIVE_REMOVABLE) {
            char utf8[32]{};
            WideCharToMultiByte(CP_UTF8, 0, cur, -1, utf8, sizeof(utf8), nullptr, nullptr);
            out.emplace_back(utf8);
        }
        i += static_cast<DWORD>(slen + 1);
    }
    return out;
}

DiskBenchResult DiskBenchmark::run(
    const std::string& drive_root,
    uint32_t test_file_mb,
    std::atomic<bool>& cancel_flag,
    const ProgressCallback& progress_cb
) {
    DiskBenchResult res;
    res.target_root = drive_root;
    test_file_mb = std::clamp(test_file_mb, 16U, 1024U);

    wchar_t root_w[64]{};
    MultiByteToWideChar(CP_UTF8, 0, drive_root.c_str(), -1, root_w, 64);

    // Choose safe temp file path: try root first, fallback to system temp if root is write-protected
    std::filesystem::path temp_path = std::filesystem::path(root_w) / L"vortex64_disk_bench.tmp";

    constexpr DWORD kBlockSize = 1024U * 1024U; // 1 MiB aligned
    constexpr DWORD kRandBlock = 4096U;         // 4 KiB sector-aligned
    const uint64_t total_bytes = static_cast<uint64_t>(test_file_mb) * kBlockSize;

    void* aligned_buf = VirtualAlloc(nullptr, kBlockSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!aligned_buf) {
        res.error_msg = "VirtualAlloc failed";
        return res;
    }
    std::memset(aligned_buf, 0xA5, kBlockSize);

    // 1. Linear Write (FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH)
    HANDLE hw = CreateFileW(
        temp_path.c_str(),
        GENERIC_WRITE | GENERIC_READ,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_DELETE_ON_CLOSE,
        nullptr
    );
    if (hw == INVALID_HANDLE_VALUE) {
        temp_path = std::filesystem::temp_directory_path() / L"vortex64_disk_bench.tmp";
        hw = CreateFileW(
            temp_path.c_str(),
            GENERIC_WRITE | GENERIC_READ,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_DELETE_ON_CLOSE,
            nullptr
        );
    }
    if (hw == INVALID_HANDLE_VALUE) {
        VirtualFree(aligned_buf, 0, MEM_RELEASE);
        res.error_msg = "Failed to open benchmark temp file (check permissions/space)";
        return res;
    }

    LARGE_INTEGER freq{}, t0{}, t1{};
    QueryPerformanceFrequency(&freq);

    if (progress_cb) progress_cb(0.10f, "Linear Write");
    QueryPerformanceCounter(&t0);
    for (uint32_t m = 0; m < test_file_mb; ++m) {
        if (cancel_flag.load(std::memory_order_relaxed)) {
            CloseHandle(hw);
            VirtualFree(aligned_buf, 0, MEM_RELEASE);
            return res;
        }
        DWORD written = 0;
        if (!WriteFile(hw, aligned_buf, kBlockSize, &written, nullptr) || written != kBlockSize) {
            CloseHandle(hw);
            VirtualFree(aligned_buf, 0, MEM_RELEASE);
            res.error_msg = "WriteFile failed";
            return res;
        }
    }
    FlushFileBuffers(hw);
    QueryPerformanceCounter(&t1);
    res.linear_write_mb_s = static_cast<double>(test_file_mb) / qpc_sec(t0, t1, freq);

    // 2. Linear Read
    if (progress_cb) progress_cb(0.40f, "Linear Read");
    LARGE_INTEGER zero{};
    SetFilePointerEx(hw, zero, nullptr, FILE_BEGIN);
    QueryPerformanceCounter(&t0);
    for (uint32_t m = 0; m < test_file_mb; ++m) {
        if (cancel_flag.load(std::memory_order_relaxed)) {
            CloseHandle(hw);
            VirtualFree(aligned_buf, 0, MEM_RELEASE);
            return res;
        }
        DWORD read = 0;
        if (!ReadFile(hw, aligned_buf, kBlockSize, &read, nullptr) || read != kBlockSize) {
            break;
        }
    }
    QueryPerformanceCounter(&t1);
    res.linear_read_mb_s = static_cast<double>(test_file_mb) / qpc_sec(t0, t1, freq);

    // 3. Random Read 4K + Access Time
    if (progress_cb) progress_cb(0.65f, "Random Read 4K");
    constexpr uint32_t kRandOps = 2000;
    uint64_t total_pages = total_bytes / kRandBlock;
    std::mt19937_64 rng(0xD15C64ULL);
    std::uniform_int_distribution<uint64_t> dist(0, total_pages > 1 ? total_pages - 1 : 0);

    QueryPerformanceCounter(&t0);
    for (uint32_t i = 0; i < kRandOps; ++i) {
        if (cancel_flag.load(std::memory_order_relaxed)) break;
        LARGE_INTEGER off{};
        off.QuadPart = static_cast<LONGLONG>(dist(rng) * kRandBlock);
        SetFilePointerEx(hw, off, nullptr, FILE_BEGIN);
        DWORD read = 0;
        ReadFile(hw, aligned_buf, kRandBlock, &read, nullptr);
    }
    QueryPerformanceCounter(&t1);
    double r_sec = qpc_sec(t0, t1, freq);
    res.random_read_iops = static_cast<double>(kRandOps) / r_sec;
    res.random_read_4k_mb_s = (static_cast<double>(kRandOps) * kRandBlock / (1024.0 * 1024.0)) / r_sec;
    res.avg_access_time_ms = (r_sec * 1000.0) / static_cast<double>(kRandOps);

    // 4. Random Write 4K
    if (progress_cb) progress_cb(0.85f, "Random Write 4K");
    constexpr uint32_t kRandWriteOps = 1000;
    QueryPerformanceCounter(&t0);
    for (uint32_t i = 0; i < kRandWriteOps; ++i) {
        if (cancel_flag.load(std::memory_order_relaxed)) break;
        LARGE_INTEGER off{};
        off.QuadPart = static_cast<LONGLONG>(dist(rng) * kRandBlock);
        SetFilePointerEx(hw, off, nullptr, FILE_BEGIN);
        DWORD written = 0;
        WriteFile(hw, aligned_buf, kRandBlock, &written, nullptr);
    }
    QueryPerformanceCounter(&t1);
    double w_sec = qpc_sec(t0, t1, freq);
    res.random_write_iops = static_cast<double>(kRandWriteOps) / w_sec;
    res.random_write_4k_mb_s = (static_cast<double>(kRandWriteOps) * kRandBlock / (1024.0 * 1024.0)) / w_sec;

    CloseHandle(hw); // Auto-deletes temp file via FILE_FLAG_DELETE_ON_CLOSE
    VirtualFree(aligned_buf, 0, MEM_RELEASE);

    if (progress_cb) progress_cb(1.0f, "Completed");
    res.completed = true;
    return res;
}

} // namespace vortex64
