# Vortex64

High-performance Windows 10/11 x64 system diagnostics, hardware telemetry, sensors, and benchmarking suite (AIDA64 Extreme architecture).

## Architecture

- **`include/vortex64/ioctl.h`** — Shared Ring-0 / Ring-3 C-ABI IOCTL codes and packed structures.
- **`driver/`** — Ring-0 WDM kernel driver (`hwaccess.sys`) providing Admin/SYSTEM-secured access to MSRs (group/processor affinity-pinned), x86/x64 I/O ports & indexed I/O, PCI/PCIe config space (`0xCF8/0xCFC` & MMIO ECAM), and physical memory read/write/user-space mapping (`MmMapIoSpace`).
- **`core/`** — Ring-3 C++20 Hardware Abstraction Layer (`DriverInterface`, SCManager lifecycle, `Global\Access_SMBUS.HTP.Method` / `Global\Access_ISABUS.HTP.Method` / `Global\Access_PCI` mutex synchronization).
- **`sensors/`** — Real-time sensors engine (Phase 3).
- **`benchmarks/`** — Cache/Memory/CPU/GPGPU/Disk benchmarks & stress testing (Phase 5).
- **`ui/`** — Dear ImGui + DirectX 11 UI & SensorPanel (Phase 3/6).
- **`cli/`** — Command-line diagnostics & report runner (`vortex64-cli.exe`).
- **`scripts/setup_dev_driver.ps1`** — Dev test-signing automation (self-signed cert, Trusted Root/Publisher store, `signtool.exe`, `bcdedit /set testsigning on`).

## Build

### Option A: LLVM-MinGW / Clang + GNU Make (both Ring-0 and Ring-3)
```powershell
mingw32-make all
mingw32-make check
```

### Option B: CMake + MSVC / WDK
```powershell
cmake -B build -DVORTEX64_BUILD_DRIVER_MSBUILD=ON
cmake --build build --config Release
ctest --test-dir build --output-on-failure
```

## Test Signing & Driver Setup (Elevated PowerShell)
```powershell
.\scripts\setup_dev_driver.ps1 -DriverPath .\build\bin\hwaccess.sys -EnableTestSigning
```
