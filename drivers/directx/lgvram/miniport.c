/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     WDDM 2.0 render-only miniport for an online LG110 PCI engine
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "provider.h"

#define LG_MINIPORT_TAG 'm01L'
#define LG_BATCH_TAG 'b01L'

typedef struct _LG_HANDLE_BATCH
{
    LIST_ENTRY Link;
    HANDLE Device;
    UINT Count;
    HANDLE Handles[ANYSIZE_ARRAY];
} LG_HANDLE_BATCH;

C_ASSERT(FIELD_OFFSET(LG_HANDLE_BATCH, Link) == 0);

typedef struct _LG_MINIPORT
{
    LG110_RENDER Render;
    LG_RENDER_INTERFACE Bus;
    PDEVICE_OBJECT Pdo;
    KMUTEX Lifecycle;
    LIST_ENTRY Allocations;
    LIST_ENTRY Bindings;
    EX_RUNDOWN_REF DpcRundown;
    volatile LONG Powered;
    BOOLEAN DpcClosed;
    BOOLEAN ResetPending;
    BOOLEAN ReadReported;
    BOOLEAN ReadFailureReported;
    BOOLEAN Started;
} LG_MINIPORT;

C_ASSERT(FIELD_OFFSET(LG_MINIPORT, Render) == 0);

DRIVER_INITIALIZE DriverEntry;

static NTSTATUS APIENTRY
LgAdd(CONST PDEVICE_OBJECT Pdo, PVOID *Context)
{
    LG_MINIPORT *Device;
    if (!Pdo || !Context)
        return STATUS_INVALID_PARAMETER;
    Device = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*Device), LG_MINIPORT_TAG);
    if (!Device)
        return STATUS_INSUFFICIENT_RESOURCES;
    Device->Pdo = Pdo;
    KeInitializeMutex(&Device->Lifecycle, 0);
    InitializeListHead(&Device->Allocations);
    InitializeListHead(&Device->Bindings);
    ExInitializeRundownProtection(&Device->DpcRundown);
    ExWaitForRundownProtectionRelease(&Device->DpcRundown);
    ExRundownCompleted(&Device->DpcRundown);
    Device->DpcClosed = TRUE;
    *Context = Device;
    return STATUS_SUCCESS;
}

static NTSTATUS
LgGetProvider(LG_MINIPORT *Device)
{
    LG_RENDER_INTERFACE *Bus = &Device->Bus;
    PIRP Irp = IoAllocateIrp(Device->Pdo->StackSize, FALSE);
    PIO_STACK_LOCATION Stack;
    NTSTATUS Status;
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Bus, sizeof(*Bus));
    Stack = IoGetNextIrpStackLocation(Irp);
    Stack->MajorFunction = IRP_MJ_PNP;
    Stack->MinorFunction = IRP_MN_QUERY_INTERFACE;
    Stack->Parameters.QueryInterface.InterfaceType = &LgRenderInterfaceId;
    Stack->Parameters.QueryInterface.Version = 1;
    Stack->Parameters.QueryInterface.Size = sizeof(*Bus);
    Stack->Parameters.QueryInterface.Interface = &Bus->Header;
    Stack->Parameters.QueryInterface.InterfaceSpecificData = NULL;
    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    Status = IoSynchronousCallDriver(Device->Pdo, Irp);
    if (Status == STATUS_SUCCESS)
        Status = Irp->IoStatus.Status;
    IoFreeIrp(Irp);
    if (Status != STATUS_SUCCESS)
        return Status;
    if (Bus->Header.Version != 1 || Bus->Header.Size != sizeof(*Bus) || !Bus->Header.Context ||
        !Bus->Header.InterfaceDereference || !Bus->Open || !Bus->Close || !Bus->Enter || !Bus->Leave ||
        !Bus->Reset || !Bus->Restart)
    {
        if (Bus->Header.InterfaceDereference)
            Bus->Header.InterfaceDereference(Bus->Header.Context);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
LgStart(PVOID Context, PDXGK_START_INFO Start, PDXGKRNL_INTERFACE Dxgk, PULONG Sources, PULONG Children)
{
    LG_MINIPORT *Device = Context;
    LG_RENDER_INTERFACE *Bus = &Device->Bus;
    NTSTATUS Status = STATUS_DEVICE_BUSY;
    if (!Start || !Dxgk || !Sources || !Children || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    *Sources = *Children = 0;
    KeWaitForSingleObject(&Device->Lifecycle, Executive, KernelMode, FALSE, NULL);
    if (!Device->Started && !Device->Render.Objects.ObjectCount &&
        IsListEmpty(&Device->Allocations) && IsListEmpty(&Device->Bindings))
    {
        Status = LgGetProvider(Device);
        if (Status == STATUS_SUCCESS)
        {
            Status = Bus->Open(Bus->Header.Context, &Device->Render, Dxgk);
            if (Status == STATUS_SUCCESS)
            {
                Device->Started = TRUE;
                Device->ResetPending = FALSE;
                ExReInitializeRundownProtection(&Device->DpcRundown);
                Device->DpcClosed = FALSE;
                InterlockedExchange(&Device->Powered, TRUE);
            }
            else
                Bus->Header.InterfaceDereference(Bus->Header.Context);
        }
    }
    KeReleaseMutex(&Device->Lifecycle, FALSE);
    return Status;
}

static VOID APIENTRY
LgDpc(PVOID Context)
{
    LG_MINIPORT *Device = Context;
    if (ExAcquireRundownProtection(&Device->DpcRundown))
    {
        Lg110SubmitDpcRoutine(&Device->Render.Submit);
        ExReleaseRundownProtection(&Device->DpcRundown);
    }
}

static VOID
LgDrainDpc(LG_MINIPORT *Device)
{
    if (Device->DpcClosed)
        return;
    ExWaitForRundownProtectionRelease(&Device->DpcRundown);
    ExRundownCompleted(&Device->DpcRundown);
    Device->DpcClosed = TRUE;
    InterlockedExchange(&Device->Render.Submit.DpcPending, 0);
}

static NTSTATUS
LgClose(LG_MINIPORT *Device, BOOLEAN Final)
{
    LG_RENDER_INTERFACE *Bus = &Device->Bus;
    NTSTATUS Status = STATUS_SUCCESS;
    KeWaitForSingleObject(&Device->Lifecycle, Executive, KernelMode, FALSE, NULL);
    InterlockedExchange(&Device->Powered, FALSE);
    if (Device->Started)
    {
        LgDrainDpc(Device);
        Status = Bus->Close(Bus->Header.Context, &Device->Render, Final);
        if (Status == STATUS_SUCCESS)
        {
            Device->Started = FALSE;
            Bus->Header.InterfaceDereference(Bus->Header.Context);
        }
    }
    KeReleaseMutex(&Device->Lifecycle, FALSE);
    return Status;
}

static NTSTATUS APIENTRY
LgStop(PVOID Context)
{
    return LgClose(Context, FALSE);
}

static NTSTATUS
LgAcquireHandles(LG_MINIPORT *Device, HANDLE Client, DXGKARG_CREATEALLOCATION *Create,
                 const DXGKARG_OPENALLOCATION *Open)
{
    LG_HANDLE_BATCH *Batch;
    UINT Index, Count;
    NTSTATUS Status = STATUS_DEVICE_NOT_READY;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Device || (Create ? !Create->pAllocationInfo : !Open || !Open->pOpenAllocation))
        return STATUS_INVALID_PARAMETER;
    Count = Create ? Create->NumAllocations : Open->NumAllocations;
    if (!Count || (SIZE_T)Count > (MAXULONG_PTR - FIELD_OFFSET(LG_HANDLE_BATCH, Handles)) / sizeof(HANDLE))
        return STATUS_INVALID_PARAMETER;
    for (Index = 0; Index < Count; ++Index)
    {
        if (Create)
            Create->pAllocationInfo[Index].hAllocation = NULL;
        else
            Open->pOpenAllocation[Index].hDeviceSpecificAllocation = NULL;
    }
    Batch = ExAllocatePool2(POOL_FLAG_NON_PAGED, FIELD_OFFSET(LG_HANDLE_BATCH, Handles) +
                            (SIZE_T)Count * sizeof(HANDLE), LG_BATCH_TAG);
    if (!Batch)
        return STATUS_NO_MEMORY;
    KeWaitForSingleObject(&Device->Lifecycle, Executive, KernelMode, FALSE, NULL);
    if (Device->Started)
    {
        Status = Create ? Lg110CreateAllocation(LG110_COPY_SEGMENT_ID, Device->Render.Objects.SegmentBytes, Create) :
                          Lg110OpenAllocation(Device->Render.GetHandleData, Open);
        if (Status == STATUS_SUCCESS)
        {
            Batch->Device = Client;
            Batch->Count = Count;
            for (Index = 0; Index < Count; ++Index)
                Batch->Handles[Index] = Create ? Create->pAllocationInfo[Index].hAllocation :
                                                 Open->pOpenAllocation[Index].hDeviceSpecificAllocation;
            InsertHeadList(Create ? &Device->Allocations : &Device->Bindings, &Batch->Link);
        }
    }
    KeReleaseMutex(&Device->Lifecycle, FALSE);
    if (Status != STATUS_SUCCESS)
        ExFreePoolWithTag(Batch, LG_BATCH_TAG);
    return Status;
}

static NTSTATUS APIENTRY
LgCreateAllocation(HANDLE Handle, DXGKARG_CREATEALLOCATION *Args)
{
    return LgAcquireHandles(Handle, NULL, Args, NULL);
}

static NTSTATUS APIENTRY
LgOpenAllocation(HANDLE Handle, const DXGKARG_OPENALLOCATION *Args)
{
    return LgAcquireHandles(Lg110GetDeviceAdapter(Handle), Handle, NULL, Args);
}

static BOOLEAN
LgFindHandle(PLIST_ENTRY Head, HANDLE Client, HANDLE Value, BOOLEAN Remove)
{
    PLIST_ENTRY Link;
    UINT Index;

    for (Link = Head->Flink; Link != Head; Link = Link->Flink)
    {
        LG_HANDLE_BATCH *Batch = (LG_HANDLE_BATCH *)Link;
        if (Batch->Device != Client)
            continue;
        for (Index = 0; Index < Batch->Count; ++Index)
        {
            if (Batch->Handles[Index] != Value)
                continue;
            if (Remove)
            {
                Batch->Handles[Index] = Batch->Handles[--Batch->Count];
                if (!Batch->Count)
                {
                    RemoveEntryList(Link);
                    ExFreePoolWithTag(Batch, LG_BATCH_TAG);
                }
            }
            return TRUE;
        }
    }
    return FALSE;
}

static NTSTATUS
LgReleaseHandles(LG_MINIPORT *Device, HANDLE Client, const DXGKARG_DESTROYALLOCATION *Destroy,
                 const DXGKARG_CLOSEALLOCATION *Close)
{
    PLIST_ENTRY Head;
    const HANDLE *Handles;
    UINT Index, Count;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Device || (!Destroy && !Close))
        return STATUS_INVALID_PARAMETER;
    Head = Destroy ? &Device->Allocations : &Device->Bindings;
    Handles = Destroy ? Destroy->pAllocationList : Close->pOpenHandleList;
    Count = Destroy ? Destroy->NumAllocations : Close->NumAllocations;
    if (Count && !Handles)
        return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&Device->Lifecycle, Executive, KernelMode, FALSE, NULL);
    for (Index = 0; Index < Count; ++Index)
        if (!LgFindHandle(Head, Client, Handles[Index], FALSE))
            goto Exit;
    Status = Destroy ? Lg110DestroyResidentAllocation(&Device->Render.Residency, Destroy) : Lg110CloseAllocation(Close);
    if (Status == STATUS_SUCCESS)
        for (Index = 0; Index < Count; ++Index)
            LgFindHandle(Head, Client, Handles[Index], TRUE);
Exit:
    KeReleaseMutex(&Device->Lifecycle, FALSE);
    return Status;
}

static NTSTATUS APIENTRY
LgDestroyAllocation(HANDLE Handle, const DXGKARG_DESTROYALLOCATION *Args)
{
    return LgReleaseHandles(Handle, NULL, Args, NULL);
}

static NTSTATUS APIENTRY
LgCloseAllocation(HANDLE Handle, const DXGKARG_CLOSEALLOCATION *Args)
{
    return LgReleaseHandles(Lg110GetDeviceAdapter(Handle), Handle, NULL, Args);
}

static NTSTATUS
LgDrainHandles(LG_MINIPORT *Device, PLIST_ENTRY Head)
{
    while (!IsListEmpty(Head))
    {
        LG_HANDLE_BATCH *Batch = (LG_HANDLE_BATCH *)Head->Flink;
        NTSTATUS Status;
        if (Head == &Device->Bindings)
        {
            DXGKARG_CLOSEALLOCATION Close = {0};
            Close.NumAllocations = Batch->Count;
            Close.pOpenHandleList = Batch->Handles;
            Status = Lg110CloseAllocation(&Close);
        }
        else
        {
            DXGKARG_DESTROYALLOCATION Destroy = {0};
            Destroy.NumAllocations = Batch->Count;
            Destroy.pAllocationList = Batch->Handles;
            Status = Lg110DestroyResidentAllocation(&Device->Render.Residency, &Destroy);
        }
        if (Status != STATUS_SUCCESS)
            return Status;
        RemoveEntryList(&Batch->Link);
        ExFreePoolWithTag(Batch, LG_BATCH_TAG);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
LgRemove(PVOID Context)
{
    LG_MINIPORT *Device = Context;
    NTSTATUS Status = LgClose(Device, TRUE);
    if (Status == STATUS_SUCCESS)
        Status = LgDrainHandles(Device, &Device->Bindings);
    if (Status == STATUS_SUCCESS)
        Status = LgDrainHandles(Device, &Device->Allocations);
    if (Status == STATUS_SUCCESS)
        Status = Lg110RetireContextState(&Device->Render.Objects);
    if (Status != STATUS_SUCCESS)
        return Status;
    ExFreePoolWithTag(Device, LG_MINIPORT_TAG);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
LgResetFromTimeout(HANDLE Context)
{
    LG_MINIPORT *Device = Context;
    NTSTATUS Status = STATUS_INVALID_DEVICE_STATE;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return Status;
    KeWaitForSingleObject(&Device->Lifecycle, Executive, KernelMode, FALSE, NULL);
    if (Device->Started)
    {
        LgDrainDpc(Device);
        Status = Device->Bus.Reset(Device->Bus.Header.Context, &Device->Render);
        Device->ResetPending = Status == STATUS_SUCCESS;
    }
    KeReleaseMutex(&Device->Lifecycle, FALSE);
    return Status;
}

static NTSTATUS APIENTRY
LgRestartFromTimeout(HANDLE Context)
{
    LG_MINIPORT *Device = Context;
    NTSTATUS Status = STATUS_INVALID_DEVICE_STATE;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return Status;
    KeWaitForSingleObject(&Device->Lifecycle, Executive, KernelMode, FALSE, NULL);
    if (Device->Started && Device->ResetPending && Device->Powered)
    {
        Status = Device->Bus.Restart(Device->Bus.Header.Context, &Device->Render);
        if (Status == STATUS_SUCCESS)
        {
            Device->ResetPending = FALSE;
            ExReInitializeRundownProtection(&Device->DpcRundown);
            Device->DpcClosed = FALSE;
        }
    }
    KeReleaseMutex(&Device->Lifecycle, FALSE);
    return Status;
}

static NTSTATUS APIENTRY
LgBuild(HANDLE Handle, DXGKARG_BUILDPAGINGBUFFER *Args)
{
    LG_MINIPORT *Device = Handle;
    NTSTATUS Status = STATUS_DEVICE_NOT_READY;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    KeWaitForSingleObject(&Device->Lifecycle, Executive, KernelMode, FALSE, NULL);
    if (Device->Started && Args && Args->Operation == DXGK_OPERATION_NOTIFY_RESIDENCY && !Args->NotifyResidency.Resident)
        Status = Lg110BuildResidentPagingBuffer(&Device->Render.Residency, Args);
    else if (Device->Started && Device->ResetPending && Args && Args->Operation == DXGK_OPERATION_TRANSFER &&
             !Args->Transfer.TransferSize && !Args->MultipassOffset)
    {
        DXGKARG_BUILDPAGINGBUFFER Evict = {0};
        Evict.Operation = DXGK_OPERATION_NOTIFY_RESIDENCY;
        Evict.NotifyResidency.hAllocation = Args->Transfer.hAllocation;
        Status = Lg110BuildResidentPagingBuffer(&Device->Render.Residency, &Evict);
    }
    else if (Device->Started && Device->Powered && !Device->DpcClosed)
    {
        Status = Device->Bus.Enter(Device->Bus.Header.Context, &Device->Render);
        if (Status == STATUS_SUCCESS)
        {
            Status = Lg110RenderBuildPaging(&Device->Render, Args);
            Device->Bus.Leave(Device->Bus.Header.Context);
        }
    }
    KeReleaseMutex(&Device->Lifecycle, FALSE);
    return Status;
}

static NTSTATUS APIENTRY
LgEscape(HANDLE Handle, const DXGKARG_ESCAPE *Args)
{
    LG_MINIPORT *Device = Handle;
    LG110_READBACK Request;
    HANDLE Process;
    NTSTATUS Status = STATUS_DEVICE_NOT_READY;
    BOOLEAN Report;
    D3DDDI_ESCAPEFLAGS Flags = {0};
    Flags.HardwareAccess = TRUE;
    if (!Args || !Args->hDevice || Args->hContext || Args->Flags.Value != Flags.Value ||
        !Args->pPrivateDriverData || Args->PrivateDriverDataSize < sizeof(Request) || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(&Request, Args->pPrivateDriverData, sizeof(Request));
    if (Request.Signature != LG110_READBACK_SIGNATURE || Request.Bytes != Args->PrivateDriverDataSize - sizeof(Request))
        return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&Device->Lifecycle, Executive, KernelMode, FALSE, NULL);
    if (Device->Started && !Device->DpcClosed && Device->Powered && Device->Render.Submit.Phase == Lg110SubmitReady &&
        Device->Bus.Enter(Device->Bus.Header.Context, &Device->Render) == STATUS_SUCCESS)
    {
        Process = Lg110GetDeviceProcess(&Device->Render.Objects, Args->hDevice);
        Status = Lg110ReadResident(&Device->Render.Residency, Process, &Request,
                                   (PUCHAR)Args->pPrivateDriverData + sizeof(Request));
        Device->Bus.Leave(Device->Bus.Header.Context);
    }
    Report = Status == STATUS_SUCCESS ? !Device->ReadReported : !Device->ReadFailureReported;
    if (Status == STATUS_SUCCESS)
        Device->ReadReported = TRUE;
    else
        Device->ReadFailureReported = TRUE;
    KeReleaseMutex(&Device->Lifecycle, FALSE);
    if (Report)
        DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "LG110: XDMA surface readback %u bytes status %08x\n",
                   (unsigned)Request.Bytes, (unsigned)Status);
    return Status;
}

static NTSTATUS APIENTRY
LgSubmit(HANDLE Handle, const DXGKARG_SUBMITCOMMANDVIRTUAL *Args)
{
    LG_MINIPORT *Device = Handle;
    LG110_SUBMIT_STATE *Submit = &Device->Render.Submit;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    ULONG Completed;

    if (!Args || KeGetCurrentIrql() != PASSIVE_LEVEL || !Args->SubmissionFenceId ||
        Args->NodeOrdinal || Args->EngineOrdinal)
        return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&Device->Lifecycle, Executive, KernelMode, FALSE, NULL);
    Completed = (ULONG)InterlockedCompareExchange(&Submit->CompletedFence, 0, 0);
    if (!Device->Started || Device->DpcClosed || (Completed && (LONG)(Args->SubmissionFenceId - Completed) <= 0))
        goto Exit;
    if (Device->Powered && Device->Bus.Enter(Device->Bus.Header.Context, &Device->Render) == STATUS_SUCCESS)
    {
        if (Submit->Phase == Lg110SubmitNotifyPending)
            Lg110RetrySubmitNotification(Submit);
        if (Submit->Phase == Lg110SubmitReady)
        {
            Status = Lg110SubmitCommandVirtual(Submit, Args);
            Device->Bus.Leave(Device->Bus.Header.Context);
            goto Retire;
        }
        Device->Bus.Leave(Device->Bus.Header.Context);
    }
    /* Keep the oldest fault outstanding for VidSch's watchdog, including a lost parent IRQ. */
    if (Submit->Phase == Lg110SubmitReady)
    {
        if (Lg110ReferenceCopySubmission(Submit->ContextState, Args, &Submit->Submission) != STATUS_SUCCESS)
            goto Retire;
        Submit->Submission.PagingData = NULL;
        Submit->Failure = STATUS_DEVICE_NOT_READY;
    }
    else
    {
        LG110_COPY_SUBMISSION Later;
        if ((Submit->Phase != Lg110SubmitNeedsReset && Submit->Phase != Lg110SubmitNotifyPending) ||
            (LONG)(Args->SubmissionFenceId - Submit->Submission.SubmissionFenceId) <= 0 ||
            Lg110ReferenceCopySubmission(Submit->ContextState, Args, &Later) != STATUS_SUCCESS)
            goto Exit;
        Lg110ReleaseCopySubmission(&Later);
    }
    InterlockedExchange(&Submit->Phase, Lg110SubmitNeedsReset);
    Status = STATUS_SUCCESS;
Retire:
    if (Status == STATUS_INVALID_PARAMETER && Submit->Phase == Lg110SubmitReady)
    {
        Completed = (ULONG)InterlockedCompareExchange(&Submit->CompletedFence, 0, 0);
        if (!Completed || (LONG)(Args->SubmissionFenceId - Completed) > 0)
            InterlockedExchange(&Submit->CompletedFence, (LONG)Args->SubmissionFenceId);
    }
Exit:
    KeReleaseMutex(&Device->Lifecycle, FALSE);
    return Status;
}

static NTSTATUS APIENTRY
LgPower(PVOID Context, ULONG Uid, DEVICE_POWER_STATE State, POWER_ACTION Action)
{
    LG_MINIPORT *Device = Context;
    NTSTATUS Status = STATUS_SUCCESS;
    UNREFERENCED_PARAMETER(Action);
    if (Uid != DISPLAY_ADAPTER_HW_ID || State < PowerDeviceD0 || State > PowerDeviceD3)
        return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&Device->Lifecycle, Executive, KernelMode, FALSE, NULL);
    if (State == PowerDeviceD0 && Device->Started)
    {
        Status = Device->DpcClosed ? STATUS_DEVICE_NOT_READY :
                 Device->Bus.Restart(Device->Bus.Header.Context, &Device->Render);
    }
    InterlockedExchange(&Device->Powered, State == PowerDeviceD0 && Status == STATUS_SUCCESS);
    KeReleaseMutex(&Device->Lifecycle, FALSE);
    return Status;
}

static VOID APIENTRY
LgReset(PVOID Context)
{
    LG_MINIPORT *Device = Context;
    InterlockedExchange(&Device->Powered, FALSE);
}

static NTSTATUS APIENTRY
LgIo(PVOID Context, ULONG Source, PVIDEO_REQUEST_PACKET Request)
{
    return STATUS_NOT_SUPPORTED;
}

static BOOLEAN APIENTRY
LgIrq(PVOID Context, ULONG Message)
{
    return FALSE;
}

static NTSTATUS APIENTRY
LgChildren(PVOID Context, PDXGK_CHILD_DESCRIPTOR Children, ULONG Bytes)
{
    if (Bytes && !Children)
        return STATUS_INVALID_PARAMETER;
    if (Bytes)
        RtlZeroMemory(Children, Bytes);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
LgChildStatus(PVOID Context, PDXGK_CHILD_STATUS Status, BOOLEAN NonDestructive)
{
    return STATUS_INVALID_PARAMETER;
}

static NTSTATUS APIENTRY
LgDescriptor(PVOID Context, ULONG Uid, PDXGK_DEVICE_DESCRIPTOR Descriptor)
{
    return STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED;
}

static VOID APIENTRY
LgUnload(VOID)
{
}

NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING Registry)
{
    DRIVER_INITIALIZATION_DATA Init = {0};
    Init.Version = DXGKDDI_INTERFACE_VERSION_WDDM2_0;
    Lg110InstallRenderCallbacks(&Init);
    Init.DxgkDdiCreateAllocation = LgCreateAllocation;
    Init.DxgkDdiDestroyAllocation = LgDestroyAllocation;
    Init.DxgkDdiOpenAllocation = LgOpenAllocation;
    Init.DxgkDdiCloseAllocation = LgCloseAllocation;
    Init.DxgkDdiAddDevice = LgAdd;
    Init.DxgkDdiStartDevice = LgStart;
    Init.DxgkDdiStopDevice = LgStop;
    Init.DxgkDdiRemoveDevice = LgRemove;
    Init.DxgkDdiDispatchIoRequest = LgIo;
    Init.DxgkDdiInterruptRoutine = LgIrq;
    Init.DxgkDdiQueryChildRelations = LgChildren;
    Init.DxgkDdiQueryChildStatus = LgChildStatus;
    Init.DxgkDdiQueryDeviceDescriptor = LgDescriptor;
    Init.DxgkDdiSetPowerState = LgPower;
    Init.DxgkDdiResetDevice = LgReset;
    Init.DxgkDdiResetFromTimeout = LgResetFromTimeout;
    Init.DxgkDdiRestartFromTimeout = LgRestartFromTimeout;
    Init.DxgkDdiDpcRoutine = LgDpc;
    Init.DxgkDdiUnload = LgUnload;
    Init.DxgkDdiBuildPagingBuffer = LgBuild;
    Init.DxgkDdiSubmitCommandVirtual = LgSubmit;
    Init.DxgkDdiEscape = LgEscape;
    return DxgkInitialize(Driver, Registry, &Init);
}
