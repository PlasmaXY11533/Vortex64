#include "vortex64/cpu_detect.hpp"
#include "vortex64/driver_interface.hpp"

#ifdef _WIN32
#include <windows.h>
#include <intrin.h>
#else
#include <cpuid.h>
#include <x86intrin.h>
#include <fstream>
#include <set>
#include <sstream>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <map>
#include <thread>
#include <tuple>

namespace vortex64 {

namespace {

std::array<int, 4> run_cpuid(uint32_t leaf, uint32_t subleaf = 0) {
    std::array<int, 4> regs{};
#ifdef _WIN32
    __cpuidex(regs.data(), static_cast<int>(leaf), static_cast<int>(subleaf));
#else
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    __cpuid_count(leaf, subleaf, eax, ebx, ecx, edx);
    regs[0] = static_cast<int>(eax);
    regs[1] = static_cast<int>(ebx);
    regs[2] = static_cast<int>(ecx);
    regs[3] = static_cast<int>(edx);
#endif
    return regs;
}

std::string trim_ascii(std::string s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\0')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
    return s;
}

void resolve_arch_and_node(
    const std::string& vendor,
    uint32_t family,
    uint32_t model,
    std::string& out_arch,
    std::string& out_node
) {
    if (vendor == "GenuineIntel" && family == 6) {
        switch (model) {
            case 0x4E: case 0x5E: out_arch = "Skylake"; out_node = "14 nm"; break;
            case 0x8E: case 0x9E: out_arch = "Kaby Lake / Coffee Lake"; out_node = "14 nm++"; break;
            case 0xA5: case 0xA6: out_arch = "Comet Lake"; out_node = "14 nm+++"; break;
            case 0x7D: case 0x7E: out_arch = "Ice Lake"; out_node = "10 nm"; break;
            case 0x8C: case 0x8D: out_arch = "Tiger Lake"; out_node = "10 nm SuperFin"; break;
            case 0xA7: out_arch = "Rocket Lake"; out_node = "14 nm"; break;
            case 0x97: case 0x9A: out_arch = "Alder Lake"; out_node = "Intel 7 (10 nm ESF)"; break;
            case 0xB7: case 0xBA: case 0xBF: out_arch = "Raptor Lake"; out_node = "Intel 7 (10 nm ESF)"; break;
            case 0xAA: case 0xAC: out_arch = "Meteor Lake"; out_node = "Intel 4 / TSMC N5"; break;
            case 0xBD: out_arch = "Lunar Lake"; out_node = "TSMC N3B"; break;
            case 0xC5: case 0xC6: out_arch = "Arrow Lake"; out_node = "TSMC N3B"; break;
            case 0x55: out_arch = "Skylake-X / Cascade Lake"; out_node = "14 nm"; break;
            case 0x6A: case 0x6C: out_arch = "Ice Lake-SP"; out_node = "10 nm+"; break;
            case 0x8F: out_arch = "Sapphire Rapids"; out_node = "Intel 7"; break;
            case 0xCF: out_arch = "Emerald Rapids"; out_node = "Intel 7"; break;
            default: out_arch = "Intel Core (Family 6)"; out_node = "Unknown"; break;
        }
        return;
    }

    if (vendor == "AuthenticAMD") {
        if (family == 0x17) {
            if (model == 0x01 || model == 0x11 || model == 0x18 || model == 0x20) {
                out_arch = "Zen / Zen+";
                out_node = (model == 0x08 || model == 0x18) ? "12 nm" : "14 nm";
            } else {
                out_arch = "Zen 2";
                out_node = "TSMC 7 nm";
            }
            return;
        }
        if (family == 0x19) {
            if (model <= 0x0F || model == 0x21 || model == 0x50 || model == 0x40 || model == 0x44) {
                out_arch = "Zen 3 / Zen 3+";
                out_node = (model == 0x40 || model == 0x44) ? "TSMC 6 nm" : "TSMC 7 nm";
            } else {
                out_arch = "Zen 4";
                out_node = "TSMC 5 nm / 4 nm";
            }
            return;
        }
        if (family == 0x1A) {
            out_arch = "Zen 5";
            out_node = "TSMC 4 nm / 3 nm";
            return;
        }
        if (family == 0x15) {
            out_arch = "Bulldozer / Excavator";
            out_node = "32 nm / 28 nm";
            return;
        }
        out_arch = "AMD x86-64";
        out_node = "Unknown";
        return;
    }

    out_arch = "x86-64 Compatible";
    out_node = "Unknown";
}

void enumerate_caches_deterministic(
    uint32_t leaf_num,
    uint32_t logical_threads,
    std::vector<CpuCacheInfo>& out_caches
) {
    struct CacheAccum {
        uint32_t level = 0;
        std::string type;
        uint32_t size_kb = 0;
        uint32_t ways = 0;
        uint32_t line_size = 0;
        uint32_t shared_threads = 0;
    };
    std::vector<CacheAccum> entries;

    for (uint32_t sub = 0; sub < 32; ++sub) {
        auto r = run_cpuid(leaf_num, sub);
        uint32_t eax = static_cast<uint32_t>(r[0]);
        uint32_t ebx = static_cast<uint32_t>(r[1]);
        uint32_t ecx = static_cast<uint32_t>(r[2]);

        uint32_t ctype = eax & 0x1FU;
        if (ctype == 0) break;

        uint32_t level = (eax >> 5) & 0x7U;
        uint32_t shared = ((eax >> 14) & 0xFFFU) + 1U;
        uint32_t line_sz = (ebx & 0xFFFU) + 1U;
        uint32_t partitions = ((ebx >> 12) & 0x3FFU) + 1U;
        uint32_t ways = ((ebx >> 22) & 0x3FFU) + 1U;
        uint32_t sets = ecx + 1U;
        uint64_t bytes = static_cast<uint64_t>(ways) * partitions * line_sz * sets;

        std::string type_name = "Unknown";
        if (ctype == 1) type_name = "Data";
        else if (ctype == 2) type_name = "Instruction";
        else if (ctype == 3) type_name = "Unified";

        CacheAccum acc;
        acc.level = level;
        acc.type = type_name;
        acc.size_kb = static_cast<uint32_t>(bytes / 1024ULL);
        acc.ways = ways;
        acc.line_size = line_sz;
        acc.shared_threads = shared;
        entries.push_back(std::move(acc));
    }

    for (const auto& e : entries) {
        CpuCacheInfo info;
        info.level = e.level;
        info.type = e.type;
        info.size_kb = e.size_kb;
        info.ways = e.ways;
        info.line_size = e.line_size;
        info.shared_threads = e.shared_threads;
        info.instance_count = (e.shared_threads > 0 && logical_threads >= e.shared_threads)
            ? std::max<uint32_t>(1U, logical_threads / e.shared_threads)
            : 1U;
        out_caches.push_back(std::move(info));
    }
}

void enumerate_os_topology(CpuTopologyAndInfo& info) {
#ifdef _WIN32
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &len);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || len == 0) {
        SYSTEM_INFO si{};
        GetNativeSystemInfo(&si);
        info.physical_packages = 1;
        info.physical_cores = si.dwNumberOfProcessors;
        info.logical_processors = si.dwNumberOfProcessors;
        info.numa_nodes = 1;
        return;
    }

    std::vector<uint8_t> buf(len);
    if (!GetLogicalProcessorInformationEx(
            RelationAll,
            reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()),
            &len)) {
        return;
    }

    DWORD offset = 0;
    while (offset < len) {
        auto* rec = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + offset);
        if (rec->Relationship == RelationProcessorPackage) {
            info.physical_packages++;
        } else if (rec->Relationship == RelationProcessorCore) {
            info.physical_cores++;
        } else if (rec->Relationship == RelationNumaNode) {
            info.numa_nodes++;
        } else if (rec->Relationship == RelationGroup) {
            for (WORD g = 0; g < rec->Group.ActiveGroupCount; ++g) {
                info.logical_processors += rec->Group.GroupInfo[g].ActiveProcessorCount;
            }
        }
        offset += rec->Size;
    }
    if (info.physical_packages == 0) info.physical_packages = 1;
    if (info.numa_nodes == 0) info.numa_nodes = 1;
#else
    std::ifstream ifs("/proc/cpuinfo");
    std::string line;
    std::set<int> pkg_ids;
    std::set<std::pair<int, int>> core_ids;
    int cur_proc = -1, cur_pkg = 0, cur_core = 0;
    while (std::getline(ifs, line)) {
        if (line.empty()) {
            if (cur_proc >= 0) {
                pkg_ids.insert(cur_pkg);
                core_ids.insert({cur_pkg, cur_core});
            }
            cur_proc = -1;
            continue;
        }
        auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = trim_ascii(line.substr(0, colon));
        std::string val = trim_ascii(line.substr(colon + 1));
        if (key == "processor") cur_proc = std::atoi(val.c_str());
        else if (key == "physical id") cur_pkg = std::atoi(val.c_str());
        else if (key == "core id") cur_core = std::atoi(val.c_str());
    }
    if (cur_proc >= 0) {
        pkg_ids.insert(cur_pkg);
        core_ids.insert({cur_pkg, cur_core});
    }
    uint32_t hc = std::max(1U, std::thread::hardware_concurrency());
    info.logical_processors = hc;
    info.physical_packages = static_cast<uint32_t>(std::max<size_t>(1, pkg_ids.size()));
    info.physical_cores = core_ids.empty() ? hc : static_cast<uint32_t>(core_ids.size());
    info.numa_nodes = 1;
#endif
}

} // namespace

double CpuDetector::measure_tsc_mhz(uint32_t sample_ms) {
#ifdef _WIN32
    LARGE_INTEGER qpf{};
    if (!QueryPerformanceFrequency(&qpf) || qpf.QuadPart <= 0) {
        return 0.0;
    }

    LARGE_INTEGER t0{}, t1{};
    _mm_lfence();
    QueryPerformanceCounter(&t0);
    uint64_t tsc0 = __rdtsc();
    _mm_lfence();

    Sleep(sample_ms);

    _mm_lfence();
    QueryPerformanceCounter(&t1);
    uint64_t tsc1 = __rdtsc();
    _mm_lfence();

    double elapsed_sec = static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(qpf.QuadPart);
#else
    auto t0 = std::chrono::steady_clock::now();
    uint64_t tsc0 = __rdtsc();
    std::this_thread::sleep_for(std::chrono::milliseconds(sample_ms));
    auto t1 = std::chrono::steady_clock::now();
    uint64_t tsc1 = __rdtsc();
    double elapsed_sec = std::chrono::duration<double>(t1 - t0).count();
#endif
    if (elapsed_sec <= 0.0 || tsc1 <= tsc0) {
        return 0.0;
    }
    return static_cast<double>(tsc1 - tsc0) / (elapsed_sec * 1'000'000.0);
}

CpuTopologyAndInfo CpuDetector::detect() {
    CpuTopologyAndInfo info;
    enumerate_os_topology(info);

    // Leaf 0: Vendor & Max Basic Leaf
    auto l0 = run_cpuid(0);
    info.max_basic_leaf = static_cast<uint32_t>(l0[0]);
    char vendor_chars[13]{};
    std::memcpy(vendor_chars + 0, &l0[1], 4);
    std::memcpy(vendor_chars + 4, &l0[3], 4);
    std::memcpy(vendor_chars + 8, &l0[2], 4);
    info.vendor = vendor_chars;

    // Leaf 1: Family/Model/Stepping + Basic Features
    if (info.max_basic_leaf >= 1) {
        auto l1 = run_cpuid(1);
        uint32_t eax = static_cast<uint32_t>(l1[0]);
        uint32_t ecx = static_cast<uint32_t>(l1[2]);
        uint32_t edx = static_cast<uint32_t>(l1[3]);

        uint32_t base_family = (eax >> 8) & 0xFU;
        uint32_t base_model = (eax >> 4) & 0xFU;
        uint32_t ext_family = (eax >> 20) & 0xFFU;
        uint32_t ext_model = (eax >> 16) & 0xFU;

        info.stepping = eax & 0xFU;
        info.family = (base_family == 0xF) ? (base_family + ext_family) : base_family;
        info.model = (base_family == 0x6 || base_family == 0xF)
            ? ((ext_model << 4) | base_model)
            : base_model;

        info.features.mmx        = (edx & (1U << 23)) != 0;
        info.features.sse        = (edx & (1U << 25)) != 0;
        info.features.sse2       = (edx & (1U << 26)) != 0;
        info.features.sse3       = (ecx & (1U << 0)) != 0;
        info.features.ssse3      = (ecx & (1U << 9)) != 0;
        info.features.fma3       = (ecx & (1U << 12)) != 0;
        info.features.sse41      = (ecx & (1U << 19)) != 0;
        info.features.sse42      = (ecx & (1U << 20)) != 0;
        info.features.popcnt     = (ecx & (1U << 23)) != 0;
        info.features.aes        = (ecx & (1U << 25)) != 0;
        info.features.avx        = (ecx & (1U << 28)) != 0;
        info.features.f16c       = (ecx & (1U << 29)) != 0;
        info.features.rdrand     = (ecx & (1U << 30)) != 0;
        info.features.vmx        = (ecx & (1U << 5)) != 0;
        info.features.hypervisor = (ecx & (1U << 31)) != 0;
    }

    // Leaf 7: Extended Features
    if (info.max_basic_leaf >= 7) {
        auto l7 = run_cpuid(7, 0);
        uint32_t ebx = static_cast<uint32_t>(l7[1]);
        uint32_t ecx = static_cast<uint32_t>(l7[2]);

        info.features.bmi1       = (ebx & (1U << 3)) != 0;
        info.features.avx2       = (ebx & (1U << 5)) != 0;
        info.features.bmi2       = (ebx & (1U << 8)) != 0;
        info.features.avx512f    = (ebx & (1U << 16)) != 0;
        info.features.avx512dq   = (ebx & (1U << 17)) != 0;
        info.features.rdseed     = (ebx & (1U << 18)) != 0;
        info.features.adx        = (ebx & (1U << 19)) != 0;
        info.features.sha        = (ebx & (1U << 29)) != 0;
        info.features.avx512bw   = (ebx & (1U << 30)) != 0;
        info.features.avx512vl   = (ebx & (1U << 31)) != 0;

        info.features.vaes       = (ecx & (1U << 9)) != 0;
        info.features.avx512vnni = (ecx & (1U << 11)) != 0;
    }

    // Leaf 0x16: Processor Frequency Info (Intel)
    if (info.max_basic_leaf >= 0x16 && info.vendor == "GenuineIntel") {
        auto l16 = run_cpuid(0x16, 0);
        info.cpuid_base_mhz = static_cast<uint32_t>(l16[0]) & 0xFFFFU;
        info.cpuid_max_mhz  = static_cast<uint32_t>(l16[1]) & 0xFFFFU;
        info.cpuid_bus_mhz  = static_cast<uint32_t>(l16[2]) & 0xFFFFU;
    }

    // Extended CPUID Leaves
    auto le0 = run_cpuid(0x80000000U);
    info.max_ext_leaf = static_cast<uint32_t>(le0[0]);

    if (info.max_ext_leaf >= 0x80000001U) {
        auto le1 = run_cpuid(0x80000001U);
        uint32_t ecx = static_cast<uint32_t>(le1[2]);
        uint32_t edx = static_cast<uint32_t>(le1[3]);
        info.features.svm    = (ecx & (1U << 2)) != 0;
        info.features.nx     = (edx & (1U << 20)) != 0;
        info.features.rdtscp = (edx & (1U << 27)) != 0;
    }

    if (info.max_ext_leaf >= 0x80000004U) {
        char brand[49]{};
        for (uint32_t i = 0; i < 3; ++i) {
            auto r = run_cpuid(0x80000002U + i);
            std::memcpy(brand + i * 16, r.data(), 16);
        }
        info.brand = trim_ascii(brand);
    }

    resolve_arch_and_node(info.vendor, info.family, info.model, info.microarchitecture, info.process_node);

    // Cache Hierarchy
    if (info.vendor == "AuthenticAMD" && info.max_ext_leaf >= 0x8000001DU) {
        enumerate_caches_deterministic(0x8000001DU, info.logical_processors, info.caches);
    } else if (info.max_basic_leaf >= 4) {
        enumerate_caches_deterministic(4, info.logical_processors, info.caches);
    }

    // Raw CPUID dump (basic + extended)
    uint32_t basic_cap = std::min<uint32_t>(info.max_basic_leaf, 0x24U);
    for (uint32_t leaf = 0; leaf <= basic_cap; ++leaf) {
        uint32_t sub_count = (leaf == 4 || leaf == 7 || leaf == 0x0B || leaf == 0x0D || leaf == 0x1F) ? 4U : 1U;
        for (uint32_t sub = 0; sub < sub_count; ++sub) {
            auto r = run_cpuid(leaf, sub);
            if (sub > 0 && r[0] == 0 && r[1] == 0 && r[2] == 0 && r[3] == 0) {
                continue;
            }
            info.raw_leaves.push_back({
                leaf, sub,
                static_cast<uint32_t>(r[0]),
                static_cast<uint32_t>(r[1]),
                static_cast<uint32_t>(r[2]),
                static_cast<uint32_t>(r[3])
            });
        }
    }
    if (info.max_ext_leaf >= 0x80000000U) {
        uint32_t ext_cap = std::min<uint32_t>(info.max_ext_leaf, 0x80000026U);
        for (uint32_t leaf = 0x80000000U; leaf <= ext_cap; ++leaf) {
            auto r = run_cpuid(leaf, 0);
            info.raw_leaves.push_back({
                leaf, 0,
                static_cast<uint32_t>(r[0]),
                static_cast<uint32_t>(r[1]),
                static_cast<uint32_t>(r[2]),
                static_cast<uint32_t>(r[3])
            });
        }
    }

    // Enumerate logical CPUs across active groups
#ifdef _WIN32
    WORD groups = GetActiveProcessorGroupCount();
    uint32_t os_idx = 0;
    HANDLE cur_thread = GetCurrentThread();
    GROUP_AFFINITY orig_affinity{};
    bool has_orig = GetThreadGroupAffinity(cur_thread, &orig_affinity) != 0;

    for (WORD g = 0; g < groups; ++g) {
        DWORD count = GetActiveProcessorCount(g);
        for (DWORD p = 0; p < count && p < 64; ++p) {
            GROUP_AFFINITY target{};
            target.Group = g;
            target.Mask = (KAFFINITY(1) << p);

            LogicalCpuInfo lcpu;
            lcpu.group = g;
            lcpu.processor = static_cast<uint16_t>(p);
            lcpu.os_index = os_idx++;
            lcpu.core_type = "Unified";

            if (SetThreadGroupAffinity(cur_thread, &target, nullptr)) {
                auto r1 = run_cpuid(1);
                lcpu.apic_id = (static_cast<uint32_t>(r1[1]) >> 24) & 0xFFU;
                if (info.max_basic_leaf >= 0x1A && info.vendor == "GenuineIntel") {
                    auto r1a = run_cpuid(0x1A, 0);
                    uint32_t ctype = (static_cast<uint32_t>(r1a[0]) >> 24) & 0xFFU;
                    if (ctype == 0x40) lcpu.core_type = "P-Core";
                    else if (ctype == 0x20) lcpu.core_type = "E-Core";
                }
            }
            info.logical_cpus.push_back(std::move(lcpu));
        }
    }
    if (has_orig) {
        SetThreadGroupAffinity(cur_thread, &orig_affinity, nullptr);
    }
#else
    for (uint32_t i = 0; i < info.logical_processors; ++i) {
        LogicalCpuInfo lcpu;
        lcpu.group = 0;
        lcpu.processor = static_cast<uint16_t>(i);
        lcpu.os_index = i;
        lcpu.apic_id = i;
        lcpu.core_type = "Unified";
        info.logical_cpus.push_back(std::move(lcpu));
    }
#endif

    info.measured_tsc_mhz = measure_tsc_mhz(15);
    sample_clocks(info, nullptr);
    return info;
}

void CpuDetector::sample_clocks(CpuTopologyAndInfo& info, DriverInterface* driver) {
    constexpr uint32_t MSR_IA32_MPERF = 0xE7U;
    constexpr uint32_t MSR_IA32_APERF = 0xE8U;

    double base_mhz = (info.measured_tsc_mhz > 100.0)
        ? info.measured_tsc_mhz
        : static_cast<double>(info.cpuid_base_mhz);

    if (driver != nullptr && driver->is_open() && base_mhz > 100.0) {
        std::vector<uint64_t> a0(info.logical_cpus.size(), 0);
        std::vector<uint64_t> m0(info.logical_cpus.size(), 0);
        bool all_ok = true;

        for (size_t i = 0; i < info.logical_cpus.size(); ++i) {
            const auto& lc = info.logical_cpus[i];
            auto a = driver->read_msr(MSR_IA32_APERF, lc.group, lc.processor);
            auto m = driver->read_msr(MSR_IA32_MPERF, lc.group, lc.processor);
            if (!a || !m) {
                all_ok = false;
                break;
            }
            a0[i] = *a;
            m0[i] = *m;
        }

        if (all_ok) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            for (size_t i = 0; i < info.logical_cpus.size(); ++i) {
                auto& lc = info.logical_cpus[i];
                auto a1 = driver->read_msr(MSR_IA32_APERF, lc.group, lc.processor);
                auto m1 = driver->read_msr(MSR_IA32_MPERF, lc.group, lc.processor);
                if (a1 && m1 && *m1 > m0[i] && *a1 >= a0[i]) {
                    double ratio = static_cast<double>(*a1 - a0[i]) / static_cast<double>(*m1 - m0[i]);
                    lc.current_mhz = base_mhz * ratio;
                    lc.from_aperf_mperf = true;
                }
            }
            return;
        }
    }

#ifndef _WIN32
    bool read_sysfs = false;
    for (auto& lc : info.logical_cpus) {
        char path[128]{};
        std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%u/cpufreq/scaling_cur_freq", lc.os_index);
        std::ifstream f(path);
        uint64_t khz = 0;
        if (f >> khz && khz > 0) {
            lc.current_mhz = static_cast<double>(khz) / 1000.0;
            lc.from_aperf_mperf = false;
            read_sysfs = true;
        }
    }
    if (read_sysfs) return;
#endif

    // Fallback: calibrated TSC MHz (without Ring-0 APERF/MPERF)
    double tsc_mhz = measure_tsc_mhz(10);
    if (tsc_mhz > 100.0) {
        info.measured_tsc_mhz = tsc_mhz;
    }
    for (auto& lc : info.logical_cpus) {
        lc.current_mhz = info.measured_tsc_mhz;
        lc.from_aperf_mperf = false;
    }
}

} // namespace vortex64
