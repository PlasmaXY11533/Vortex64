#include "vortex64/driver_interface.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace vortex64 {

#ifdef _WIN32

namespace {

std::string format_win32_error(DWORD code, const char* context) {
    LPWSTR msg_buf = nullptr;
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    DWORD len = FormatMessageW(flags, nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                               reinterpret_cast<LPWSTR>(&msg_buf), 0, nullptr);
    std::string out = context ? std::string(context) + ": " : std::string();
    if (len > 0 && msg_buf != nullptr) {
        int utf8_len = WideCharToMultiByte(CP_UTF8, 0, msg_buf, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
        if (utf8_len > 0) {
            std::string sys_msg(static_cast<size_t>(utf8_len), '\0');
            WideCharToMultiByte(CP_UTF8, 0, msg_buf, static_cast<int>(len), sys_msg.data(), utf8_len, nullptr, nullptr);
            while (!sys_msg.empty() && (sys_msg.back() == '\r' || sys_msg.back() == '\n' || sys_msg.back() == ' ' || sys_msg.back() == '\0')) {
                sys_msg.pop_back();
            }
            out += sys_msg;
        }
        LocalFree(msg_buf);
    } else {
        out += "Win32 error " + std::to_string(code);
    }
    return out;
}

class ScHandleGuard final {
public:
    explicit ScHandleGuard(SC_HANDLE h = nullptr) noexcept : handle_(h) {}
    ~ScHandleGuard() { reset(); }

    ScHandleGuard(const ScHandleGuard&) = delete;
    ScHandleGuard& operator=(const ScHandleGuard&) = delete;

    [[nodiscard]] SC_HANDLE get() const noexcept { return handle_; }
    [[nodiscard]] explicit operator bool() const noexcept { return handle_ != nullptr; }

    void reset(SC_HANDLE h = nullptr) noexcept {
        if (handle_ != nullptr) {
            CloseServiceHandle(handle_);
        }
        handle_ = h;
    }

private:
    SC_HANDLE handle_ = nullptr;
};

} // namespace

// =========================================================================
// NamedMutexGuard
// =========================================================================

NamedMutexGuard::~NamedMutexGuard() {
    unlock();
}

NamedMutexGuard::NamedMutexGuard(NamedMutexGuard&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)) {}

NamedMutexGuard& NamedMutexGuard::operator=(NamedMutexGuard&& other) noexcept {
    if (this != &other) {
        unlock();
        handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
}

void NamedMutexGuard::unlock() noexcept {
    if (handle_ != nullptr) {
        ReleaseMutex(handle_);
        CloseHandle(handle_);
        handle_ = nullptr;
    }
}

// =========================================================================
// MappedPhysRegion
// =========================================================================

MappedPhysRegion::~MappedPhysRegion() {
    unmap();
}

MappedPhysRegion::MappedPhysRegion(MappedPhysRegion&& other) noexcept
    : owner_(std::exchange(other.owner_, nullptr))
    , user_ptr_(std::exchange(other.user_ptr_, nullptr))
    , size_(std::exchange(other.size_, 0)) {}

MappedPhysRegion& MappedPhysRegion::operator=(MappedPhysRegion&& other) noexcept {
    if (this != &other) {
        unmap();
        owner_ = std::exchange(other.owner_, nullptr);
        user_ptr_ = std::exchange(other.user_ptr_, nullptr);
        size_ = std::exchange(other.size_, 0);
    }
    return *this;
}

void MappedPhysRegion::unmap() noexcept {
    if (owner_ != nullptr && user_ptr_ != nullptr) {
        owner_->unmap_phys_mem(user_ptr_);
    }
    owner_ = nullptr;
    user_ptr_ = nullptr;
    size_ = 0;
}

// =========================================================================
// DriverInterface Lifecycle
// =========================================================================

DriverInterface::~DriverInterface() {
    close(false);
}

DriverInterface::DriverInterface(DriverInterface&& other) noexcept
    : device_(std::exchange(other.device_, INVALID_HANDLE_VALUE))
    , installed_service_(std::exchange(other.installed_service_, false))
    , started_service_(std::exchange(other.started_service_, false))
    , last_error_(std::exchange(other.last_error_, 0))
    , last_error_msg_(std::move(other.last_error_msg_)) {}

DriverInterface& DriverInterface::operator=(DriverInterface&& other) noexcept {
    if (this != &other) {
        close(false);
        device_ = std::exchange(other.device_, INVALID_HANDLE_VALUE);
        installed_service_ = std::exchange(other.installed_service_, false);
        started_service_ = std::exchange(other.started_service_, false);
        last_error_ = std::exchange(other.last_error_, 0);
        last_error_msg_ = std::move(other.last_error_msg_);
    }
    return *this;
}

std::filesystem::path DriverInterface::default_driver_path() {
    wchar_t module_path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, module_path, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        std::filesystem::path exe_dir = std::filesystem::path(module_path).parent_path();
        auto candidate = exe_dir / HWACCESS_DRIVER_FILENAME;
        if (std::filesystem::exists(candidate)) {
            return candidate;
        }
    }
    return std::filesystem::current_path() / HWACCESS_DRIVER_FILENAME;
}

bool DriverInterface::is_process_elevated() noexcept {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elevation{};
    DWORD ret_len = 0;
    BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &ret_len);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

void DriverInterface::set_error(DWORD code, const char* context) {
    last_error_ = code;
    last_error_msg_ = format_win32_error(code, context);
}

void DriverInterface::clear_error() noexcept {
    last_error_ = 0;
    last_error_msg_.clear();
}

bool DriverInterface::open_device_handle() {
    HANDLE h = CreateFileW(
        HWACCESS_USERMODE_PATH,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (h == INVALID_HANDLE_VALUE) {
        set_error(GetLastError(), "CreateFileW(\\\\.\\HwAccessDriver)");
        return false;
    }

    device_ = h;
    auto ver = get_version();
    if (!ver.has_value()) {
        CloseHandle(device_);
        device_ = INVALID_HANDLE_VALUE;
        return false;
    }

    if (ver->abi_version != HWACCESS_ABI_VERSION) {
        CloseHandle(device_);
        device_ = INVALID_HANDLE_VALUE;
        last_error_ = ERROR_REVISION_MISMATCH;
        last_error_msg_ = "Driver ABI version mismatch";
        return false;
    }

    clear_error();
    return true;
}

bool DriverInterface::open_existing() {
    close(false);
    return open_device_handle();
}

bool DriverInterface::ensure_service_running(const std::filesystem::path& driver_path) {
    std::error_code ec;
    std::filesystem::path abs_path = std::filesystem::absolute(driver_path, ec);
    if (ec || !std::filesystem::exists(abs_path, ec)) {
        set_error(ERROR_FILE_NOT_FOUND, "Driver binary hwaccess.sys not found");
        return false;
    }

    ScHandleGuard scm(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS));
    if (!scm) {
        set_error(GetLastError(), "OpenSCManagerW");
        return false;
    }

    std::wstring bin_path = abs_path.wstring();
    ScHandleGuard svc(OpenServiceW(scm.get(), HWACCESS_SERVICE_NAME, SERVICE_ALL_ACCESS));

    if (!svc) {
        DWORD err = GetLastError();
        if (err != ERROR_SERVICE_DOES_NOT_EXIST) {
            set_error(err, "OpenServiceW");
            return false;
        }

        svc.reset(CreateServiceW(
            scm.get(),
            HWACCESS_SERVICE_NAME,
            L"Vortex64 Hardware Access Driver",
            SERVICE_ALL_ACCESS,
            SERVICE_KERNEL_DRIVER,
            SERVICE_DEMAND_START,
            SERVICE_ERROR_NORMAL,
            bin_path.c_str(),
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr
        ));
        if (!svc) {
            set_error(GetLastError(), "CreateServiceW");
            return false;
        }
        installed_service_ = true;
    }

    SERVICE_STATUS_PROCESS ssp{};
    DWORD bytes_needed = 0;
    if (!QueryServiceStatusEx(svc.get(), SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp),
                              sizeof(ssp), &bytes_needed)) {
        set_error(GetLastError(), "QueryServiceStatusEx");
        return false;
    }

    if (ssp.dwCurrentState == SERVICE_RUNNING) {
        return true;
    }

    // Ensure service binary path points to our resolved driver binary when stopped
    if (!installed_service_) {
        ChangeServiceConfigW(
            svc.get(),
            SERVICE_KERNEL_DRIVER,
            SERVICE_DEMAND_START,
            SERVICE_ERROR_NORMAL,
            bin_path.c_str(),
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr
        );
    }

    if (!StartServiceW(svc.get(), 0, nullptr)) {
        DWORD start_err = GetLastError();
        if (start_err != ERROR_SERVICE_ALREADY_RUNNING) {
            set_error(start_err, "StartServiceW");
            return false;
        }
    } else {
        started_service_ = true;
    }

    for (int attempt = 0; attempt < 50; ++attempt) {
        if (!QueryServiceStatusEx(svc.get(), SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp),
                                  sizeof(ssp), &bytes_needed)) {
            set_error(GetLastError(), "QueryServiceStatusEx");
            return false;
        }
        if (ssp.dwCurrentState == SERVICE_RUNNING) {
            return true;
        }
        if (ssp.dwCurrentState == SERVICE_STOPPED) {
            set_error(ERROR_SERVICE_NOT_ACTIVE, "Service entered STOPPED state after StartServiceW");
            return false;
        }
        Sleep(100);
    }

    set_error(ERROR_TIMEOUT, "Timed out waiting for HwAccessDriver to start");
    return false;
}

bool DriverInterface::stop_and_delete_service() {
    ScHandleGuard scm(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS));
    if (!scm) {
        set_error(GetLastError(), "OpenSCManagerW");
        return false;
    }

    ScHandleGuard svc(OpenServiceW(scm.get(), HWACCESS_SERVICE_NAME, SERVICE_ALL_ACCESS));
    if (!svc) {
        DWORD err = GetLastError();
        if (err == ERROR_SERVICE_DOES_NOT_EXIST) {
            installed_service_ = false;
            started_service_ = false;
            return true;
        }
        set_error(err, "OpenServiceW");
        return false;
    }

    SERVICE_STATUS status{};
    if (ControlService(svc.get(), SERVICE_CONTROL_STOP, &status)) {
        for (int attempt = 0; attempt < 50; ++attempt) {
            SERVICE_STATUS_PROCESS ssp{};
            DWORD bytes_needed = 0;
            if (!QueryServiceStatusEx(svc.get(), SC_STATUS_PROCESS_INFO,
                                      reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytes_needed)) {
                break;
            }
            if (ssp.dwCurrentState == SERVICE_STOPPED) {
                break;
            }
            Sleep(100);
        }
    }

    BOOL deleted = DeleteService(svc.get());
    if (!deleted) {
        DWORD err = GetLastError();
        if (err != ERROR_SERVICE_MARKED_FOR_DELETE) {
            set_error(err, "DeleteService");
            return false;
        }
    }

    installed_service_ = false;
    started_service_ = false;
    return true;
}

bool DriverInterface::open_or_install(const std::filesystem::path& driver_path) {
    close(false);

    if (open_device_handle()) {
        return true;
    }

    if (!ensure_service_running(driver_path)) {
        return false;
    }

    return open_device_handle();
}

void DriverInterface::close(bool stop_and_delete) {
    if (device_ != INVALID_HANDLE_VALUE) {
        CloseHandle(device_);
        device_ = INVALID_HANDLE_VALUE;
    }
    if (stop_and_delete) {
        stop_and_delete_service();
    }
}

// =========================================================================
// Hardware Bus Named Mutexes
// =========================================================================

NamedMutexGuard DriverInterface::acquire_named_mutex(const wchar_t* name, DWORD timeout_ms) {
    HANDLE mtx = CreateMutexW(nullptr, FALSE, name);
    if (mtx == nullptr) {
        mtx = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, name);
        if (mtx == nullptr) {
            set_error(GetLastError(), "CreateMutexW/OpenMutexW");
            return NamedMutexGuard{};
        }
    }

    DWORD wait = WaitForSingleObject(mtx, timeout_ms);
    if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) {
        return NamedMutexGuard(mtx);
    }

    DWORD err = (wait == WAIT_TIMEOUT) ? WAIT_TIMEOUT : GetLastError();
    CloseHandle(mtx);
    set_error(err, "WaitForSingleObject(bus mutex)");
    return NamedMutexGuard{};
}

NamedMutexGuard DriverInterface::acquire_smbus_lock(DWORD timeout_ms) {
    return acquire_named_mutex(HWACCESS_MUTEX_SMBUS, timeout_ms);
}

NamedMutexGuard DriverInterface::acquire_isabus_lock(DWORD timeout_ms) {
    return acquire_named_mutex(HWACCESS_MUTEX_ISABUS, timeout_ms);
}

NamedMutexGuard DriverInterface::acquire_pci_lock(DWORD timeout_ms) {
    return acquire_named_mutex(HWACCESS_MUTEX_PCI, timeout_ms);
}

// =========================================================================
// IOCTL Wrappers
// =========================================================================

std::optional<HWACCESS_VERSION_INFO> DriverInterface::get_version() {
    if (!is_open()) {
        set_error(ERROR_INVALID_HANDLE, "Driver handle is not open");
        return std::nullopt;
    }

    HWACCESS_VERSION_INFO info{};
    DWORD bytes = 0;
    if (!DeviceIoControl(device_, IOCTL_HWACCESS_GET_VERSION, nullptr, 0,
                         &info, sizeof(info), &bytes, nullptr)) {
        set_error(GetLastError(), "IOCTL_HWACCESS_GET_VERSION");
        return std::nullopt;
    }
    if (bytes < sizeof(info)) {
        set_error(ERROR_BAD_LENGTH, "IOCTL_HWACCESS_GET_VERSION short read");
        return std::nullopt;
    }
    clear_error();
    return info;
}

std::optional<uint64_t> DriverInterface::read_msr(uint32_t msr, uint16_t group, uint16_t processor) {
    if (!is_open()) {
        set_error(ERROR_INVALID_HANDLE, "Driver handle is not open");
        return std::nullopt;
    }

    HWACCESS_MSR_READ_REQ req{msr, group, processor};
    HWACCESS_MSR_VALUE resp{};
    DWORD bytes = 0;
    if (!DeviceIoControl(device_, IOCTL_HWACCESS_READ_MSR, &req, sizeof(req),
                         &resp, sizeof(resp), &bytes, nullptr)) {
        set_error(GetLastError(), "IOCTL_HWACCESS_READ_MSR");
        return std::nullopt;
    }
    clear_error();
    return resp.value;
}

bool DriverInterface::write_msr(uint32_t msr, uint64_t value, uint16_t group, uint16_t processor) {
    if (!is_open()) {
        set_error(ERROR_INVALID_HANDLE, "Driver handle is not open");
        return false;
    }

    HWACCESS_MSR_WRITE_REQ req{msr, group, processor, value};
    DWORD bytes = 0;
    if (!DeviceIoControl(device_, IOCTL_HWACCESS_WRITE_MSR, &req, sizeof(req),
                         nullptr, 0, &bytes, nullptr)) {
        set_error(GetLastError(), "IOCTL_HWACCESS_WRITE_MSR");
        return false;
    }
    clear_error();
    return true;
}

std::optional<uint32_t> DriverInterface::read_io_port(uint16_t port, uint8_t width) {
    if (!is_open()) {
        set_error(ERROR_INVALID_HANDLE, "Driver handle is not open");
        return std::nullopt;
    }

    HWACCESS_IO_PORT_READ_REQ req{port, width, 0};
    HWACCESS_IO_PORT_VALUE resp{};
    DWORD bytes = 0;
    if (!DeviceIoControl(device_, IOCTL_HWACCESS_READ_IO_PORT, &req, sizeof(req),
                         &resp, sizeof(resp), &bytes, nullptr)) {
        set_error(GetLastError(), "IOCTL_HWACCESS_READ_IO_PORT");
        return std::nullopt;
    }
    clear_error();
    return resp.value;
}

bool DriverInterface::write_io_port(uint16_t port, uint8_t width, uint32_t value) {
    if (!is_open()) {
        set_error(ERROR_INVALID_HANDLE, "Driver handle is not open");
        return false;
    }

    HWACCESS_IO_PORT_WRITE_REQ req{port, width, 0, value};
    DWORD bytes = 0;
    if (!DeviceIoControl(device_, IOCTL_HWACCESS_WRITE_IO_PORT, &req, sizeof(req),
                         nullptr, 0, &bytes, nullptr)) {
        set_error(GetLastError(), "IOCTL_HWACCESS_WRITE_IO_PORT");
        return false;
    }
    clear_error();
    return true;
}

std::optional<uint8_t> DriverInterface::read_io_u8(uint16_t port) {
    auto v = read_io_port(port, 1);
    if (!v.has_value()) return std::nullopt;
    return static_cast<uint8_t>(*v & 0xFFU);
}

std::optional<uint16_t> DriverInterface::read_io_u16(uint16_t port) {
    auto v = read_io_port(port, 2);
    if (!v.has_value()) return std::nullopt;
    return static_cast<uint16_t>(*v & 0xFFFFU);
}

std::optional<uint32_t> DriverInterface::read_io_u32(uint16_t port) {
    return read_io_port(port, 4);
}

std::optional<uint8_t> DriverInterface::read_io_indexed(uint16_t index_port, uint16_t data_port, uint8_t reg_index) {
    if (!is_open()) {
        set_error(ERROR_INVALID_HANDLE, "Driver handle is not open");
        return std::nullopt;
    }

    HWACCESS_IO_INDEXED_REQ req{index_port, data_port, reg_index, 0, 0};
    HWACCESS_IO_INDEXED_REQ resp{};
    DWORD bytes = 0;
    if (!DeviceIoControl(device_, IOCTL_HWACCESS_READ_IO_INDEXED, &req, sizeof(req),
                         &resp, sizeof(resp), &bytes, nullptr)) {
        set_error(GetLastError(), "IOCTL_HWACCESS_READ_IO_INDEXED");
        return std::nullopt;
    }
    clear_error();
    return resp.value;
}

bool DriverInterface::write_io_indexed(uint16_t index_port, uint16_t data_port, uint8_t reg_index, uint8_t value) {
    if (!is_open()) {
        set_error(ERROR_INVALID_HANDLE, "Driver handle is not open");
        return false;
    }

    HWACCESS_IO_INDEXED_REQ req{index_port, data_port, reg_index, value, 0};
    DWORD bytes = 0;
    if (!DeviceIoControl(device_, IOCTL_HWACCESS_WRITE_IO_INDEXED, &req, sizeof(req),
                         nullptr, 0, &bytes, nullptr)) {
        set_error(GetLastError(), "IOCTL_HWACCESS_WRITE_IO_INDEXED");
        return false;
    }
    clear_error();
    return true;
}

bool DriverInterface::read_pci_config(
    uint16_t segment,
    uint8_t bus,
    uint8_t device,
    uint8_t function,
    uint16_t offset,
    void* out_buffer,
    uint32_t size,
    uint64_t ecam_base
) {
    if (!is_open()) {
        set_error(ERROR_INVALID_HANDLE, "Driver handle is not open");
        return false;
    }
    if (out_buffer == nullptr || size == 0 || size > HWACCESS_MAX_PCI_CONFIG_LEN) {
        set_error(ERROR_INVALID_PARAMETER, "read_pci_config invalid buffer/size");
        return false;
    }

    HWACCESS_PCI_CONFIG_REQ req{};
    req.ecam_base = ecam_base;
    req.segment = segment;
    req.bus = bus;
    req.device = device;
    req.function = function;
    req.offset = offset;
    req.size = size;

    DWORD bytes = 0;
    if (!DeviceIoControl(device_, IOCTL_HWACCESS_READ_PCI_CONFIG, &req, sizeof(req),
                         out_buffer, size, &bytes, nullptr)) {
        set_error(GetLastError(), "IOCTL_HWACCESS_READ_PCI_CONFIG");
        return false;
    }
    clear_error();
    return bytes == size;
}

bool DriverInterface::write_pci_config(
    uint16_t segment,
    uint8_t bus,
    uint8_t device,
    uint8_t function,
    uint16_t offset,
    const void* in_buffer,
    uint32_t size,
    uint64_t ecam_base
) {
    if (!is_open()) {
        set_error(ERROR_INVALID_HANDLE, "Driver handle is not open");
        return false;
    }
    if (in_buffer == nullptr || size == 0 || size > HWACCESS_MAX_PCI_CONFIG_LEN) {
        set_error(ERROR_INVALID_PARAMETER, "write_pci_config invalid buffer/size");
        return false;
    }

    std::vector<uint8_t> packet(sizeof(HWACCESS_PCI_WRITE_REQ) + size);
    auto* hdr = reinterpret_cast<HWACCESS_PCI_WRITE_REQ*>(packet.data());
    hdr->ecam_base = ecam_base;
    hdr->segment = segment;
    hdr->bus = bus;
    hdr->device = device;
    hdr->function = function;
    hdr->reserved = 0;
    hdr->offset = offset;
    hdr->size = size;
    std::memcpy(packet.data() + sizeof(HWACCESS_PCI_WRITE_REQ), in_buffer, size);

    DWORD bytes = 0;
    if (!DeviceIoControl(device_, IOCTL_HWACCESS_WRITE_PCI_CONFIG,
                         packet.data(), static_cast<DWORD>(packet.size()),
                         nullptr, 0, &bytes, nullptr)) {
        set_error(GetLastError(), "IOCTL_HWACCESS_WRITE_PCI_CONFIG");
        return false;
    }
    clear_error();
    return true;
}

std::optional<uint32_t> DriverInterface::read_pci_u32(
    uint16_t segment,
    uint8_t bus,
    uint8_t device,
    uint8_t function,
    uint16_t offset,
    uint64_t ecam_base
) {
    uint32_t value = 0;
    if (!read_pci_config(segment, bus, device, function, offset, &value, sizeof(value), ecam_base)) {
        return std::nullopt;
    }
    return value;
}

bool DriverInterface::read_phys_mem(
    uint64_t physical_address,
    void* out_buffer,
    uint32_t size,
    HWACCESS_MEMORY_CACHING_TYPE caching_type
) {
    if (!is_open()) {
        set_error(ERROR_INVALID_HANDLE, "Driver handle is not open");
        return false;
    }
    if (out_buffer == nullptr || size == 0) {
        set_error(ERROR_INVALID_PARAMETER, "read_phys_mem invalid buffer/size");
        return false;
    }

    auto* dst = static_cast<uint8_t*>(out_buffer);
    uint32_t offset = 0;
    while (offset < size) {
        uint32_t chunk = std::min<uint32_t>(size - offset, HWACCESS_MAX_PHYS_TRANSFER);
        HWACCESS_PHYS_MEM_REQ req{};
        req.physical_address = physical_address + offset;
        req.size = chunk;
        req.caching_type = static_cast<uint32_t>(caching_type);

        DWORD bytes = 0;
        if (!DeviceIoControl(device_, IOCTL_HWACCESS_READ_PHYS_MEM, &req, sizeof(req),
                             dst + offset, chunk, &bytes, nullptr)) {
            set_error(GetLastError(), "IOCTL_HWACCESS_READ_PHYS_MEM");
            return false;
        }
        if (bytes != chunk) {
            set_error(ERROR_BAD_LENGTH, "IOCTL_HWACCESS_READ_PHYS_MEM short read");
            return false;
        }
        offset += chunk;
    }

    clear_error();
    return true;
}

bool DriverInterface::write_phys_mem(
    uint64_t physical_address,
    const void* in_buffer,
    uint32_t size,
    HWACCESS_MEMORY_CACHING_TYPE caching_type
) {
    if (!is_open()) {
        set_error(ERROR_INVALID_HANDLE, "Driver handle is not open");
        return false;
    }
    if (in_buffer == nullptr || size == 0) {
        set_error(ERROR_INVALID_PARAMETER, "write_phys_mem invalid buffer/size");
        return false;
    }

    const auto* src = static_cast<const uint8_t*>(in_buffer);
    uint32_t offset = 0;
    while (offset < size) {
        uint32_t chunk = std::min<uint32_t>(size - offset, HWACCESS_MAX_PHYS_TRANSFER);
        std::vector<uint8_t> packet(sizeof(HWACCESS_PHYS_MEM_WRITE_REQ) + chunk);
        auto* hdr = reinterpret_cast<HWACCESS_PHYS_MEM_WRITE_REQ*>(packet.data());
        hdr->physical_address = physical_address + offset;
        hdr->size = chunk;
        hdr->caching_type = static_cast<uint32_t>(caching_type);
        std::memcpy(packet.data() + sizeof(HWACCESS_PHYS_MEM_WRITE_REQ), src + offset, chunk);

        DWORD bytes = 0;
        if (!DeviceIoControl(device_, IOCTL_HWACCESS_WRITE_PHYS_MEM,
                             packet.data(), static_cast<DWORD>(packet.size()),
                             nullptr, 0, &bytes, nullptr)) {
            set_error(GetLastError(), "IOCTL_HWACCESS_WRITE_PHYS_MEM");
            return false;
        }
        offset += chunk;
    }

    clear_error();
    return true;
}

std::optional<MappedPhysRegion> DriverInterface::map_phys_mem(
    uint64_t physical_address,
    uint32_t size,
    HWACCESS_MEMORY_CACHING_TYPE caching_type
) {
    if (!is_open()) {
        set_error(ERROR_INVALID_HANDLE, "Driver handle is not open");
        return std::nullopt;
    }
    if (size == 0) {
        set_error(ERROR_INVALID_PARAMETER, "map_phys_mem size cannot be zero");
        return std::nullopt;
    }

    HWACCESS_PHYS_MAP_REQ req{};
    req.physical_address = physical_address;
    req.size = size;
    req.caching_type = static_cast<uint32_t>(caching_type);

    HWACCESS_PHYS_MAP_RESP resp{};
    DWORD bytes = 0;
    if (!DeviceIoControl(device_, IOCTL_HWACCESS_MAP_PHYS_MEM, &req, sizeof(req),
                         &resp, sizeof(resp), &bytes, nullptr)) {
        set_error(GetLastError(), "IOCTL_HWACCESS_MAP_PHYS_MEM");
        return std::nullopt;
    }

    clear_error();
    return MappedPhysRegion(
        this,
        reinterpret_cast<void*>(static_cast<uintptr_t>(resp.user_address)),
        resp.mapped_size
    );
}

bool DriverInterface::unmap_phys_mem(void* user_address) {
    if (!is_open() || user_address == nullptr) {
        return false;
    }

    HWACCESS_PHYS_UNMAP_REQ req{};
    req.user_address = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(user_address));

    DWORD bytes = 0;
    if (!DeviceIoControl(device_, IOCTL_HWACCESS_UNMAP_PHYS_MEM, &req, sizeof(req),
                         nullptr, 0, &bytes, nullptr)) {
        set_error(GetLastError(), "IOCTL_HWACCESS_UNMAP_PHYS_MEM");
        return false;
    }
    clear_error();
    return true;
}

#else // Linux / Arch native sysfs + /dev/cpu/*/msr + /dev/port + /dev/mem implementation



namespace {
std::mutex g_linux_smbus_mtx;
std::mutex g_linux_isabus_mtx;
std::mutex g_linux_pci_mtx;
} // namespace

NamedMutexGuard::~NamedMutexGuard() { unlock(); }
NamedMutexGuard::NamedMutexGuard(NamedMutexGuard&& other) noexcept : locked_(other.locked_) { other.locked_ = false; }
NamedMutexGuard& NamedMutexGuard::operator=(NamedMutexGuard&& other) noexcept {
    if (this != &other) { unlock(); locked_ = other.locked_; other.locked_ = false; }
    return *this;
}
void NamedMutexGuard::unlock() noexcept { locked_ = false; }

MappedPhysRegion::~MappedPhysRegion() { unmap(); }
MappedPhysRegion::MappedPhysRegion(MappedPhysRegion&& other) noexcept
    : owner_(other.owner_), user_ptr_(other.user_ptr_), size_(other.size_) {
    other.owner_ = nullptr; other.user_ptr_ = nullptr; other.size_ = 0;
}
MappedPhysRegion& MappedPhysRegion::operator=(MappedPhysRegion&& other) noexcept {
    if (this != &other) {
        unmap();
        owner_ = other.owner_; user_ptr_ = other.user_ptr_; size_ = other.size_;
        other.owner_ = nullptr; other.user_ptr_ = nullptr; other.size_ = 0;
    }
    return *this;
}
void MappedPhysRegion::unmap() noexcept {
    if (user_ptr_ != nullptr && size_ > 0) {
        munmap(user_ptr_, size_);
        user_ptr_ = nullptr; size_ = 0; owner_ = nullptr;
    }
}

DriverInterface::~DriverInterface() { close(false); }
DriverInterface::DriverInterface(DriverInterface&& other) noexcept
    : linux_open_(other.linux_open_), port_fd_(other.port_fd_), mem_fd_(other.mem_fd_),
      last_error_(other.last_error_), last_error_msg_(std::move(other.last_error_msg_)) {
    other.linux_open_ = false; other.port_fd_ = -1; other.mem_fd_ = -1;
}
DriverInterface& DriverInterface::operator=(DriverInterface&& other) noexcept {
    if (this != &other) {
        close(false);
        linux_open_ = other.linux_open_; port_fd_ = other.port_fd_; mem_fd_ = other.mem_fd_;
        last_error_ = other.last_error_; last_error_msg_ = std::move(other.last_error_msg_);
        other.linux_open_ = false; other.port_fd_ = -1; other.mem_fd_ = -1;
    }
    return *this;
}

std::filesystem::path DriverInterface::default_driver_path() {
    return "/dev/cpu/0/msr";
}

bool DriverInterface::is_process_elevated() noexcept {
    return geteuid() == 0;
}

bool DriverInterface::open_or_install(const std::filesystem::path&) {
    if (!is_process_elevated()) {
        last_error_ = EACCES;
        last_error_msg_ = "Root privileges required (run with sudo/pkexec for /dev/cpu/msr and /dev/port)";
        return false;
    }
    if (access("/dev/cpu/0/msr", R_OK) != 0) {
        int rc = std::system("modprobe msr 2>/dev/null");
        (void)rc;
    }
    return open_existing();
}

bool DriverInterface::open_existing() {
    close(false);
    if (access("/dev/cpu/0/msr", R_OK) == 0 || access("/sys/bus/pci/devices", R_OK) == 0) {
        if (is_process_elevated()) {
            port_fd_ = open("/dev/port", O_RDWR);
            mem_fd_ = open("/dev/mem", O_RDONLY);
            linux_open_ = (access("/dev/cpu/0/msr", R_OK) == 0 || port_fd_ >= 0 || mem_fd_ >= 0);
        }
    }
    if (!linux_open_) {
        last_error_ = errno ? static_cast<v64_dword_t>(errno) : EACCES;
        last_error_msg_ = is_process_elevated()
            ? "Linux msr/port interfaces unavailable"
            : "Non-root user: using Linux sysfs Ring-3 telemetry";
    } else {
        last_error_ = 0;
        last_error_msg_.clear();
    }
    return linux_open_;
}

void DriverInterface::close(bool) {
    if (port_fd_ >= 0) { ::close(port_fd_); port_fd_ = -1; }
    if (mem_fd_ >= 0) { ::close(mem_fd_); mem_fd_ = -1; }
    linux_open_ = false;
}

NamedMutexGuard DriverInterface::acquire_smbus_lock(v64_dword_t) { std::lock_guard<std::mutex> lk(g_linux_smbus_mtx); return NamedMutexGuard(true); }
NamedMutexGuard DriverInterface::acquire_isabus_lock(v64_dword_t) { std::lock_guard<std::mutex> lk(g_linux_isabus_mtx); return NamedMutexGuard(true); }
NamedMutexGuard DriverInterface::acquire_pci_lock(v64_dword_t) { std::lock_guard<std::mutex> lk(g_linux_pci_mtx); return NamedMutexGuard(true); }

std::optional<HWACCESS_VERSION_INFO> DriverInterface::get_version() {
    if (!is_open()) return std::nullopt;
    HWACCESS_VERSION_INFO v{};
    v.abi_version = HWACCESS_ABI_VERSION;
    v.major = HWACCESS_VERSION_MAJOR;
    v.minor = HWACCESS_VERSION_MINOR;
    v.patch = HWACCESS_VERSION_PATCH;
    if (access("/dev/cpu/0/msr", R_OK) == 0) v.capabilities |= HWACCESS_CAP_MSR;
    if (port_fd_ >= 0) v.capabilities |= HWACCESS_CAP_IO_PORT;
    if (access("/sys/bus/pci/devices", R_OK) == 0) v.capabilities |= HWACCESS_CAP_PCI_LEGACY | HWACCESS_CAP_PCI_ECAM;
    if (mem_fd_ >= 0) v.capabilities |= HWACCESS_CAP_PHYS_MEM | HWACCESS_CAP_PHYS_MAP;
    return v;
}

std::optional<uint64_t> DriverInterface::read_msr(uint32_t msr, uint16_t, uint16_t processor) {
    if (!is_open()) return std::nullopt;
    char path[64]{};
    std::snprintf(path, sizeof(path), "/dev/cpu/%u/msr", processor);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return std::nullopt;
    uint64_t val = 0;
    ssize_t n = pread(fd, &val, sizeof(val), static_cast<off_t>(msr));
    ::close(fd);
    if (n != sizeof(val)) return std::nullopt;
    return val;
}

bool DriverInterface::write_msr(uint32_t msr, uint64_t value, uint16_t, uint16_t processor) {
    if (!is_open()) return false;
    char path[64]{};
    std::snprintf(path, sizeof(path), "/dev/cpu/%u/msr", processor);
    int fd = open(path, O_WRONLY);
    if (fd < 0) return false;
    ssize_t n = pwrite(fd, &value, sizeof(value), static_cast<off_t>(msr));
    ::close(fd);
    return n == sizeof(value);
}

std::optional<uint32_t> DriverInterface::read_io_port(uint16_t port, uint8_t width) {
    if (port_fd_ < 0 || (width != 1 && width != 2 && width != 4)) return std::nullopt;
    uint32_t val = 0;
    if (pread(port_fd_, &val, width, static_cast<off_t>(port)) != width) return std::nullopt;
    return val;
}

bool DriverInterface::write_io_port(uint16_t port, uint8_t width, uint32_t value) {
    if (port_fd_ < 0 || (width != 1 && width != 2 && width != 4)) return false;
    return pwrite(port_fd_, &value, width, static_cast<off_t>(port)) == width;
}

std::optional<uint8_t> DriverInterface::read_io_u8(uint16_t port) {
    if (auto v = read_io_port(port, 1)) return static_cast<uint8_t>(*v & 0xFFU);
    return std::nullopt;
}
std::optional<uint16_t> DriverInterface::read_io_u16(uint16_t port) {
    if (auto v = read_io_port(port, 2)) return static_cast<uint16_t>(*v & 0xFFFFU);
    return std::nullopt;
}
std::optional<uint32_t> DriverInterface::read_io_u32(uint16_t port) {
    return read_io_port(port, 4);
}

std::optional<uint8_t> DriverInterface::read_io_indexed(uint16_t index_port, uint16_t data_port, uint8_t reg_index) {
    if (!write_io_u8(index_port, reg_index)) return std::nullopt;
    return read_io_u8(data_port);
}
bool DriverInterface::write_io_indexed(uint16_t index_port, uint16_t data_port, uint8_t reg_index, uint8_t value) {
    return write_io_u8(index_port, reg_index) && write_io_u8(data_port, value);
}

bool DriverInterface::read_pci_config(
    uint16_t segment, uint8_t bus, uint8_t device, uint8_t function,
    uint16_t offset, void* out_buffer, uint32_t size, uint64_t
) {
    if (!out_buffer || size == 0) return false;
    char path[128]{};
    std::snprintf(path, sizeof(path), "/sys/bus/pci/devices/%04x:%02x:%02x.%u/config",
                  segment, bus, device, function);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    ssize_t n = pread(fd, out_buffer, size, static_cast<off_t>(offset));
    ::close(fd);
    return n == static_cast<ssize_t>(size);
}

bool DriverInterface::write_pci_config(
    uint16_t segment, uint8_t bus, uint8_t device, uint8_t function,
    uint16_t offset, const void* in_buffer, uint32_t size, uint64_t
) {
    if (!in_buffer || size == 0) return false;
    char path[128]{};
    std::snprintf(path, sizeof(path), "/sys/bus/pci/devices/%04x:%02x:%02x.%u/config",
                  segment, bus, device, function);
    int fd = open(path, O_WRONLY);
    if (fd < 0) return false;
    ssize_t n = pwrite(fd, in_buffer, size, static_cast<off_t>(offset));
    ::close(fd);
    return n == static_cast<ssize_t>(size);
}

std::optional<uint32_t> DriverInterface::read_pci_u32(
    uint16_t segment, uint8_t bus, uint8_t device, uint8_t function, uint16_t offset, uint64_t ecam_base
) {
    uint32_t val = 0;
    if (!read_pci_config(segment, bus, device, function, offset, &val, sizeof(val), ecam_base)) return std::nullopt;
    return val;
}

bool DriverInterface::read_phys_mem(uint64_t physical_address, void* out_buffer, uint32_t size, HWACCESS_MEMORY_CACHING_TYPE) {
    if (mem_fd_ < 0 || !out_buffer || size == 0) return false;
    return pread(mem_fd_, out_buffer, size, static_cast<off_t>(physical_address)) == static_cast<ssize_t>(size);
}

bool DriverInterface::write_phys_mem(uint64_t, const void*, uint32_t, HWACCESS_MEMORY_CACHING_TYPE) {
    return false;
}

std::optional<MappedPhysRegion> DriverInterface::map_phys_mem(uint64_t physical_address, uint32_t size, HWACCESS_MEMORY_CACHING_TYPE) {
    if (mem_fd_ < 0 || size == 0) return std::nullopt;
    void* p = mmap(nullptr, size, PROT_READ, MAP_SHARED, mem_fd_, static_cast<off_t>(physical_address));
    if (p == MAP_FAILED) return std::nullopt;
    return MappedPhysRegion(this, p, size);
}

bool DriverInterface::unmap_phys_mem(void*) {
    return true;
}

#endif // _WIN32

} // namespace vortex64
