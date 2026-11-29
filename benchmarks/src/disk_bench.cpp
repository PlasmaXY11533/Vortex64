#include "vortex64/disk_bench.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <mntent.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>

namespace vortex64 {

std::vector<std::string> DiskBenchmark::enumerate_fixed_drives() {
    std::vector<std::string> out;
#ifdef _WIN32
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
#else
    FILE* m = setmntent("/proc/mounts", "r");
    if (m) {
        while (const struct mntent* ent = getmntent(m)) {
            if (!ent->mnt_fsname || !ent->mnt_dir) continue;
            if (std::strncmp(ent->mnt_fsname, "/dev/", 5) != 0) continue;
            if (std::strncmp(ent->mnt_dir, "/boot", 5) == 0 || std::strncmp(ent->mnt_dir, "/efi", 4) == 0) continue;
            if (std::find(out.begin(), out.end(), ent->mnt_dir) == out.end()) {
                out.emplace_back(ent->mnt_dir);
            }
        }
        endmntent(m);
    }
    if (out.empty()) out.emplace_back("/");
#endif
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

    constexpr uint32_t kBlockSize = 1024U * 1024U; // 1 MiB aligned
    constexpr uint32_t kRandBlock = 4096U;         // 4 KiB sector-aligned
    const uint64_t total_bytes = static_cast<uint64_t>(test_file_mb) * kBlockSize;

#ifdef _WIN32
    wchar_t root_w[64]{};
    MultiByteToWideChar(CP_UTF8, 0, drive_root.c_str(), -1, root_w, 64);

    // Choose safe temp file path: try root first, fallback to system temp if root is write-protected
    std::filesystem::path temp_path = std::filesystem::path(root_w) / L"vortex64_disk_bench.tmp";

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

    auto elapsed_s = [](auto a, auto b) {
        return std::max(1e-6, std::chrono::duration<double>(b - a).count());
    };

    if (progress_cb) progress_cb(0.10f, "Linear Write");
    auto t0 = std::chrono::steady_clock::now();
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
    auto t1 = std::chrono::steady_clock::now();
    res.linear_write_mb_s = static_cast<double>(test_file_mb) / elapsed_s(t0, t1);

    // 2. Linear Read
    if (progress_cb) progress_cb(0.40f, "Linear Read");
    LARGE_INTEGER zero{};
    SetFilePointerEx(hw, zero, nullptr, FILE_BEGIN);
    t0 = std::chrono::steady_clock::now();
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
    t1 = std::chrono::steady_clock::now();
    res.linear_read_mb_s = static_cast<double>(test_file_mb) / elapsed_s(t0, t1);

    // 3. Random Read 4K + Access Time
    if (progress_cb) progress_cb(0.65f, "Random Read 4K");
    constexpr uint32_t kRandOps = 2000;
    uint64_t total_pages = total_bytes / kRandBlock;
    std::mt19937_64 rng(0xD15C64ULL);
    std::uniform_int_distribution<uint64_t> dist(0, total_pages > 1 ? total_pages - 1 : 0);

    t0 = std::chrono::steady_clock::now();
    for (uint32_t i = 0; i < kRandOps; ++i) {
        if (cancel_flag.load(std::memory_order_relaxed)) break;
        LARGE_INTEGER off{};
        off.QuadPart = static_cast<LONGLONG>(dist(rng) * kRandBlock);
        SetFilePointerEx(hw, off, nullptr, FILE_BEGIN);
        DWORD read = 0;
        ReadFile(hw, aligned_buf, kRandBlock, &read, nullptr);
    }
    t1 = std::chrono::steady_clock::now();
    double r_sec = elapsed_s(t0, t1);
    res.random_read_iops = static_cast<double>(kRandOps) / r_sec;
    res.random_read_4k_mb_s = (static_cast<double>(kRandOps) * kRandBlock / (1024.0 * 1024.0)) / r_sec;
    res.avg_access_time_ms = (r_sec * 1000.0) / static_cast<double>(kRandOps);

    // 4. Random Write 4K
    if (progress_cb) progress_cb(0.85f, "Random Write 4K");
    constexpr uint32_t kRandWriteOps = 1000;
    t0 = std::chrono::steady_clock::now();
    for (uint32_t i = 0; i < kRandWriteOps; ++i) {
        if (cancel_flag.load(std::memory_order_relaxed)) break;
        LARGE_INTEGER off{};
        off.QuadPart = static_cast<LONGLONG>(dist(rng) * kRandBlock);
        SetFilePointerEx(hw, off, nullptr, FILE_BEGIN);
        DWORD written = 0;
        WriteFile(hw, aligned_buf, kRandBlock, &written, nullptr);
    }
    t1 = std::chrono::steady_clock::now();
    double w_sec = elapsed_s(t0, t1);
    res.random_write_iops = static_cast<double>(kRandWriteOps) / w_sec;
    res.random_write_4k_mb_s = (static_cast<double>(kRandWriteOps) * kRandBlock / (1024.0 * 1024.0)) / w_sec;

    CloseHandle(hw);
    VirtualFree(aligned_buf, 0, MEM_RELEASE);
#else
    void* aligned_buf = nullptr;
    if (posix_memalign(&aligned_buf, 4096, kBlockSize) != 0 || !aligned_buf) {
        res.error_msg = "posix_memalign failed";
        return res;
    }
    std::memset(aligned_buf, 0xA5, kBlockSize);

    std::filesystem::path temp_path = std::filesystem::path(drive_root) / "vortex64_disk_bench.tmp";
    int fd = open(temp_path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_DIRECT, 0600);
    if (fd < 0) fd = open(temp_path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        temp_path = std::filesystem::temp_directory_path() / "vortex64_disk_bench.tmp";
        fd = open(temp_path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_DIRECT, 0600);
        if (fd < 0) fd = open(temp_path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
    }
    if (fd < 0) {
        std::free(aligned_buf);
        res.error_msg = "Failed to open benchmark temp file (check permissions/space)";
        return res;
    }

    auto elapsed_s = [](auto a, auto b) {
        return std::max(1e-6, std::chrono::duration<double>(b - a).count());
    };

    if (progress_cb) progress_cb(0.10f, "Linear Write");
    auto t0 = std::chrono::steady_clock::now();
    for (uint32_t m = 0; m < test_file_mb; ++m) {
        if (cancel_flag.load(std::memory_order_relaxed)) {
            close(fd);
            std::filesystem::remove(temp_path);
            std::free(aligned_buf);
            return res;
        }
        if (write(fd, aligned_buf, kBlockSize) != static_cast<ssize_t>(kBlockSize)) {
            close(fd);
            std::filesystem::remove(temp_path);
            std::free(aligned_buf);
            res.error_msg = "write failed";
            return res;
        }
    }
    fsync(fd);
    auto t1 = std::chrono::steady_clock::now();
    res.linear_write_mb_s = static_cast<double>(test_file_mb) / elapsed_s(t0, t1);

    if (progress_cb) progress_cb(0.40f, "Linear Read");
    lseek(fd, 0, SEEK_SET);
    t0 = std::chrono::steady_clock::now();
    for (uint32_t m = 0; m < test_file_mb; ++m) {
        if (cancel_flag.load(std::memory_order_relaxed)) {
            close(fd);
            std::filesystem::remove(temp_path);
            std::free(aligned_buf);
            return res;
        }
        if (read(fd, aligned_buf, kBlockSize) != static_cast<ssize_t>(kBlockSize)) break;
    }
    t1 = std::chrono::steady_clock::now();
    res.linear_read_mb_s = static_cast<double>(test_file_mb) / elapsed_s(t0, t1);

    if (progress_cb) progress_cb(0.65f, "Random Read 4K");
    constexpr uint32_t kRandOps = 2000;
    uint64_t total_pages = total_bytes / kRandBlock;
    std::mt19937_64 rng(0xD15C64ULL);
    std::uniform_int_distribution<uint64_t> dist(0, total_pages > 1 ? total_pages - 1 : 0);

    t0 = std::chrono::steady_clock::now();
    for (uint32_t i = 0; i < kRandOps; ++i) {
        if (cancel_flag.load(std::memory_order_relaxed)) break;
        off_t off = static_cast<off_t>(dist(rng) * kRandBlock);
        (void)pread(fd, aligned_buf, kRandBlock, off);
    }
    t1 = std::chrono::steady_clock::now();
    double r_sec = elapsed_s(t0, t1);
    res.random_read_iops = static_cast<double>(kRandOps) / r_sec;
    res.random_read_4k_mb_s = (static_cast<double>(kRandOps) * kRandBlock / (1024.0 * 1024.0)) / r_sec;
    res.avg_access_time_ms = (r_sec * 1000.0) / static_cast<double>(kRandOps);

    if (progress_cb) progress_cb(0.85f, "Random Write 4K");
    constexpr uint32_t kRandWriteOps = 1000;
    t0 = std::chrono::steady_clock::now();
    for (uint32_t i = 0; i < kRandWriteOps; ++i) {
        if (cancel_flag.load(std::memory_order_relaxed)) break;
        off_t off = static_cast<off_t>(dist(rng) * kRandBlock);
        (void)pwrite(fd, aligned_buf, kRandBlock, off);
    }
    t1 = std::chrono::steady_clock::now();
    double w_sec = elapsed_s(t0, t1);
    res.random_write_iops = static_cast<double>(kRandWriteOps) / w_sec;
    res.random_write_4k_mb_s = (static_cast<double>(kRandWriteOps) * kRandBlock / (1024.0 * 1024.0)) / w_sec;

    close(fd);
    std::error_code ec;
    std::filesystem::remove(temp_path, ec);
    std::free(aligned_buf);
#endif

    if (progress_cb) progress_cb(1.0f, "Completed");
    res.completed = true;
    return res;
}

} // namespace vortex64
