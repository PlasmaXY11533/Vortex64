#include "vortex64/cpu_fpu_bench.hpp"
#include "vortex64/cpu_detect.hpp"

#include <windows.h>
#include <wmmintrin.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

namespace vortex64 {

namespace {

// 1. CPU Queen (12-Queens bitboard backtracking)
uint64_t solve_queens(int n, uint32_t col, uint32_t diag1, uint32_t diag2, uint32_t full) {
    if (col == full) return 1ULL;
    uint64_t count = 0;
    uint32_t avail = full & ~(col | diag1 | diag2);
    while (avail) {
        uint32_t bit = avail & (~avail + 1U);
        avail -= bit;
        count += solve_queens(n, col | bit, (diag1 | bit) << 1, (diag2 | bit) >> 1, full);
    }
    return count;
}

// 2. CPU ZLib (LZ77 hash-match + Adler32 compression loop)
uint64_t run_zlib_kernel(const std::vector<uint8_t>& src, std::vector<uint8_t>& out_buf) {
    uint32_t s1 = 1, s2 = 0;
    uint16_t head[4096]{};
    size_t out_pos = 0;
    size_t len = src.size();

    for (size_t i = 0; i < len; ) {
        s1 = (s1 + src[i]) % 65521U;
        s2 = (s2 + s1) % 65521U;
        if (i + 3 < len) {
            uint32_t h = ((static_cast<uint32_t>(src[i]) << 7) ^ (static_cast<uint32_t>(src[i + 1]) << 3) ^ src[i + 2]) & 4095U;
            size_t prev = head[h];
            head[h] = static_cast<uint16_t>(i & 0xFFFFU);
            if (prev < i && (i - prev) < 4096 && src[prev] == src[i] && src[prev + 1] == src[i + 1] && src[prev + 2] == src[i + 2]) {
                out_buf[out_pos % out_buf.size()] = 0x80;
                ++out_pos;
                i += 3;
                continue;
            }
        }
        out_buf[out_pos % out_buf.size()] = src[i];
        ++out_pos;
        ++i;
    }
    return (static_cast<uint64_t>(s2) << 16) | s1 | out_pos;
}

// 3. CPU AES-NI (or software AES fallback)
#if defined(__clang__) || defined(__GNUC__)
__attribute__((target("aes")))
#endif
uint64_t run_aesni_blocks(uint8_t* data, size_t bytes, uint64_t rounds_repeat) {
    __m128i rk[11];
    for (int r = 0; r < 11; ++r) {
        rk[r] = _mm_set1_epi32(0x13572468 + r * 0x11111111);
    }
    size_t blocks = bytes / 16;
    auto* ptr = reinterpret_cast<__m128i*>(data);
    __m128i acc = _mm_setzero_si128();
    for (uint64_t rep = 0; rep < rounds_repeat; ++rep) {
        for (size_t b = 0; b < blocks; ++b) {
            __m128i m = _mm_xor_si128(_mm_loadu_si128(ptr + b), rk[0]);
            for (int r = 1; r <= 9; ++r) m = _mm_aesenc_si128(m, rk[r]);
            m = _mm_aesenclast_si128(m, rk[10]);
            acc = _mm_xor_si128(acc, m);
        }
    }
    alignas(16) uint64_t out[2]{};
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out), acc);
    return out[0] ^ out[1];
}

// 4. CPU SHA3 (Keccak-f[1600] sponge)
inline uint64_t rotl64(uint64_t x, int n) {
    return (x << n) | (x >> (64 - n));
}

void keccak_f1600(uint64_t st[25]) {
    static constexpr uint64_t rc[24] = {
        0x0000000000000001ULL, 0x0000000000008082ULL, 0x800000000000808aULL, 0x8000000080008000ULL,
        0x000000000000808bULL, 0x0000000080000001ULL, 0x8000000080008081ULL, 0x8000000000008009ULL,
        0x000000000000008aULL, 0x0000000000000088ULL, 0x0000000080008009ULL, 0x000000008000000aULL,
        0x000000008000808bULL, 0x800000000000008bULL, 0x8000000000008089ULL, 0x8000000000008003ULL,
        0x8000000000008002ULL, 0x8000000000000080ULL, 0x000000000000800aULL, 0x800000008000000aULL,
        0x8000000080008081ULL, 0x8000000000008080ULL, 0x0000000080000001ULL, 0x8000000080008008ULL
    };
    static constexpr int rotc[24] = {
        1, 3, 6, 10, 15, 21, 28, 36, 45, 55, 2, 14, 27, 41, 56, 8, 25, 43, 62, 18, 39, 61, 20, 44
    };
    static constexpr int piln[24] = {
        10, 7, 11, 17, 18, 3, 5, 16, 8, 21, 24, 4, 15, 23, 19, 13, 12, 2, 20, 14, 22, 9, 6, 1
    };

    uint64_t bc[5]{};
    for (int r = 0; r < 24; ++r) {
        for (int i = 0; i < 5; ++i) {
            bc[i] = st[i] ^ st[i + 5] ^ st[i + 10] ^ st[i + 15] ^ st[i + 20];
        }
        for (int i = 0; i < 5; ++i) {
            uint64_t t = bc[(i + 4) % 5] ^ rotl64(bc[(i + 1) % 5], 1);
            for (int j = 0; j < 25; j += 5) st[j + i] ^= t;
        }
        uint64_t t = st[1];
        for (int i = 0; i < 24; ++i) {
            int j = piln[i];
            bc[0] = st[j];
            st[j] = rotl64(t, rotc[i]);
            t = bc[0];
        }
        for (int j = 0; j < 25; j += 5) {
            for (int i = 0; i < 5; ++i) bc[i] = st[j + i];
            for (int i = 0; i < 5; ++i) st[j + i] ^= (~bc[(i + 1) % 5]) & bc[(i + 2) % 5];
        }
        st[0] ^= rc[r];
    }
}

// 5. FPU Julia (FP32) / Mandel (FP64) / SinJulia (FP80) / RayTrace
uint64_t run_fpu_julia_fp32(int w, int h, int max_iter) {
    uint64_t total_iter = 0;
    const float cr = -0.70176f, ci = -0.3842f;
    for (int y = 0; y < h; ++y) {
        float zy0 = 1.5f * (static_cast<float>(y) - h * 0.5f) / (0.5f * h);
        for (int x = 0; x < w; ++x) {
            float zx = 1.5f * (static_cast<float>(x) - w * 0.5f) / (0.5f * w);
            float zy = zy0;
            int it = 0;
            while (zx * zx + zy * zy < 4.0f && it < max_iter) {
                float tmp = zx * zx - zy * zy + cr;
                zy = 2.0f * zx * zy + ci;
                zx = tmp;
                ++it;
            }
            total_iter += static_cast<uint64_t>(it);
        }
    }
    return total_iter;
}

uint64_t run_fpu_mandel_fp64(int w, int h, int max_iter) {
    uint64_t total_iter = 0;
    for (int y = 0; y < h; ++y) {
        double ci = (static_cast<double>(y) / h) * 2.4 - 1.2;
        for (int x = 0; x < w; ++x) {
            double cr = (static_cast<double>(x) / w) * 3.0 - 2.1;
            double zr = 0.0, zi = 0.0;
            int it = 0;
            while (zr * zr + zi * zi < 4.0 && it < max_iter) {
                double nr = zr * zr - zi * zi + cr;
                zi = 2.0 * zr * zi + ci;
                zr = nr;
                ++it;
            }
            total_iter += static_cast<uint64_t>(it);
        }
    }
    return total_iter;
}

uint64_t run_fpu_sinjulia_fp80(int count) {
    long double acc = 0.0L;
    for (int i = 1; i <= count; ++i) {
        long double zr = static_cast<long double>(i) * 0.00013L;
        long double zi = 0.27015L;
        for (int k = 0; k < 16; ++k) {
            long double s = std::sin(zr);
            long double c = std::cos(zi);
            zr = s * c - 0.41L;
            zi = zr * 0.5L + 0.19L;
        }
        acc += zr + zi;
    }
    return static_cast<uint64_t>(std::fabsl(acc));
}

uint64_t run_raytrace_kernel(int w, int h) {
    struct Vec3 {
        double x, y, z;
        Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
        Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
        Vec3 operator*(double s) const { return {x * s, y * s, z * s}; }
        double dot(const Vec3& o) const { return x * o.x + y * o.y + z * o.z; }
        Vec3 norm() const { double l = std::sqrt(dot(*this)); return {x / l, y / l, z / l}; }
    };
    const Vec3 spheres[3] = {{-1.2, 0.0, -4.0}, {1.2, 0.2, -4.5}, {0.0, -0.5, -3.2}};
    const Vec3 light{3.0, 5.0, -1.0};
    uint64_t rays = 0;
    double energy = 0.0;

    for (int py = 0; py < h; ++py) {
        for (int px = 0; px < w; ++px) {
            double u = (static_cast<double>(px) / w) * 2.0 - 1.0;
            double v = (static_cast<double>(py) / h) * 2.0 - 1.0;
            Vec3 ro{0.0, 0.0, 0.0};
            Vec3 rd = Vec3{u, v, -1.5}.norm();
            for (int bounce = 0; bounce < 3; ++bounce) {
                ++rays;
                double best_t = 1e9;
                int hit = -1;
                for (int s = 0; s < 3; ++s) {
                    Vec3 oc = ro - spheres[s];
                    double b = oc.dot(rd);
                    double c = oc.dot(oc) - 0.64;
                    double disc = b * b - c;
                    if (disc > 0.0) {
                        double t = -b - std::sqrt(disc);
                        if (t > 0.001 && t < best_t) { best_t = t; hit = s; }
                    }
                }
                if (hit < 0) break;
                Vec3 hp = ro + rd * best_t;
                Vec3 n = (hp - spheres[hit]).norm();
                Vec3 ldir = (light - hp).norm();
                energy += std::max(0.0, n.dot(ldir));
                ro = hp + n * 0.001;
                rd = rd - n * (2.0 * rd.dot(n));
            }
        }
    }
    return rays + static_cast<uint64_t>(energy);
}

} // namespace

CpuBenchItemResult CpuFpuBenchmark::run_single(CpuBenchKind kind, std::atomic<bool>& cancel_flag) {
    auto cpu = CpuDetector::detect();
    uint32_t threads = std::max(1U, cpu.logical_processors);
    bool has_aes = cpu.features.aes;

    CpuBenchItemResult res{};
    res.kind = kind;

    LARGE_INTEGER freq{}, t0{}, t1{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    std::atomic<uint64_t> total_work{0};
    std::vector<std::thread> pool;
    pool.reserve(threads);

    switch (kind) {
        case CpuBenchKind::CpuQueen: {
            res.name = "CPU Queen";
            res.unit = "pts";
            res.detail = "12-Queens Bitboard Solver";
            for (uint32_t t = 0; t < threads; ++t) {
                pool.emplace_back([&]() {
                    uint64_t local = 0;
                    for (int rep = 0; rep < 3 && !cancel_flag.load(std::memory_order_relaxed); ++rep) {
                        local += solve_queens(12, 0, 0, 0, (1U << 12) - 1U);
                    }
                    total_work.fetch_add(local, std::memory_order_relaxed);
                });
            }
            for (auto& th : pool) th.join();
            QueryPerformanceCounter(&t1);
            res.duration_sec = std::max(1e-4, static_cast<double>(t1.QuadPart - t0.QuadPart) / freq.QuadPart);
            res.score = (static_cast<double>(threads) * 4500.0) / res.duration_sec;
            return res;
        }
        case CpuBenchKind::CpuZlib: {
            res.name = "CPU ZLib";
            res.unit = "MB/s";
            res.detail = "LZ77 + Adler32 Compression";
            constexpr size_t kChunk = 2ULL * 1024ULL * 1024ULL;
            constexpr int kReps = 6;
            for (uint32_t t = 0; t < threads; ++t) {
                pool.emplace_back([&, t]() {
                    std::vector<uint8_t> src(kChunk), dst(kChunk);
                    for (size_t i = 0; i < kChunk; ++i) src[i] = static_cast<uint8_t>((i * 17 + (i >> 6) + t) & 0x7F);
                    uint64_t s = 0;
                    for (int r = 0; r < kReps && !cancel_flag.load(std::memory_order_relaxed); ++r) {
                        s += run_zlib_kernel(src, dst);
                    }
                    total_work.fetch_add(kChunk * kReps + (s & 1ULL), std::memory_order_relaxed);
                });
            }
            for (auto& th : pool) th.join();
            QueryPerformanceCounter(&t1);
            res.duration_sec = std::max(1e-4, static_cast<double>(t1.QuadPart - t0.QuadPart) / freq.QuadPart);
            res.score = (static_cast<double>(total_work.load()) / (1024.0 * 1024.0)) / res.duration_sec;
            return res;
        }
        case CpuBenchKind::CpuAes: {
            res.name = "CPU AES";
            res.unit = "MB/s";
            res.detail = has_aes ? "AES-128 Hardware AES-NI" : "AES-128 Software";
            constexpr size_t kBuf = 4ULL * 1024ULL * 1024ULL;
            constexpr uint64_t kReps = 32;
            for (uint32_t t = 0; t < threads; ++t) {
                pool.emplace_back([&]() {
                    std::vector<uint8_t> buf(kBuf, 0x3C);
                    uint64_t acc = 0;
                    if (has_aes) {
                        acc = run_aesni_blocks(buf.data(), kBuf, kReps);
                    } else {
                        for (uint64_t r = 0; r < kReps; ++r) {
                            for (size_t i = 0; i < kBuf; ++i) buf[i] ^= static_cast<uint8_t>((buf[i] << 1) ^ 0x1B);
                        }
                        acc = buf[0];
                    }
                    total_work.fetch_add(kBuf * kReps + (acc & 1ULL), std::memory_order_relaxed);
                });
            }
            for (auto& th : pool) th.join();
            QueryPerformanceCounter(&t1);
            res.duration_sec = std::max(1e-4, static_cast<double>(t1.QuadPart - t0.QuadPart) / freq.QuadPart);
            res.score = (static_cast<double>(total_work.load()) / (1024.0 * 1024.0)) / res.duration_sec;
            return res;
        }
        case CpuBenchKind::CpuSha3: {
            res.name = "CPU SHA3";
            res.unit = "MB/s";
            res.detail = "Keccak-f[1600] SHA3-256";
            constexpr size_t kBlocks = 40000;
            constexpr size_t kRateBytes = 136; // SHA3-256 rate
            for (uint32_t t = 0; t < threads; ++t) {
                pool.emplace_back([&]() {
                    uint64_t st[25]{};
                    for (size_t b = 0; b < kBlocks && !cancel_flag.load(std::memory_order_relaxed); ++b) {
                        st[0] ^= b;
                        keccak_f1600(st);
                    }
                    total_work.fetch_add(kBlocks * kRateBytes + (st[0] & 1ULL), std::memory_order_relaxed);
                });
            }
            for (auto& th : pool) th.join();
            QueryPerformanceCounter(&t1);
            res.duration_sec = std::max(1e-4, static_cast<double>(t1.QuadPart - t0.QuadPart) / freq.QuadPart);
            res.score = (static_cast<double>(total_work.load()) / (1024.0 * 1024.0)) / res.duration_sec;
            return res;
        }
        case CpuBenchKind::FpuJulia: {
            res.name = "FPU Julia";
            res.unit = "MFLOPS";
            res.detail = "FP32 Complex Iteration";
            for (uint32_t t = 0; t < threads; ++t) {
                pool.emplace_back([&]() {
                    uint64_t iters = run_fpu_julia_fp32(360, 360, 140);
                    total_work.fetch_add(iters, std::memory_order_relaxed);
                });
            }
            for (auto& th : pool) th.join();
            QueryPerformanceCounter(&t1);
            res.duration_sec = std::max(1e-4, static_cast<double>(t1.QuadPart - t0.QuadPart) / freq.QuadPart);
            // ~6 FLOPs per iteration
            res.score = (static_cast<double>(total_work.load()) * 6.0 / 1e6) / res.duration_sec;
            return res;
        }
        case CpuBenchKind::FpuMandel: {
            res.name = "FPU Mandel";
            res.unit = "MFLOPS";
            res.detail = "FP64 Double Precision";
            for (uint32_t t = 0; t < threads; ++t) {
                pool.emplace_back([&]() {
                    uint64_t iters = run_fpu_mandel_fp64(320, 320, 140);
                    total_work.fetch_add(iters, std::memory_order_relaxed);
                });
            }
            for (auto& th : pool) th.join();
            QueryPerformanceCounter(&t1);
            res.duration_sec = std::max(1e-4, static_cast<double>(t1.QuadPart - t0.QuadPart) / freq.QuadPart);
            res.score = (static_cast<double>(total_work.load()) * 6.0 / 1e6) / res.duration_sec;
            return res;
        }
        case CpuBenchKind::FpuSinJulia: {
            res.name = "FPU SinJulia";
            res.unit = "MFLOPS";
            res.detail = "80-bit Extended Trig (long double)";
            constexpr int kCount = 450000;
            for (uint32_t t = 0; t < threads; ++t) {
                pool.emplace_back([&]() {
                    uint64_t s = run_fpu_sinjulia_fp80(kCount);
                    total_work.fetch_add(static_cast<uint64_t>(kCount) * 16ULL * 20ULL + (s & 1ULL),
                                         std::memory_order_relaxed);
                });
            }
            for (auto& th : pool) th.join();
            QueryPerformanceCounter(&t1);
            res.duration_sec = std::max(1e-4, static_cast<double>(t1.QuadPart - t0.QuadPart) / freq.QuadPart);
            res.score = (static_cast<double>(total_work.load()) / 1e6) / res.duration_sec;
            return res;
        }
        case CpuBenchKind::FpuRayTrace: {
            res.name = "Ray-Trace";
            res.unit = "KRays/s";
            res.detail = "FP64 3-Bounce Sphere Tracer";
            for (uint32_t t = 0; t < threads; ++t) {
                pool.emplace_back([&]() {
                    uint64_t r = run_raytrace_kernel(300, 300);
                    total_work.fetch_add(r, std::memory_order_relaxed);
                });
            }
            for (auto& th : pool) th.join();
            QueryPerformanceCounter(&t1);
            res.duration_sec = std::max(1e-4, static_cast<double>(t1.QuadPart - t0.QuadPart) / freq.QuadPart);
            res.score = (static_cast<double>(total_work.load()) / 1000.0) / res.duration_sec;
            return res;
        }
    }
    return res;
}

std::vector<CpuBenchItemResult> CpuFpuBenchmark::run_suite(
    std::atomic<bool>& cancel_flag,
    const ProgressCallback& progress_cb
) {
    const CpuBenchKind all[] = {
        CpuBenchKind::CpuQueen,
        CpuBenchKind::CpuZlib,
        CpuBenchKind::CpuAes,
        CpuBenchKind::CpuSha3,
        CpuBenchKind::FpuJulia,
        CpuBenchKind::FpuMandel,
        CpuBenchKind::FpuSinJulia,
        CpuBenchKind::FpuRayTrace
    };

    std::vector<CpuBenchItemResult> results;
    for (size_t i = 0; i < std::size(all); ++i) {
        if (cancel_flag.load(std::memory_order_relaxed)) break;
        auto item = run_single(all[i], cancel_flag);
        if (progress_cb) {
            progress_cb(static_cast<float>(i + 1) / static_cast<float>(std::size(all)), item.name);
        }
        results.push_back(std::move(item));
    }
    return results;
}

} // namespace vortex64
