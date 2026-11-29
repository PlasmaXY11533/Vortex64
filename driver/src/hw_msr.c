#include "driver_internal.h"

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, HwAccessHandleReadMsr)
#pragma alloc_text(PAGE, HwAccessHandleWriteMsr)
#endif

static __inline ULONG64 V64ReadMsrIntrinsic(_In_ ULONG Msr)
{
#if defined(_MSC_VER)
    return __readmsr(Msr);
#else
    ULONG low = 0;
    ULONG high = 0;
    __asm__ __volatile__("rdmsr" : "=a"(low), "=d"(high) : "c"(Msr));
    return (((ULONG64)high) << 32) | (ULONG64)low;
#endif
}

static __inline VOID V64WriteMsrIntrinsic(_In_ ULONG Msr, _In_ ULONG64 Value)
{
#if defined(_MSC_VER)
    __writemsr(Msr, Value);
#else
    ULONG low = (ULONG)(Value & 0xFFFFFFFFULL);
    ULONG high = (ULONG)(Value >> 32);
    __asm__ __volatile__("wrmsr" : : "c"(Msr), "a"(low), "d"(high));
#endif
}

static NTSTATUS V64ValidateAndBindAffinity(
    _In_  USHORT Group,
    _In_  USHORT Processor,
    _Out_ PGROUP_AFFINITY PreviousAffinity
)
{
    USHORT activeGroups;
    ULONG groupProcessors;
    GROUP_AFFINITY targetAffinity;

    activeGroups = KeQueryActiveGroupCount();
    if (Group >= activeGroups) {
        return STATUS_INVALID_PARAMETER;
    }

    groupProcessors = KeQueryActiveProcessorCountEx(Group);
    if (Processor >= groupProcessors || Processor >= 64) {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(&targetAffinity, sizeof(targetAffinity));
    targetAffinity.Group = Group;
    targetAffinity.Mask = ((KAFFINITY)1ULL) << Processor;

    KeSetSystemGroupAffinityThread(&targetAffinity, PreviousAffinity);
    return STATUS_SUCCESS;
}

NTSTATUS HwAccessHandleReadMsr(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    NTSTATUS status;
    ULONG inLen = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;
    HWACCESS_MSR_READ_REQ req;
    PHWACCESS_MSR_VALUE resp;
    GROUP_AFFINITY prevAffinity;
    ULONG64 msrValue = 0;

    PAGED_CODE();
    *BytesReturned = 0;

    if (inLen < sizeof(HWACCESS_MSR_READ_REQ) || outLen < sizeof(HWACCESS_MSR_VALUE) ||
        Irp->AssociatedIrp.SystemBuffer == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));

    status = V64ValidateAndBindAffinity(req.group, req.processor, &prevAffinity);
    if (!NT_SUCCESS(status)) {
        return status;
    }

#if defined(_MSC_VER)
    VORTEX_TRY {
        msrValue = V64ReadMsrIntrinsic(req.msr);
    } VORTEX_EXCEPT(status) {
        KeRevertToUserGroupAffinityThread(&prevAffinity);
        return status;
    }
#else
    msrValue = V64ReadMsrIntrinsic(req.msr);
#endif

    KeRevertToUserGroupAffinityThread(&prevAffinity);

    resp = (PHWACCESS_MSR_VALUE)Irp->AssociatedIrp.SystemBuffer;
    resp->value = msrValue;
    *BytesReturned = sizeof(HWACCESS_MSR_VALUE);
    return STATUS_SUCCESS;
}

NTSTATUS HwAccessHandleWriteMsr(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    NTSTATUS status;
    ULONG inLen = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    HWACCESS_MSR_WRITE_REQ req;
    GROUP_AFFINITY prevAffinity;

    PAGED_CODE();
    *BytesReturned = 0;

    if (inLen < sizeof(HWACCESS_MSR_WRITE_REQ) || Irp->AssociatedIrp.SystemBuffer == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));

    status = V64ValidateAndBindAffinity(req.group, req.processor, &prevAffinity);
    if (!NT_SUCCESS(status)) {
        return status;
    }

#if defined(_MSC_VER)
    VORTEX_TRY {
        V64WriteMsrIntrinsic(req.msr, req.value);
    } VORTEX_EXCEPT(status) {
        KeRevertToUserGroupAffinityThread(&prevAffinity);
        return status;
    }
#else
    V64WriteMsrIntrinsic(req.msr, req.value);
#endif

    KeRevertToUserGroupAffinityThread(&prevAffinity);
    return STATUS_SUCCESS;
}
