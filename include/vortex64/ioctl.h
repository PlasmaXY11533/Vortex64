#ifndef VORTEX64_IOCTL_H
#define VORTEX64_IOCTL_H

#if defined(_KERNEL_MODE)
#include <ntddk.h>
#ifndef CTL_CODE
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))
#endif
typedef unsigned char      v64_u8;
typedef unsigned short     v64_u16;
typedef unsigned long      v64_u32;
typedef unsigned long long v64_u64;
#elif defined(_WIN32)
#include <windows.h>
#include <winioctl.h>
#include <stdint.h>
typedef uint8_t  v64_u8;
typedef uint16_t v64_u16;
typedef uint32_t v64_u32;
typedef uint64_t v64_u64;
#else
#include <stdint.h>
#ifndef CTL_CODE
#define METHOD_BUFFERED   0U
#define FILE_ANY_ACCESS   0U
#define FILE_READ_ACCESS  1U
#define FILE_WRITE_ACCESS 2U
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((uint32_t)(DeviceType) << 16) | ((uint32_t)(Access) << 14) | ((uint32_t)(Function) << 2) | (uint32_t)(Method))
#endif
typedef uint8_t  v64_u8;
typedef uint16_t v64_u16;
typedef uint32_t v64_u32;
typedef uint64_t v64_u64;
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Device & Service Identifiers
 * ========================================================================= */
#define HWACCESS_DEVICE_NAME_NT     L"\\Device\\HwAccessDriver"
#define HWACCESS_SYMLINK_NAME_NT    L"\\DosDevices\\HwAccessDriver"
#define HWACCESS_USERMODE_PATH      L"\\\\.\\HwAccessDriver"
#define HWACCESS_SERVICE_NAME       L"HwAccessDriver"
#define HWACCESS_DRIVER_FILENAME    L"hwaccess.sys"

/* Standard cross-tool hardware access mutexes (AIDA64 / HWiNFO / CPU-Z convention) */
#define HWACCESS_MUTEX_SMBUS        L"Global\\Access_SMBUS.HTP.Method"
#define HWACCESS_MUTEX_ISABUS       L"Global\\Access_ISABUS.HTP.Method"
#define HWACCESS_MUTEX_PCI          L"Global\\Access_PCI"

#define HWACCESS_ABI_VERSION        0x00010000U
#define HWACCESS_VERSION_MAJOR      1U
#define HWACCESS_VERSION_MINOR      0U
#define HWACCESS_VERSION_PATCH      0U

#define HWACCESS_MAX_PHYS_TRANSFER  (4U * 1024U * 1024U) /* 4 MiB max per buffered IOCTL */
#define HWACCESS_MAX_PCI_CONFIG_LEN 4096U

/* =========================================================================
 * IOCTL Codes
 * ========================================================================= */
#define HWACCESS_DEVICE_TYPE        0x8000U

#define IOCTL_HWACCESS_GET_VERSION \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_HWACCESS_READ_MSR \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x810, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_HWACCESS_WRITE_MSR \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x811, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_HWACCESS_READ_IO_PORT \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x820, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_HWACCESS_WRITE_IO_PORT \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x821, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_HWACCESS_READ_IO_INDEXED \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x822, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_HWACCESS_WRITE_IO_INDEXED \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x823, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_HWACCESS_READ_PCI_CONFIG \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x830, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_HWACCESS_WRITE_PCI_CONFIG \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x831, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_HWACCESS_READ_PHYS_MEM \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x840, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_HWACCESS_WRITE_PHYS_MEM \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x841, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_HWACCESS_MAP_PHYS_MEM \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x842, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_HWACCESS_UNMAP_PHYS_MEM \
    CTL_CODE(HWACCESS_DEVICE_TYPE, 0x843, METHOD_BUFFERED, FILE_READ_ACCESS)

/* =========================================================================
 * Capability Flags
 * ========================================================================= */
#define HWACCESS_CAP_MSR            (1U << 0)
#define HWACCESS_CAP_IO_PORT        (1U << 1)
#define HWACCESS_CAP_PCI_LEGACY     (1U << 2)
#define HWACCESS_CAP_PCI_ECAM       (1U << 3)
#define HWACCESS_CAP_PHYS_MEM       (1U << 4)
#define HWACCESS_CAP_PHYS_MAP       (1U << 5)

/* =========================================================================
 * Caching Types for MmMapIoSpace
 * ========================================================================= */
typedef enum _HWACCESS_MEMORY_CACHING_TYPE {
    HwAccessNonCached     = 0,
    HwAccessCached        = 1,
    HwAccessWriteCombined = 2
} HWACCESS_MEMORY_CACHING_TYPE;

/* =========================================================================
 * C-ABI Structures (Explicitly packed/aligned for 64-bit Ring0 <-> Ring3)
 * ========================================================================= */
#pragma pack(push, 1)

typedef struct _HWACCESS_VERSION_INFO {
    v64_u32 abi_version;
    v64_u16 major;
    v64_u16 minor;
    v64_u16 patch;
    v64_u16 reserved;
    v64_u32 capabilities;
} HWACCESS_VERSION_INFO, *PHWACCESS_VERSION_INFO;

typedef struct _HWACCESS_MSR_READ_REQ {
    v64_u32 msr;
    v64_u16 group;
    v64_u16 processor;
} HWACCESS_MSR_READ_REQ, *PHWACCESS_MSR_READ_REQ;

typedef struct _HWACCESS_MSR_VALUE {
    v64_u64 value;
} HWACCESS_MSR_VALUE, *PHWACCESS_MSR_VALUE;

typedef struct _HWACCESS_MSR_WRITE_REQ {
    v64_u32 msr;
    v64_u16 group;
    v64_u16 processor;
    v64_u64 value;
} HWACCESS_MSR_WRITE_REQ, *PHWACCESS_MSR_WRITE_REQ;

typedef struct _HWACCESS_IO_PORT_READ_REQ {
    v64_u16 port;
    v64_u8  width;     /* 1, 2, or 4 bytes */
    v64_u8  reserved;
} HWACCESS_IO_PORT_READ_REQ, *PHWACCESS_IO_PORT_READ_REQ;

typedef struct _HWACCESS_IO_PORT_VALUE {
    v64_u32 value;
} HWACCESS_IO_PORT_VALUE, *PHWACCESS_IO_PORT_VALUE;

typedef struct _HWACCESS_IO_PORT_WRITE_REQ {
    v64_u16 port;
    v64_u8  width;     /* 1, 2, or 4 bytes */
    v64_u8  reserved;
    v64_u32 value;
} HWACCESS_IO_PORT_WRITE_REQ, *PHWACCESS_IO_PORT_WRITE_REQ;

typedef struct _HWACCESS_IO_INDEXED_REQ {
    v64_u16 index_port;
    v64_u16 data_port;
    v64_u8  reg_index;
    v64_u8  value;
    v64_u16 reserved;
} HWACCESS_IO_INDEXED_REQ, *PHWACCESS_IO_INDEXED_REQ;

typedef struct _HWACCESS_PCI_CONFIG_REQ {
    v64_u64 ecam_base; /* 0 => legacy 0xCF8/0xCFC; non-zero => MMIO ECAM base for this segment */
    v64_u16 segment;
    v64_u8  bus;
    v64_u8  device;    /* 0..31 */
    v64_u8  function;  /* 0..7 */
    v64_u8  reserved;
    v64_u16 offset;    /* 0..255 (legacy) or 0..4095 (ECAM) */
    v64_u32 size;      /* Number of bytes to read */
} HWACCESS_PCI_CONFIG_REQ, *PHWACCESS_PCI_CONFIG_REQ;

typedef struct _HWACCESS_PCI_WRITE_REQ {
    v64_u64 ecam_base;
    v64_u16 segment;
    v64_u8  bus;
    v64_u8  device;
    v64_u8  function;
    v64_u8  reserved;
    v64_u16 offset;
    v64_u32 size;      /* Followed immediately by `size` bytes of payload */
} HWACCESS_PCI_WRITE_REQ, *PHWACCESS_PCI_WRITE_REQ;

typedef struct _HWACCESS_PHYS_MEM_REQ {
    v64_u64 physical_address;
    v64_u32 size;
    v64_u32 caching_type; /* HWACCESS_MEMORY_CACHING_TYPE */
} HWACCESS_PHYS_MEM_REQ, *PHWACCESS_PHYS_MEM_REQ;

typedef struct _HWACCESS_PHYS_MEM_WRITE_REQ {
    v64_u64 physical_address;
    v64_u32 size;
    v64_u32 caching_type; /* HWACCESS_MEMORY_CACHING_TYPE */
    /* Followed immediately by `size` bytes of payload */
} HWACCESS_PHYS_MEM_WRITE_REQ, *PHWACCESS_PHYS_MEM_WRITE_REQ;

typedef struct _HWACCESS_PHYS_MAP_REQ {
    v64_u64 physical_address;
    v64_u32 size;
    v64_u32 caching_type; /* HWACCESS_MEMORY_CACHING_TYPE */
} HWACCESS_PHYS_MAP_REQ, *PHWACCESS_PHYS_MAP_REQ;

typedef struct _HWACCESS_PHYS_MAP_RESP {
    v64_u64 user_address;
    v64_u32 mapped_size;
    v64_u32 reserved;
} HWACCESS_PHYS_MAP_RESP, *PHWACCESS_PHYS_MAP_RESP;

typedef struct _HWACCESS_PHYS_UNMAP_REQ {
    v64_u64 user_address;
} HWACCESS_PHYS_UNMAP_REQ, *PHWACCESS_PHYS_UNMAP_REQ;

#pragma pack(pop)

#ifdef __cplusplus
}
#endif

#endif /* VORTEX64_IOCTL_H */
