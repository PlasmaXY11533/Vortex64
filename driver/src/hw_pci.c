#include "driver_internal.h"

#define PCI_CONFIG_ADDRESS_PORT 0x0CF8U
#define PCI_CONFIG_DATA_PORT    0x0CFCU

static __inline ULONG V64BuildPciCf8Address(
    _In_ UCHAR Bus,
    _In_ UCHAR Device,
    _In_ UCHAR Function,
    _In_ USHORT Offset
)
{
    return (1UL << 31)
        | (((ULONG)Bus & 0xFFUL) << 16)
        | (((ULONG)Device & 0x1FUL) << 11)
        | (((ULONG)Function & 0x07UL) << 8)
        | ((ULONG)Offset & 0xFCUL);
}

static NTSTATUS V64ReadPciLegacy(
    _In_ PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_ UCHAR Bus,
    _In_ UCHAR Device,
    _In_ UCHAR Function,
    _In_ USHORT Offset,
    _In_ ULONG Size,
    _Out_writes_bytes_(Size) PUCHAR OutBuffer
)
{
    KIRQL oldIrql;
    ULONG remaining = Size;
    USHORT curOffset = Offset;
    PUCHAR dst = OutBuffer;

    if ((ULONG)Offset + Size > 256U) {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLock(&DevExt->PciConfigLock, &oldIrql);

    while (remaining > 0) {
        ULONG cf8 = V64BuildPciCf8Address(Bus, Device, Function, curOffset);
        USHORT dataPort = (USHORT)(PCI_CONFIG_DATA_PORT + (curOffset & 3U));
        ULONG alignOff = curOffset & 3U;

        WRITE_PORT_ULONG((PULONG)(ULONG_PTR)PCI_CONFIG_ADDRESS_PORT, cf8);

        if (alignOff == 0 && remaining >= 4U) {
            ULONG val = READ_PORT_ULONG((PULONG)(ULONG_PTR)PCI_CONFIG_DATA_PORT);
            RtlCopyMemory(dst, &val, 4);
            curOffset = (USHORT)(curOffset + 4U);
            dst += 4;
            remaining -= 4U;
        } else if ((alignOff & 1U) == 0 && remaining >= 2U) {
            USHORT val = READ_PORT_USHORT((PUSHORT)(ULONG_PTR)dataPort);
            RtlCopyMemory(dst, &val, 2);
            curOffset = (USHORT)(curOffset + 2U);
            dst += 2;
            remaining -= 2U;
        } else {
            *dst = READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)dataPort);
            curOffset = (USHORT)(curOffset + 1U);
            dst += 1;
            remaining -= 1U;
        }
    }

    KeReleaseSpinLock(&DevExt->PciConfigLock, oldIrql);
    return STATUS_SUCCESS;
}

static NTSTATUS V64WritePciLegacy(
    _In_ PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_ UCHAR Bus,
    _In_ UCHAR Device,
    _In_ UCHAR Function,
    _In_ USHORT Offset,
    _In_ ULONG Size,
    _In_reads_bytes_(Size) const UCHAR* InBuffer
)
{
    KIRQL oldIrql;
    ULONG remaining = Size;
    USHORT curOffset = Offset;
    const UCHAR* src = InBuffer;

    if ((ULONG)Offset + Size > 256U) {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLock(&DevExt->PciConfigLock, &oldIrql);

    while (remaining > 0) {
        ULONG cf8 = V64BuildPciCf8Address(Bus, Device, Function, curOffset);
        USHORT dataPort = (USHORT)(PCI_CONFIG_DATA_PORT + (curOffset & 3U));
        ULONG alignOff = curOffset & 3U;

        WRITE_PORT_ULONG((PULONG)(ULONG_PTR)PCI_CONFIG_ADDRESS_PORT, cf8);

        if (alignOff == 0 && remaining >= 4U) {
            ULONG val = 0;
            RtlCopyMemory(&val, src, 4);
            WRITE_PORT_ULONG((PULONG)(ULONG_PTR)PCI_CONFIG_DATA_PORT, val);
            curOffset = (USHORT)(curOffset + 4U);
            src += 4;
            remaining -= 4U;
        } else if ((alignOff & 1U) == 0 && remaining >= 2U) {
            USHORT val = 0;
            RtlCopyMemory(&val, src, 2);
            WRITE_PORT_USHORT((PUSHORT)(ULONG_PTR)dataPort, val);
            curOffset = (USHORT)(curOffset + 2U);
            src += 2;
            remaining -= 2U;
        } else {
            WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)dataPort, *src);
            curOffset = (USHORT)(curOffset + 1U);
            src += 1;
            remaining -= 1U;
        }
    }

    KeReleaseSpinLock(&DevExt->PciConfigLock, oldIrql);
    return STATUS_SUCCESS;
}

static NTSTATUS V64AccessPciEcam(
    _In_ ULONG64 EcamBase,
    _In_ UCHAR Bus,
    _In_ UCHAR Device,
    _In_ UCHAR Function,
    _In_ USHORT Offset,
    _In_ ULONG Size,
    _Inout_updates_bytes_(Size) PUCHAR Buffer,
    _In_ BOOLEAN IsWrite
)
{
    PHYSICAL_ADDRESS physAddr;
    PVOID mapped;
    ULONG64 configOffset;
    ULONG i;

    if ((EcamBase & 0xFFFULL) != 0ULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if ((ULONG)Offset + Size > HWACCESS_MAX_PCI_CONFIG_LEN) {
        return STATUS_INVALID_PARAMETER;
    }

    configOffset = ((ULONG64)Bus << 20)
                 | ((ULONG64)Device << 15)
                 | ((ULONG64)Function << 12)
                 | (ULONG64)Offset;

    if (EcamBase > (~0ULL - configOffset - Size)) {
        return STATUS_INTEGER_OVERFLOW;
    }

    physAddr.QuadPart = (LONGLONG)(EcamBase + configOffset);
    mapped = MmMapIoSpace(physAddr, Size, MmNonCached);
    if (mapped == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    for (i = 0; i < Size; ) {
        ULONG remaining = Size - i;
        ULONG_PTR va = (ULONG_PTR)mapped + i;

        if ((va & 3U) == 0U && remaining >= 4U) {
            if (IsWrite) {
                ULONG val;
                RtlCopyMemory(&val, Buffer + i, 4);
                WRITE_REGISTER_ULONG((PULONG)va, val);
            } else {
                ULONG val = READ_REGISTER_ULONG((PULONG)va);
                RtlCopyMemory(Buffer + i, &val, 4);
            }
            i += 4U;
        } else if ((va & 1U) == 0U && remaining >= 2U) {
            if (IsWrite) {
                USHORT val;
                RtlCopyMemory(&val, Buffer + i, 2);
                WRITE_REGISTER_USHORT((PUSHORT)va, val);
            } else {
                USHORT val = READ_REGISTER_USHORT((PUSHORT)va);
                RtlCopyMemory(Buffer + i, &val, 2);
            }
            i += 2U;
        } else {
            if (IsWrite) {
                WRITE_REGISTER_UCHAR((PUCHAR)va, Buffer[i]);
            } else {
                Buffer[i] = READ_REGISTER_UCHAR((PUCHAR)va);
            }
            i += 1U;
        }
    }

    MmUnmapIoSpace(mapped, Size);
    return STATUS_SUCCESS;
}

NTSTATUS HwAccessHandleReadPciConfig(
    _In_  PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    NTSTATUS status;
    ULONG inLen = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;
    HWACCESS_PCI_CONFIG_REQ req;

    *BytesReturned = 0;

    if (inLen < sizeof(HWACCESS_PCI_CONFIG_REQ) || Irp->AssociatedIrp.SystemBuffer == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));

    if (req.device >= 32U || req.function >= 8U ||
        req.size == 0U || req.size > HWACCESS_MAX_PCI_CONFIG_LEN ||
        (ULONG)req.offset + req.size > HWACCESS_MAX_PCI_CONFIG_LEN) {
        return STATUS_INVALID_PARAMETER;
    }

    if (outLen < req.size) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    if (req.ecam_base != 0ULL) {
        status = V64AccessPciEcam(
            req.ecam_base,
            req.bus,
            req.device,
            req.function,
            req.offset,
            req.size,
            (PUCHAR)Irp->AssociatedIrp.SystemBuffer,
            FALSE
        );
    } else {
        if (req.segment != 0U) {
            return STATUS_INVALID_PARAMETER;
        }
        status = V64ReadPciLegacy(
            DevExt,
            req.bus,
            req.device,
            req.function,
            req.offset,
            req.size,
            (PUCHAR)Irp->AssociatedIrp.SystemBuffer
        );
    }

    if (NT_SUCCESS(status)) {
        *BytesReturned = req.size;
    }
    return status;
}

NTSTATUS HwAccessHandleWritePciConfig(
    _In_  PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    NTSTATUS status;
    ULONG inLen = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    HWACCESS_PCI_WRITE_REQ req;
    PUCHAR payload;

    *BytesReturned = 0;

    if (inLen < sizeof(HWACCESS_PCI_WRITE_REQ) || Irp->AssociatedIrp.SystemBuffer == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));

    if (req.device >= 32U || req.function >= 8U ||
        req.size == 0U || req.size > HWACCESS_MAX_PCI_CONFIG_LEN ||
        (ULONG)req.offset + req.size > HWACCESS_MAX_PCI_CONFIG_LEN) {
        return STATUS_INVALID_PARAMETER;
    }

    if (inLen - sizeof(HWACCESS_PCI_WRITE_REQ) < req.size) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    payload = (PUCHAR)Irp->AssociatedIrp.SystemBuffer + sizeof(HWACCESS_PCI_WRITE_REQ);

    if (req.ecam_base != 0ULL) {
        status = V64AccessPciEcam(
            req.ecam_base,
            req.bus,
            req.device,
            req.function,
            req.offset,
            req.size,
            payload,
            TRUE
        );
    } else {
        if (req.segment != 0U) {
            return STATUS_INVALID_PARAMETER;
        }
        status = V64WritePciLegacy(
            DevExt,
            req.bus,
            req.device,
            req.function,
            req.offset,
            req.size,
            payload
        );
    }

    return status;
}
