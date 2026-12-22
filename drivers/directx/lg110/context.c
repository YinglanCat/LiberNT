/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Retain WDDM process and device ownership through virtual COPY retirement
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "context.h"

#define LG110_WDDM_PAGE_BYTES 4096u
#define LG110_ROOT_ENTRIES    (1u << 10)
#define LG110_ROOT_BYTES      (LG110_ROOT_ENTRIES * sizeof(ULONGLONG))

C_ASSERT(LG110_ROOT_BYTES == 2 * LG110_WDDM_PAGE_BYTES);

#define LG110_PROCESS_TAG 'p01L'
#define LG110_DEVICE_TAG  'd01L'
#define LG110_CONTEXT_TAG 'c01L'

typedef struct _LG110_OBJECT
{
    LIST_ENTRY Link;
    LG110_CONTEXT_STATE *State;
    struct _LG110_OBJECT *Parent;
    HANDLE Runtime;
    ULONG Tag;
    volatile LONG References;
    BOOLEAN System;
} LG110_OBJECT;

typedef struct _LG110_KMD_CONTEXT
{
    LG110_OBJECT Object;
    D3DGPU_PHYSICAL_ADDRESS RootAddress;
    UINT RootEntries;
} LG110_KMD_CONTEXT;

C_ASSERT(FIELD_OFFSET(LG110_OBJECT, Link) == 0);
C_ASSERT(FIELD_OFFSET(LG110_KMD_CONTEXT, Object) == 0);

NTSTATUS
Lg110InitializeContextState(LG110_CONTEXT_STATE *State, HANDLE Adapter, const LG110_COPY_ADAPTER *Copy)
{
    DXGKARG_QUERYADAPTERINFO Query = {0};
    LG110_ADAPTER_INFO Info = {0};
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!State || !Adapter || !Copy)
        return STATUS_INVALID_PARAMETER;
    Query.Type = DXGKQAITYPE_UMDRIVERPRIVATE;
    Query.pInputData = Query.pOutputData = &Info;
    Query.InputDataSize = Query.OutputDataSize = sizeof(Info);
    Status = Lg110QueryAdapterInfo((HANDLE)Copy, &Query);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Copy->GpuPageBytes != LG110_WDDM_PAGE_BYTES)
        return STATUS_NOT_SUPPORTED;
    State->Adapter = Adapter;
    State->SegmentBase = Copy->Segment.DcAddress;
    State->SegmentBytes = Copy->Segment.Cpu.Length;
    State->CopyReady = Info.CopyReady != 0;
    State->Retired = FALSE;
    State->ObjectCount = 0;
    InitializeListHead(&State->Objects);
    ExInitializeFastMutex(&State->Lock);
    return STATUS_SUCCESS;
}

static LG110_OBJECT *
LookupLocked(LG110_CONTEXT_STATE *State, HANDLE Handle, ULONG Tag)
{
    PLIST_ENTRY Link;

    for (Link = State->Objects.Flink; Link != &State->Objects; Link = Link->Flink)
    {
        LG110_OBJECT *Object = (LG110_OBJECT *)Link;
        if (Object == Handle && Object->Tag == Tag)
            return Object;
    }
    return NULL;
}

static BOOLEAN
ActiveLocked(const LG110_OBJECT *Object)
{
    if (Object->State->Retired)
        return FALSE;
    for (; Object; Object = Object->Parent)
        if (!Object->Link.Flink)
            return FALSE;
    return TRUE;
}

static NTSTATUS
CreateObject(LG110_CONTEXT_STATE *State, ULONG Tag, HANDLE ParentHandle,
             BOOLEAN System, HANDLE Runtime, HANDLE *Result)
{
    LG110_OBJECT *Object, *Parent = NULL;
    SIZE_T Size = Tag == LG110_CONTEXT_TAG ? sizeof(LG110_KMD_CONTEXT) : sizeof(*Object);
    NTSTATUS Status = STATUS_INVALID_PARAMETER;

    ExAcquireFastMutex(&State->Lock);
    if (State->Retired)
    {
        Status = STATUS_INVALID_DEVICE_STATE;
        goto Exit;
    }
    if (Tag != LG110_PROCESS_TAG)
    {
        Parent = LookupLocked(State, ParentHandle, Tag == LG110_DEVICE_TAG ? LG110_PROCESS_TAG : LG110_DEVICE_TAG);
        if (!Parent || Parent->System != System || !ActiveLocked(Parent) || Parent->References == MAXLONG)
            goto Exit;
    }
    if (State->ObjectCount == MAXLONG)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Exit;
    }
    Object = ExAllocatePool2(POOL_FLAG_NON_PAGED, Size, Tag);
    if (!Object)
    {
        Status = STATUS_NO_MEMORY;
        goto Exit;
    }
    Object->State = State;
    Object->Parent = Parent;
    Object->Runtime = Runtime;
    Object->Tag = Tag;
    Object->System = System;
    Object->References = 1;
    if (Parent)
        InterlockedIncrement(&Parent->References);
    InterlockedIncrement(&State->ObjectCount);
    InsertHeadList(&State->Objects, &Object->Link);
    *Result = Object;
    Status = STATUS_SUCCESS;
Exit:
    ExReleaseFastMutex(&State->Lock);
    return Status;
}

static VOID
DereferenceObject(LG110_OBJECT *Object)
{
    while (Object && !InterlockedDecrement(&Object->References))
    {
        LG110_CONTEXT_STATE *State = Object->State;
        LG110_OBJECT *Parent = Object->Parent;
        ExFreePoolWithTag(Object, Object->Tag);
        InterlockedDecrement(&State->ObjectCount);
        Object = Parent;
    }
}

NTSTATUS
Lg110RetireContextState(LG110_CONTEXT_STATE *State)
{
    PLIST_ENTRY Link;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!State)
        return STATUS_INVALID_PARAMETER;
    if (!State->Adapter)
        return STATUS_SUCCESS;

    ExAcquireFastMutex(&State->Lock);
    State->Retired = TRUE;
    Link = State->Objects.Flink;
    InitializeListHead(&State->Objects);
    ExReleaseFastMutex(&State->Lock);

    while (Link != &State->Objects)
    {
        LG110_OBJECT *Object = (LG110_OBJECT *)Link;
        Link = Link->Flink;
        Object->Link.Flink = Object->Link.Blink = NULL;
        DereferenceObject(Object);
    }
    return InterlockedCompareExchange(&State->ObjectCount, 0, 0) ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

static NTSTATUS
DestroyObject(LG110_CONTEXT_STATE *State, HANDLE Handle, ULONG Tag)
{
    LG110_OBJECT *Object;

    if (!State || !State->Adapter || !Handle)
        return STATUS_INVALID_PARAMETER;
    ExAcquireFastMutex(&State->Lock);
    Object = LookupLocked(State, Handle, Tag);
    if (Object)
    {
        RemoveEntryList(&Object->Link);
        Object->Link.Flink = NULL;
    }
    ExReleaseFastMutex(&State->Lock);
    if (!Object)
        return STATUS_INVALID_PARAMETER;
    DereferenceObject(Object);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY
Lg110CreateProcess(HANDLE Adapter, DXGKARG_CREATEPROCESS *Args)
{
    LG110_CONTEXT_STATE *State = Adapter;
    DXGK_CREATEPROCESSFLAGS Allowed = {0};

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!State || !State->Adapter || !Args || !Args->hDxgkProcess)
        return STATUS_INVALID_PARAMETER;
    Allowed.SystemProcess = Allowed.GdiProcess = 1;
    if (Args->Flags.Value & ~Allowed.Value || Args->NumPasid || Args->pPasid)
        return STATUS_NOT_SUPPORTED;
    return CreateObject(State, LG110_PROCESS_TAG, NULL, Args->Flags.SystemProcess,
                        Args->hDxgkProcess, &Args->hKmdProcess);
}

NTSTATUS APIENTRY
Lg110DestroyProcess(HANDLE Adapter, HANDLE Process)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    return DestroyObject(Adapter, Process, LG110_PROCESS_TAG);
}

NTSTATUS APIENTRY
Lg110CreateDevice(HANDLE Adapter, DXGKARG_CREATEDEVICE *Args)
{
    LG110_CONTEXT_STATE *State = Adapter;
    DXGK_CREATEDEVICEFLAGS Allowed = {0};
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!State || !State->Adapter || !Args || !Args->hKmdProcess || (!Args->hDevice && !Args->Flags.SystemDevice))
        return STATUS_INVALID_PARAMETER;
    Allowed.SystemDevice = 1;
    if (Args->Flags.Value & ~Allowed.Value || Args->Pasid)
        return STATUS_NOT_SUPPORTED;
    Status = CreateObject(State, LG110_DEVICE_TAG, Args->hKmdProcess, Args->Flags.SystemDevice,
                          Args->hDevice, &Args->hDevice);
    if (NT_SUCCESS(Status))
        Args->pInfo = NULL;
    return Status;
}

NTSTATUS APIENTRY
Lg110DestroyDevice(HANDLE Handle)
{
    LG110_OBJECT *Device = Handle;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    return DestroyObject(Device ? Device->State : NULL, Handle, LG110_DEVICE_TAG);
}

HANDLE
Lg110GetDeviceAdapter(HANDLE Handle)
{
    LG110_OBJECT *Device = Handle;
    LG110_CONTEXT_STATE *State;
    HANDLE Adapter = NULL;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !Device || Device->Tag != LG110_DEVICE_TAG)
        return NULL;
    State = Device->State;
    ExAcquireFastMutex(&State->Lock);
    if (ActiveLocked(Device))
        Adapter = State->Adapter;
    ExReleaseFastMutex(&State->Lock);
    return Adapter;
}

HANDLE
Lg110GetDeviceProcess(LG110_CONTEXT_STATE *State, HANDLE Handle)
{
    LG110_OBJECT *Device;
    HANDLE Process = NULL;
    ExAcquireFastMutex(&State->Lock);
    Device = LookupLocked(State, Handle, LG110_DEVICE_TAG);
    if (Device && !Device->System && ActiveLocked(Device))
        Process = Device->Parent;
    ExReleaseFastMutex(&State->Lock);
    return Process;
}

NTSTATUS APIENTRY
Lg110CreateContext(HANDLE Handle, DXGKARG_CREATECONTEXT *Args)
{
    LG110_OBJECT *Device = Handle;
    LG110_CONTEXT_STATE *State;
    DXGK_CREATECONTEXTFLAGS Allowed = {0};
    DXGK_CONTEXTINFO Info = {0};
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Device || Device->Tag != LG110_DEVICE_TAG || !Args)
        return STATUS_INVALID_PARAMETER;
    State = Device->State;
    Allowed.VirtualAddressing = 1;
    Allowed.SystemContext = Device->System;
    if (Args->PrivateDriverDataSize || Args->pPrivateDriverData)
        return STATUS_GRAPHICS_DRIVER_MISMATCH;
    if (Args->Flags.Value & ~Allowed.Value)
        return STATUS_NOT_SUPPORTED;
    if (Args->Flags.SystemContext != Device->System || Args->EngineAffinity != 1 || Args->NodeOrdinal)
        return STATUS_INVALID_PARAMETER;
    if (!Device->System)
    {
        if (!State->CopyReady)
            return STATUS_DEVICE_NOT_READY;
        if (!Args->Flags.VirtualAddressing)
            return STATUS_NOT_SUPPORTED;
        if (!Args->hContext)
            return STATUS_INVALID_PARAMETER;
        Info.DmaBufferSize = LG110_COPY_IB_BYTES;
        Info.DmaBufferSegmentSet = 1u << (LG110_COPY_SEGMENT_ID - 1);
        Info.Caps.NoPatchingRequired = 1;
    }
    Status = CreateObject(State, LG110_CONTEXT_TAG, Handle, Device->System, Args->hContext, &Args->hContext);
    if (NT_SUCCESS(Status))
        Args->ContextInfo = Info;
    return Status;
}

NTSTATUS APIENTRY
Lg110DestroyContext(HANDLE Handle)
{
    LG110_OBJECT *Context = Handle;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    return DestroyObject(Context ? Context->State : NULL, Handle, LG110_CONTEXT_TAG);
}

VOID APIENTRY
Lg110SetRootPageTable(HANDLE Adapter, const DXGKARG_SETROOTPAGETABLE *Args)
{
    LG110_CONTEXT_STATE *State = Adapter;
    LG110_KMD_CONTEXT *Context;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !State || !State->Adapter || !Args)
        return;
    ExAcquireFastMutex(&State->Lock);
    Context = (LG110_KMD_CONTEXT *)LookupLocked(State, Args->hContext, LG110_CONTEXT_TAG);
    if (Context && ActiveLocked(&Context->Object))
    {
        Context->RootEntries = 0;
        if (Args->Address.SegmentId == LG110_COPY_SEGMENT_ID && Args->NumEntries == LG110_ROOT_ENTRIES &&
            !(Args->Address.SegmentOffset & (LG110_WDDM_PAGE_BYTES - 1)) && State->SegmentBytes >= LG110_ROOT_BYTES &&
            Args->Address.SegmentOffset <= State->SegmentBytes - LG110_ROOT_BYTES)
        {
            Context->RootAddress = Args->Address;
            Context->RootEntries = Args->NumEntries;
        }
    }
    ExReleaseFastMutex(&State->Lock);
}

NTSTATUS
Lg110ReferenceCopySubmission(LG110_CONTEXT_STATE *State, const DXGKARG_SUBMITCOMMANDVIRTUAL *Args,
                             LG110_COPY_SUBMISSION *Submission)
{
    const ULONGLONG Reserved = 1ULL << 20;
    DXGK_SUBMITCOMMANDFLAGS Allowed = {0};
    LG110_KMD_CONTEXT *Context;
    LG110_OBJECT *Device, *Process;

    if (!Submission)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Submission, sizeof(*Submission));
    Allowed.Resubmission = Allowed.Paging = 1;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !State || !State->Adapter || !Args ||
        Args->NodeOrdinal || Args->EngineOrdinal || !Args->SubmissionFenceId ||
        Args->Flags.Value & ~Allowed.Value || Args->DmaBufferUmdPrivateDataSize ||
        (!Args->Flags.Paging && (Args->DmaBufferPrivateDataSize || Args->pDmaBufferPrivateData)) ||
        Args->DmaBufferSize < LG110_XDMA_WORDS * sizeof(ULONG) ||
        Args->DmaBufferSize > (Args->Flags.Paging ? LG110_PAGING_IB_BYTES : LG110_COPY_IB_BYTES) ||
        Args->DmaBufferSize % (8 * sizeof(ULONG)) || Args->DmaBufferVirtualAddress % LG110_XDMA_IB_ALIGNMENT ||
        /* VidMm starts paging buffers at 64 KiB; the GPU fetches their staged copy at LG_COPY_IB_VA. */
        Args->DmaBufferVirtualAddress < (Args->Flags.Paging ? 64ULL * 1024 : Reserved) ||
        Args->DmaBufferVirtualAddress > (1ULL << 40) - Reserved - Args->DmaBufferSize)
        return STATUS_INVALID_PARAMETER;

    ExAcquireFastMutex(&State->Lock);
    Context = (LG110_KMD_CONTEXT *)LookupLocked(State, Args->hContext, LG110_CONTEXT_TAG);
    if (!Context || Context->Object.System != Args->Flags.Paging || !ActiveLocked(&Context->Object) ||
        !Context->RootEntries || Context->Object.References == MAXLONG)
    {
        ExReleaseFastMutex(&State->Lock);
        return STATUS_INVALID_PARAMETER;
    }
    if (Args->Flags.Paging)
    {
        LG110_PAGING_IB Ib;
        if (!Args->pDmaBufferPrivateData || Args->DmaBufferPrivateDataSize != sizeof(LG110_PAGING_PRIVATE) ||
            (ULONG_PTR)Args->pDmaBufferPrivateData % TYPE_ALIGNMENT(LG110_PAGING_PRIVATE))
        {
            ExReleaseFastMutex(&State->Lock);
            return STATUS_INVALID_PARAMETER;
        }
        RtlCopyMemory(&Ib, Args->pDmaBufferPrivateData, sizeof(Ib));
        if (Ib.Context != Context || Ib.Va != Args->DmaBufferVirtualAddress || Ib.Bytes != Args->DmaBufferSize ||
            !Ib.Physical || ((Ib.Physical | Ib.Va) & (LG110_WDDM_PAGE_BYTES - 1)))
        {
            ExReleaseFastMutex(&State->Lock);
            return STATUS_INVALID_PARAMETER;
        }
        Submission->Paging = TRUE;
        Submission->PagingPhysical = Ib.Physical;
        Submission->PagingData = Args->pDmaBufferPrivateData;
    }
    InterlockedIncrement(&Context->Object.References);
    Device = Context->Object.Parent;
    Process = Device->Parent;
    Submission->hKmdProcess = Process;
    Submission->hKmdDevice = Device;
    Submission->hKmdContext = Context;
    Submission->hDxgkProcess = Process->Runtime;
    Submission->hDxgkDevice = Device->Runtime;
    Submission->hDxgkContext = Context->Object.Runtime;
    Submission->RootAddress = Context->RootAddress;
    Submission->RootEntries = Context->RootEntries;
    Submission->RootGpuAddress = State->SegmentBase + Context->RootAddress.SegmentOffset;
    Submission->IbVa = Args->DmaBufferVirtualAddress;
    Submission->WordCount = Args->DmaBufferSize / sizeof(ULONG);
    Submission->SubmissionFenceId = Args->SubmissionFenceId;
    Submission->NodeOrdinal = Args->NodeOrdinal;
    Submission->EngineOrdinal = Args->EngineOrdinal;
    Submission->Resubmission = Args->Flags.Resubmission;
    ExReleaseFastMutex(&State->Lock);
    return STATUS_SUCCESS;
}

VOID
Lg110ReleaseCopySubmission(LG110_COPY_SUBMISSION *Submission)
{
    if (Submission)
    {
        LG110_OBJECT *Context = Submission->hKmdContext;
        RtlZeroMemory(Submission, sizeof(*Submission));
        DereferenceObject(Context);
    }
}
