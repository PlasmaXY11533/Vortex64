#include "vortex64/mem_cache_bench.hpp"
#include "vortex64/cpu_detect.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#include <cstdlib>
#endif
#include <immintrin.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <numeric>
#include <random>
#include <thread>
#include <vector>

namespace vortex64 {

namespace {

void* v64_alloc_rw(size_t bytes) {
#ifdef _WIN32
    return VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#else
    void* p = nullptr;
    if (posix_memalign(&p, 64, std::max<size_t>(64, bytes)) != 0) return nullptr;
    return p;
#endif
}

void v64_free_rw(void* p) {
    if (!p) return;
#ifdef _WIN32
    VirtualFree(p, 0, MEM_RELEASE);
#else
    std::free(p);
#endif
}

void v64_pin_thread(uint32_t t) {
#ifdef _WIN32
    SetThreadAffinityMask(GetCurrentThread(), (t < 64) ? (DWORD_PTR(1) << t) : DWORD_PTR(0));
#else
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(t % CPU_SETSIZE, &cpuset);
    pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
#endif
}

inline void v64_cpu_relax() {
#ifdef _WIN32
    YieldProcessor();
#else
    __builtin_ia32_pause();
#endif
}

#if defined(__clang__) || defined(__GNUC__)
#define V64_TARGET_AVX2 __attribute__((target("avx2")))
#define V64_TARGET_AVX512 __attribute__((target("avx512f")))
#else
#define V64_TARGET_AVX2
#define V64_TARGET_AVX512
#endif

V64_TARGET_AVX2
uint64_t read_loop_avx2(const uint8_t* buf, size_t bytes, uint64_t iters) {
    __m256i acc0 = _mm256_setzero_si256();
    __m256i acc1 = _mm256_setzero_si256();
    size_t vecs = bytes / 64;
    const auto* ptr = reinterpret_cast<const __m256i*>(buf);
    for (uint64_t it = 0; it < iters; ++it) {
        for (size_t i = 0; i < vecs; ++i) {
            acc0 = _mm256_xor_si256(acc0, _mm256_load_si256(ptr + i * 2));
            acc1 = _mm256_xor_si256(acc1, _mm256_load_si256(ptr + i * 2 + 1));
        }
    }
    acc0 = _mm256_xor_si256(acc0, acc1);
    alignas(32) uint64_t tmp[4]{};
    _mm256_store_si256(reinterpret_cast<__m256i*>(tmp), acc0);
    return tmp[0] ^ tmp[1] ^ tmp[2] ^ tmp[3];
}

V64_TARGET_AVX2
void write_loop_avx2(uint8_t* buf, size_t bytes, uint64_t iters, bool streaming) {
    __m256i v0 = _mm256_set1_epi64x(0x123456789ABCDEF0LL);
    size_t vecs = bytes / 64;
    auto* ptr = reinterpret_cast<__m256i*>(buf);
    if (streaming) {
        for (uint64_t it = 0; it < iters; ++it) {
            for (size_t i = 0; i < vecs; ++i) {
                _mm256_stream_si256(ptr + i * 2, v0);
                _mm256_stream_si256(ptr + i * 2 + 1, v0);
            }
        }
        _mm_sfence();
    } else {
        for (uint64_t it = 0; it < iters; ++it) {
            for (size_t i = 0; i < vecs; ++i) {
                _mm256_store_si256(ptr + i * 2, v0);
                _mm256_store_si256(ptr + i * 2 + 1, v0);
            }
        }
    }
}

V64_TARGET_AVX2
void copy_loop_avx2(uint8_t* dst, const uint8_t* src, size_t bytes, uint64_t iters, bool streaming) {
    size_t vecs = bytes / 64;
    const auto* sp = reinterpret_cast<const __m256i*>(src);
    auto* dp = reinterpret_cast<__m256i*>(dst);
    if (streaming) {
        for (uint64_t it = 0; it < iters; ++it) {
            for (size_t i = 0; i < vecs; ++i) {
                __m256i a = _mm256_load_si256(sp + i * 2);
                __m256i b = _mm256_load_si256(sp + i * 2 + 1);
                _mm256_stream_si256(dp + i * 2, a);
                _mm256_stream_si256(dp + i * 2 + 1, b);
            }
        }
        _mm_sfence();
    } else {
        for (uint64_t it = 0; it < iters; ++it) {
            for (size_t i = 0; i < vecs; ++i) {
                __m256i a = _mm256_load_si256(sp + i * 2);
                __m256i b = _mm256_load_si256(sp + i * 2 + 1);
                _mm256_store_si256(dp + i * 2, a);
                _mm256_store_si256(dp + i * 2 + 1, b);
            }
        }
    }
}

uint64_t read_loop_sse2(const uint8_t* buf, size_t bytes, uint64_t iters) {
    __m128i acc0 = _mm_setzero_si128();
    size_t vecs = bytes / 16;
    const auto* ptr = reinterpret_cast<const __m128i*>(buf);
    for (uint64_t it = 0; it < iters; ++it) {
        for (size_t i = 0; i < vecs; ++i) {
            acc0 = _mm_xor_si128(acc0, _mm_load_si128(ptr + i));
        }
    }
    alignas(16) uint64_t tmp[2]{};
    _mm_store_si128(reinterpret_cast<__m128i*>(tmp), acc0);
    return tmp[0] ^ tmp[1];
}

void write_loop_sse2(uint8_t* buf, size_t bytes, uint64_t iters) {
    __m128i v0 = _mm_set1_epi64x(0x123456789ABCDEF0LL);
    size_t vecs = bytes / 16;
    auto* ptr = reinterpret_cast<__m128i*>(buf);
    for (uint64_t it = 0; it < iters; ++it) {
        for (size_t i = 0; i < vecs; ++i) {
            _mm_store_si128(ptr + i, v0);
        }
    }
}

void copy_loop_sse2(uint8_t* dst, const uint8_t* src, size_t bytes, uint64_t iters) {
    size_t vecs = bytes / 16;
    const auto* sp = reinterpret_cast<const __m128i*>(src);
    auto* dp = reinterpret_cast<__m128i*>(dst);
    for (uint64_t it = 0; it < iters; ++it) {
        for (size_t i = 0; i < vecs; ++i) {
            _mm_store_si128(dp + i, _mm_load_si128(sp + i));
        }
    }
}

// Randomized Sattolo cyclic pointer-chasing across 64-byte strides to defeat HW prefetchers
double measure_pointer_chase_ns(size_t working_set_bytes, uint64_t steps) {
    constexpr size_t kStride = 64;
    size_t nodes = std::max<size_t>(16, working_set_bytes / kStride);
    void* raw = v64_alloc_rw(nodes * kStride);
    if (!raw) return 0.0;

    auto* base = static_cast<uint8_t*>(raw);
    std::vector<size_t> perm(nodes);
    std::iota(perm.begin(), perm.end(), 0);
    std::mt19937_64 rng(0x563634ULL ^ working_set_bytes);
    // Sattolo's algorithm -> guaranteed single full Hamiltonian cycle
    for (size_t i = nodes - 1; i > 0; --i) {
        std::uniform_int_distribution<size_t> dist(0, i - 1);
        std::swap(perm[i], perm[dist(rng)]);
    }

    for (size_t i = 0; i < nodes; ++i) {
        size_t next_idx = perm[i];
        void* next_ptr = base + next_idx * kStride;
        std::memcpy(base + i * kStride, &next_ptr, sizeof(void*));
    }

    volatile void* cur = base;
    // Warm-up
    for (size_t w = 0; w < std::min<size_t>(nodes * 2, 10000); ++w) {
        cur = *reinterpret_cast<void* const volatile*>(cur);
    }

    auto t0 = std::chrono::steady_clock::now();
    std::atomic_signal_fence(std::memory_order_seq_cst);

    void* p = const_cast<void*>(cur);
    for (uint64_t s = 0; s < steps; ++s) {
        p = *reinterpret_cast<void**>(p);
    }

#if defined(__clang__) || defined(__GNUC__)
    asm volatile("" : "+r"(p) : : "memory");
#endif
    cur = p;
    std::atomic_signal_fence(std::memory_order_seq_cst);
    auto t1 = std::chrono::steady_clock::now();

    v64_free_rw(raw);
    double secs = std::chrono::duration<double>(t1 - t0).count();
    return (secs > 0.0) ? ((secs * 1e9) / static_cast<double>(steps)) : 0.0;
}

double run_bandwidth_tier(
    uint32_t threads,
    size_t per_thread_bytes,
    uint64_t iters,
    int op, // 0=read, 1=write, 2=copy
    bool use_avx2,
    bool streaming_ram
) {
    struct ThreadBuf {
        uint8_t* a = nullptr;
        uint8_t* b = nullptr;
    };
    std::vector<ThreadBuf> bufs(threads);
    for (uint32_t t = 0; t < threads; ++t) {
        bufs[t].a = static_cast<uint8_t*>(v64_alloc_rw(per_thread_bytes));
        if (op == 2) {
            bufs[t].b = static_cast<uint8_t*>(v64_alloc_rw(per_thread_bytes));
        }
        if (bufs[t].a) std::memset(bufs[t].a, 0x5A, per_thread_bytes);
        if (bufs[t].b) std::memset(bufs[t].b, 0xA5, per_thread_bytes);
    }

    std::atomic<uint32_t> ready{0};
    std::atomic<bool> go{false};
    std::atomic<uint64_t> sink{0};

    std::vector<std::thread> pool;
    pool.reserve(threads);
    for (uint32_t t = 0; t < threads; ++t) {
        pool.emplace_back([&, t]() {
            v64_pin_thread(t);
            ready.fetch_add(1, std::memory_order_release);
            while (!go.load(std::memory_order_acquire)) {
                v64_cpu_relax();
            }
            if (op == 0) {
                uint64_t r = use_avx2
                    ? read_loop_avx2(bufs[t].a, per_thread_bytes, iters)
                    : read_loop_sse2(bufs[t].a, per_thread_bytes, iters);
                sink.fetch_add(r, std::memory_order_relaxed);
            } else if (op == 1) {
                if (use_avx2) write_loop_avx2(bufs[t].a, per_thread_bytes, iters, streaming_ram);
                else write_loop_sse2(bufs[t].a, per_thread_bytes, iters);
            } else {
                if (use_avx2) copy_loop_avx2(bufs[t].b, bufs[t].a, per_thread_bytes, iters, streaming_ram);
                else copy_loop_sse2(bufs[t].b, bufs[t].a, per_thread_bytes, iters);
            }
        });
    }

    while (ready.load(std::memory_order_acquire) < threads) {
        std::this_thread::yield();
    }

    auto t0 = std::chrono::steady_clock::now();
    go.store(true, std::memory_order_release);

    for (auto& th : pool) th.join();
    auto t1 = std::chrono::steady_clock::now();

    for (auto& tb : bufs) {
        if (tb.a) v64_free_rw(tb.a);
        if (tb.b) v64_free_rw(tb.b);
    }

    double secs = std::max(1e-6, std::chrono::duration<double>(t1 - t0).count());
    double total_mb = (static_cast<double>(threads) * static_cast<double>(per_thread_bytes) * static_cast<double>(iters))
                    / (1024.0 * 1024.0);
    if (op == 2) total_mb *= 1.0; // copy measured as logical payload MB/s (AIDA64 convention)
    return total_mb / secs;
}

} // namespace

CacheMemoryBenchResult CacheMemoryBenchmark::run(
    std::atomic<bool>& cancel_flag,
    const ProgressCallback& progress_cb
) {
    CacheMemoryBenchResult res;
    auto cpu = CpuDetector::detect();
    bool use_avx2 = cpu.features.avx2;
    res.simd_path = cpu.features.avx512f ? "AVX-512 / AVX2" : (use_avx2 ? "AVX2" : "SSE2");
    res.threads_used = std::max(1U, cpu.logical_processors);

    struct TierSpec {
        const char* name;
        size_t per_thread_bytes;
        uint64_t bw_iters;
        size_t chase_bytes;
        uint64_t chase_steps;
        bool streaming;
    };

    uint32_t t = res.threads_used;
    const TierSpec specs[] = {
        {"L1 Cache",     16ULL * 1024ULL,  30000ULL, 16ULL * 1024ULL,        6'000'000ULL, false},
        {"L2 Cache",     128ULL * 1024ULL,  4000ULL, 128ULL * 1024ULL,       4'000'000ULL, false},
        {"L3 Cache",     std::max<size_t>(256ULL * 1024ULL, (4ULL * 1024ULL * 1024ULL) / t) & ~63ULL,
                                            400ULL,  4ULL * 1024ULL * 1024ULL, 1'500'000ULL, false},
        {"Memory (RAM)", std::max<size_t>(4ULL * 1024ULL * 1024ULL, (128ULL * 1024ULL * 1024ULL) / t) & ~63ULL,
                                             16ULL,  128ULL * 1024ULL * 1024ULL, 1'000'000ULL, true}
    };

    for (size_t i = 0; i < std::size(specs); ++i) {
        if (cancel_flag.load(std::memory_order_relaxed)) {
            return res;
        }
        const auto& sp = specs[i];
        float base_p = static_cast<float>(i) / 4.0f;

        CacheMemoryTierResult tier;
        tier.tier_name = sp.name;

        if (progress_cb) progress_cb(base_p + 0.05f, std::string(sp.name) + " - Read");
        tier.read_mb_s = run_bandwidth_tier(t, sp.per_thread_bytes, sp.bw_iters, 0, use_avx2, sp.streaming);

        if (cancel_flag.load(std::memory_order_relaxed)) return res;
        if (progress_cb) progress_cb(base_p + 0.11f, std::string(sp.name) + " - Write");
        tier.write_mb_s = run_bandwidth_tier(t, sp.per_thread_bytes, sp.bw_iters, 1, use_avx2, sp.streaming);

        if (cancel_flag.load(std::memory_order_relaxed)) return res;
        if (progress_cb) progress_cb(base_p + 0.17f, std::string(sp.name) + " - Copy");
        tier.copy_mb_s = run_bandwidth_tier(t, sp.per_thread_bytes, sp.bw_iters, 2, use_avx2, sp.streaming);

        if (cancel_flag.load(std::memory_order_relaxed)) return res;
        if (progress_cb) progress_cb(base_p + 0.22f, std::string(sp.name) + " - Latency");
        tier.latency_ns = measure_pointer_chase_ns(sp.chase_bytes, sp.chase_steps);

        res.tiers.push_back(std::move(tier));
    }

    if (progress_cb) progress_cb(1.0f, "Completed");
    res.completed = true;
    return res;
}

} // namespace vortex64
