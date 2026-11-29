#include "vortex64/gpgpu_bench.hpp"

#ifdef _WIN32
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#define V64_CL_CALL __stdcall
#else
#include <dlfcn.h>
#define V64_CL_CALL
#endif

#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

namespace vortex64 {

namespace {

// Minimal OpenCL 1.2 C-ABI types & constants for dynamic LoadLibraryW(L"OpenCL.dll")
using cl_int = int32_t;
using cl_uint = uint32_t;
using cl_ulong = uint64_t;
using cl_platform_id = void*;
using cl_device_id = void*;
using cl_context = void*;
using cl_command_queue = void*;
using cl_mem = void*;
using cl_program = void*;
using cl_kernel = void*;
using cl_event = void*;
using cl_device_type = cl_ulong;
using cl_mem_flags = cl_ulong;
using cl_bool = cl_uint;

constexpr cl_int CL_SUCCESS_V = 0;
constexpr cl_device_type CL_DEVICE_TYPE_GPU_V = (1ULL << 2);
constexpr cl_uint CL_DEVICE_MAX_COMPUTE_UNITS_V = 0x1002;
constexpr cl_uint CL_DEVICE_GLOBAL_MEM_SIZE_V = 0x101F;
constexpr cl_uint CL_DEVICE_NAME_V = 0x102B;
constexpr cl_uint CL_DEVICE_EXTENSIONS_V = 0x1030;
constexpr cl_mem_flags CL_MEM_READ_WRITE_V = (1ULL << 0);
constexpr cl_bool CL_TRUE_V = 1;

using FnClGetPlatformIDs = cl_int(V64_CL_CALL*)(cl_uint, cl_platform_id*, cl_uint*);
using FnClGetDeviceIDs = cl_int(V64_CL_CALL*)(cl_platform_id, cl_device_type, cl_uint, cl_device_id*, cl_uint*);
using FnClGetDeviceInfo = cl_int(V64_CL_CALL*)(cl_device_id, cl_uint, size_t, void*, size_t*);
using FnClCreateContext = cl_context(V64_CL_CALL*)(const intptr_t*, cl_uint, const cl_device_id*, void*, void*, cl_int*);
using FnClReleaseContext = cl_int(V64_CL_CALL*)(cl_context);
using FnClCreateCommandQueue = cl_command_queue(V64_CL_CALL*)(cl_context, cl_device_id, cl_ulong, cl_int*);
using FnClReleaseCommandQueue = cl_int(V64_CL_CALL*)(cl_command_queue);
using FnClCreateBuffer = cl_mem(V64_CL_CALL*)(cl_context, cl_mem_flags, size_t, void*, cl_int*);
using FnClReleaseMemObject = cl_int(V64_CL_CALL*)(cl_mem);
using FnClEnqueueWriteBuffer = cl_int(V64_CL_CALL*)(cl_command_queue, cl_mem, cl_bool, size_t, size_t, const void*, cl_uint, const cl_event*, cl_event*);
using FnClEnqueueReadBuffer = cl_int(V64_CL_CALL*)(cl_command_queue, cl_mem, cl_bool, size_t, size_t, void*, cl_uint, const cl_event*, cl_event*);
using FnClEnqueueCopyBuffer = cl_int(V64_CL_CALL*)(cl_command_queue, cl_mem, cl_mem, size_t, size_t, size_t, cl_uint, const cl_event*, cl_event*);
using FnClFinish = cl_int(V64_CL_CALL*)(cl_command_queue);
using FnClCreateProgramWithSource = cl_program(V64_CL_CALL*)(cl_context, cl_uint, const char**, const size_t*, cl_int*);
using FnClBuildProgram = cl_int(V64_CL_CALL*)(cl_program, cl_uint, const cl_device_id*, const char*, void*, void*);
using FnClReleaseProgram = cl_int(V64_CL_CALL*)(cl_program);
using FnClCreateKernel = cl_kernel(V64_CL_CALL*)(cl_program, const char*, cl_int*);
using FnClReleaseKernel = cl_int(V64_CL_CALL*)(cl_kernel);
using FnClSetKernelArg = cl_int(V64_CL_CALL*)(cl_kernel, cl_uint, size_t, const void*);
using FnClEnqueueNDRangeKernel = cl_int(V64_CL_CALL*)(cl_command_queue, cl_kernel, cl_uint, const size_t*, const size_t*, const size_t*, cl_uint, const cl_event*, cl_event*);

const char* kOpenClSource = R"CL(
__kernel void bench_fp32(__global float4* out, float4 a, float4 b, uint iters) {
    uint gid = get_global_id(0);
    float4 x = a + (float4)(gid * 0.0001f);
    float4 y = b;
    for (uint i = 0; i < iters; ++i) {
        x = fma(x, y, a);
        y = fma(y, x, b);
        x = fma(x, y, a);
        y = fma(y, x, b);
    }
    out[gid] = x + y;
}
__kernel void bench_int32(__global uint4* out, uint4 a, uint4 b, uint iters) {
    uint gid = get_global_id(0);
    uint4 x = a ^ (uint4)(gid);
    uint4 y = b;
    for (uint i = 0; i < iters; ++i) {
        x = mad24(x, y, a) ^ y;
        y = mad24(y, x, b) ^ x;
        x = mad24(x, y, a) ^ y;
        y = mad24(y, x, b) ^ x;
    }
    out[gid] = x ^ y;
}
)CL";

const char* kOpenClFp64Source = R"CL(
#pragma OPENCL EXTENSION cl_khr_fp64 : enable
__kernel void bench_fp64(__global double2* out, double2 a, double2 b, uint iters) {
    uint gid = get_global_id(0);
    double2 x = a + (double2)(gid * 0.0001);
    double2 y = b;
    for (uint i = 0; i < iters; ++i) {
        x = fma(x, y, a);
        y = fma(y, x, b);
    }
    out[gid] = x + y;
}
)CL";

double elapsed_sec(std::chrono::steady_clock::time_point t0, std::chrono::steady_clock::time_point t1) {
    return std::max(1e-6, std::chrono::duration<double>(t1 - t0).count());
}

bool try_opencl_bench(std::atomic<bool>& cancel_flag, std::vector<GpgpuDeviceResult>& out) {
#ifdef _WIN32
    HMODULE ocl = LoadLibraryW(L"OpenCL.dll");
    auto load_sym = [&](const char* name) -> void* {
        return reinterpret_cast<void*>(GetProcAddress(ocl, name));
    };
    auto close_ocl = [&]() {
        if (ocl) FreeLibrary(ocl);
    };
#else
    void* ocl = dlopen("libOpenCL.so.1", RTLD_LAZY);
    if (!ocl) ocl = dlopen("libOpenCL.so", RTLD_LAZY);
    auto load_sym = [&](const char* name) -> void* {
        return dlsym(ocl, name);
    };
    auto close_ocl = [&]() {
        if (ocl) dlclose(ocl);
    };
#endif
    if (!ocl) return false;

    auto clGetPlatformIDs = reinterpret_cast<FnClGetPlatformIDs>(load_sym("clGetPlatformIDs"));
    auto clGetDeviceIDs = reinterpret_cast<FnClGetDeviceIDs>(load_sym("clGetDeviceIDs"));
    auto clGetDeviceInfo = reinterpret_cast<FnClGetDeviceInfo>(load_sym("clGetDeviceInfo"));
    auto clCreateContext = reinterpret_cast<FnClCreateContext>(load_sym("clCreateContext"));
    auto clReleaseContext = reinterpret_cast<FnClReleaseContext>(load_sym("clReleaseContext"));
    auto clCreateCommandQueue = reinterpret_cast<FnClCreateCommandQueue>(load_sym("clCreateCommandQueue"));
    auto clReleaseCommandQueue = reinterpret_cast<FnClReleaseCommandQueue>(load_sym("clReleaseCommandQueue"));
    auto clCreateBuffer = reinterpret_cast<FnClCreateBuffer>(load_sym("clCreateBuffer"));
    auto clReleaseMemObject = reinterpret_cast<FnClReleaseMemObject>(load_sym("clReleaseMemObject"));
    auto clEnqueueWriteBuffer = reinterpret_cast<FnClEnqueueWriteBuffer>(load_sym("clEnqueueWriteBuffer"));
    auto clEnqueueReadBuffer = reinterpret_cast<FnClEnqueueReadBuffer>(load_sym("clEnqueueReadBuffer"));
    auto clEnqueueCopyBuffer = reinterpret_cast<FnClEnqueueCopyBuffer>(load_sym("clEnqueueCopyBuffer"));
    auto clFinish = reinterpret_cast<FnClFinish>(load_sym("clFinish"));
    auto clCreateProgramWithSource = reinterpret_cast<FnClCreateProgramWithSource>(load_sym("clCreateProgramWithSource"));
    auto clBuildProgram = reinterpret_cast<FnClBuildProgram>(load_sym("clBuildProgram"));
    auto clReleaseProgram = reinterpret_cast<FnClReleaseProgram>(load_sym("clReleaseProgram"));
    auto clCreateKernel = reinterpret_cast<FnClCreateKernel>(load_sym("clCreateKernel"));
    auto clReleaseKernel = reinterpret_cast<FnClReleaseKernel>(load_sym("clReleaseKernel"));
    auto clSetKernelArg = reinterpret_cast<FnClSetKernelArg>(load_sym("clSetKernelArg"));
    auto clEnqueueNDRangeKernel = reinterpret_cast<FnClEnqueueNDRangeKernel>(load_sym("clEnqueueNDRangeKernel"));

    if (!clGetPlatformIDs || !clGetDeviceIDs || !clGetDeviceInfo || !clCreateContext ||
        !clCreateCommandQueue || !clCreateBuffer || !clCreateProgramWithSource || !clBuildProgram) {
        close_ocl();
        return false;
    }

    cl_uint num_plat = 0;
    if (clGetPlatformIDs(0, nullptr, &num_plat) != CL_SUCCESS_V || num_plat == 0) {
        close_ocl();
        return false;
    }

    std::vector<cl_platform_id> plats(num_plat);
    clGetPlatformIDs(num_plat, plats.data(), nullptr);

    for (auto plat : plats) {
        cl_uint num_dev = 0;
        if (clGetDeviceIDs(plat, CL_DEVICE_TYPE_GPU_V, 0, nullptr, &num_dev) != CL_SUCCESS_V || num_dev == 0) {
            continue;
        }
        std::vector<cl_device_id> devs(num_dev);
        clGetDeviceIDs(plat, CL_DEVICE_TYPE_GPU_V, num_dev, devs.data(), nullptr);

        for (auto dev : devs) {
            if (cancel_flag.load(std::memory_order_relaxed)) break;

            GpgpuDeviceResult res;
            res.backend = "OpenCL";

            char name[256]{};
            clGetDeviceInfo(dev, CL_DEVICE_NAME_V, sizeof(name), name, nullptr);
            res.device_name = name;

            cl_ulong gmem = 0;
            clGetDeviceInfo(dev, CL_DEVICE_GLOBAL_MEM_SIZE_V, sizeof(gmem), &gmem, nullptr);
            res.global_mem_mb = gmem / (1024ULL * 1024ULL);

            cl_uint cu = 0;
            clGetDeviceInfo(dev, CL_DEVICE_MAX_COMPUTE_UNITS_V, sizeof(cu), &cu, nullptr);
            res.compute_units = cu;

            char exts[4096]{};
            clGetDeviceInfo(dev, CL_DEVICE_EXTENSIONS_V, sizeof(exts), exts, nullptr);
            bool has_fp64 = (std::strstr(exts, "cl_khr_fp64") != nullptr);

            cl_int err = 0;
            cl_context ctx = clCreateContext(nullptr, 1, &dev, nullptr, nullptr, &err);
            if (!ctx || err != CL_SUCCESS_V) continue;

            cl_command_queue q = clCreateCommandQueue(ctx, dev, 0, &err);
            if (!q || err != CL_SUCCESS_V) {
                clReleaseContext(ctx);
                continue;
            }

            constexpr size_t kMemBytes = 32ULL * 1024ULL * 1024ULL;
            std::vector<uint8_t> host_buf(kMemBytes, 0x5A);
            cl_mem buf_a = clCreateBuffer(ctx, CL_MEM_READ_WRITE_V, kMemBytes, nullptr, &err);
            cl_mem buf_b = clCreateBuffer(ctx, CL_MEM_READ_WRITE_V, kMemBytes, nullptr, &err);

            if (buf_a && buf_b) {
                std::chrono::steady_clock::time_point t0, t1;
                // Host -> Device
                clEnqueueWriteBuffer(q, buf_a, CL_TRUE_V, 0, kMemBytes, host_buf.data(), 0, nullptr, nullptr);
                t0 = std::chrono::steady_clock::now();
                for (int r = 0; r < 4; ++r) {
                    clEnqueueWriteBuffer(q, buf_a, CL_TRUE_V, 0, kMemBytes, host_buf.data(), 0, nullptr, nullptr);
                }
                clFinish(q);
                t1 = std::chrono::steady_clock::now();
                res.host_to_dev_gb_s = (4.0 * kMemBytes / 1e9) / elapsed_sec(t0, t1);

                // Device -> Host
                t0 = std::chrono::steady_clock::now();
                for (int r = 0; r < 4; ++r) {
                    clEnqueueReadBuffer(q, buf_a, CL_TRUE_V, 0, kMemBytes, host_buf.data(), 0, nullptr, nullptr);
                }
                clFinish(q);
                t1 = std::chrono::steady_clock::now();
                res.dev_to_host_gb_s = (4.0 * kMemBytes / 1e9) / elapsed_sec(t0, t1);

                // Device -> Device Copy
                clEnqueueCopyBuffer(q, buf_a, buf_b, 0, 0, kMemBytes, 0, nullptr, nullptr);
                clFinish(q);
                t0 = std::chrono::steady_clock::now();
                for (int r = 0; r < 8; ++r) {
                    clEnqueueCopyBuffer(q, buf_a, buf_b, 0, 0, kMemBytes, 0, nullptr, nullptr);
                }
                clFinish(q);
                t1 = std::chrono::steady_clock::now();
                res.mem_copy_gb_s = (8.0 * kMemBytes / 1e9) / elapsed_sec(t0, t1);

                // Compute Kernels
                const char* src_ptr = kOpenClSource;
                cl_program prog = clCreateProgramWithSource(ctx, 1, &src_ptr, nullptr, &err);
                if (prog && clBuildProgram(prog, 1, &dev, "", nullptr, nullptr) == CL_SUCCESS_V) {
                    constexpr size_t kWorkItems = 262144;
                    constexpr cl_uint kIters = 1024;
                    float fa[4] = {1.0001f, 1.0002f, 1.0003f, 1.0004f};
                    float fb[4] = {0.9999f, 0.9998f, 0.9997f, 0.9996f};

                    cl_kernel k_fp32 = clCreateKernel(prog, "bench_fp32", &err);
                    if (k_fp32) {
                        clSetKernelArg(k_fp32, 0, sizeof(cl_mem), &buf_a);
                        clSetKernelArg(k_fp32, 1, sizeof(fa), fa);
                        clSetKernelArg(k_fp32, 2, sizeof(fb), fb);
                        clSetKernelArg(k_fp32, 3, sizeof(kIters), &kIters);
                        // Warmup + Timed
                        clEnqueueNDRangeKernel(q, k_fp32, 1, nullptr, &kWorkItems, nullptr, 0, nullptr, nullptr);
                        clFinish(q);
                        t0 = std::chrono::steady_clock::now();
                        for (int r = 0; r < 4; ++r) {
                            clEnqueueNDRangeKernel(q, k_fp32, 1, nullptr, &kWorkItems, nullptr, 0, nullptr, nullptr);
                        }
                        clFinish(q);
                        t1 = std::chrono::steady_clock::now();
                        // 4 FMAs * 2 ops * 4 lanes = 32 FLOPs per iter
                        double ops = 4.0 * static_cast<double>(kWorkItems) * static_cast<double>(kIters) * 32.0;
                        res.fp32_gflops = (ops / 1e9) / elapsed_sec(t0, t1);
                        clReleaseKernel(k_fp32);
                    }

                    cl_kernel k_int = clCreateKernel(prog, "bench_int32", &err);
                    if (k_int) {
                        uint32_t ia[4] = {3, 5, 7, 11};
                        uint32_t ib[4] = {13, 17, 19, 23};
                        clSetKernelArg(k_int, 0, sizeof(cl_mem), &buf_b);
                        clSetKernelArg(k_int, 1, sizeof(ia), ia);
                        clSetKernelArg(k_int, 2, sizeof(ib), ib);
                        clSetKernelArg(k_int, 3, sizeof(kIters), &kIters);
                        clEnqueueNDRangeKernel(q, k_int, 1, nullptr, &kWorkItems, nullptr, 0, nullptr, nullptr);
                        clFinish(q);
                        t0 = std::chrono::steady_clock::now();
                        for (int r = 0; r < 4; ++r) {
                            clEnqueueNDRangeKernel(q, k_int, 1, nullptr, &kWorkItems, nullptr, 0, nullptr, nullptr);
                        }
                        clFinish(q);
                        t1 = std::chrono::steady_clock::now();
                        double ops = 4.0 * static_cast<double>(kWorkItems) * static_cast<double>(kIters) * 32.0;
                        res.int32_giops = (ops / 1e9) / elapsed_sec(t0, t1);
                        clReleaseKernel(k_int);
                    }
                    clReleaseProgram(prog);
                }

                if (has_fp64) {
                    const char* s64 = kOpenClFp64Source;
                    cl_program p64 = clCreateProgramWithSource(ctx, 1, &s64, nullptr, &err);
                    if (p64 && clBuildProgram(p64, 1, &dev, "", nullptr, nullptr) == CL_SUCCESS_V) {
                        cl_kernel k_fp64 = clCreateKernel(p64, "bench_fp64", &err);
                        if (k_fp64) {
                            constexpr size_t kWorkItems = 131072;
                            constexpr cl_uint kIters = 512;
                            double da[2] = {1.0001, 1.0002};
                            double db[2] = {0.9999, 0.9998};
                            clSetKernelArg(k_fp64, 0, sizeof(cl_mem), &buf_a);
                            clSetKernelArg(k_fp64, 1, sizeof(da), da);
                            clSetKernelArg(k_fp64, 2, sizeof(db), db);
                            clSetKernelArg(k_fp64, 3, sizeof(kIters), &kIters);
                            clEnqueueNDRangeKernel(q, k_fp64, 1, nullptr, &kWorkItems, nullptr, 0, nullptr, nullptr);
                            clFinish(q);
                            t0 = std::chrono::steady_clock::now();
                            clEnqueueNDRangeKernel(q, k_fp64, 1, nullptr, &kWorkItems, nullptr, 0, nullptr, nullptr);
                            clFinish(q);
                            t1 = std::chrono::steady_clock::now();
                            double ops = static_cast<double>(kWorkItems) * static_cast<double>(kIters) * 8.0;
                            res.fp64_gflops = (ops / 1e9) / elapsed_sec(t0, t1);
                            clReleaseKernel(k_fp64);
                        }
                        clReleaseProgram(p64);
                    }
                }
            }

            if (buf_a) clReleaseMemObject(buf_a);
            if (buf_b) clReleaseMemObject(buf_b);
            clReleaseCommandQueue(q);
            clReleaseContext(ctx);
            out.push_back(std::move(res));
        }
    }

    close_ocl();
    return !out.empty();
}

#ifdef _WIN32

const char* kD3d11ComputeHlsl = R"HLSL(
RWStructuredBuffer<float4> OutBuf : register(u0);
[numthreads(256, 1, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    float4 x = float4(1.0001f, 1.0002f, 1.0003f, 1.0004f) + dtid.x * 0.0001f;
    float4 y = float4(0.9999f, 0.9998f, 0.9997f, 0.9996f);
    float4 a = x;
    float4 b = y;
    [loop]
    for (uint i = 0; i < 512; ++i) {
        x = mad(x, y, a);
        y = mad(y, x, b);
        x = mad(x, y, a);
        y = mad(y, x, b);
    }
    OutBuf[dtid.x] = x + y;
}
)HLSL";

void run_d3d11_compute_fallback(std::vector<GpgpuDeviceResult>& out) {
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl{};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                 nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx))) {
        return;
    }

    GpgpuDeviceResult res;
    res.backend = "Direct3D 11 Compute";

    IDXGIDevice* dxgi_dev = nullptr;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dxgi_dev))) && dxgi_dev) {
        IDXGIAdapter* adapter = nullptr;
        if (SUCCEEDED(dxgi_dev->GetAdapter(&adapter)) && adapter) {
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(adapter->GetDesc(&desc))) {
                char name[256]{};
                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), nullptr, nullptr);
                res.device_name = name;
                res.global_mem_mb = desc.DedicatedVideoMemory / (1024ULL * 1024ULL);
            }
            adapter->Release();
        }
        dxgi_dev->Release();
    }

    ID3DBlob* cs_blob = nullptr;
    if (SUCCEEDED(D3DCompile(kD3d11ComputeHlsl, std::strlen(kD3d11ComputeHlsl), nullptr, nullptr, nullptr,
                             "CSMain", "cs_5_0", 0, 0, &cs_blob, nullptr)) && cs_blob) {
        ID3D11ComputeShader* cs = nullptr;
        if (SUCCEEDED(dev->CreateComputeShader(cs_blob->GetBufferPointer(), cs_blob->GetBufferSize(), nullptr, &cs))) {
            constexpr UINT kElements = 262144;
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = kElements * 16;
            bd.Usage = D3D11_USAGE_DEFAULT;
            bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            bd.StructureByteStride = 16;

            ID3D11Buffer* gpu_buf = nullptr;
            ID3D11Buffer* readback = nullptr;
            if (SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &gpu_buf)) && gpu_buf) {
                D3D11_BUFFER_DESC rbd = bd;
                rbd.Usage = D3D11_USAGE_STAGING;
                rbd.BindFlags = 0;
                rbd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                dev->CreateBuffer(&rbd, nullptr, &readback);

                ID3D11UnorderedAccessView* uav = nullptr;
                if (SUCCEEDED(dev->CreateUnorderedAccessView(gpu_buf, nullptr, &uav)) && uav) {
                    ctx->CSSetShader(cs, nullptr, 0);
                    ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);

                    // Warmup + GPU sync via staging copy
                    ctx->Dispatch(kElements / 256, 1, 1);
                    ctx->Flush();
                    if (readback) {
                        ctx->CopySubresourceRegion(readback, 0, 0, 0, 0, gpu_buf, 0, nullptr);
                        D3D11_MAPPED_SUBRESOURCE map{};
                        if (SUCCEEDED(ctx->Map(readback, 0, D3D11_MAP_READ, 0, &map))) {
                            ctx->Unmap(readback, 0);
                        }
                    }

                    auto dt0 = std::chrono::steady_clock::now();
                    for (int r = 0; r < 4; ++r) {
                        ctx->Dispatch(kElements / 256, 1, 1);
                    }
                    if (readback) {
                        ctx->CopySubresourceRegion(readback, 0, 0, 0, 0, gpu_buf, 0, nullptr);
                        D3D11_MAPPED_SUBRESOURCE map{};
                        if (SUCCEEDED(ctx->Map(readback, 0, D3D11_MAP_READ, 0, &map))) {
                            ctx->Unmap(readback, 0);
                        }
                    } else {
                        ctx->Flush();
                    }
                    auto dt1 = std::chrono::steady_clock::now();

                    double ops = 4.0 * static_cast<double>(kElements) * 512.0 * 32.0;
                    res.fp32_gflops = (ops / 1e9) / elapsed_sec(dt0, dt1);
                    uav->Release();
                }
                if (readback) readback->Release();
                gpu_buf->Release();
            }
            cs->Release();
        }
        cs_blob->Release();
    }

    ctx->Release();
    dev->Release();
    if (!res.device_name.empty()) {
        out.push_back(std::move(res));
    }
}
#endif

} // namespace

std::vector<GpgpuDeviceResult> GpgpuBenchmark::run(std::atomic<bool>& cancel_flag) {
    std::vector<GpgpuDeviceResult> results;
    if (!try_opencl_bench(cancel_flag, results)) {
#ifdef _WIN32
        run_d3d11_compute_fallback(results);
#endif
    }
    return results;
}

} // namespace vortex64
