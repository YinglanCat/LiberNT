/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Pair a validated POST pipe with a cursor lease from the LG110 aperture owner
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "planes.h"
#include "cursor.h"
#include "scanout.h"
#include "storage.h"

typedef struct _LSDC_ENGINE_START
{
    PLSDC_MAPPING Dc;
    PSOFTGPU_DEVICE Device;
    LSDC_POST Post;
    BOOLEAN Attempted;
    BOOLEAN RestorePending;
} LSDC_ENGINE_START, *PLSDC_ENGINE_START;

typedef struct _LSDC_PLANES
{
    LSDC_CURSOR Cursor;
    LSDC_STORAGE Storage;
    LSDC_ENGINE_START Recovery;
    EX_RUNDOWN_REF RecoveryRundown;
    LSDC_POST Original;
} LSDC_PLANES, *PLSDC_PLANES;

static VOID LsdcAcquirePointer(PSOFTGPU_DEVICE Device);
static NTSTATUS NTAPI LsdcBlankRecovery(PVOID Context);
static NTSTATUS NTAPI LsdcRestoreRecovery(PVOID Context);

static BOOLEAN
LsdcCheckPost(_In_ PLSDC_ENGINE_START Start, _In_ BOOLEAN Blanked)
{
    PLSDC_MAPPING Dc = Start->Dc;

    ASSERT(Dc->Busy);
    if (Dc->CursorMirror.Mode.Config)
    {
        if (!Dc->Pairing || Dc->Scanout.Acquired || Dc->Scanout.Pending || Dc->VBlankBit || Dc->Armed ||
            (Dc->CursorContext && Start != &((PLSDC_PLANES)Dc->CursorContext)->Recovery) ||
            !LsdcCursorsDisabled(Dc->Base))
            return FALSE;
        return LsdcMirrorStable(Dc, Blanked) && LsdcCursorsDisabled(Dc->Base);
    }
    if (Dc->CursorContext && Start == &((PLSDC_PLANES)Dc->CursorContext)->Recovery)
        return Dc->Pairing && !Dc->Scanout.Pending && !Dc->Armed &&
               LsdcPostMatches(Dc->Base, &Start->Post, Blanked);
    return !Dc->Scanout.Acquired && !Dc->Scanout.Pending && !Dc->VBlankBit && !Dc->CursorContext &&
           LsdcCursorsDisabled(Dc->Base) && LsdcPostMatches(Dc->Base, &Start->Post, Blanked) &&
           LsdcCursorsDisabled(Dc->Base);
}

static BOOLEAN
LsdcSwitchMirror(PLSDC_MAPPING Dc, BOOLEAN Blanked)
{
    ULONG Config = Dc->CursorMirror.Mode.Config;
    ULONG Index, Attempt;
    LARGE_INTEGER Interval;
    ULONGLONG Begin;

    ASSERT(Dc->Busy);
    if (Blanked)
    {
        if (Dc->MirrorWrites || (LsdcRead(Dc->Base, LSDC_HDMI_HPD) & 3) != (1u << Dc->CursorMirror.Mode.PipeIndex))
            return FALSE;
        for (Index = 0; Index < 2; ++Index)
        {
            PUCHAR Pipe = LsdcPipeBase(Dc->Base, Index);
            if (LsdcRead(Pipe, LSDC_CONFIG) != Config)
                return FALSE;
            Dc->MirrorWrites |= (UCHAR)(1u << Index);
            WRITE_REGISTER_ULONG((PULONG)(Pipe + LSDC_CONFIG), Config & ~LSDC_CONFIG_ENABLED);
        }
    }

    Begin = KeQueryInterruptTime();
    Interval.QuadPart = -10000;
    for (Attempt = 0; Attempt < 50; ++Attempt)
    {
        for (Index = 0; !Blanked && Index < 2; ++Index)
        {
            PUCHAR Pipe = LsdcPipeBase(Dc->Base, Index);
            ULONG Live;
            if (!(Dc->MirrorWrites & (1u << Index)))
                continue;
            Live = LsdcRead(Pipe, LSDC_CONFIG);
            if ((Live ^ Config) & ~(LSDC_CONFIG_ENABLED | LSDC_CONFIG_FB1))
                continue;
            WRITE_REGISTER_ULONG((PULONG)(Pipe + LSDC_CONFIG), Live | LSDC_CONFIG_ENABLED);
            if (LsdcRead(Pipe, LSDC_CONFIG) == Config)
                Dc->MirrorWrites &= (UCHAR)~(1u << Index);
        }
        if ((Blanked || !Dc->MirrorWrites) && LsdcMirrorStable(Dc, Blanked))
            return TRUE;
        if (KeQueryInterruptTime() - Begin >= 3 * SOFTGPU_VSYNC_PERIOD_100NS ||
            KeDelayExecutionThread(KernelMode, FALSE, &Interval) != STATUS_SUCCESS)
            break;
    }
    DPRINT1("LSDC: mirror blank %u pending %x expected %08lx, read %08lx/%08lx\n", (unsigned)Blanked,
            (unsigned)Dc->MirrorWrites, Blanked ? Config & ~LSDC_CONFIG_ENABLED : Config,
            LsdcRead(Dc->Base, LSDC_CONFIG), LsdcRead(Dc->Base, LSDC_CONFIG + LSDC_PIPE_STEP));
    return FALSE;
}

static BOOLEAN
LsdcSetPostConfig(_In_ PLSDC_ENGINE_START Start, _In_ BOOLEAN Blanked)
{
    PLSDC_MODE Mode = &Start->Post.Mode;
    PUCHAR Pipe = LsdcPipeBase(Start->Dc->Base, Mode->PipeIndex);
    ULONG Value = Blanked ? Mode->Config & ~LSDC_CONFIG_ENABLED : Mode->Config;

    if (Start->Dc->CursorMirror.Mode.Config)
        return LsdcSwitchMirror(Start->Dc, Blanked) && LsdcCheckPost(Start, Blanked);
    WRITE_REGISTER_ULONG((PULONG)(Pipe + LSDC_CONFIG), Value);
    return LsdcCheckPost(Start, Blanked);
}

static NTSTATUS NTAPI
LsdcRestorePost(PVOID Context)
{
    PLSDC_ENGINE_START Start = Context;

    if (!Start->RestorePending)
        return STATUS_INVALID_DEVICE_STATE;
    if (Start->Dc->CursorMirror.Mode.Config || LsdcCheckPost(Start, TRUE))
    {
        if (!LsdcSetPostConfig(Start, FALSE))
            return STATUS_DEVICE_DATA_ERROR;
    }
    else if (!LsdcCheckPost(Start, FALSE))
        return STATUS_DEVICE_DATA_ERROR;
    Start->RestorePending = FALSE;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
LsdcBlankPost(PVOID Context)
{
    PLSDC_ENGINE_START Start = Context;

    if (Start->Attempted)
        return STATUS_INVALID_DEVICE_STATE;
    Start->Attempted = TRUE;
    if (Start->Dc->Pairing && Start->Device->Stopped)
        return STATUS_DELETE_PENDING;
    if (!LsdcCheckPost(Start, FALSE))
        return STATUS_DEVICE_BUSY;

    Start->RestorePending = TRUE;
    if (!LsdcSetPostConfig(Start, TRUE))
    {
        (VOID)LsdcRestorePost(Start);
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
LsdcColdStart(_In_ PSOFTGPU_DEVICE Device, _Inout_ PLSDC_PLANES Planes,
              _In_ ULONG Pipe, _In_ ULONGLONG Front)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    LSDC_ENGINE_START Start = {0};
    LG110_ENGINE_REQUEST Request = {&Start, LsdcBlankPost, LsdcRestorePost, Device->PhysicalDeviceObject, NULL};
    NTSTATUS Status = STATUS_SUCCESS;

    Dc->EngineStatus = STATUS_DEVICE_NOT_READY;
    if (!Device->PhysicalDeviceObject || Device->PlatformHardwarePointer || Device->BlankedScanout)
        return STATUS_SUCCESS;
    if (!LsdcTryEnter(Dc))
        return Dc->Pairing ? STATUS_DEVICE_BUSY : STATUS_NOT_SUPPORTED;
    Start.Dc = Dc;
    Start.Device = Device;
    if (Dc->CursorMirror.Mode.Config)
        Start.Post = Dc->CursorMirror;
    else if (!LsdcCapturePost(Device, Pipe, Front, &Start.Post))
    {
        LsdcLeave(Dc);
        return STATUS_SUCCESS;
    }
    if (Start.Post.Mode.PipeIndex == Pipe && Start.Post.Front == Front && LsdcCheckPost(&Start, FALSE))
    {
        if (Dc->CursorMirror.Mode.Config && !Dc->PairReports)
            DPRINT1("LSDC: LG110 lease %I64x, engine already started %u\n",
                    Planes->Storage.Lease.Offset, Planes->Storage.Lease.EngineStarted);
        Planes->Original = Start.Post;
        Planes->Recovery.Dc = Dc;
        Planes->Recovery.Device = Device;
        Dc->EngineStatus = Planes->Storage.Lease.EngineStarted ? STATUS_SUCCESS :
                           LsdcRequestEngine(&Planes->Storage, &Request);
        if (!NT_SUCCESS(Dc->EngineStatus))
            DPRINT1("LSDC: LG110 cold start returned %08lx on pipe %lu\n", Dc->EngineStatus, Pipe);

        if (Start.RestorePending && !NT_SUCCESS(LsdcRestorePost(&Start)))
        {
            DPRINT1("LSDC: POST restore failed on pipe %lu, saved config %08lx, front %I64x\n",
                    Pipe, Start.Post.Mode.Config, Front);
            Status = STATUS_DEVICE_DATA_ERROR;
        }
        else if (!LsdcCheckPost(&Start, FALSE))
            Status = STATUS_NOT_SUPPORTED;
    }
    else if (Dc->CursorMirror.Mode.Config)
    {
        Status = STATUS_RETRY;
    }
    LsdcLeave(Dc);
    return Status;
}

static BOOLEAN NTAPI
LsdcUpdateInterruptBack(PVOID Context)
{
    PLSDC_MAPPING Dc = Context;

    Dc->InterruptBack = Dc->Scanout.Address[1];
    return TRUE;
}

static BOOLEAN
LsdcPauseVBlank(PSOFTGPU_DEVICE Device, PLSDC_MAPPING Dc)
{
    KIRQL Irql;
    BOOLEAN Ready;

    KeAcquireSpinLock(&Device->FenceLock, &Irql);
    Ready = !Device->Stopped && !Device->VsyncSuspended && !Dc->Pairing &&
            (!Device->VsyncInterrupt || (Device->PlatformVsync &&
             Device->PlatformVsync(Device, SoftGpuVsyncDisarm)));
    if (Ready)
        Dc->Pairing = TRUE;
    KeReleaseSpinLock(&Device->FenceLock, Irql);
    return Ready;
}

static VOID
LsdcResumeVBlank(PSOFTGPU_DEVICE Device, PLSDC_MAPPING Dc)
{
    KIRQL Irql;

    KeAcquireSpinLock(&Device->FenceLock, &Irql);
    if (Device->VsyncInterrupt && Device->PlatformFlipFrame && Dc->DesktopBack)
        KeSynchronizeExecution(Device->VsyncInterrupt, LsdcUpdateInterruptBack, Dc);
    Dc->Pairing = FALSE;
    if (Device->PlatformVsync && Device->VsyncEnabled && !Device->VsyncSuspended && !Device->Stopped)
        Device->PlatformVsync(Device, SoftGpuVsyncArm);
    KeReleaseSpinLock(&Device->FenceLock, Irql);
}

static VOID
LsdcEndRecovery(PLSDC_ENGINE_START Start)
{
    PSOFTGPU_DEVICE Device = Start->Device;
    Start->Attempted = FALSE;
    LsdcLeave(Start->Dc);
    LsdcResumeVBlank(Device, Start->Dc);
    KeReleaseMutex(&Device->PointerMutex, FALSE);
    KeReleaseMutex(&Device->ScanoutMutex, FALSE);
    ExReleaseRundownProtection(&Device->ScanoutRundown);
}

static NTSTATUS NTAPI
LsdcRestoreRecovery(PVOID Context)
{
    PLSDC_PLANES Planes = Context;
    PLSDC_ENGINE_START Start = &Planes->Recovery;
    NTSTATUS Status;
    if (!Start->Attempted)
        return STATUS_INVALID_DEVICE_STATE;
    Status = LsdcRestorePost(Start);
    if (Status != STATUS_SUCCESS && (Start->Dc->MirrorWrites || LsdcCheckPost(Start, TRUE)))
        Status = LsdcRestorePost(Start);
    LsdcEndRecovery(Start);
    return Status;
}

static NTSTATUS NTAPI
LsdcBlankRecovery(PVOID Context)
{
    PLSDC_PLANES Planes = Context;
    PLSDC_ENGINE_START Start = &Planes->Recovery;
    PSOFTGPU_DEVICE Device = Start->Device;
    PLSDC_MAPPING Dc = Start->Dc;

    if (!ExAcquireRundownProtection(&Device->ScanoutRundown))
        return STATUS_DEVICE_BUSY;
    if (KeWaitForSingleObject(&Device->ScanoutMutex, Executive, KernelMode, FALSE, NULL) != STATUS_SUCCESS)
        goto Release;
    if (KeWaitForSingleObject(&Device->PointerMutex, Executive, KernelMode, FALSE, NULL) != STATUS_SUCCESS)
        goto Scanout;
    if (Device->PlatformServicesContext != Dc || Device->BlankedScanout || Device->FrameSuspended ||
        !LsdcPauseVBlank(Device, Dc))
        goto Pointer;
    if (!LsdcTryEnter(Dc))
        goto Resume;
    if (Dc->CursorContext != Planes || Start->Attempted ||
        (Start->RestorePending && !NT_SUCCESS(LsdcRestorePost(Start))))
    {
        LsdcLeave(Dc);
        goto Resume;
    }
    Start->Post = Planes->Original;
    if (Dc->Scanout.Acquired && Dc->Scanout.FrontIndex == 1 && Dc->Scanout.HasBack)
    {
        Start->Post.Mode.Config ^= LSDC_CONFIG_FB1;
        Start->Post.Front = Dc->Scanout.Address[1];
    }
    if (!LsdcCheckPost(Start, FALSE))
    {
        LsdcLeave(Dc);
        goto Resume;
    }
    Start->Attempted = Start->RestorePending = TRUE;
    if (LsdcSetPostConfig(Start, TRUE))
        return STATUS_SUCCESS;
    (VOID)LsdcRestoreRecovery(Planes);
    return STATUS_DEVICE_DATA_ERROR;
Resume:
    LsdcResumeVBlank(Device, Dc);
Pointer:
    KeReleaseMutex(&Device->PointerMutex, FALSE);
Scanout:
    KeReleaseMutex(&Device->ScanoutMutex, FALSE);
Release:
    ExReleaseRundownProtection(&Device->ScanoutRundown);
    return STATUS_DEVICE_BUSY;
}

static NTSTATUS
LsdcUseUploadedSlot(PVOID Context, ULONG Slot, const ULONG *Pixels)
{
    PLSDC_STORAGE Storage = Context;

    return !Slot && RtlEqualMemory(Storage->Upload.Pixels, Pixels, sizeof(Storage->Upload.Pixels)) ?
           STATUS_SUCCESS : STATUS_RETRY;
}

static NTSTATUS
LsdcActivatePointer(PSOFTGPU_DEVICE Device, PLSDC_PLANES Planes, ULONG Pipe, ULONGLONG Front)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    PLSDC_STORAGE Storage = &Planes->Storage;
    ULONGLONG Confirm;
    ULONG Generation;
    KIRQL Irql;
    NTSTATUS Status;

    Status = KeWaitForSingleObject(&Device->PointerMutex, Executive, KernelMode, FALSE, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Generation = Device->PointerShapeGeneration;
    if (!Device->PointerShapeValid && Dc->CursorMirror.Mode.Config)
    {
        KeAcquireSpinLock(&Device->PointerLock, &Irql);
        KeAcquireSpinLockAtDpcLevel(&Device->FenceLock);
        if (Device->Stopped || Device->VsyncSuspended || Device->PlatformHardwarePointer)
            Status = STATUS_DEVICE_NOT_READY;
        else
        {
            Planes->Cursor.Surface.Upload = LsdcUploadSlot;
            Dc->CursorContext = Planes;
            Device->PlatformHardwarePointer = TRUE;
        }
        KeReleaseSpinLockFromDpcLevel(&Device->FenceLock);
        KeReleaseSpinLock(&Device->PointerLock, Irql);
        goto Exit;
    }
    if (Device->Stopped || !Device->PointerShapeValid || !Generation)
    {
        KeReleaseMutex(&Device->PointerMutex, FALSE);
        return STATUS_DEVICE_NOT_READY;
    }
    RtlCopyMemory(Storage->Upload.Pixels, Device->PointerPixels, sizeof(Storage->Upload.Pixels));
    KeReleaseMutex(&Device->PointerMutex, FALSE);

    Status = LsdcUploadSlot(Storage, 0, Storage->Upload.Pixels);
    if (Status != STATUS_SUCCESS)
        return NT_SUCCESS(Status) ? STATUS_DEVICE_DATA_ERROR : Status;
    if (Device->Stopped)
        return STATUS_DELETE_PENDING;
    if (!Dc->CursorMirror.Mode.Config)
        LsdcStartDesktop(Device, Storage, Pipe, Front);
    if (!NT_SUCCESS(LsdcGetFrontAddress(Device, Pipe, &Confirm)) || Confirm != Front ||
        (Device->VsyncInterrupt && !LsdcPostMatches(Dc->Base, &Dc->InterruptPost, FALSE)))
        return STATUS_DEVICE_NOT_READY;

    Status = KeWaitForSingleObject(&Device->PointerMutex, Executive, KernelMode, FALSE, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Device->Stopped || Device->PlatformHardwarePointer || !Device->PointerShapeValid ||
        Generation != Device->PointerShapeGeneration)
    {
        Status = STATUS_RETRY;
        goto Exit;
    }
    Status = LsdcCursorUpdate(&Planes->Cursor, Device);
    if (!NT_SUCCESS(Status))
        goto Exit;

    KeAcquireSpinLock(&Device->PointerLock, &Irql);
    KeAcquireSpinLockAtDpcLevel(&Device->FenceLock);
    KeAcquireSpinLockAtDpcLevel(&Storage->Gate.Lock);
    if (Device->Stopped || Device->VsyncSuspended || !Storage->Gate.Ready)
        Status = STATUS_DEVICE_NOT_READY;
    else
    {
        Planes->Cursor.Surface.Upload = LsdcUploadSlot;
        Planes->Cursor.Generation = Generation;
        Dc->CursorContext = Planes;
        Device->PlatformHardwarePointer = TRUE;
    }
    KeReleaseSpinLockFromDpcLevel(&Storage->Gate.Lock);
    KeReleaseSpinLockFromDpcLevel(&Device->FenceLock);
    if (NT_SUCCESS(Status))
        SoftGpuPointerRestoreLocked(Device);
    KeReleaseSpinLock(&Device->PointerLock, Irql);
Exit:
    KeReleaseMutex(&Device->PointerMutex, FALSE);
    return Status;
}

static NTSTATUS
LsdcPairPlanes(PSOFTGPU_DEVICE Device, BOOLEAN First)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    PLSDC_PLANES Planes;
    LG110_CURSOR_LEASE *Lease;
    LSDC_CURSOR_SURFACE Surface;
    ULONGLONG Front, Confirm;
    ULONG Pipe;
    KIRQL Irql;
    NTSTATUS Status, Result = STATUS_NOT_SUPPORTED;
    BOOLEAN Paused = FALSE;

    PAGED_CODE();
    if (!Dc || Dc->CursorContext || !Device->Scanout || Device->ScanoutPhys.QuadPart <= 0 ||
        Device->ModeCount || Device->ScanoutShadowed ||
        (Device->Format != D3DDDIFMT_X8R8G8B8 && Device->Format != D3DDDIFMT_A8R8G8B8))
        return STATUS_NOT_SUPPORTED;

    if (!First && Dc->MirrorWrites)
    {
        if (!LsdcTryEnter(Dc))
            return STATUS_DEVICE_BUSY;
        Status = LsdcSwitchMirror(Dc, FALSE) ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
        LsdcLeave(Dc);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    if (Dc->CursorMirror.Mode.Config)
    {
        Pipe = Dc->CursorMirror.Mode.PipeIndex;
        Front = Dc->CursorMirror.Front;
        Status = STATUS_SUCCESS;
    }
    else
    {
        Status = LsdcReadCursorPlane(Device, &Pipe, &Front);
        if (!NT_SUCCESS(Status) && (!First || (Status != STATUS_DEVICE_BUSY && Status != STATUS_RETRY)))
            return First ? STATUS_NOT_SUPPORTED : Status;
    }

    /* AOSC routes VRAM with bit 48; upstream DRM programs the low 40 bits of BAR2. */
    if (NT_SUCCESS(Status) && Front != LSDC_VRAM_ROUTE &&
        Front != (Device->ScanoutPhys.QuadPart & LSDC_BUS_MASK))
    {
        if (First)
            DPRINT1("LSDC: pipe %lu has an unrecognized POST address %I64x\n", Pipe, Front);
        return STATUS_NOT_SUPPORTED;
    }
    if (First)
    {
        Dc->EngineStatus = STATUS_DEVICE_NOT_READY;
        Device->PlatformSwitchablePointer = TRUE;
        Device->PlatformAcquirePointer = LsdcAcquirePointer;
        Device->PlatformRefreshPointer = LsdcRefreshVisibility;
        if (Dc->CursorMirror.Mode.Config || !NT_SUCCESS(Status))
            return STATUS_NOT_SUPPORTED;
    }
    Planes = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Planes), SOFTGPU_POOL_TAG);
    if (!Planes)
        return First ? STATUS_NOT_SUPPORTED : STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Planes, sizeof(*Planes));
    ExInitializeRundownProtection(&Planes->RecoveryRundown);
    if (Dc->CursorMirror.Mode.Config && !Dc->PairReports)
        DPRINT1("LSDC: acquiring LG110 VRAM for pipe %lu, GOP %I64x+%Iu\n",
                Pipe, Device->ScanoutPhys.QuadPart, Device->ScanoutSize);
    Status = LsdcOpenStorage(&Planes->Storage, Device->ScanoutPhys, Device->ScanoutSize);
    if (!NT_SUCCESS(Status))
        goto Fail;
    Lease = &Planes->Storage.Lease;
    if (Lease->Offset < Device->ScanoutSize || (Lease->Offset & (LG110_CURSOR_SLOT_BYTES - 1)) ||
        Lease->VramBytes > MAXULONG || Lease->Offset > Lease->VramBytes ||
        LG110_CURSOR_BYTES > Lease->VramBytes - Lease->Offset)
    {
        Status = STATUS_DEVICE_DATA_ERROR;
        goto Release;
    }
    Status = LsdcGetFrontAddress(Device, Pipe, &Confirm);
    if (!NT_SUCCESS(Status) || Confirm != Front)
    {
        if (NT_SUCCESS(Status))
            Status = STATUS_DEVICE_DATA_ERROR;
        goto Release;
    }
    if (!First)
    {
        Status = STATUS_DEVICE_BUSY;
        if (Device->BlankedScanout || Device->VsyncSuspended || Device->FrameSuspended ||
            (Device->VsyncInterrupt && !LsdcPostMatches(Dc->Base, &Dc->InterruptPost, FALSE)))
            goto Release;
        Paused = LsdcPauseVBlank(Device, Dc);
        if (!Paused)
            goto Release;
    }
    Status = LsdcColdStart(Device, Planes, Pipe, Front);
    if (!NT_SUCCESS(Status))
    {
        Result = Status;
        goto Release;
    }
    if (!First && Device->Stopped)
    {
        Status = STATUS_DELETE_PENDING;
        goto Release;
    }
    Surface.DeviceAddress = Front + Lease->Offset;
    Surface.Bytes = LG110_CURSOR_BYTES;
    Surface.Context = &Planes->Storage;
    Surface.Upload = First ? LsdcUploadSlot : LsdcUseUploadedSlot;
    Surface.Gate = &Planes->Storage.Gate;
    Status = LsdcCursorInitialize(&Planes->Cursor, Dc->Base, LSDC_REGISTER_BYTES, Pipe, &Surface);
    if (!NT_SUCCESS(Status))
        goto Release;
    if (First)
    {
        Dc->CursorContext = Planes;
        KeAcquireSpinLock(&Device->PointerLock, &Irql);
        SoftGpuPointerRestoreLocked(Device);
        Device->PlatformHardwarePointer = TRUE;
        KeReleaseSpinLock(&Device->PointerLock, Irql);
        LsdcStartDesktop(Device, &Planes->Storage, Pipe, Front);
    }
    else
    {
        Status = LsdcActivatePointer(Device, Planes, Pipe, Front);
        if (!NT_SUCCESS(Status))
        {
            NTSTATUS Retired = LsdcCursorRetire(&Planes->Cursor);
            if (!NT_SUCCESS(LsdcStopDesktop(Device)) || !NT_SUCCESS(Retired))
            {
                Dc->CursorContext = Planes;
                LsdcResumeVBlank(Device, Dc);
                return STATUS_DEVICE_DATA_ERROR;
            }
            goto Release;
        }
        LsdcPublishDesktop(Device);
        if (!Device->VsyncInterrupt && !Device->Stopped)
            LsdcConnectVBlank(Device);
        LsdcResumeVBlank(Device, Dc);
    }
    if (Dc->EngineStatus == STATUS_SUCCESS && Planes->Recovery.Dc == Dc)
    {
        LG110_ENGINE_REQUEST Request = {Planes, LsdcBlankRecovery, LsdcRestoreRecovery,
                                        Device->PhysicalDeviceObject, &Planes->RecoveryRundown};
        Status = LsdcBindRecovery(&Planes->Storage, &Request);
        if (Status != STATUS_SUCCESS)
            DPRINT1("LSDC: LG110 recovery bind failed %08lx on pipe %lu\n", Status, Pipe);
    }
    DPRINT1("LSDC: pipe %lu POST %I64x, LG110 cursor %I64x, two 64x64 slots\n",
            Pipe, Front, Surface.DeviceAddress);
    return STATUS_SUCCESS;

Release:
    if (Paused)
        LsdcResumeVBlank(Device, Dc);
    LsdcCloseStorage(&Planes->Storage);
Fail:
    if (First && !NT_SUCCESS(Status))
        DPRINT1("LSDC: pipe %lu POST %I64x, GPU pairing failed %08lx\n", Pipe, Front, Status);
    ExFreePoolWithTag(Planes, SOFTGPU_POOL_TAG);
    return First ? Result : Status;
}

NTSTATUS
LsdcStartPlanes(_Inout_ PSOFTGPU_DEVICE Device)
{
    LsdcSelectPostOutput(Device);
    return LsdcPairPlanes(Device, TRUE);
}

static VOID NTAPI
LsdcPairWorker(PVOID Object, PVOID Context, PIO_WORKITEM WorkItem)
{
    PSOFTGPU_DEVICE Device = Context;
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    KIRQL Irql;
    BOOLEAN Retry, Contended = FALSE;
    NTSTATUS Status = STATUS_DEVICE_NOT_READY;

    PAGED_CODE();
    UNREFERENCED_PARAMETER(Object);
    if (NT_SUCCESS(KeWaitForSingleObject(&Device->ScanoutMutex, Executive, KernelMode, FALSE, NULL)))
    {
        if (!Device->Stopped && !Device->VsyncSuspended && !Device->FrameSuspended &&
            !Device->BlankedScanout && !Device->PlatformHardwarePointer && !Dc->CursorContext &&
            !Dc->Scanout.Acquired && !Dc->Scanout.Pending)
        {
            Status = LsdcPairPlanes(Device, FALSE);
            Contended = (Status == STATUS_DEVICE_BUSY || Status == STATUS_RETRY) &&
                        !Dc->PairRetried && !Dc->MirrorWrites && Dc->EngineStatus == STATUS_DEVICE_NOT_READY;
        }
        if (Dc->CursorMirror.Mode.Config && Dc->PairReports < 2)
        {
            ++Dc->PairReports;
            DPRINT1("LSDC: LG110 pairing %08lx engine %08lx, stopped %ld vsync %u frame %u blank %u cursor %u busy %ld\n",
                    Status, Dc->EngineStatus, Device->Stopped, Device->VsyncSuspended, Device->FrameSuspended,
                    Device->BlankedScanout != NULL, Device->PlatformHardwarePointer, Dc->Busy);
        }
        KeReleaseMutex(&Device->ScanoutMutex, FALSE);
    }

    KeAcquireSpinLock(&Device->FenceLock, &Irql);
    Retry = (Dc->PairAgain || Contended) && !Device->Stopped && !Device->VsyncSuspended && !Dc->CursorContext;
    Dc->PairRetried |= Contended;
    Dc->PairAgain = FALSE;
    Dc->PairQueued = Retry;
    KeReleaseSpinLock(&Device->FenceLock, Irql);
    if (Retry)
    {
        IoQueueWorkItemEx(WorkItem, LsdcPairWorker, DelayedWorkQueue, Device);
        return;
    }
    IoFreeWorkItem(WorkItem);
    ExReleaseRundownProtection(&Device->ScanoutRundown);
}

static VOID
LsdcAcquirePointer(PSOFTGPU_DEVICE Device)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    PIO_WORKITEM WorkItem;
    PDEVICE_OBJECT Stack;
    KIRQL Irql;

    if (!Dc || !Device->PhysicalDeviceObject || Device->BlankedScanout)
        return;
    KeAcquireSpinLock(&Device->FenceLock, &Irql);
    if (Device->Stopped || Device->VsyncSuspended || Dc->PairQueued || Dc->CursorContext)
    {
        if (Dc->PairQueued)
            Dc->PairAgain = TRUE;
        KeReleaseSpinLock(&Device->FenceLock, Irql);
        return;
    }
    if (!ExAcquireRundownProtection(&Device->ScanoutRundown))
    {
        KeReleaseSpinLock(&Device->FenceLock, Irql);
        return;
    }
    Dc->PairQueued = TRUE;
    Dc->PairRetried = Dc->PairAgain = FALSE;
    KeReleaseSpinLock(&Device->FenceLock, Irql);

    Stack = IoGetAttachedDeviceReference(Device->PhysicalDeviceObject);
    WorkItem = IoAllocateWorkItem(Stack);
    if (WorkItem)
    {
        if (Dc->CursorMirror.Mode.Config && !Dc->PairReports)
            DPRINT1("LSDC: queueing LG110 pairing on pipe %lu\n", Dc->CursorMirror.Mode.PipeIndex);
        IoQueueWorkItemEx(WorkItem, LsdcPairWorker, DelayedWorkQueue, Device);
    }
    else
    {
        DPRINT1("LSDC: failed to allocate GPU pairing work item\n");
        KeAcquireSpinLock(&Device->FenceLock, &Irql);
        Dc->PairQueued = FALSE;
        KeReleaseSpinLock(&Device->FenceLock, Irql);
        ExReleaseRundownProtection(&Device->ScanoutRundown);
    }
    ObDereferenceObject(Stack);
}

NTSTATUS
LsdcStopPlanes(_Inout_ PSOFTGPU_DEVICE Device)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    PLSDC_PLANES Planes;
    NTSTATUS Status;
    KIRQL Irql;

    PAGED_CODE();
    KeAcquireSpinLock(&Device->FenceLock, &Irql);
    if (Dc->PairQueued)
    {
        KeReleaseSpinLock(&Device->FenceLock, Irql);
        return STATUS_DEVICE_BUSY;
    }
    KeReleaseSpinLock(&Device->FenceLock, Irql);
    Status = LsdcStopDesktop(Device);
    if (!NT_SUCCESS(Status))
        return Status;
    if (!LsdcTryEnter(Dc))
        return STATUS_DEVICE_BUSY;
    if (Dc->Scanout.Acquired || Dc->Scanout.Pending || Dc->VBlankBit)
    {
        LsdcLeave(Dc);
        return STATUS_DEVICE_BUSY;
    }
    Planes = Dc->CursorContext;
    Device->PlatformSwitchablePointer = FALSE;
    Device->PlatformAcquirePointer = NULL;
    Device->PlatformRefreshPointer = NULL;
    if (Planes)
    {
        Status = LsdcCursorRetire(&Planes->Cursor);
        if (!NT_SUCCESS(Status))
            goto Exit;
    }
    if (Dc->MirrorWrites && !LsdcSwitchMirror(Dc, FALSE))
    {
        Status = STATUS_DEVICE_DATA_ERROR;
        goto Exit;
    }
    Dc->CursorMirror.Mode.Config = 0;
    if (!Planes)
        goto Exit;
    Device->PlatformHardwarePointer = FALSE;
    Dc->CursorContext = NULL;
    LsdcCloseStorage(&Planes->Storage);
    LsdcLeave(Dc);
    ExWaitForRundownProtectionRelease(&Planes->RecoveryRundown);
    ExFreePoolWithTag(Planes, SOFTGPU_POOL_TAG);
    return STATUS_SUCCESS;
Exit:
    LsdcLeave(Dc);
    return Status;
}

NTSTATUS
LsdcMovePointer(_Inout_ PSOFTGPU_DEVICE Device)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    PLSDC_PLANES Planes = Dc ? Dc->CursorContext : NULL;
    BOOLEAN First;
    NTSTATUS Status;

    if (!Planes)
        return STATUS_NOT_SUPPORTED;
    First = !Planes->Cursor.Generation;
    Status = LsdcCursorUpdate(&Planes->Cursor, Device);
    if (First && NT_SUCCESS(Status) && Planes->Cursor.Generation)
        DPRINT1("LSDC: hardware cursor active on pipe %lu, generation %lu, vblank %lu\n",
                Planes->Cursor.Pipe, Planes->Cursor.Generation,
                LsdcRead(LsdcPipeBase(Dc->Base, Planes->Cursor.Pipe), LSDC_VSYNC_COUNTER));
    return Status;
}

VOID
LsdcRefreshVisibility(_Inout_ PSOFTGPU_DEVICE Device)
{
    PAGED_CODE();
    if (!NT_SUCCESS(KeWaitForSingleObject(&Device->PointerMutex, Executive, KernelMode, FALSE, NULL)))
        return;
    if (Device->PlatformHardwarePointer)
        (VOID)LsdcMovePointer(Device);
    KeReleaseMutex(&Device->PointerMutex, FALSE);
}
