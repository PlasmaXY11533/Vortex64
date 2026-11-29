# Vortex64 GNU Make Build Configuration (LLVM-MinGW / Clang x64)
# Builds both Ring-0 kernel driver (hwaccess.sys) and Ring-3 User-Mode binaries.

CC      := clang
CXX     := clang++
WINDRES := llvm-windres

BUILD_DIR := build
BIN_DIR   := $(BUILD_DIR)/bin

# Shared compiler flags
COMMON_WARN := -Wall -Wextra -Werror -Wno-unknown-pragmas
INC_SHARED  := -Iinclude

# ---------------------------------------------------------------------------
# Ring-0 Kernel Driver (hwaccess.sys)
# ---------------------------------------------------------------------------
DRV_SRCS := \
	driver/src/driver.c \
	driver/src/hw_msr.c \
	driver/src/hw_io.c \
	driver/src/hw_pci.c \
	driver/src/hw_physmem.c

DRV_OBJS := $(patsubst driver/src/%.c,$(BUILD_DIR)/driver/%.o,$(DRV_SRCS))
DRV_TARGET := $(BIN_DIR)/hwaccess.sys

# Locate MinGW DDK headers automatically from clang's installation directory
MINGW_DDK_INC := $(shell powershell -NoProfile -Command "(Split-Path (Split-Path (Get-Command clang).Source)) + '/include/ddk'")

DRV_CFLAGS := \
	-target x86_64-w64-windows-gnu \
	-std=c17 -O2 \
	$(COMMON_WARN) \
	-D_KERNEL_MODE=1 \
	-D_AMD64_=1 \
	-DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 \
	-Iinclude -Idriver/src \
	-isystem "$(MINGW_DDK_INC)" \
	-ffreestanding -fno-stack-protector -mno-red-zone \
	-fno-builtin -fno-exceptions -fno-asynchronous-unwind-tables

DRV_LDFLAGS := \
	-target x86_64-w64-windows-gnu \
	-nostdlib \
	-Wl,--subsystem,native \
	-Wl,--entry,DriverEntry \
	-Wl,--image-base,0x1C0000000 \
	-Wl,--file-alignment,4096 \
	-Wl,--major-os-version,10 -Wl,--minor-os-version,0 \
	-Wl,--major-subsystem-version,10 -Wl,--minor-subsystem-version,0 \
	-Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va \
	-Wl,--disable-tsaware -Wl,--strip-all \
	-lntoskrnl -lhal

# ---------------------------------------------------------------------------
# Ring-3 Core Engine + ImGui + GUI + CLI + Tests
# ---------------------------------------------------------------------------
CORE_SRCS := \
	core/src/driver_interface.cpp \
	core/src/cpu_detect.cpp \
	core/src/smbios_acpi.cpp \
	core/src/memory_spd.cpp \
	core/src/gpu_display.cpp \
	core/src/storage_smart.cpp \
	core/src/devices_network.cpp \
	core/src/settings.cpp \
	core/src/software_audit.cpp \
	core/src/security_battery.cpp \
	core/src/report_engine.cpp \
	core/src/auto_updater.cpp
CORE_OBJS := $(patsubst core/src/%.cpp,$(BUILD_DIR)/core/%.o,$(CORE_SRCS))
CORE_LIB  := $(BUILD_DIR)/libvortex64_core.a

SENSORS_SRCS := \
	sensors/src/superio_probe.cpp \
	sensors/src/cpu_gpu_drive_sensors.cpp \
	sensors/src/sensor_outputs.cpp \
	sensors/src/tray_osd.cpp \
	sensors/src/sensor_manager.cpp
SENSORS_OBJS := $(patsubst sensors/src/%.cpp,$(BUILD_DIR)/sensors/%.o,$(SENSORS_SRCS))
SENSORS_LIB  := $(BUILD_DIR)/libvortex64_sensors.a

BENCH_SRCS := \
	benchmarks/src/mem_cache_bench.cpp \
	benchmarks/src/cpu_fpu_bench.cpp \
	benchmarks/src/gpgpu_bench.cpp \
	benchmarks/src/disk_bench.cpp \
	benchmarks/src/stability_test.cpp \
	benchmarks/src/network_bench.cpp
BENCH_OBJS := $(patsubst benchmarks/src/%.cpp,$(BUILD_DIR)/benchmarks/%.o,$(BENCH_SRCS))
BENCH_LIB  := $(BUILD_DIR)/libvortex64_benchmarks.a

IMGUI_DIR  := third_party/imgui
IMGUI_SRCS := \
	$(IMGUI_DIR)/imgui.cpp \
	$(IMGUI_DIR)/imgui_draw.cpp \
	$(IMGUI_DIR)/imgui_tables.cpp \
	$(IMGUI_DIR)/imgui_widgets.cpp \
	$(IMGUI_DIR)/backends/imgui_impl_win32.cpp \
	$(IMGUI_DIR)/backends/imgui_impl_dx11.cpp
IMGUI_OBJS := \
	$(BUILD_DIR)/imgui/imgui.o \
	$(BUILD_DIR)/imgui/imgui_draw.o \
	$(BUILD_DIR)/imgui/imgui_tables.o \
	$(BUILD_DIR)/imgui/imgui_widgets.o \
	$(BUILD_DIR)/imgui/imgui_impl_win32.o \
	$(BUILD_DIR)/imgui/imgui_impl_dx11.o
IMGUI_LIB  := $(BUILD_DIR)/libimgui.a

UI_SRCS   := ui/src/main.cpp ui/src/app.cpp ui/src/monitor_diag.cpp
UI_OBJS   := $(patsubst ui/src/%.cpp,$(BUILD_DIR)/ui/%.o,$(UI_SRCS)) $(BUILD_DIR)/ui/resources.o
UI_TARGET := $(BIN_DIR)/vortex64.exe

CLI_SRCS  := cli/src/main.cpp
CLI_OBJS  := $(BUILD_DIR)/cli/main.o
CLI_TARGET := $(BIN_DIR)/vortex64-cli.exe

TEST_SRCS := tests/test_ioctl_abi.cpp
TEST_OBJS := $(BUILD_DIR)/tests/test_ioctl_abi.o
TEST_TARGET := $(BIN_DIR)/vortex64-tests.exe

USER_CXXFLAGS := \
	-target x86_64-w64-windows-gnu \
	-std=c++20 -O2 \
	$(COMMON_WARN) \
	-DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE \
	-DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 \
	-Iinclude -Icore/include -Isensors/include -Ibenchmarks/include

IMGUI_CXXFLAGS := \
	-target x86_64-w64-windows-gnu \
	-std=c++20 -O2 \
	-DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE \
	-DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 \
	-I$(IMGUI_DIR) -I$(IMGUI_DIR)/backends

USER_LDFLAGS := \
	-target x86_64-w64-windows-gnu \
	-static -municode -ladvapi32 -lkernel32 -luser32 -lsetupapi -lcfgmgr32 -liphlpapi -lws2_32 -lwinhttp -ldxgi -lshell32 -lgdi32 -lwinmm -lpsapi -lcrypt32 -lole32 -loleaut32 -lwbemuuid -ltaskschd -luuid -ld3d11 -ld3dcompiler

UI_LDFLAGS := \
	$(USER_LDFLAGS) -mwindows -ldwmapi -lcomdlg32

.PHONY: all driver user gui tests check clean

all: driver user gui tests

driver: $(DRV_TARGET)

user: $(CLI_TARGET)

gui: $(UI_TARGET)

tests: $(TEST_TARGET)

check: $(TEST_TARGET) $(UI_TARGET)
	$(TEST_TARGET)
	$(UI_TARGET) --smoke-test

$(BIN_DIR) $(BUILD_DIR)/driver $(BUILD_DIR)/core $(BUILD_DIR)/sensors $(BUILD_DIR)/benchmarks $(BUILD_DIR)/imgui $(BUILD_DIR)/ui $(BUILD_DIR)/cli $(BUILD_DIR)/tests:
	@powershell -NoProfile -Command "New-Item -ItemType Directory -Force -Path '$@' | Out-Null"

$(BUILD_DIR)/driver/%.o: driver/src/%.c include/vortex64/ioctl.h driver/src/driver_internal.h | $(BUILD_DIR)/driver
	$(CC) $(DRV_CFLAGS) -c $< -o $@

$(DRV_TARGET): $(DRV_OBJS) | $(BIN_DIR)
	$(CC) $(DRV_OBJS) $(DRV_LDFLAGS) -o $@
	python scripts/set_pe_checksum.py $@

$(BUILD_DIR)/core/%.o: core/src/%.cpp include/vortex64/ioctl.h core/include/vortex64/*.hpp | $(BUILD_DIR)/core
	$(CXX) $(USER_CXXFLAGS) -c $< -o $@

$(CORE_LIB): $(CORE_OBJS)
	llvm-ar rcs $@ $^

$(BUILD_DIR)/sensors/%.o: sensors/src/%.cpp include/vortex64/ioctl.h core/include/vortex64/*.hpp sensors/include/vortex64/*.hpp | $(BUILD_DIR)/sensors
	$(CXX) $(USER_CXXFLAGS) -c $< -o $@

$(SENSORS_LIB): $(SENSORS_OBJS)
	llvm-ar rcs $@ $^

$(BUILD_DIR)/benchmarks/%.o: benchmarks/src/%.cpp include/vortex64/ioctl.h core/include/vortex64/*.hpp benchmarks/include/vortex64/*.hpp | $(BUILD_DIR)/benchmarks
	$(CXX) $(USER_CXXFLAGS) -c $< -o $@

$(BENCH_LIB): $(BENCH_OBJS)
	llvm-ar rcs $@ $^

$(BUILD_DIR)/imgui/%.o: $(IMGUI_DIR)/%.cpp | $(BUILD_DIR)/imgui
	$(CXX) $(IMGUI_CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/imgui/%.o: $(IMGUI_DIR)/backends/%.cpp | $(BUILD_DIR)/imgui
	$(CXX) $(IMGUI_CXXFLAGS) -c $< -o $@

$(IMGUI_LIB): $(IMGUI_OBJS)
	llvm-ar rcs $@ $^

$(BUILD_DIR)/ui/resources.o: ui/src/resources.rc ui/src/resource.h ui/assets/vortex64.ico | $(BUILD_DIR)/ui
	$(WINDRES) -Iui/src -O coff $< -o $@

$(BUILD_DIR)/ui/%.o: ui/src/%.cpp ui/src/app.hpp ui/src/monitor_diag.hpp ui/src/page_hints.hpp ui/src/resource.h include/vortex64/ioctl.h core/include/vortex64/*.hpp sensors/include/vortex64/*.hpp benchmarks/include/vortex64/*.hpp | $(BUILD_DIR)/ui
	$(CXX) $(USER_CXXFLAGS) -I$(IMGUI_DIR) -I$(IMGUI_DIR)/backends -c $< -o $@

$(UI_TARGET): $(UI_OBJS) $(BENCH_LIB) $(SENSORS_LIB) $(CORE_LIB) $(IMGUI_LIB) | $(BIN_DIR)
	$(CXX) $(UI_OBJS) $(BENCH_LIB) $(SENSORS_LIB) $(CORE_LIB) $(IMGUI_LIB) $(UI_LDFLAGS) -o $@

$(BUILD_DIR)/cli/%.o: cli/src/%.cpp include/vortex64/ioctl.h core/include/vortex64/*.hpp sensors/include/vortex64/*.hpp benchmarks/include/vortex64/*.hpp | $(BUILD_DIR)/cli
	$(CXX) $(USER_CXXFLAGS) -c $< -o $@

$(CLI_TARGET): $(CLI_OBJS) $(BENCH_LIB) $(SENSORS_LIB) $(CORE_LIB) | $(BIN_DIR)
	$(CXX) $(CLI_OBJS) $(BENCH_LIB) $(SENSORS_LIB) $(CORE_LIB) $(USER_LDFLAGS) -o $@

$(BUILD_DIR)/tests/%.o: tests/%.cpp include/vortex64/ioctl.h core/include/vortex64/*.hpp sensors/include/vortex64/*.hpp benchmarks/include/vortex64/*.hpp | $(BUILD_DIR)/tests
	$(CXX) $(USER_CXXFLAGS) -c $< -o $@

$(TEST_TARGET): $(TEST_OBJS) $(BENCH_LIB) $(SENSORS_LIB) $(CORE_LIB) | $(BIN_DIR)
	$(CXX) $(TEST_OBJS) $(BENCH_LIB) $(SENSORS_LIB) $(CORE_LIB) $(USER_LDFLAGS) -o $@

clean:
	@powershell -NoProfile -Command "if (Test-Path '$(BUILD_DIR)') { Remove-Item -Recurse -Force '$(BUILD_DIR)' }"
