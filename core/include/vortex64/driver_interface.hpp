#pragma once

#include "vortex64/ioctl.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace vortex64 {

#ifdef _WIN32
using v64_handle_t = HANDLE;
using v64_dword_t = DWORD;
#else
using v64_handle_t = void*;
using v64_dword_t = uint32_t;
#endif

class DriverInterface;

class NamedMutexGuard final {
public:
    NamedMutexGuard() = default;
#ifdef _WIN32
    explicit NamedMutexGuard(HANDLE mutex_handle) noexcept : handle_(mutex_handle) {}
#else
    explicit NamedMutexGuard(bool locked) noexcept : locked_(locked) {}
#endif
    ~NamedMutexGuard();

    NamedMutexGuard(const NamedMutexGuard&) = delete;
    NamedMutexGuard& operator=(const NamedMutexGuard&) = delete;

    NamedMutexGuard(NamedMutexGuard&& other) noexcept;
    NamedMutexGuard& operator=(NamedMutexGuard&& other) noexcept;

#ifdef _WIN32
    [[nodiscard]] bool is_locked() const noexcept { return handle_ != nullptr; }
#else
    [[nodiscard]] bool is_locked() const noexcept { return locked_; }
#endif
    void unlock() noexcept;

private:
#ifdef _WIN32
    HANDLE handle_ = nullptr;
#else
    bool locked_ = false;
#endif
};

class MappedPhysRegion final {
public:
    MappedPhysRegion() = default;
    ~MappedPhysRegion();

    MappedPhysRegion(const MappedPhysRegion&) = delete;
    MappedPhysRegion& operator=(const MappedPhysRegion&) = delete;

    MappedPhysRegion(MappedPhysRegion&& other) noexcept;
    MappedPhysRegion& operator=(MappedPhysRegion&& other) noexcept;

    [[nodiscard]] bool valid() const noexcept { return user_ptr_ != nullptr; }
    [[nodiscard]] void* data() noexcept { return user_ptr_; }
    [[nodiscard]] const void* data() const noexcept { return user_ptr_; }
    [[nodiscard]] uint32_t size() const noexcept { return size_; }

    void unmap() noexcept;

private:
    friend class DriverInterface;
    MappedPhysRegion(DriverInterface* owner, void* ptr, uint32_t size) noexcept
        : owner_(owner), user_ptr_(ptr), size_(size) {}

    DriverInterface* owner_ = nullptr;
    void* user_ptr_ = nullptr;
    uint32_t size_ = 0;
};

class DriverInterface final {
public:
    DriverInterface() = default;
    ~DriverInterface();

    DriverInterface(const DriverInterface&) = delete;
    DriverInterface& operator=(const DriverInterface&) = delete;

    DriverInterface(DriverInterface&& other) noexcept;
    DriverInterface& operator=(DriverInterface&& other) noexcept;

    [[nodiscard]] static std::filesystem::path default_driver_path();
    [[nodiscard]] static bool is_process_elevated() noexcept;

    /// Connects to an already-running HwAccessDriver or installs & starts it via SCManager.
    bool open_or_install(const std::filesystem::path& driver_path = default_driver_path());

    /// Connects only if the driver device is already openable (does not modify SCM).
    bool open_existing();

    /// Closes device handle; if stop_and_delete is true, stops and removes the SCM service.
    void close(bool stop_and_delete = false);

#ifdef _WIN32
    [[nodiscard]] bool is_open() const noexcept { return device_ != INVALID_HANDLE_VALUE; }
#else
    [[nodiscard]] bool is_open() const noexcept { return linux_open_; }
#endif
    [[nodiscard]] v64_dword_t last_error_code() const noexcept { return last_error_; }
    [[nodiscard]] const std::string& last_error_message() const noexcept { return last_error_msg_; }

    /// Cross-tool named mutex synchronization for SMBus, ISA/Super I/O, and PCI config.
    [[nodiscard]] NamedMutexGuard acquire_smbus_lock(v64_dword_t timeout_ms = 2000);
    [[nodiscard]] NamedMutexGuard acquire_isabus_lock(v64_dword_t timeout_ms = 2000);
    [[nodiscard]] NamedMutexGuard acquire_pci_lock(v64_dword_t timeout_ms = 2000);

    /// Driver version & capability query
    [[nodiscard]] std::optional<HWACCESS_VERSION_INFO> get_version();

    /// MSR access (pinned to logical processor inside `group`)
    [[nodiscard]] std::optional<uint64_t> read_msr(uint32_t msr, uint16_t group = 0, uint16_t processor = 0);
    bool write_msr(uint32_t msr, uint64_t value, uint16_t group = 0, uint16_t processor = 0);

    /// Raw I/O port access
    [[nodiscard]] std::optional<uint32_t> read_io_port(uint16_t port, uint8_t width);
    bool write_io_port(uint16_t port, uint8_t width, uint32_t value);

    [[nodiscard]] std::optional<uint8_t>  read_io_u8(uint16_t port);
    [[nodiscard]] std::optional<uint16_t> read_io_u16(uint16_t port);
    [[nodiscard]] std::optional<uint32_t> read_io_u32(uint16_t port);

    bool write_io_u8(uint16_t port, uint8_t value)   { return write_io_port(port, 1, value); }
    bool write_io_u16(uint16_t port, uint16_t value) { return write_io_port(port, 2, value); }
    bool write_io_u32(uint16_t port, uint32_t value) { return write_io_port(port, 4, value); }

    /// Atomic indexed I/O (Super I/O / EC index + data port pair)
    [[nodiscard]] std::optional<uint8_t> read_io_indexed(uint16_t index_port, uint16_t data_port, uint8_t reg_index);
    bool write_io_indexed(uint16_t index_port, uint16_t data_port, uint8_t reg_index, uint8_t value);

    /// PCI / PCIe configuration space access (legacy 0xCF8/0xCFC or MMIO ECAM)
    bool read_pci_config(
        uint16_t segment,
        uint8_t bus,
        uint8_t device,
        uint8_t function,
        uint16_t offset,
        void* out_buffer,
        uint32_t size,
        uint64_t ecam_base = 0
    );

    bool write_pci_config(
        uint16_t segment,
        uint8_t bus,
        uint8_t device,
        uint8_t function,
        uint16_t offset,
        const void* in_buffer,
        uint32_t size,
        uint64_t ecam_base = 0
    );

    [[nodiscard]] std::optional<uint32_t> read_pci_u32(
        uint16_t segment,
        uint8_t bus,
        uint8_t device,
        uint8_t function,
        uint16_t offset,
        uint64_t ecam_base = 0
    );

    /// Physical memory access (chunked safely up to HWACCESS_MAX_PHYS_TRANSFER per IOCTL)
    bool read_phys_mem(
        uint64_t physical_address,
        void* out_buffer,
        uint32_t size,
        HWACCESS_MEMORY_CACHING_TYPE caching_type = HwAccessNonCached
    );

    bool write_phys_mem(
        uint64_t physical_address,
        const void* in_buffer,
        uint32_t size,
        HWACCESS_MEMORY_CACHING_TYPE caching_type = HwAccessNonCached
    );

    [[nodiscard]] std::optional<MappedPhysRegion> map_phys_mem(
        uint64_t physical_address,
        uint32_t size,
        HWACCESS_MEMORY_CACHING_TYPE caching_type = HwAccessNonCached
    );

    bool unmap_phys_mem(void* user_address);

private:
#ifdef _WIN32
    bool open_device_handle();
    bool ensure_service_running(const std::filesystem::path& driver_path);
    bool stop_and_delete_service();
    NamedMutexGuard acquire_named_mutex(const wchar_t* name, DWORD timeout_ms);
    void set_error(DWORD code, const char* context);
    void clear_error() noexcept;

    HANDLE device_ = INVALID_HANDLE_VALUE;
    bool installed_service_ = false;
    bool started_service_ = false;
    DWORD last_error_ = 0;
#else
    bool linux_open_ = false;
    int port_fd_ = -1;
    int mem_fd_ = -1;
    v64_dword_t last_error_ = 0;
#endif
    std::string last_error_msg_;
};

} // namespace vortex64
