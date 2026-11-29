#include "driver_internal.h"

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, HwAccessHandleReadIoPort)
#pragma alloc_text(PAGE, HwAccessHandleWriteIoPort)
#endif

NTSTATUS HwAccessHandleReadIoPort(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    ULONG inLen = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;
    HWACCESS_IO_PORT_READ_REQ req;
    PHWACCESS_IO_PORT_VALUE resp;
    ULONG value = 0;

    PAGED_CODE();
    *BytesReturned = 0;

    if (inLen < sizeof(HWACCESS_IO_PORT_READ_REQ) || outLen < sizeof(HWACCESS_IO_PORT_VALUE) ||
        Irp->AssociatedIrp.SystemBuffer == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));

    switch (req.width) {
        case 1:
            value = (ULONG)READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)req.port);
            break;
        case 2:
            value = (ULONG)READ_PORT_USHORT((PUSHORT)(ULONG_PTR)req.port);
            break;
        case 4:
            value = READ_PORT_ULONG((PULONG)(ULONG_PTR)req.port);
            break;
        default:
            return STATUS_INVALID_PARAMETER;
    }

    resp = (PHWACCESS_IO_PORT_VALUE)Irp->AssociatedIrp.SystemBuffer;
    resp->value = value;
    *BytesReturned = sizeof(HWACCESS_IO_PORT_VALUE);
    return STATUS_SUCCESS;
}

NTSTATUS HwAccessHandleWriteIoPort(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    ULONG inLen = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    HWACCESS_IO_PORT_WRITE_REQ req;

    PAGED_CODE();
    *BytesReturned = 0;

    if (inLen < sizeof(HWACCESS_IO_PORT_WRITE_REQ) || Irp->AssociatedIrp.SystemBuffer == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));

    switch (req.width) {
        case 1:
            WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)req.port, (UCHAR)(req.value & 0xFFU));
            break;
        case 2:
            WRITE_PORT_USHORT((PUSHORT)(ULONG_PTR)req.port, (USHORT)(req.value & 0xFFFFU));
            break;
        case 4:
            WRITE_PORT_ULONG((PULONG)(ULONG_PTR)req.port, req.value);
            break;
        default:
            return STATUS_INVALID_PARAMETER;
    }

    return STATUS_SUCCESS;
}

NTSTATUS HwAccessHandleReadIoIndexed(
    _In_  PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    ULONG inLen = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;
    HWACCESS_IO_INDEXED_REQ req;
    PHWACCESS_IO_INDEXED_REQ resp;
    KIRQL oldIrql;

    *BytesReturned = 0;

    if (inLen < sizeof(HWACCESS_IO_INDEXED_REQ) || outLen < sizeof(HWACCESS_IO_INDEXED_REQ) ||
        Irp->AssociatedIrp.SystemBuffer == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));

    KeAcquireSpinLock(&DevExt->IoIndexedLock, &oldIrql);
    WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)req.index_port, req.reg_index);
    req.value = READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)req.data_port);
    KeReleaseSpinLock(&DevExt->IoIndexedLock, oldIrql);

    resp = (PHWACCESS_IO_INDEXED_REQ)Irp->AssociatedIrp.SystemBuffer;
    *resp = req;
    *BytesReturned = sizeof(HWACCESS_IO_INDEXED_REQ);
    return STATUS_SUCCESS;
}

NTSTATUS HwAccessHandleWriteIoIndexed(
    _In_  PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    ULONG inLen = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    HWACCESS_IO_INDEXED_REQ req;
    KIRQL oldIrql;

    *BytesReturned = 0;

    if (inLen < sizeof(HWACCESS_IO_INDEXED_REQ) || Irp->AssociatedIrp.SystemBuffer == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));

    KeAcquireSpinLock(&DevExt->IoIndexedLock, &oldIrql);
    WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)req.index_port, req.reg_index);
    WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)req.data_port, req.value);
    KeReleaseSpinLock(&DevExt->IoIndexedLock, oldIrql);

    return STATUS_SUCCESS;
}
