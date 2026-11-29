#include "vortex64/stability_test.hpp"
#include "vortex64/cpu_detect.hpp"

#ifdef _WIN32
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif
#include <immintrin.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <vector>

namespace vortex64 {

namespace {

#if defined(__clang__) || defined(__GNUC__)
__attribute__((target("avx2,fma")))
#endif
void fpu_avx2_stress_chunk(uint64_t& sink) {
    __m256d a = _mm256_set_pd(1.0001, 1.0002, 1.0003, 1.0004);
    __m256d b = _mm256_set_pd(0.9999, 0.9998, 0.9997, 0.9996);
    __m256d c = _mm256_set1_pd(0.5);
    for (int i = 0; i < 4096; ++i) {
        a = _mm256_fmadd_pd(a, b, c);
        b = _mm256_fmadd_pd(b, a, c);
        a = _mm256_mul_pd(a, _mm256_set1_pd(0.5));
        b = _mm256_mul_pd(b, _mm256_set1_pd(0.5));
    }
    alignas(32) double out[4]{};
    _mm256_store_pd(out, _mm256_add_pd(a, b));
    sink += static_cast<uint64_t>(out[0]);
}

#ifdef _WIN32
const char* kGpuStressHlsl = R"HLSL(
RWStructuredBuffer<float4> Buf : register(u0);
[numthreads(256, 1, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    float4 x = float4(1.01f, 1.02f, 1.03f, 1.04f) + dtid.x * 0.00001f;
    float4 y = float4(0.99f, 0.98f, 0.97f, 0.96f);
    for (int i = 0; i < 256; ++i) {
        x = mad(x, y, float4(0.25f, 0.25f, 0.25f, 0.25f));
        y = mad(y, x, float4(0.25f, 0.25f, 0.25f, 0.25f));
    }
    Buf[dtid.x] = x + y;
}
)HLSL";
#endif

} // namespace

StabilityStressEngine::~StabilityStressEngine() {
    stop();
}

double StabilityStressEngine::elapsed_seconds() const {
    if (!running_.load()) return 0.0;
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time_).count();
}

void StabilityStressEngine::start(const StabilityTestOptions& opts) {
    stop();
    opts_ = opts;
    ops_counter_.store(0);
    start_time_ = std::chrono::steady_clock::now();
    running_.store(true);

    auto cpu = CpuDetector::detect();
    uint32_t threads = std::max(1U, cpu.logical_processors);
    bool has_avx2_fma = cpu.features.avx2 && cpu.features.fma3;

    // 1. CPU / FPU / Cache / Memory workers across all logical threads
    if (opts.stress_cpu || opts.stress_fpu || opts.stress_cache || opts.stress_memory) {
        for (uint32_t t = 0; t < threads; ++t) {
            workers_.emplace_back([this, t, has_avx2_fma]() {
                std::vector<uint8_t> cache_buf(opts_.stress_cache ? (256U * 1024U) : 64U, 0x5A);
                std::vector<uint8_t> mem_buf(opts_.stress_memory ? (16ULL * 1024ULL * 1024ULL) : 64ULL, 0xA5);
                uint64_t acc = 0x123456789ABCDEF0ULL + t;
                size_t mem_off = 0;

                while (running_.load(std::memory_order_relaxed)) {
                    if (opts_.stress_cpu) {
                        for (int i = 0; i < 50000; ++i) {
                            acc = (acc * 6364136223846793005ULL + 1442695040888963407ULL) ^ (acc >> 17);
                        }
                    }
                    if (opts_.stress_fpu) {
                        if (has_avx2_fma) {
                            fpu_avx2_stress_chunk(acc);
                        } else {
                            volatile double x = 1.0001, y = 0.9999;
                            for (int i = 0; i < 8000; ++i) {
                                x = x * y + 0.5;
                                y = y * x + 0.5;
                                x *= 0.5;
                                y *= 0.5;
                            }
                            acc += static_cast<uint64_t>(x);
                        }
                    }
                    if (opts_.stress_cache) {
                        for (size_t i = 0; i < cache_buf.size(); i += 64) {
                            cache_buf[i] ^= static_cast<uint8_t>(acc & 0xFF);
                        }
                    }
                    if (opts_.stress_memory) {
                        size_t chunk = std::min<size_t>(1024ULL * 1024ULL, mem_buf.size() - mem_off);
                        std::memset(mem_buf.data() + mem_off, static_cast<int>(acc & 0xFF), chunk);
                        mem_off = (mem_off + chunk) % mem_buf.size();
                    }
                    ops_counter_.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }
    }

    // 2. Disk stress worker (safe temp file)
    if (opts.stress_disk) {
        workers_.emplace_back([this]() {
#ifdef _WIN32
            auto tmp = std::filesystem::temp_directory_path() / L"vortex64_disk_stress.tmp";
            void* buf = VirtualAlloc(nullptr, 1024U * 1024U, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            HANDLE hf = CreateFileW(
                tmp.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_DELETE_ON_CLOSE, nullptr
            );
            if (buf && hf != INVALID_HANDLE_VALUE) {
                std::memset(buf, 0x33, 1024U * 1024U);
                while (running_.load(std::memory_order_relaxed)) {
                    LARGE_INTEGER zero{};
                    SetFilePointerEx(hf, zero, nullptr, FILE_BEGIN);
                    for (int m = 0; m < 16 && running_.load(std::memory_order_relaxed); ++m) {
                        DWORD w = 0;
                        WriteFile(hf, buf, 1024U * 1024U, &w, nullptr);
                    }
                    SetFilePointerEx(hf, zero, nullptr, FILE_BEGIN);
                    for (int m = 0; m < 16 && running_.load(std::memory_order_relaxed); ++m) {
                        DWORD r = 0;
                        ReadFile(hf, buf, 1024U * 1024U, &r, nullptr);
                    }
                    ops_counter_.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf);
            if (buf) VirtualFree(buf, 0, MEM_RELEASE);
#else
            auto tmp = std::filesystem::temp_directory_path() / "vortex64_disk_stress.tmp";
            std::vector<uint8_t> buf(1024U * 1024U, 0x33);
            int fd = open(tmp.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
            if (fd >= 0) {
                while (running_.load(std::memory_order_relaxed)) {
                    lseek(fd, 0, SEEK_SET);
                    for (int m = 0; m < 16 && running_.load(std::memory_order_relaxed); ++m) {
                        (void)write(fd, buf.data(), buf.size());
                    }
                    fsync(fd);
                    lseek(fd, 0, SEEK_SET);
                    for (int m = 0; m < 16 && running_.load(std::memory_order_relaxed); ++m) {
                        (void)read(fd, buf.data(), buf.size());
                    }
                    ops_counter_.fetch_add(1, std::memory_order_relaxed);
                }
                close(fd);
                std::error_code ec;
                std::filesystem::remove(tmp, ec);
            }
#endif
        });
    }

    // 3. GPU stress worker (D3D11 Compute Shader continuous loop on Windows)
    if (opts.stress_gpu) {
        workers_.emplace_back([this]() {
#ifdef _WIN32
            ID3D11Device* dev = nullptr;
            ID3D11DeviceContext* ctx = nullptr;
            D3D_FEATURE_LEVEL fl{};
            if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                         nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx))) {
                return;
            }
            ID3DBlob* blob = nullptr;
            if (SUCCEEDED(D3DCompile(kGpuStressHlsl, std::strlen(kGpuStressHlsl), nullptr, nullptr, nullptr,
                                     "CSMain", "cs_5_0", 0, 0, &blob, nullptr)) && blob) {
                ID3D11ComputeShader* cs = nullptr;
                if (SUCCEEDED(dev->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &cs))) {
                    D3D11_BUFFER_DESC bd{};
                    bd.ByteWidth = 131072 * 16;
                    bd.Usage = D3D11_USAGE_DEFAULT;
                    bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
                    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                    bd.StructureByteStride = 16;
                    ID3D11Buffer* buf = nullptr;
                    ID3D11UnorderedAccessView* uav = nullptr;
                    if (SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &buf)) &&
                        SUCCEEDED(dev->CreateUnorderedAccessView(buf, nullptr, &uav))) {
                        ctx->CSSetShader(cs, nullptr, 0);
                        ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
                        while (running_.load(std::memory_order_relaxed)) {
                            ctx->Dispatch(131072 / 256, 1, 1);
                            ctx->Flush();
                            ops_counter_.fetch_add(1, std::memory_order_relaxed);
                            Sleep(2);
                        }
                    }
                    if (uav) uav->Release();
                    if (buf) buf->Release();
                    cs->Release();
                }
                blob->Release();
            }
            ctx->Release();
            dev->Release();
#endif
        });
    }
}

void StabilityStressEngine::stop() {
    running_.store(false);
    for (auto& th : workers_) {
        if (th.joinable()) th.join();
    }
    workers_.clear();
}

} // namespace vortex64
