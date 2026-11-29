#include "driver_internal.h"

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, HwAccessHandleReadPhysMem)
#pragma alloc_text(PAGE, HwAccessHandleWritePhysMem)
#pragma alloc_text(PAGE, HwAccessHandleMapPhysMem)
#pragma alloc_text(PAGE, HwAccessHandleUnmapPhysMem)
#pragma alloc_text(PAGE, HwAccessCleanupFileMappings)
#endif

static BOOLEAN V64ToCachingType(
    _In_  ULONG RawType,
    _Out_ MEMORY_CACHING_TYPE* OutType
)
{
    switch (RawType) {
        case HwAccessNonCached:
            *OutType = MmNonCached;
            return TRUE;
        case HwAccessCached:
            *OutType = MmCached;
            return TRUE;
        case HwAccessWriteCombined:
            *OutType = MmWriteCombined;
            return TRUE;
        default:
            return FALSE;
    }
}

static VOID V64FreeMappingNode(_In_ PHWACCESS_PHYS_MAPPING Node)
{
    if (Node->UserVa != NULL && Node->Mdl != NULL) {
        MmUnmapLockedPages(Node->UserVa, Node->Mdl);
    }
    if (Node->Mdl != NULL) {
        IoFreeMdl(Node->Mdl);
    }
    if (Node->KernelVa != NULL) {
        MmUnmapIoSpace(Node->KernelVa, Node->Size);
    }
    ExFreePoolWithTag(Node, HWACCESS_POOL_TAG);
}

NTSTATUS HwAccessHandleReadPhysMem(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG inLen = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;
    HWACCESS_PHYS_MEM_REQ req;
    MEMORY_CACHING_TYPE cacheType;
    PHYSICAL_ADDRESS physAddr;
    PVOID mapped;

    PAGED_CODE();
    *BytesReturned = 0;

    if (inLen < sizeof(HWACCESS_PHYS_MEM_REQ) || Irp->AssociatedIrp.SystemBuffer == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));

    if (req.size == 0U || req.size > HWACCESS_MAX_PHYS_TRANSFER) {
        return STATUS_INVALID_PARAMETER;
    }
    if (req.physical_address > (~0ULL - (ULONG64)req.size)) {
        return STATUS_INTEGER_OVERFLOW;
    }
    if (!V64ToCachingType(req.caching_type, &cacheType)) {
        return STATUS_INVALID_PARAMETER;
    }
    if (outLen < req.size) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    physAddr.QuadPart = (LONGLONG)req.physical_address;
    mapped = MmMapIoSpace(physAddr, req.size, cacheType);
    if (mapped == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

#if defined(_MSC_VER)
    VORTEX_TRY {
        RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, mapped, req.size);
    } VORTEX_EXCEPT(status) {
        MmUnmapIoSpace(mapped, req.size);
        return status;
    }
#else
    RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, mapped, req.size);
#endif

    MmUnmapIoSpace(mapped, req.size);
    *BytesReturned = req.size;
    return status;
}

NTSTATUS HwAccessHandleWritePhysMem(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG inLen = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    HWACCESS_PHYS_MEM_WRITE_REQ req;
    MEMORY_CACHING_TYPE cacheType;
    PHYSICAL_ADDRESS physAddr;
    PVOID mapped;
    const UCHAR* payload;

    PAGED_CODE();
    *BytesReturned = 0;

    if (inLen < sizeof(HWACCESS_PHYS_MEM_WRITE_REQ) || Irp->AssociatedIrp.SystemBuffer == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));

    if (req.size == 0U || req.size > HWACCESS_MAX_PHYS_TRANSFER) {
        return STATUS_INVALID_PARAMETER;
    }
    if (inLen - sizeof(HWACCESS_PHYS_MEM_WRITE_REQ) < req.size) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    if (req.physical_address > (~0ULL - (ULONG64)req.size)) {
        return STATUS_INTEGER_OVERFLOW;
    }
    if (!V64ToCachingType(req.caching_type, &cacheType)) {
        return STATUS_INVALID_PARAMETER;
    }

    payload = (const UCHAR*)Irp->AssociatedIrp.SystemBuffer + sizeof(HWACCESS_PHYS_MEM_WRITE_REQ);
    physAddr.QuadPart = (LONGLONG)req.physical_address;
    mapped = MmMapIoSpace(physAddr, req.size, cacheType);
    if (mapped == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

#if defined(_MSC_VER)
    VORTEX_TRY {
        RtlCopyMemory(mapped, payload, req.size);
    } VORTEX_EXCEPT(status) {
        MmUnmapIoSpace(mapped, req.size);
        return status;
    }
#else
    RtlCopyMemory(mapped, payload, req.size);
#endif

    MmUnmapIoSpace(mapped, req.size);
    return status;
}

NTSTATUS HwAccessHandleMapPhysMem(
    _In_  PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG inLen = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;
    HWACCESS_PHYS_MAP_REQ req;
    PHWACCESS_PHYS_MAP_RESP resp;
    MEMORY_CACHING_TYPE cacheType;
    ULONG64 alignedPhys;
    ULONG pageOffset;
    SIZE_T alignedSize;
    PHYSICAL_ADDRESS physAddr;
    PHWACCESS_PHYS_MAPPING node = NULL;
    PVOID userVa = NULL;

    PAGED_CODE();
    *BytesReturned = 0;

    if (inLen < sizeof(HWACCESS_PHYS_MAP_REQ) || outLen < sizeof(HWACCESS_PHYS_MAP_RESP) ||
        Irp->AssociatedIrp.SystemBuffer == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));

    if (req.size == 0U || req.size > (64U * 1024U * 1024U)) {
        return STATUS_INVALID_PARAMETER;
    }
    if (req.physical_address > (~0ULL - (ULONG64)req.size)) {
        return STATUS_INTEGER_OVERFLOW;
    }
    if (!V64ToCachingType(req.caching_type, &cacheType)) {
        return STATUS_INVALID_PARAMETER;
    }

    pageOffset = (ULONG)(req.physical_address & (PAGE_SIZE - 1ULL));
    alignedPhys = req.physical_address & ~((ULONG64)(PAGE_SIZE - 1ULL));
    alignedSize = (SIZE_T)ROUND_TO_PAGES((SIZE_T)req.size + (SIZE_T)pageOffset);
    if (alignedSize == 0) {
        return STATUS_INTEGER_OVERFLOW;
    }

    node = (PHWACCESS_PHYS_MAPPING)ExAllocatePoolWithTag(
        NonPagedPool,
        sizeof(HWACCESS_PHYS_MAPPING),
        HWACCESS_POOL_TAG
    );
    if (node == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(node, sizeof(*node));
    node->OwnerFileObject = IrpSp->FileObject;
    node->Size = alignedSize;

    physAddr.QuadPart = (LONGLONG)alignedPhys;
    node->KernelVa = MmMapIoSpace(physAddr, alignedSize, cacheType);
    if (node->KernelVa == NULL) {
        ExFreePoolWithTag(node, HWACCESS_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    node->Mdl = IoAllocateMdl(node->KernelVa, (ULONG)alignedSize, FALSE, FALSE, NULL);
    if (node->Mdl == NULL) {
        V64FreeMappingNode(node);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    MmBuildMdlForNonPagedPool(node->Mdl);

#if defined(_MSC_VER)
    VORTEX_TRY {
        userVa = MmMapLockedPagesSpecifyCache(
            node->Mdl,
            UserMode,
            cacheType,
            NULL,
            FALSE,
            NormalPagePriority
        );
    } VORTEX_EXCEPT(status) {
        node->UserVa = NULL;
        V64FreeMappingNode(node);
        return status;
    }
#else
    userVa = MmMapLockedPagesSpecifyCache(
        node->Mdl,
        UserMode,
        cacheType,
        NULL,
        FALSE,
        NormalPagePriority
    );
#endif

    if (userVa == NULL) {
        V64FreeMappingNode(node);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    node->UserVa = userVa;

    if (Irp->RequestorMode == UserMode) {
#if defined(_MSC_VER)
        VORTEX_TRY {
            ProbeForRead((PUCHAR)userVa + pageOffset, req.size, 1);
        } VORTEX_EXCEPT(status) {
            V64FreeMappingNode(node);
            return status;
        }
#endif
    }

    ExAcquireFastMutex(&DevExt->MappingMutex);
    InsertTailList(&DevExt->MappingList, &node->Entry);
    ExReleaseFastMutex(&DevExt->MappingMutex);

    resp = (PHWACCESS_PHYS_MAP_RESP)Irp->AssociatedIrp.SystemBuffer;
    resp->user_address = (ULONG64)(ULONG_PTR)((PUCHAR)userVa + pageOffset);
    resp->mapped_size = req.size;
    resp->reserved = 0;

    *BytesReturned = sizeof(HWACCESS_PHYS_MAP_RESP);
    return status;
}

NTSTATUS HwAccessHandleUnmapPhysMem(
    _In_  PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    ULONG inLen = IrpSp->Parameters.DeviceIoControl.InputBufferLength;
    HWACCESS_PHYS_UNMAP_REQ req;
    PLIST_ENTRY link;
    PHWACCESS_PHYS_MAPPING found = NULL;

    PAGED_CODE();
    *BytesReturned = 0;

    if (inLen < sizeof(HWACCESS_PHYS_UNMAP_REQ) || Irp->AssociatedIrp.SystemBuffer == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));

    ExAcquireFastMutex(&DevExt->MappingMutex);
    for (link = DevExt->MappingList.Flink; link != &DevExt->MappingList; link = link->Flink) {
        PHWACCESS_PHYS_MAPPING cur = CONTAINING_RECORD(link, HWACCESS_PHYS_MAPPING, Entry);
        ULONG_PTR base = (ULONG_PTR)cur->UserVa;
        ULONG_PTR target = (ULONG_PTR)req.user_address;

        if (cur->OwnerFileObject == IrpSp->FileObject &&
            target >= base &&
            target < (base + cur->Size)) {
            RemoveEntryList(&cur->Entry);
            found = cur;
            break;
        }
    }
    ExReleaseFastMutex(&DevExt->MappingMutex);

    if (found == NULL) {
        return STATUS_NOT_FOUND;
    }

    V64FreeMappingNode(found);
    return STATUS_SUCCESS;
}

VOID HwAccessCleanupFileMappings(
    _In_ PHWACCESS_DEVICE_EXTENSION DevExt,
    _In_opt_ PFILE_OBJECT FileObject
)
{
    LIST_ENTRY toFree;
    PLIST_ENTRY link;

    PAGED_CODE();
    InitializeListHead(&toFree);

    ExAcquireFastMutex(&DevExt->MappingMutex);
    link = DevExt->MappingList.Flink;
    while (link != &DevExt->MappingList) {
        PHWACCESS_PHYS_MAPPING cur = CONTAINING_RECORD(link, HWACCESS_PHYS_MAPPING, Entry);
        PLIST_ENTRY next = link->Flink;

        if (FileObject == NULL || cur->OwnerFileObject == FileObject) {
            RemoveEntryList(&cur->Entry);
            InsertTailList(&toFree, &cur->Entry);
        }
        link = next;
    }
    ExReleaseFastMutex(&DevExt->MappingMutex);

    while (!IsListEmpty(&toFree)) {
        PLIST_ENTRY entry = RemoveHeadList(&toFree);
        PHWACCESS_PHYS_MAPPING cur = CONTAINING_RECORD(entry, HWACCESS_PHYS_MAPPING, Entry);
        V64FreeMappingNode(cur);
    }
}
