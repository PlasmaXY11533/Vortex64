#ifndef VORTEX64_DRIVER_INTERNAL_H
#define VORTEX64_DRIVER_INTERNAL_H

#ifndef _KERNEL_MODE
#define _KERNEL_MODE 1
#endif

#include <ntifs.h>
#include <ntddk.h>
#include "vortex64/ioctl.h"

#define HWACCESS_POOL_TAG '46XV' /* 'VX64' */

#if defined(_MSC_VER)
#include <intrin.h>
#define VORTEX_TRY              __try
#define VORTEX_EXCEPT(codeVar)  __except((codeVar) = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
#endif

/* =========================================================================
 * Device Extension & Per-Handle Mapping Tracking
 * ========================================================================= */
typedef struct _HWACCESS_PHYS_MAPPING {
    LIST_ENTRY   Entry;
    PFILE_OBJECT OwnerFileObject;
    PVOID        KernelVa;
    PMDL         Mdl;
    PVOID        UserVa;
    SIZE_T       Size;
} HWACCESS_PHYS_MAPPING, *PHWACCESS_PHYS_MAPPING;

typedef struct _HWACCESS_DEVICE_EXTENSION {
    KSPIN_LOCK PciConfigLock;
    KSPIN_LOCK IoIndexedLock;
    FAST_MUTEX MappingMutex;
    LIST_ENTRY MappingList;
} HWACCESS_DEVICE_EXTENSION, *PHWACCESS_DEVICE_EXTENSION;

/* =========================================================================
 * Driver Dispatch Routines
 * ========================================================================= */
NTSTATUS HwAccessApplyDeviceSecurity(
    _In_ PDEVICE_OBJECT DeviceObject
);

/* =========================================================================
 * MSR Handlers (hw_msr.c)
 * ========================================================================= */
NTSTATUS HwAccessHandleReadMsr(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
);

NTSTATUS HwAccessHandleWriteMsr(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
);

/* =========================================================================
 * I/O Port Handlers (hw_io.c)
 * ========================================================================= */
NTSTATUS HwAccessHandleReadIoPort(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
);

NTSTATUS HwAccessHandleWriteIoPort(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
);

NTSTATUS HwAccessHandleReadIoIndexed(
    _In_  PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
);

NTSTATUS HwAccessHandleWriteIoIndexed(
    _In_  PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
);

/* =========================================================================
 * PCI / PCIe Configuration Space Handlers (hw_pci.c)
 * ========================================================================= */
NTSTATUS HwAccessHandleReadPciConfig(
    _In_  PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
);

NTSTATUS HwAccessHandleWritePciConfig(
    _In_  PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
);

/* =========================================================================
 * Physical Memory Handlers (hw_physmem.c)
 * ========================================================================= */
NTSTATUS HwAccessHandleReadPhysMem(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
);

NTSTATUS HwAccessHandleWritePhysMem(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
);

NTSTATUS HwAccessHandleMapPhysMem(
    _In_  PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
);

NTSTATUS HwAccessHandleUnmapPhysMem(
    _In_  PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
);

VOID HwAccessCleanupFileMappings(
    _In_ PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_opt_ PFILE_OBJECT FileObject
);

#endif /* VORTEX64_DRIVER_INTERNAL_H */
