#include "vortex64/gpu_display.hpp"

#ifdef _WIN32
#include <windows.h>
#include <dxgi1_6.h>
#include <setupapi.h>
#include <devguid.h>
#include <initguid.h>
#else
#include <filesystem>
#include <fstream>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace vortex64 {

namespace {

#ifdef _WIN32
DEFINE_GUID(V64_GUID_DEVINTERFACE_MONITOR, 0xE6F07B5F, 0xEE97, 0x4A90,
            0xB0, 0x76, 0x33, 0xF5, 0x7B, 0xF4, 0xEA, 0xA7);

std::string wide_to_utf8(const wchar_t* ws) {
    if (ws == nullptr || ws[0] == L'\0') return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), len, nullptr, nullptr);
    return out;
}
#endif

std::string vendor_name_from_id(uint32_t vid) {
    switch (vid) {
        case 0x10DE: return "NVIDIA";
        case 0x1002: return "AMD";
        case 0x8086: return "Intel";
        case 0x1414: return "Microsoft";
        default: {
            char buf[16]{};
            std::snprintf(buf, sizeof(buf), "0x%04X", vid);
            return buf;
        }
    }
}

std::string trim_edid_text(const uint8_t* bytes, size_t len) {
    std::string s;
    for (size_t i = 0; i < len; ++i) {
        uint8_t c = bytes[i];
        if (c == 0x0A || c == 0x00) break;
        if (c >= 0x20 && c <= 0x7E) s.push_back(static_cast<char>(c));
    }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

#ifdef _WIN32
// Lightweight runtime NVAPI probe (without requiring external SDK headers)
void probe_nvidia_nvapi(std::vector<GpuAdapterInfo>& gpus) {
    HMODULE nvapi = LoadLibraryW(L"nvapi64.dll");
    if (!nvapi) return;

    using NvQueryInterfaceFn = void*(__cdecl*)(unsigned int);
    auto query = reinterpret_cast<NvQueryInterfaceFn>(GetProcAddress(nvapi, "nvapi_QueryInterface"));
    if (!query) {
        FreeLibrary(nvapi);
        return;
    }

    using NvInitFn = int(__cdecl*)();
    using NvEnumGpusFn = int(__cdecl*)(void**, unsigned int*);
    using NvGetNameFn = int(__cdecl*)(void*, char*);
    using NvGetVbiosFn = int(__cdecl*)(void*, char*);
    using NvGetThermalFn = int(__cdecl*)(void*, unsigned int, void*);

    auto nv_init = reinterpret_cast<NvInitFn>(query(0x0150E828U));
    auto nv_enum = reinterpret_cast<NvEnumGpusFn>(query(0xE5AC921FU));
    auto nv_name = reinterpret_cast<NvGetNameFn>(query(0xCEEE8E9FU));
    auto nv_vbios = reinterpret_cast<NvGetVbiosFn>(query(0xD8265D24U));
    auto nv_therm = reinterpret_cast<NvGetThermalFn>(query(0xE3640A56U));

    if (!nv_init || nv_init() != 0 || !nv_enum) {
        FreeLibrary(nvapi);
        return;
    }

    void* handles[64]{};
    unsigned int gpu_count = 0;
    if (nv_enum(handles, &gpu_count) == 0 && gpu_count > 0) {
        for (unsigned int i = 0; i < gpu_count && i < 64; ++i) {
            char full_name[64]{};
            if (nv_name && nv_name(handles[i], full_name) == 0) {
                for (auto& g : gpus) {
                    if (g.vendor_id != 0x10DE || g.vendor_api_active) continue;
                    g.vendor_api_active = true;
                    if (nv_vbios) {
                        char vb[64]{};
                        if (nv_vbios(handles[i], vb) == 0) {
                            g.vbios_version = vb;
                        }
                    }
                    if (nv_therm) {
                        struct alignas(4) {
                            unsigned int version;
                            unsigned int count;
                            struct {
                                unsigned int controller;
                                int defaultMinTemp;
                                int defaultMaxTemp;
                                int currentTemp;
                                unsigned int target;
                            } sensor[3];
                        } ts{};
                        ts.version = (2U << 16) | sizeof(ts);
                        if (nv_therm(handles[i], 0, &ts) == 0 && ts.count > 0) {
                            g.temperature_c = ts.sensor[0].currentTemp;
                        }
                    }
                    break;
                }
            }
        }
    }

    FreeLibrary(nvapi);
}

// Lightweight runtime AMD ADL probe
void probe_amd_adl(std::vector<GpuAdapterInfo>& gpus) {
    HMODULE adl = LoadLibraryW(L"atiadlxx.dll");
    if (!adl) adl = LoadLibraryW(L"atiadlxy.dll");
    if (!adl) return;

    using AdlAllocFn = void*(__stdcall*)(int);
    auto adl_malloc = [](int size) -> void* { return std::malloc(static_cast<size_t>(size)); };
    using AdlInitFn = int(__cdecl*)(AdlAllocFn, int);
    using AdlDestroyFn = int(__cdecl*)();
    using AdlNumAdaptersFn = int(__cdecl*)(int*);

    auto fn_init = reinterpret_cast<AdlInitFn>(GetProcAddress(adl, "ADL_Main_Control_Create"));
    auto fn_destroy = reinterpret_cast<AdlDestroyFn>(GetProcAddress(adl, "ADL_Main_Control_Destroy"));
    auto fn_num = reinterpret_cast<AdlNumAdaptersFn>(GetProcAddress(adl, "ADL_Adapter_NumberOfAdapters_Get"));

    if (fn_init && fn_init(+adl_malloc, 1) == 0) {
        int count = 0;
        if (fn_num && fn_num(&count) == 0 && count > 0) {
            for (auto& g : gpus) {
                if (g.vendor_id == 0x1002) {
                    g.vendor_api_active = true;
                }
            }
        }
        if (fn_destroy) fn_destroy();
    }
    FreeLibrary(adl);
}
#endif // _WIN32

} // namespace

MonitorEdidInfo GpuDisplayDetector::parse_edid_bytes(const std::vector<uint8_t>& edid, const std::string& pnp_id) {
    MonitorEdidInfo m;
    m.pnp_device_id = pnp_id;
    if (edid.size() < 128) return m;

    // Validate 8-byte EDID header 00 FF FF FF FF FF FF 00
    const uint8_t magic[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    if (std::memcmp(edid.data(), magic, 8) != 0) {
        return m;
    }

    uint16_t mfg_be = static_cast<uint16_t>((edid[8] << 8) | edid[9]);
    char mfg_chars[4] = {
        static_cast<char>('A' + ((mfg_be >> 10) & 0x1F) - 1),
        static_cast<char>('A' + ((mfg_be >> 5) & 0x1F) - 1),
        static_cast<char>('A' + (mfg_be & 0x1F) - 1),
        '\0'
    };
    m.manufacturer_id = mfg_chars;
    m.product_code = static_cast<uint16_t>(edid[10] | (edid[11] << 8));
    m.manufacture_week = edid[16];
    m.manufacture_year = static_cast<uint16_t>(1990 + edid[17]);
    m.edid_major = edid[18];
    m.edid_minor = edid[19];

    if ((edid[20] & 0x80U) && m.edid_major == 1 && m.edid_minor >= 4) {
        uint8_t bpc_code = (edid[20] >> 4) & 0x07U;
        const uint32_t bpc_map[] = {0, 6, 8, 10, 12, 14, 16, 0};
        m.bits_per_color = bpc_map[bpc_code];
    } else {
        m.bits_per_color = 8;
    }

    m.width_cm = edid[21];
    m.height_cm = edid[22];
    if (m.width_cm > 0 && m.height_cm > 0) {
        m.diagonal_inches = std::sqrt(static_cast<double>(m.width_cm * m.width_cm + m.height_cm * m.height_cm)) / 2.54;
    }

    // Parse 4 18-byte descriptor blocks (offsets 54, 72, 90, 108)
    for (int d = 0; d < 4; ++d) {
        size_t off = static_cast<size_t>(54 + d * 18);
        uint16_t pix_clk = static_cast<uint16_t>(edid[off] | (edid[off + 1] << 8));
        if (pix_clk != 0) {
            if (m.native_width == 0) {
                uint32_t h_active = edid[off + 2] | ((edid[off + 4] & 0xF0U) << 4);
                uint32_t h_blank  = edid[off + 3] | ((edid[off + 4] & 0x0FU) << 8);
                uint32_t v_active = edid[off + 5] | ((edid[off + 7] & 0xF0U) << 4);
                uint32_t v_blank  = edid[off + 6] | ((edid[off + 7] & 0x0FU) << 8);
                m.native_width = h_active;
                m.native_height = v_active;
                uint64_t h_total = h_active + h_blank;
                uint64_t v_total = v_active + v_blank;
                if (h_total > 0 && v_total > 0) {
                    m.native_refresh_hz = (static_cast<double>(pix_clk) * 10'000.0) / static_cast<double>(h_total * v_total);
                }
            }
        } else if (edid[off + 2] == 0x00) {
            uint8_t tag = edid[off + 3];
            if (tag == 0xFC) { // Monitor Name
                m.monitor_name = trim_edid_text(&edid[off + 5], 13);
            } else if (tag == 0xFF) { // Monitor Serial
                m.serial_number = trim_edid_text(&edid[off + 5], 13);
            }
        }
    }

    // Check CTA-861 Extension block (block 1+) for HDR Static Metadata (Extended Tag 0x06)
    uint8_t ext_count = edid[126];
    for (uint8_t ext = 1; ext <= ext_count && static_cast<size_t>((ext + 1) * 128) <= edid.size(); ++ext) {
        const uint8_t* blk = edid.data() + ext * 128;
        if (blk[0] == 0x02 && blk[2] > 4 && blk[2] <= 127) { // CTA-861
            size_t pos = 4;
            size_t dtd_start = blk[2];
            while (pos < dtd_start) {
                uint8_t hdr = blk[pos];
                uint8_t tag = (hdr >> 5) & 0x07U;
                uint8_t len = hdr & 0x1FU;
                if (pos + 1 + len > dtd_start) break;
                if (tag == 0x07 && len >= 2 && blk[pos + 1] == 0x06) {
                    m.hdr_supported = true;
                }
                pos += 1 + len;
            }
        }
    }

    if (m.monitor_name.empty()) {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%s-%04X", m.manufacturer_id.c_str(), m.product_code);
        m.monitor_name = buf;
    }

    return m;
}

GpuAndDisplayInfo GpuDisplayDetector::detect() {
    GpuAndDisplayInfo out;

#ifdef _WIN32
    IDXGIFactory1* factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && factory != nullptr) {
        IDXGIAdapter1* adapter = nullptr;
        for (UINT idx = 0; factory->EnumAdapters1(idx, &adapter) != DXGI_ERROR_NOT_FOUND; ++idx) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc))) {
                if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 || desc.VendorId != 0x1414) {
                    GpuAdapterInfo gpu;
                    gpu.name = wide_to_utf8(desc.Description);
                    gpu.vendor_id = desc.VendorId;
                    gpu.vendor_name = vendor_name_from_id(desc.VendorId);
                    gpu.device_id = desc.DeviceId;
                    gpu.subsys_id = desc.SubSysId;
                    gpu.revision = desc.Revision;
                    gpu.dedicated_vram_mb = desc.DedicatedVideoMemory / (1024ULL * 1024ULL);
                    gpu.shared_mem_mb = desc.SharedSystemMemory / (1024ULL * 1024ULL);
                    gpu.luid = (static_cast<uint64_t>(desc.AdapterLuid.HighPart) << 32) | desc.AdapterLuid.LowPart;
                    out.gpus.push_back(std::move(gpu));
                }
            }
            adapter->Release();
        }
        factory->Release();
    }

    probe_nvidia_nvapi(out.gpus);
    probe_amd_adl(out.gpus);

    // Enumerate monitor EDID blocks via SetupAPI
    HDEVINFO dev_info = SetupDiGetClassDevsW(
        &V64_GUID_DEVINTERFACE_MONITOR, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (dev_info != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA dev_data{};
        dev_data.cbSize = sizeof(dev_data);
        for (DWORD idx = 0; SetupDiEnumDeviceInfo(dev_info, idx, &dev_data); ++idx) {
            wchar_t inst_id[256]{};
            SetupDiGetDeviceInstanceIdW(dev_info, &dev_data, inst_id, 256, nullptr);

            HKEY hkey = SetupDiOpenDevRegKey(dev_info, &dev_data, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
            if (hkey != INVALID_HANDLE_VALUE) {
                DWORD edid_size = 0;
                DWORD reg_type = 0;
                if (RegQueryValueExW(hkey, L"EDID", nullptr, &reg_type, nullptr, &edid_size) == ERROR_SUCCESS &&
                    edid_size >= 128 && edid_size <= 4096) {
                    std::vector<uint8_t> edid(edid_size);
                    if (RegQueryValueExW(hkey, L"EDID", nullptr, &reg_type, edid.data(), &edid_size) == ERROR_SUCCESS) {
                        auto mon = parse_edid_bytes(edid, wide_to_utf8(inst_id));
                        if (!mon.manufacturer_id.empty()) {
                            out.monitors.push_back(std::move(mon));
                        }
                    }
                }
                RegCloseKey(hkey);
            }
        }
        SetupDiDestroyDeviceInfoList(dev_info);
    }
#else
    // Linux DRM sysfs GPU + EDID enumeration
    auto read_hex_u32 = [](const std::filesystem::path& p) -> uint32_t {
        std::ifstream f(p);
        std::string s;
        if (f >> s) return static_cast<uint32_t>(std::strtoul(s.c_str(), nullptr, 0));
        return 0;
    };
    auto read_u64 = [](const std::filesystem::path& p) -> uint64_t {
        std::ifstream f(p);
        uint64_t v = 0;
        if (f >> v) return v;
        return 0;
    };

    std::error_code ec;
    std::filesystem::path drm("/sys/class/drm");
    if (std::filesystem::exists(drm, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(drm, ec)) {
            std::string name = entry.path().filename().string();
            // Card entries: card0, card1 (without '-')
            if (name.rfind("card", 0) == 0 && name.find('-') == std::string::npos) {
                std::filesystem::path dev = entry.path() / "device";
                if (!std::filesystem::exists(dev, ec)) continue;
                GpuAdapterInfo gpu;
                gpu.vendor_id = read_hex_u32(dev / "vendor");
                gpu.device_id = read_hex_u32(dev / "device");
                gpu.vendor_name = vendor_name_from_id(gpu.vendor_id);
                gpu.revision = read_hex_u32(dev / "revision");
                uint64_t vram = read_u64(dev / "mem_info_vram_total");
                if (vram > 0) gpu.dedicated_vram_mb = vram / (1024ULL * 1024ULL);

                char nbuf[128]{};
                std::snprintf(nbuf, sizeof(nbuf), "%s GPU (0x%04X:0x%04X) [%s]",
                              gpu.vendor_name.c_str(), gpu.vendor_id, gpu.device_id, name.c_str());
                gpu.name = nbuf;
                out.gpus.push_back(std::move(gpu));
            } else if (name.rfind("card", 0) == 0 && name.find('-') != std::string::npos) {
                std::filesystem::path edid_p = entry.path() / "edid";
                std::ifstream ef(edid_p, std::ios::binary | std::ios::ate);
                if (!ef.is_open()) continue;
                auto sz = ef.tellg();
                if (sz >= 128 && sz <= 4096) {
                    ef.seekg(0, std::ios::beg);
                    std::vector<uint8_t> edid(static_cast<size_t>(sz));
                    if (ef.read(reinterpret_cast<char*>(edid.data()), sz)) {
                        auto mon = parse_edid_bytes(edid, name);
                        if (!mon.manufacturer_id.empty()) out.monitors.push_back(std::move(mon));
                    }
                }
            }
        }
    }
#endif

    return out;
}

} // namespace vortex64
