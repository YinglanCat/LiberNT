/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Hold a per-file cursor lease on the GPU that owns the POST surface
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "storage.h"

static NTSTATUS
LsdcRequest(_In_ PFILE_OBJECT File, _In_ ULONG Code, _In_ PVOID Input, _In_ ULONG InputBytes,
            _Out_opt_ PVOID Output, _In_ ULONG OutputBytes)
{
    PDEVICE_OBJECT Target = IoGetRelatedDeviceObject(File);
    IO_STATUS_BLOCK Result = {0};
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(Code, Target, Input, InputBytes, Output, OutputBytes, TRUE, &Event, &Result);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;
    IoGetNextIrpStackLocation(Irp)->FileObject = File;
    Status = IoCallDriver(Target, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = Result.Status;
    }
    if (NT_SUCCESS(Status) && Result.Information != OutputBytes)
        return STATUS_DEVICE_DATA_ERROR;
    return Status;
}

NTSTATUS
LsdcRequestEngine(_In_ PLSDC_STORAGE Storage, _In_ LG110_ENGINE_REQUEST *Request)
{
    PAGED_CODE();
    if (!Storage->File || !Request->DisplayPdo || Request->Rundown || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    return LsdcRequest(Storage->File, IOCTL_LG110_START_ENGINE, Request, sizeof(*Request), NULL, 0);
}

NTSTATUS
LsdcBindRecovery(_In_ PLSDC_STORAGE Storage, _In_ LG110_ENGINE_REQUEST *Request)
{
    PAGED_CODE();
    if (!Storage->File || !Request->DisplayPdo || !Request->Rundown || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    return LsdcRequest(Storage->File, IOCTL_LG110_BIND_RECOVERY, Request, sizeof(*Request), NULL, 0);
}

NTSTATUS
LsdcRequestScanout(_In_ PLSDC_STORAGE Storage, _In_ PDEVICE_OBJECT DisplayPdo,
                   _In_ SIZE_T Bytes, _Out_ LG110_SCANOUT_LEASE *Lease)
{
    LG110_SCANOUT_REQUEST Request = {0};

    PAGED_CODE();
    if (!Storage->File || !DisplayPdo || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    Request.DisplayPdo = DisplayPdo;
    Request.Bytes = Bytes;
    return LsdcRequest(Storage->File, IOCTL_LG110_ACQUIRE_SCANOUT, &Request, sizeof(Request),
                       Lease, sizeof(*Lease));
}

VOID
LsdcCloseStorage(_Inout_ PLSDC_STORAGE Storage)
{
    PAGED_CODE();
    if (Storage->File)
    {
        ObDereferenceObject(Storage->File);
        Storage->File = NULL;
    }
    if (Storage->Handle)
    {
        ZwClose(Storage->Handle);
        Storage->Handle = NULL;
    }
}

NTSTATUS
LsdcOpenStorage(_Inout_ PLSDC_STORAGE Storage, _In_ PHYSICAL_ADDRESS Base, _In_ SIZE_T Bytes)
{
    LG110_CURSOR_REQUEST Request = {0};
    PWSTR Interfaces, Path;
    UNICODE_STRING Name;
    NTSTATUS Status;

    PAGED_CODE();
    KeInitializeSpinLock(&Storage->Gate.Lock);
    Request.Gate = &Storage->Gate;
    Request.GopBase = Base;
    Request.GopBytes = Bytes;
    Status = IoGetDeviceInterfaces(&GUID_DEVINTERFACE_LG110_VRAM, NULL, 0, &Interfaces);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = STATUS_NO_SUCH_DEVICE;
    for (Path = Interfaces; *Path; Path += Name.Length / sizeof(WCHAR) + 1)
    {
        OBJECT_ATTRIBUTES Attributes;
        IO_STATUS_BLOCK Result;
        HANDLE Handle;
        PFILE_OBJECT File;

        RtlInitUnicodeString(&Name, Path);
        InitializeObjectAttributes(&Attributes, &Name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
        Status = ZwCreateFile(&Handle, FILE_READ_DATA | SYNCHRONIZE, &Attributes, &Result, NULL, 0,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
        if (!NT_SUCCESS(Status))
            continue;
        Storage->Handle = Handle;
        Status = ObReferenceObjectByHandle(Handle, FILE_READ_DATA, *IoFileObjectType, KernelMode,
                                           (PVOID *)&File, NULL);
        if (NT_SUCCESS(Status))
        {
            Storage->File = File;
            Status = LsdcRequest(File, IOCTL_LG110_ACQUIRE_CURSOR, &Request, sizeof(Request),
                                 &Storage->Lease, sizeof(Storage->Lease));
            if (NT_SUCCESS(Status))
                break;
        }
        LsdcCloseStorage(Storage);
    }
    ExFreePool(Interfaces);
    return Status;
}

NTSTATUS
LsdcUploadSlot(_In_ PVOID Context, _In_ ULONG Slot, _In_ const ULONG *Pixels)
{
    PLSDC_STORAGE Storage = Context;

    if (Slot > 1 || !Pixels || !Storage || !Storage->File || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    Storage->Upload.Slot = Slot;
    if (Pixels != Storage->Upload.Pixels)
        RtlCopyMemory(Storage->Upload.Pixels, Pixels, sizeof(Storage->Upload.Pixels));
    return LsdcRequest(Storage->File, IOCTL_LG110_UPLOAD_CURSOR, &Storage->Upload,
                       sizeof(Storage->Upload), NULL, 0);
}
