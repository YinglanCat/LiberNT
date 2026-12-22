/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Lease one validated engine, VidMm segment and DMA window to the render child
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "owner.h"

#define LG_TABLE_TAG 't01L'

static NTSTATUS LgReboot(LG_OWNER *Owner);
static NTSTATUS LgRestartLocked(LG_OWNER *Owner, LG110_RENDER *Render);

static BOOLEAN
LgOwnerAvailable(const LG_OWNER *Owner)
{
    const LG110_ENGINE_REQUEST *Lease = &Owner->Recovery;
    return Owner->Available && !Owner->Isolated && !Owner->ReleasePending &&
           Owner->Engine.Io.PowerState == PowerDeviceD0 && Lease->Context && Lease->Rundown &&
           Lease->DisplayPdo && Lease->Blank && Lease->Restore;
}

static VOID NTAPI
LgReference(PVOID Context)
{
    ObReferenceObject(Context);
}

static VOID NTAPI
LgDereference(PVOID Context)
{
    ObDereferenceObject(Context);
}

static NTSTATUS NTAPI
LgEnterRender(PVOID Context, LG110_RENDER *Render)
{
    LG_OWNER *Owner = ((PDEVICE_OBJECT)Context)->DeviceExtension;
    KeWaitForSingleObject(&Owner->Mutex, Executive, KernelMode, FALSE, NULL);
    if (!Owner->Recovering && LgOwnerAvailable(Owner) && Owner->Client == Render)
    {
        if (Owner->Engine.Online && Owner->Engine.Interrupt && Owner->Engine.Interrupt == Render->Submit.ParentInterrupt)
            return STATUS_SUCCESS;
        if (!Owner->Engine.Online && Owner->Engine.Halted && Render->Submit.Phase == Lg110SubmitReady &&
            LgRestartLocked(Owner, Render) == STATUS_SUCCESS)
            return STATUS_SUCCESS;
    }
    KeReleaseMutex(&Owner->Mutex, FALSE);
    return STATUS_DEVICE_NOT_READY;
}

static VOID NTAPI
LgLeaveRender(PVOID Context)
{
    LG_OWNER *Owner = ((PDEVICE_OBJECT)Context)->DeviceExtension;
    KeReleaseMutex(&Owner->Mutex, FALSE);
}

static VOID
LgFreeWorkspace(LG_OWNER *Owner)
{
    PDMA_ADAPTER Adapter = Owner->Engine.Adapter;
    PHYSICAL_ADDRESS Logical;
    Logical.QuadPart = Owner->Paging.Bus;
    if (Owner->Paging.Cpu)
        Adapter->DmaOperations->FreeCommonBuffer(Adapter, LG110_PAGING_DMA_BYTES, Logical, Owner->Paging.Cpu, FALSE);
    if (Owner->Paging.Tables)
        ExFreePoolWithTag(Owner->Paging.Tables, LG_TABLE_TAG);
    RtlZeroMemory(&Owner->Paging, sizeof(Owner->Paging));
    LgUnmapSegment(&Owner->Segment);
}

static NTSTATUS NTAPI
LgOpenRender(PVOID Context, LG110_RENDER *Render, const DXGKRNL_INTERFACE *Dxgk)
{
    LG_OWNER *Owner = ((PDEVICE_OBJECT)Context)->DeviceExtension;
    LG_ENGINE *Engine = &Owner->Engine;
    LG_SEGMENT *Segment = &Owner->Segment;
    PDMA_ADAPTER Adapter;
    PHYSICAL_ADDRESS Logical = {0};
    NTSTATUS Status = STATUS_DEVICE_NOT_READY;

    KeWaitForSingleObject(&Owner->Mutex, Executive, KernelMode, FALSE, NULL);
    Adapter = Engine->Adapter;
    if (!LgOwnerAvailable(Owner) || Owner->Recovering || Owner->Client || Engine->Copy.Queue ||
        !Adapter || !Adapter->DmaOperations || !Adapter->DmaOperations->AllocateCommonBuffer ||
        !Adapter->DmaOperations->FreeCommonBuffer)
        goto Exit;
    if (!Engine->Online)
    {
        Status = LgReboot(Owner);
        if (Status != STATUS_SUCCESS)
            goto Exit;
    }
    if (!Engine->Interrupt)
    {
        Status = STATUS_DEVICE_NOT_READY;
        goto Exit;
    }
    Status = LgMapSegment(Segment, Dxgk->DeviceHandle, &Engine->Ring.Resources, &Engine->Config.Gop,
                          &Owner->Cursor, Engine, &Owner->Scanout);
    if (Status != STATUS_SUCCESS)
        goto Exit;
    Status = STATUS_INSUFFICIENT_RESOURCES;
    Owner->Paging.TableCapacity = (ULONG)Segment->Scratch.Cpu.Length;
    Owner->Paging.Tables = ExAllocatePool2(POOL_FLAG_NON_PAGED, Owner->Paging.TableCapacity, LG_TABLE_TAG);
    if (!Owner->Paging.Tables)
        goto Fail;
    Owner->Paging.Cpu = Adapter->DmaOperations->AllocateCommonBuffer(Adapter, LG110_PAGING_DMA_BYTES, &Logical, FALSE);
    Owner->Paging.Bus = Logical.QuadPart;
    if (!Owner->Paging.Cpu || !Owner->Paging.Bus || Owner->Paging.Bus % PAGE_SIZE ||
        Owner->Paging.Bus > (1ULL << Segment->Adapter.DmaBits) - LG110_PAGING_DMA_BYTES)
        goto Fail;
    Status = LgBindCopyQueue(Engine, &Owner->Queue, &Segment->Adapter, &Owner->Mutex,
                             &Segment->Scratch, Segment->ScratchCpu, 2);
    if (Status != STATUS_SUCCESS)
        goto Fail;
    Segment->Adapter.GraphicsReady = Engine->DrawVerified && Engine->Graphics.GfxVerified;
    Segment->Adapter.InverseBlendReady = Segment->Adapter.GraphicsReady && Engine->InverseBlendVerified;
    Segment->Adapter.ProcessVmReady = Segment->Adapter.PhysicalPagingReady = TRUE;
    Segment->Adapter.VirtualSubmitReady = Segment->Adapter.FenceReady = TRUE;
    Status = Lg110InitializeRender(Render, &Owner->Queue, Segment->SegmentCpu, Dxgk, 0);
    if (Status == STATUS_SUCCESS)
    {
        Render->Submit.ParentInterrupt = Engine->Interrupt;
        Render->PagingDma = Owner->Paging;
        Owner->Client = Render;
        goto Exit;
    }
    if (LgUnbindCopyQueue(Engine, &Owner->Queue, FALSE) != STATUS_SUCCESS)
        goto Exit;
Fail:
    LgFreeWorkspace(Owner);
Exit:
    KeReleaseMutex(&Owner->Mutex, FALSE);
    return Status;
}

VOID
LgRetireOwner(LG_OWNER *Owner)
{
    Owner->Available = FALSE;
    Owner->ReleasePending = Owner->Isolated = TRUE;
    if (Owner->Client || Owner->Recovering)
        return;
    if (Owner->Engine.Copy.Queue && LgUnbindCopyQueue(&Owner->Engine, &Owner->Queue, TRUE) != STATUS_SUCCESS)
        return;
    if (Owner->Segment.Engine)
        LgFreeWorkspace(Owner);
    LgReleaseEngine(&Owner->Engine);
    Owner->ReleasePending = Owner->Isolated = FALSE;
}

static BOOLEAN
LgHaltRender(LG_OWNER *Owner)
{
    LG_ENGINE *Engine = &Owner->Engine;
    BOOLEAN Accessible = Owner->Available && !Owner->ReleasePending && !Owner->Isolated;

    if (Accessible && !Engine->Halted && Engine->HaltAttempted && !Engine->Interrupt)
        Engine->HaltAttempted = FALSE;
    Owner->Segment.Adapter.InverseBlendReady = FALSE;
    LgQuiesceEngine(Engine, Accessible);
    return Engine->Halted || Owner->Isolated;
}

static NTSTATUS NTAPI
LgResetRender(PVOID Context, LG110_RENDER *Render)
{
    LG_OWNER *Owner = ((PDEVICE_OBJECT)Context)->DeviceExtension;
    NTSTATUS Status = STATUS_DEVICE_NOT_READY;

    KeWaitForSingleObject(&Owner->Mutex, Executive, KernelMode, FALSE, NULL);
    if (Owner->Client == Render && !Owner->Recovering)
    {
        Render->Submit.ParentInterrupt = NULL;
        Status = LgHaltRender(Owner) ? Lg110StopSubmitStateAfterQuiesce(&Render->Submit) : STATUS_IO_DEVICE_ERROR;
    }
    KeReleaseMutex(&Owner->Mutex, FALSE);
    return Status;
}

typedef struct _LG_RECOVERY
{
    LG_OWNER *Owner;
    LG110_ENGINE_REQUEST Lease;
    BOOLEAN RestorePending;
} LG_RECOVERY;

static NTSTATUS NTAPI
LgConfirmBlank(PVOID Context)
{
    LG_RECOVERY *Recovery = Context;
    LG110_CP_IO *Io = &Recovery->Owner->Engine.Io;
    ULONG Control = MAXULONG;
    NTSTATUS Status = Io->Read32(Io->Context, 0x80, &Control);
    if (Status != STATUS_SUCCESS || (Control & 1))
    {
        Recovery->Owner->Engine.HaltAttempted = TRUE;
        return Status != STATUS_SUCCESS ? Status : STATUS_DEVICE_DATA_ERROR;
    }
    return Io->BothCrtcsDisabled ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_STATE;
}

static NTSTATUS NTAPI
LgRestoreDisplay(PVOID Context)
{
    LG_RECOVERY *Recovery = Context;
    LG110_ENGINE_REQUEST *Request = &Recovery->Lease;
    Recovery->RestorePending = FALSE;
    return Request->Restore(Request->Context);
}

static NTSTATUS
LgBootBlanked(LG_RECOVERY *Recovery, PULONGLONG Staging)
{
    static const ULONG Pointers[] = {0x24, 0x28, 0x38, 0x3c, 0x4c, 0x50};
    LG_ENGINE *Engine = &Recovery->Owner->Engine;
    LG110_CP_IO *Io = &Engine->Io;
    LG110_RESOURCES Resources = Engine->Ring.Resources;
    LG110_ENGINE_REQUEST Boot = {Recovery, LgConfirmBlank, LgRestoreDisplay, Recovery->Lease.DisplayPdo, NULL};
    LG110_COPY_QUEUE *Queue = Engine->Copy.Queue;
    ULONG Index;
    NTSTATUS Status;

    Recovery->RestorePending = TRUE;
    Io->BothCrtcsDisabled = TRUE;
    Status = Lg110StopCp(Io);
    if (Status != STATUS_SUCCESS)
    {
        Engine->Halted = FALSE;
        goto Restore;
    }
    for (Index = 0; Index < RTL_NUMBER_OF(Pointers); ++Index)
    {
        Status = Io->Write32(Io->Context, Pointers[Index], 0);
        if (Status != STATUS_SUCCESS)
            goto Restore;
    }
    RtlZeroMemory(&Engine->Mmu, sizeof(Engine->Mmu));
    RtlZeroMemory(&Engine->Ring, sizeof(Engine->Ring));
    RtlZeroMemory(&Engine->Graphics, sizeof(Engine->Graphics));
    RtlZeroMemory(&Engine->Ih, sizeof(Engine->Ih));
    Engine->Vectors = NULL;
    Engine->InterruptWriteIndex = 0;
    Engine->InterruptStatus = STATUS_SUCCESS;
    Engine->WriteVerified = Engine->VmVerified = Engine->DrawVerified = FALSE;
    Engine->InverseBlendVerified = FALSE;
    Engine->UploadVerified = FALSE;
    Engine->Config.TablePublished = FALSE;
    Engine->Halted = Engine->HaltAttempted = Engine->Attempted = FALSE;
    /* Suspend WDDM publication while the private VMID 1 draw test owns the offline rings. */
    Engine->Copy.Queue = NULL;
    Status = LgRunEngine(Engine, &Resources, &Boot, Engine->Firmware.Words, Staging, LG110_MMU_VRAM_BYTES_4K);
    Engine->Copy.Queue = Queue;
    if (!Engine->Attempted)
    {
        Engine->Halted = !Engine->HaltAttempted;
        Engine->Attempted = Engine->HaltAttempted = TRUE;
    }
    if (Status != STATUS_SUCCESS)
        Engine->Ring.Resources = Resources;
    else
        Engine->UploadBlocked = FALSE;
Restore:
    if (Recovery->RestorePending)
    {
        NTSTATUS Restored = LgRestoreDisplay(Recovery);
        Io->BothCrtcsDisabled = FALSE;
        if (Restored != STATUS_SUCCESS)
            return Restored;
    }
    return Status;
}

static BOOLEAN
LgCanReboot(const LG_OWNER *Owner)
{
    const LG_ENGINE *Engine = &Owner->Engine;
    return LgOwnerAvailable(Owner) && !Engine->Online && Engine->Halted && !Engine->Interrupt &&
           Engine->Io.Context && Engine->Vram && Engine->Common && Engine->Adapter &&
           Engine->Config.GpuPageBytes == LG_PAGE_4K && Engine->Firmware.Words &&
           Engine->Firmware.WordCount == LG110_CP_WORDS;
}

static NTSTATUS
LgReboot(LG_OWNER *Owner)
{
    LG_ENGINE *Engine = &Owner->Engine;
    LG_RECOVERY Recovery = {Owner, Owner->Recovery, FALSE};
    LG110_ENGINE_REQUEST *Lease = &Recovery.Lease;
    ULONGLONG Generation = Owner->RecoveryGeneration;
    LG110_RENDER *Client = Owner->Client;
    LONG Phase = Client ? Client->Submit.Phase : Lg110SubmitStopped;
    PVOID Registers = Engine->Io.Context;
    volatile ULONG *Vram = Engine->Vram;
    PUCHAR Common = Engine->Common;
    PDMA_ADAPTER Adapter = Engine->Adapter;
    PULONG Firmware = Engine->Firmware.Words;
    PULONGLONG Staging;
    ULONG Count;
    NTSTATUS Status;

    if (Owner->Recovering || !LgCanReboot(Owner))
        return STATUS_DEVICE_NOT_READY;
    Staging = ExAllocatePool2(POOL_FLAG_NON_PAGED, LG110_MMU_VRAM_BYTES_4K, LG_TABLE_TAG);
    if (!Staging)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = Lg110PrepareCp((PUCHAR)Firmware, LG110_CP_BYTES, (PULONG)Staging,
                            LG110_MMU_VRAM_BYTES_4K / sizeof(ULONG), &Count);
    if (Status != STATUS_SUCCESS)
        goto Exit;
    if (!ExAcquireRundownProtection(Lease->Rundown))
    {
        Status = STATUS_DEVICE_NOT_READY;
        goto Exit;
    }
    Owner->Recovering = TRUE;
    /* A pointer upload can hold the display locks while waiting for this mutex. */
    KeReleaseMutex(&Owner->Mutex, FALSE);
    Status = Lease->Blank(Lease->Context);
    KeWaitForSingleObject(&Owner->Mutex, Executive, KernelMode, FALSE, NULL);
    if (Status == STATUS_SUCCESS)
    {
        if (Generation != Owner->RecoveryGeneration || !LgCanReboot(Owner) ||
            Lease->Context != Owner->Recovery.Context || Lease->Rundown != Owner->Recovery.Rundown ||
            Lease->DisplayPdo != Owner->Recovery.DisplayPdo || Lease->Blank != Owner->Recovery.Blank ||
            Lease->Restore != Owner->Recovery.Restore || Owner->Client != Client ||
            Engine->Io.Context != Registers || Engine->Vram != Vram || Engine->Common != Common ||
            Engine->Adapter != Adapter || Engine->Firmware.Words != Firmware ||
            Engine->Copy.Queue != (Client ? &Owner->Queue : NULL) ||
            (Client && (Client->Queue != &Owner->Queue || Client->Submit.Phase != Phase)))
        {
            Status = Lease->Restore(Lease->Context);
            if (Status == STATUS_SUCCESS)
                Status = STATUS_DEVICE_NOT_READY;
        }
        else
            Status = LgBootBlanked(&Recovery, Staging);
    }
    ExReleaseRundownProtection(Lease->Rundown);
    Owner->Recovering = FALSE;
    if (Owner->ReleasePending && Owner->Isolated && !Owner->Client)
        LgRetireOwner(Owner);
Exit:
    ExFreePoolWithTag(Staging, LG_TABLE_TAG);
    return NT_SUCCESS(Status) && Status != STATUS_SUCCESS ? STATUS_IO_DEVICE_ERROR : Status;
}

static NTSTATUS
LgRestartLocked(LG_OWNER *Owner, LG110_RENDER *Render)
{
    LG_ENGINE *Engine = &Owner->Engine;
    LG110_SUBMIT_STATE *Submit = &Render->Submit;
    NTSTATUS Status;

    if (Owner->Client != Render || Owner->Recovering || !LgOwnerAvailable(Owner) ||
        Engine->Copy.Queue != &Owner->Queue || Render->Queue != &Owner->Queue ||
        (Submit->Phase != Lg110SubmitStopped && Submit->Phase != Lg110SubmitReady))
        return STATUS_DEVICE_NOT_READY;
    if (!Engine->Online)
    {
        Submit->ParentInterrupt = NULL;
        Status = LgReboot(Owner);
        if (Status != STATUS_SUCCESS)
            return Status;
        Submit->LastSequence = Submit->LastGraphicsSequence = 0;
    }
    if (!Engine->Interrupt || Owner->Queue.CheckInterrupts(Engine) != STATUS_SUCCESS)
    {
        LgHaltRender(Owner);
        return STATUS_IO_DEVICE_ERROR;
    }
    Owner->Segment.Adapter.GraphicsReady = Engine->DrawVerified && Engine->Graphics.GfxVerified;
    Owner->Segment.Adapter.InverseBlendReady = Owner->Segment.Adapter.GraphicsReady && Engine->InverseBlendVerified;
    Submit->ParentInterrupt = Engine->Interrupt;
    Submit->Failure = STATUS_SUCCESS;
    InterlockedExchange(&Submit->Phase, Lg110SubmitReady);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
LgRestartRender(PVOID Context, LG110_RENDER *Render)
{
    LG_OWNER *Owner = ((PDEVICE_OBJECT)Context)->DeviceExtension;
    NTSTATUS Status;
    KeWaitForSingleObject(&Owner->Mutex, Executive, KernelMode, FALSE, NULL);
    Status = LgRestartLocked(Owner, Render);
    KeReleaseMutex(&Owner->Mutex, FALSE);
    return Status;
}

static NTSTATUS NTAPI
LgCloseRender(PVOID Context, LG110_RENDER *Render, BOOLEAN Final)
{
    LG_OWNER *Owner = ((PDEVICE_OBJECT)Context)->DeviceExtension;
    LG_ENGINE *Engine = &Owner->Engine;
    NTSTATUS Status = STATUS_DEVICE_BUSY;
    KeWaitForSingleObject(&Owner->Mutex, Executive, KernelMode, FALSE, NULL);
    if (Owner->Client != Render || Owner->Recovering)
        goto Exit;
    if ((!Engine->Online || Render->Submit.Phase == Lg110SubmitNeedsReset || !Owner->Available) &&
        !LgHaltRender(Owner) && !Final)
        goto Exit;
    Status = Lg110StopSubmitStateAfterQuiesce(&Render->Submit);
    if (Status != STATUS_SUCCESS)
        goto Exit;
    Status = LgUnbindCopyQueue(Engine, &Owner->Queue, Owner->Isolated);
    if (Status == STATUS_SUCCESS)
        LgFreeWorkspace(Owner);
    else if (Final)
    {
        /* Only driver-private DMA and VRAM remain reachable; retain both until parent isolation. */
        Owner->Available = FALSE;
        Owner->ReleasePending = TRUE;
        Status = STATUS_SUCCESS;
    }
    else
        goto Exit;
    Owner->Client = NULL;
    Render->Submit.ParentInterrupt = NULL;
    RtlZeroMemory(&Render->PagingDma, sizeof(Render->PagingDma));
    if (Owner->ReleasePending && Owner->Isolated)
        LgRetireOwner(Owner);
Exit:
    KeReleaseMutex(&Owner->Mutex, FALSE);
    return Status;
}

NTSTATUS NTAPI
LgQueryRenderInterface(PDEVICE_OBJECT Fdo, PIO_STACK_LOCATION Stack)
{
    LG_RENDER_INTERFACE *Bus = (LG_RENDER_INTERFACE *)Stack->Parameters.QueryInterface.Interface;
    if (!Stack->Parameters.QueryInterface.InterfaceType ||
        !RtlEqualMemory(Stack->Parameters.QueryInterface.InterfaceType, &LgRenderInterfaceId, sizeof(GUID)))
        return STATUS_NOT_SUPPORTED;
    if (!Bus || Stack->Parameters.QueryInterface.Version != 1 || Stack->Parameters.QueryInterface.Size < sizeof(*Bus))
        return STATUS_INVALID_PARAMETER;
    Bus->Header.Size = sizeof(*Bus);
    Bus->Header.Version = 1;
    Bus->Header.Context = Fdo;
    Bus->Header.InterfaceReference = LgReference;
    Bus->Header.InterfaceDereference = LgDereference;
    Bus->Open = LgOpenRender;
    Bus->Enter = LgEnterRender;
    Bus->Leave = LgLeaveRender;
    Bus->Close = LgCloseRender;
    Bus->Reset = LgResetRender;
    Bus->Restart = LgRestartRender;
    LgReference(Fdo);
    return STATUS_SUCCESS;
}
