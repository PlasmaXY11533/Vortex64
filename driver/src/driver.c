#include "driver_internal.h"

DRIVER_INITIALIZE DriverEntry;
static DRIVER_UNLOAD HwAccessUnload;
static DRIVER_DISPATCH HwAccessDispatchCreateClose;
static DRIVER_DISPATCH HwAccessDispatchCleanup;
static DRIVER_DISPATCH HwAccessDispatchDeviceControl;

/* Force emission of at least one DIR64 base relocation (.reloc) for MmLoadSystemImage */
static volatile PVOID g_KernelRelocAnchor = (PVOID)(ULONG_PTR)&DriverEntry;

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(INIT, HwAccessApplyDeviceSecurity)
#pragma alloc_text(PAGE, HwAccessUnload)
#pragma alloc_text(PAGE, HwAccessDispatchCreateClose)
#pragma alloc_text(PAGE, HwAccessDispatchCleanup)
#pragma alloc_text(PAGE, HwAccessDispatchDeviceControl)
#endif

/*
 * Restrict device access to LocalSystem and Builtin Administrators only.
 * Prevents unprivileged processes from accessing Ring-0 hardware primitives.
 */
NTSTATUS HwAccessApplyDeviceSecurity(_In_ PDEVICE_OBJECT DeviceObject)
{
    NTSTATUS status;
    HANDLE deviceHandle = NULL;
    PACL dacl = NULL;
    ULONG daclSize;
    SECURITY_DESCRIPTOR sd;
    PSID systemSid;
    PSID adminsSid;

    PAGED_CODE();

    if (SeExports == NULL || SeExports->SeLocalSystemSid == NULL || SeExports->SeAliasAdminsSid == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    systemSid = SeExports->SeLocalSystemSid;
    adminsSid = SeExports->SeAliasAdminsSid;

    daclSize = (ULONG)(sizeof(ACL)
        + (2U * sizeof(ACCESS_ALLOWED_ACE))
        - (2U * sizeof(ULONG))
        + RtlLengthSid(systemSid)
        + RtlLengthSid(adminsSid));

    dacl = (PACL)ExAllocatePoolWithTag(PagedPool, daclSize, HWACCESS_POOL_TAG);
    if (dacl == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = RtlCreateAcl(dacl, daclSize, ACL_REVISION);
    if (!NT_SUCCESS(status)) {
        goto cleanup;
    }

    status = RtlAddAccessAllowedAce(dacl, ACL_REVISION, GENERIC_ALL, systemSid);
    if (!NT_SUCCESS(status)) {
        goto cleanup;
    }

    status = RtlAddAccessAllowedAce(dacl, ACL_REVISION, GENERIC_ALL, adminsSid);
    if (!NT_SUCCESS(status)) {
        goto cleanup;
    }

    status = RtlCreateSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    if (!NT_SUCCESS(status)) {
        goto cleanup;
    }

    status = RtlSetDaclSecurityDescriptor(&sd, TRUE, dacl, FALSE);
    if (!NT_SUCCESS(status)) {
        goto cleanup;
    }

    status = ObOpenObjectByPointer(
        DeviceObject,
        OBJ_KERNEL_HANDLE,
        NULL,
        WRITE_DAC,
        NULL,
        KernelMode,
        &deviceHandle
    );
    if (!NT_SUCCESS(status)) {
        goto cleanup;
    }

    status = ZwSetSecurityObject(deviceHandle, DACL_SECURITY_INFORMATION, &sd);

cleanup:
    if (deviceHandle != NULL) {
        ZwClose(deviceHandle);
    }
    if (dacl != NULL) {
        ExFreePoolWithTag(dacl, HWACCESS_POOL_TAG);
    }
    return status;
}

static NTSTATUS HwAccessHandleGetVersion(
    _In_  PIRP Irp,
    _In_  PIO_STACK_LOCATION IrpSp,
    _Out_ PULONG_PTR BytesReturned
)
{
    PHWACCESS_VERSION_INFO info;
    ULONG outLen = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;

    if (outLen < sizeof(HWACCESS_VERSION_INFO) || Irp->AssociatedIrp.SystemBuffer == NULL) {
        *BytesReturned = 0;
        return STATUS_BUFFER_TOO_SMALL;
    }

    info = (PHWACCESS_VERSION_INFO)Irp->AssociatedIrp.SystemBuffer;
    RtlZeroMemory(info, sizeof(*info));

    info->abi_version  = HWACCESS_ABI_VERSION;
    info->major        = HWACCESS_VERSION_MAJOR;
    info->minor        = HWACCESS_VERSION_MINOR;
    info->patch        = HWACCESS_VERSION_PATCH;
    info->capabilities = HWACCESS_CAP_MSR
                       | HWACCESS_CAP_IO_PORT
                       | HWACCESS_CAP_PCI_LEGACY
                       | HWACCESS_CAP_PCI_ECAM
                       | HWACCESS_CAP_PHYS_MEM
                       | HWACCESS_CAP_PHYS_MAP;

    *BytesReturned = sizeof(HWACCESS_VERSION_INFO);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI HwAccessDispatchCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    PAGED_CODE();

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI HwAccessDispatchCleanup(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
)
{
    PIO_STACK_LOCATION irpSp;
    PHWACCESS_DEVICE_EXTENSION devExt;

    PAGED_CODE();

    irpSp = IoGetCurrentIrpStackLocation(Irp);
    devExt = (PHWACCESS_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

    if (devExt != NULL && irpSp != NULL && irpSp->FileObject != NULL) {
        HwAccessCleanupFileMappings(devExt, irpSp->FileObject);
    }

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI HwAccessDispatchDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
)
{
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR bytesReturned = 0;
    PIO_STACK_LOCATION irpSp;
    PHWACCESS_DEVICE_EXTENSION devExt;
    ULONG ioctlCode;

    PAGED_CODE();

    irpSp = IoGetCurrentIrpStackLocation(Irp);
    devExt = (PHWACCESS_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    ioctlCode = irpSp->Parameters.DeviceIoControl.IoControlCode;

    switch (ioctlCode) {
        case IOCTL_HWACCESS_GET_VERSION:
            status = HwAccessHandleGetVersion(Irp, irpSp, &bytesReturned);
            break;

        case IOCTL_HWACCESS_READ_MSR:
            status = HwAccessHandleReadMsr(Irp, irpSp, &bytesReturned);
            break;

        case IOCTL_HWACCESS_WRITE_MSR:
            status = HwAccessHandleWriteMsr(Irp, irpSp, &bytesReturned);
            break;

        case IOCTL_HWACCESS_READ_IO_PORT:
            status = HwAccessHandleReadIoPort(Irp, irpSp, &bytesReturned);
            break;

        case IOCTL_HWACCESS_WRITE_IO_PORT:
            status = HwAccessHandleWriteIoPort(Irp, irpSp, &bytesReturned);
            break;

        case IOCTL_HWACCESS_READ_IO_INDEXED:
            status = HwAccessHandleReadIoIndexed(devExt, Irp, irpSp, &bytesReturned);
            break;

        case IOCTL_HWACCESS_WRITE_IO_INDEXED:
            status = HwAccessHandleWriteIoIndexed(devExt, Irp, irpSp, &bytesReturned);
            break;

        case IOCTL_HWACCESS_READ_PCI_CONFIG:
            status = HwAccessHandleReadPciConfig(devExt, Irp, irpSp, &bytesReturned);
            break;

        case IOCTL_HWACCESS_WRITE_PCI_CONFIG:
            status = HwAccessHandleWritePciConfig(devExt, Irp, irpSp, &bytesReturned);
            break;

        case IOCTL_HWACCESS_READ_PHYS_MEM:
            status = HwAccessHandleReadPhysMem(Irp, irpSp, &bytesReturned);
            break;

        case IOCTL_HWACCESS_WRITE_PHYS_MEM:
            status = HwAccessHandleWritePhysMem(Irp, irpSp, &bytesReturned);
            break;

        case IOCTL_HWACCESS_MAP_PHYS_MEM:
            status = HwAccessHandleMapPhysMem(devExt, Irp, irpSp, &bytesReturned);
            break;

        case IOCTL_HWACCESS_UNMAP_PHYS_MEM:
            status = HwAccessHandleUnmapPhysMem(devExt, Irp, irpSp, &bytesReturned);
            break;

        default:
            status = STATUS_INVALID_DEVICE_REQUEST;
            bytesReturned = 0;
            break;
    }

    Irp->IoStatus.Status = status;
    Irp->IoStatus.Information = bytesReturned;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

static VOID NTAPI HwAccessUnload(_In_ PDRIVER_OBJECT DriverObject)
{
    UNICODE_STRING symLink;
    PDEVICE_OBJECT deviceObject;
    PHWACCESS_DEVICE_EXTENSION devExt;

    PAGED_CODE();

    deviceObject = DriverObject->DeviceObject;
    if (deviceObject != NULL) {
        devExt = (PHWACCESS_DEVICE_EXTENSION)deviceObject->DeviceExtension;
        if (devExt != NULL) {
            HwAccessCleanupFileMappings(devExt, NULL);
        }

        RtlInitUnicodeString(&symLink, HWACCESS_SYMLINK_NAME_NT);
        IoDeleteSymbolicLink(&symLink);
        IoDeleteDevice(deviceObject);
    }
}

NTSTATUS NTAPI DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    NTSTATUS status;
    UNICODE_STRING deviceName;
    UNICODE_STRING symLink;
    PDEVICE_OBJECT deviceObject = NULL;
    PHWACCESS_DEVICE_EXTENSION devExt;

    UNREFERENCED_PARAMETER(RegistryPath);
    UNREFERENCED_PARAMETER(g_KernelRelocAnchor);

    RtlInitUnicodeString(&deviceName, HWACCESS_DEVICE_NAME_NT);
    RtlInitUnicodeString(&symLink, HWACCESS_SYMLINK_NAME_NT);

    status = IoCreateDevice(
        DriverObject,
        sizeof(HWACCESS_DEVICE_EXTENSION),
        &deviceName,
        FILE_DEVICE_UNKNOWN,
        FILE_DEVICE_SECURE_OPEN,
        FALSE,
        &deviceObject
    );
    if (!NT_SUCCESS(status)) {
        return status;
    }

    devExt = (PHWACCESS_DEVICE_EXTENSION)deviceObject->DeviceExtension;
    RtlZeroMemory(devExt, sizeof(*devExt));
    KeInitializeSpinLock(&devExt->PciConfigLock);
    KeInitializeSpinLock(&devExt->IoIndexedLock);
    ExInitializeFastMutex(&devExt->MappingMutex);
    InitializeListHead(&devExt->MappingList);

    status = HwAccessApplyDeviceSecurity(deviceObject);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(deviceObject);
        return status;
    }

    status = IoCreateSymbolicLink(&symLink, &deviceName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(deviceObject);
        return status;
    }

    DriverObject->MajorFunction[IRP_MJ_CREATE]         = HwAccessDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = HwAccessDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]        = HwAccessDispatchCleanup;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = HwAccessDispatchDeviceControl;
    DriverObject->DriverUnload                         = HwAccessUnload;

    deviceObject->Flags |= DO_BUFFERED_IO;
    deviceObject->Flags &= ~DO_DEVICE_INITIALIZING;

    return STATUS_SUCCESS;
}
