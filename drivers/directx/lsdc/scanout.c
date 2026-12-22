/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     LS7A2000 owned double-buffer scanout and per-pipe VBlank
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "scanout.h"
#include "planes.h"
#include "storage.h"
#include "cursor.h"
#include "softgpu_2d_core.h"

#define LSDC_DMA_ALIGNMENT      256u
#define LSDC_INTERRUPT          0x1570
#define LSDC_INTERRUPT_ENABLES  0xffff0000u
#define LSDC_VSYNC0             (1u << 2)
#define LSDC_VSYNC1             (1u << 0)

static ULONG
LsdcVSyncBit(_In_ ULONG PipeIndex)
{
    ASSERT(PipeIndex < 2);
    return PipeIndex ? LSDC_VSYNC1 : LSDC_VSYNC0;
}

static VOID
LsdcWrite(_In_ PUCHAR Base, _In_ ULONG Offset, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Base + Offset), Value);
}

NTSTATUS
LsdcReadVBlank(_In_ PSOFTGPU_DEVICE Device, _Out_ PLSDC_VBLANK VBlank)
{
    LSDC_MODE Mode;
    PLSDC_MAPPING Dc;
    PUCHAR Pipe;
    ULONG Bit, Counter, Interrupt;
    NTSTATUS Status;

    if (!Device || !VBlank)
        return STATUS_INVALID_PARAMETER;
    Dc = Device->PlatformServicesContext;
    if (!Dc)
        return STATUS_NOT_SUPPORTED;
    if (!LsdcTryEnter(Dc))
        return STATUS_DEVICE_BUSY;
    Status = LsdcReadMode(Device, &Mode, NULL);
    if (!NT_SUCCESS(Status))
        goto Exit;
    Pipe = LsdcPipeBase(Dc->Base, Mode.PipeIndex);
    Bit = LsdcVSyncBit(Mode.PipeIndex);
    Counter = LsdcRead(Pipe, LSDC_VSYNC_COUNTER);
    Interrupt = LsdcRead(Dc->Base, LSDC_INTERRUPT);
    if (Interrupt == MAXULONG)
    {
        Status = STATUS_DEVICE_DATA_ERROR;
        goto Exit;
    }
    if (Counter != LsdcRead(Pipe, LSDC_VSYNC_COUNTER) || LsdcRead(Pipe, LSDC_CONFIG) != Mode.Config)
    {
        Status = STATUS_RETRY;
        goto Exit;
    }
    VBlank->Counter = Counter;
    VBlank->Enabled = !!(Interrupt & (Bit << 16));
    VBlank->Pending = !!(Interrupt & Bit);
Exit:
    LsdcLeave(Dc);
    return Status;
}

static BOOLEAN
LsdcBufferValid(_In_ const LSDC_BUFFER *Buffer, _In_ ULONGLONG FrameBytes)
{
    return Buffer->Bytes >= FrameBytes && Buffer->DcAddress < LSDC_ADDRESS_LIMIT &&
           !(Buffer->DcAddress & (LSDC_DMA_ALIGNMENT - 1)) &&
           Buffer->Bytes <= LSDC_VRAM_ROUTE - (Buffer->DcAddress & (LSDC_VRAM_ROUTE - 1));
}

static BOOLEAN
LsdcModeUnchanged(_In_ PSOFTGPU_DEVICE Device, _In_ const LSDC_MODE *Expected)
{
    LSDC_MODE Check;
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;

    /* LS7A2000 manual 20.2.9: the byte origin is shared by both slots and independent of CONFIG. */
    return NT_SUCCESS(LsdcReadMode(Device, &Check, NULL)) &&
           RtlEqualMemory(&Check, Expected, sizeof(Check)) &&
           !(LsdcRead(LsdcPipeBase(Dc->Base, Check.PipeIndex ^ 1), LSDC_CONFIG) & LSDC_CONFIG_SWITCH);
}

static NTSTATUS
LsdcAcquireBuffers(_In_ PSOFTGPU_DEVICE Device,
                   _In_ const LSDC_BUFFER *OwnedFront,
                   _In_opt_ const LSDC_BUFFER *OwnedBack,
                   _In_opt_ const LSDC_POST *Post)
{
    PLSDC_MAPPING Dc;
    LSDC_SCANOUT State = {0};
    PUCHAR Pipe;
    ULONGLONG Bytes;
    NTSTATUS Status;

    if (!Device || !OwnedFront)
        return STATUS_INVALID_PARAMETER;
    Dc = Device->PlatformServicesContext;
    if (!Dc)
        return STATUS_NOT_SUPPORTED;
    if (!LsdcTryEnter(Dc))
        return STATUS_DEVICE_BUSY;
    if (Dc->Scanout.Acquired || (Device->VsyncInterrupt && (!Post || !Dc->Pairing)))
    {
        Status = STATUS_DEVICE_BUSY;
        goto Exit;
    }
    Status = LsdcReadMode(Device, &State.Mode, NULL);
    if (!NT_SUCCESS(Status))
        goto Exit;
    if (State.Mode.Config & LSDC_CONFIG_SWITCH)
    {
        Status = STATUS_DEVICE_BUSY;
        goto Exit;
    }
    Bytes = (ULONGLONG)State.Mode.Pitch * (State.Mode.Vertical & 0xfff);
    if ((State.Mode.Pitch & (LSDC_DMA_ALIGNMENT - 1)) || !LsdcBufferValid(OwnedFront, Bytes) ||
        (OwnedBack && (!LsdcBufferValid(OwnedBack, Bytes) ||
                       ((OwnedFront->DcAddress ^ OwnedBack->DcAddress) & LSDC_VRAM_ROUTE) ||
                       (OwnedFront->DcAddress < OwnedBack->DcAddress + OwnedBack->Bytes &&
                        OwnedBack->DcAddress < OwnedFront->DcAddress + OwnedFront->Bytes))))
    {
        Status = STATUS_INVALID_PARAMETER;
        goto Exit;
    }

    Pipe = LsdcPipeBase(Dc->Base, State.Mode.PipeIndex);
    State.InitialSlot = !!(State.Mode.Config & LSDC_CONFIG_FB1);
    State.Address[0] = OwnedFront->DcAddress;
    State.HasBack = OwnedBack != NULL;
    if (OwnedBack)
    {
        State.Address[1] = OwnedBack->DcAddress;
        State.SavedBack = LsdcReadSlot(Pipe, State.InitialSlot ^ 1);
        State.BackSlot = State.SavedBack;
        if (State.SavedBack && State.SavedBack != State.Address[0] &&
            (Post || State.SavedBack != State.Address[1]))
        {
            Status = STATUS_DEVICE_BUSY;
            goto Exit;
        }
    }
    if ((OwnedBack && LsdcReadSlot(Pipe, State.InitialSlot ^ 1) != State.SavedBack) ||
        LsdcReadSlot(Pipe, State.InitialSlot) != State.Address[0] ||
        !LsdcModeUnchanged(Device, &State.Mode) ||
        (Post && (!RtlEqualMemory(&Post->Mode, &State.Mode, sizeof(State.Mode)) ||
                  !LsdcPostMatches(Dc->Base, Post, FALSE) || !LsdcCursorsDisabled(Dc->Base))))
    {
        Status = STATUS_DEVICE_NOT_READY;
        goto Exit;
    }
    State.Acquired = TRUE;
    Dc->Scanout = State;
Exit:
    LsdcLeave(Dc);
    return Status;
}

NTSTATUS
LsdcAcquireScanout(_In_ PSOFTGPU_DEVICE Device,
                   _In_ const LSDC_BUFFER *OwnedFront,
                   _In_opt_ const LSDC_BUFFER *OwnedBack)
{
    return LsdcAcquireBuffers(Device, OwnedFront, OwnedBack, NULL);
}

static NTSTATUS
LsdcCheckOwner(_In_ PSOFTGPU_DEVICE Device, _In_ PLSDC_MAPPING Dc, _Out_ PULONG Config)
{
    PLSDC_SCANOUT State = &Dc->Scanout;
    LSDC_MODE Live;
    ULONG Index;
    PUCHAR Pipe;
    NTSTATUS Status;

    ASSERT(Dc->Busy);
    ASSERT(State->Acquired);
    Status = LsdcReadMode(Device, &Live, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    *Config = Live.Config;
    Live.Config &= ~(LSDC_CONFIG_FB1 | LSDC_CONFIG_SWITCH);
    Live.Config |= State->Mode.Config & LSDC_CONFIG_FB1;
    if (!RtlEqualMemory(&Live, &State->Mode, sizeof(Live)))
        return STATUS_DEVICE_NOT_READY;
    Live.Config = *Config;

    Pipe = LsdcPipeBase(Dc->Base, Live.PipeIndex);
    Index = !!(*Config & LSDC_CONFIG_FB1) ^ State->InitialSlot;
    if ((!State->Pending && (Index != State->FrontIndex || (*Config & LSDC_CONFIG_SWITCH))) ||
        LsdcReadSlot(Pipe, State->InitialSlot) != State->Address[0] ||
        (State->HasBack && LsdcReadSlot(Pipe, State->InitialSlot ^ 1) != State->BackSlot) ||
        !LsdcModeUnchanged(Device, &Live))
    {
        return STATUS_DEVICE_NOT_READY;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
LsdcEnterScanout(_In_ PSOFTGPU_DEVICE Device, _Out_ PLSDC_MAPPING *Mapping)
{
    PLSDC_MAPPING Dc;

    if (!Device)
        return STATUS_INVALID_PARAMETER;
    Dc = Device->PlatformServicesContext;
    if (!Dc)
        return STATUS_NOT_SUPPORTED;
    if (!LsdcTryEnter(Dc))
        return STATUS_DEVICE_BUSY;
    if (!Dc->Scanout.Acquired)
    {
        LsdcLeave(Dc);
        return STATUS_DEVICE_NOT_READY;
    }
    *Mapping = Dc;
    return STATUS_SUCCESS;
}

static NTSTATUS
LsdcEnterOwned(_In_ PSOFTGPU_DEVICE Device, _Out_ PLSDC_MAPPING *Mapping, _Out_ PULONG Config)
{
    NTSTATUS Status = LsdcEnterScanout(Device, Mapping);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = LsdcCheckOwner(Device, *Mapping, Config);
    if (!NT_SUCCESS(Status))
        LsdcLeave(*Mapping);
    return Status;
}

static NTSTATUS
LsdcWriteBackSlot(_In_ PSOFTGPU_DEVICE Device,
                  _Inout_ PLSDC_MAPPING Dc,
                  _In_ ULONGLONG Address)
{
    PLSDC_SCANOUT State = &Dc->Scanout;
    PUCHAR Pipe = LsdcPipeBase(Dc->Base, State->Mode.PipeIndex);
    ULONG Slot = State->InitialSlot ^ 1;
    ULONG Config;
    NTSTATUS Status;
    ULONGLONG Partial;

    ASSERT(Dc->Busy);
    ASSERT(State->HasBack);
    ASSERT(!State->Pending);
    ASSERT(State->FrontIndex == 0);
    if (LsdcRead(Pipe, LSDC_CONFIG) != State->Mode.Config)
        return STATUS_DEVICE_NOT_READY;
    Partial = (State->BackSlot & ~0xffffffffull) | (ULONG)Address;
    if (Partial != State->BackSlot)
    {
        LsdcWrite(Pipe, Slot ? LSDC_FB1_LOW : LSDC_FB0_LOW, (ULONG)Address);
        if (LsdcReadSlot(Pipe, Slot) != Partial)
            return STATUS_DEVICE_DATA_ERROR;
        State->BackSlot = Partial;
    }
    if (State->BackSlot != Address)
    {
        Status = LsdcCheckOwner(Device, Dc, &Config);
        if (!NT_SUCCESS(Status))
            return Status;
        LsdcWrite(Pipe, Slot ? LSDC_FB1_HIGH : LSDC_FB0_HIGH, (ULONG)(Address >> 32));
        if (LsdcReadSlot(Pipe, Slot) != Address)
            return STATUS_DEVICE_DATA_ERROR;
        State->BackSlot = Address;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
LsdcQueueFlip(_In_ PSOFTGPU_DEVICE Device, _In_ ULONG BufferIndex)
{
    PLSDC_MAPPING Dc;
    PLSDC_SCANOUT State;
    ULONG Config;
    PUCHAR Pipe;
    NTSTATUS Status;

    if (BufferIndex > 1)
        return STATUS_INVALID_PARAMETER;
    Status = LsdcEnterOwned(Device, &Dc, &Config);
    if (!NT_SUCCESS(Status))
        return Status;
    State = &Dc->Scanout;
    if (!State->HasBack)
        Status = STATUS_NOT_SUPPORTED;
    else if (State->Pending)
        Status = STATUS_DEVICE_BUSY;
    else if (BufferIndex == State->FrontIndex)
        Status = STATUS_INVALID_PARAMETER;
    else
    {
        Pipe = LsdcPipeBase(Dc->Base, State->Mode.PipeIndex);
        KeMemoryBarrier();
        if (State->BackSlot != State->Address[1])
        {
            Status = LsdcWriteBackSlot(Device, Dc, State->Address[1]);
            if (!NT_SUCCESS(Status))
                goto Exit;
            Status = LsdcCheckOwner(Device, Dc, &Config);
            if (!NT_SUCCESS(Status))
                goto Exit;
        }
        State->Pending = TRUE;
        LsdcWrite(Pipe, LSDC_CONFIG, Config | LSDC_CONFIG_SWITCH);
        (VOID)LsdcRead(Pipe, LSDC_CONFIG);
    }
Exit:
    LsdcLeave(Dc);
    return Status;
}

NTSTATUS
LsdcPollFlip(_In_ PSOFTGPU_DEVICE Device, _Out_ PULONG FrontIndex)
{
    PLSDC_MAPPING Dc;
    PLSDC_SCANOUT State;
    ULONG Config, Index;
    NTSTATUS Status;

    if (!FrontIndex)
        return STATUS_INVALID_PARAMETER;
    Status = LsdcEnterOwned(Device, &Dc, &Config);
    if (!NT_SUCCESS(Status))
        return Status;
    State = &Dc->Scanout;
    Index = !!(Config & LSDC_CONFIG_FB1) ^ State->InitialSlot;
    if (State->Pending && (Index == State->FrontIndex || (Config & LSDC_CONFIG_SWITCH)))
        Status = STATUS_DEVICE_BUSY;
    else
    {
        State->FrontIndex = Index;
        State->Pending = FALSE;
        *FrontIndex = Index;
    }
    LsdcLeave(Dc);
    return Status;
}

static NTSTATUS
LsdcProgramVBlank(_Inout_ PLSDC_MAPPING Dc, _In_ ULONG Source)
{
    ULONG Owned = (ULONG)InterlockedCompareExchange(&Dc->VBlankBit, 0, 0);
    ULONG Bit = Source ? Source : Owned;
    ULONG Mask = Bit << 16;
    ULONG Value, Write, Check;

    if (!Bit)
        return STATUS_SUCCESS;
    if ((Bit != LSDC_VSYNC0 && Bit != LSDC_VSYNC1) || (Owned && Owned != Bit))
        return STATUS_DEVICE_DATA_ERROR;
    Value = LsdcRead(Dc->Base, LSDC_INTERRUPT);
    if (Value == MAXULONG)
    {
        if (Source || LsdcRead(Dc->Base, LSDC_CONFIG) != MAXULONG ||
            LsdcRead(Dc->Base, LSDC_CONFIG + LSDC_PIPE_STEP) != MAXULONG)
            return STATUS_DEVICE_DATA_ERROR;
    }
    else if (Source && (Value & Mask) != (Owned << 16))
        return STATUS_DEVICE_BUSY;
    else if (!!Source != !!(Value & Mask))
    {
        Write = (Value & LSDC_INTERRUPT_ENABLES & ~Mask) | (Source << 16);
        LsdcWrite(Dc->Base, LSDC_INTERRUPT, Write | (Value & Bit));
        Check = LsdcRead(Dc->Base, LSDC_INTERRUPT);
        if (Check == MAXULONG || !!(Check & Mask) != !!Source || (Source && (Check & Bit)))
        {
            if (Source && (Check & Mask))
                InterlockedExchange(&Dc->VBlankBit, (LONG)Bit);
            return STATUS_DEVICE_DATA_ERROR;
        }
    }
    InterlockedExchange(&Dc->VBlankBit, (LONG)Source);
    return STATUS_SUCCESS;
}

NTSTATUS
LsdcSetVBlankInterrupt(_In_ PSOFTGPU_DEVICE Device, _In_ BOOLEAN Enable)
{
    PLSDC_MAPPING Dc;
    ULONG Config;
    NTSTATUS Status = Enable ? LsdcEnterOwned(Device, &Dc, &Config) : LsdcEnterScanout(Device, &Dc);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = Device->VsyncInterrupt ? STATUS_DEVICE_BUSY : Dc->HasInterrupt ?
             LsdcProgramVBlank(Dc, Enable ? LsdcVSyncBit(Dc->Scanout.Mode.PipeIndex) : 0) :
             STATUS_NOT_SUPPORTED;
    LsdcLeave(Dc);
    return Status;
}

static NTSTATUS
LsdcAckSource(_In_ PLSDC_MAPPING Dc)
{
    ULONG Bit = (ULONG)InterlockedCompareExchange(&Dc->VBlankBit, 0, 0);
    ULONG Value;

    if (!Bit)
        return STATUS_NOT_FOUND;
    ASSERT(Bit == LSDC_VSYNC0 || Bit == LSDC_VSYNC1);
    Value = LsdcRead(Dc->Base, LSDC_INTERRUPT);
    if (Value == MAXULONG || !(Value & Bit) || !(Value & (Bit << 16)))
        return STATUS_NOT_FOUND;
    LsdcWrite(Dc->Base, LSDC_INTERRUPT, (Value & LSDC_INTERRUPT_ENABLES) | Bit);
    Value = LsdcRead(Dc->Base, LSDC_INTERRUPT);
    return !(Value & Bit) && (Value & (Bit << 16)) ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

BOOLEAN
LsdcAcknowledgeVBlank(_In_ PSOFTGPU_DEVICE Device)
{
    return Device && !Device->VsyncInterrupt && Device->PlatformServicesContext &&
           NT_SUCCESS(LsdcAckSource(Device->PlatformServicesContext));
}

static NTSTATUS
LsdcRestoreSlots(_In_ PSOFTGPU_DEVICE Device, _In_ BOOLEAN Release)
{
    PLSDC_MAPPING Dc;
    PLSDC_SCANOUT State;
    ULONG Config;
    NTSTATUS Status = LsdcEnterOwned(Device, &Dc, &Config);
    if (!NT_SUCCESS(Status))
        return Status;
    State = &Dc->Scanout;
    if (State->Pending || State->FrontIndex || (Release && InterlockedCompareExchange(&Dc->VBlankBit, 0, 0)))
        Status = STATUS_DEVICE_BUSY;
    else
    {
        if (State->BackSlot != State->SavedBack)
        {
            Status = LsdcWriteBackSlot(Device, Dc, State->SavedBack);
            if (NT_SUCCESS(Status) && !LsdcModeUnchanged(Device, &State->Mode))
                Status = STATUS_DEVICE_NOT_READY;
        }
        if (NT_SUCCESS(Status) && Release)
            RtlZeroMemory(State, sizeof(*State));
    }
    LsdcLeave(Dc);
    return Status;
}

NTSTATUS
LsdcReleaseScanout(_In_ PSOFTGPU_DEVICE Device)
{
    return LsdcRestoreSlots(Device, TRUE);
}

static BOOLEAN
LsdcInterruptMatches(_In_ PLSDC_MAPPING Dc)
{
    const LSDC_POST *Saved = &Dc->InterruptPost;
    PUCHAR Pipe = LsdcPipeBase(Dc->Base, Saved->Mode.PipeIndex);
    ULONG Attempt;

    if (!Dc->InterruptBack)
        return LsdcPostMatches(Dc->Base, Saved, FALSE);
    for (Attempt = 0; Attempt < 2; Attempt++)
    {
        LSDC_POST Post = *Saved;
        ULONG Config = LsdcRead(Pipe, LSDC_CONFIG);
        ULONG Change = Config ^ Post.Mode.Config;
        ULONG Slot = !!(Post.Mode.Config & LSDC_CONFIG_FB1);

        if (Change & ~(LSDC_CONFIG_SWITCH | LSDC_CONFIG_FB1))
            return FALSE;
        if (Change && (LsdcReadSlot(Pipe, Slot) != Saved->Front ||
                       LsdcReadSlot(Pipe, Slot ^ 1) != Dc->InterruptBack))
            return FALSE;
        if (Change & LSDC_CONFIG_FB1)
            Post.Front = Dc->InterruptBack;
        Post.Mode.Config = Config;
        if (LsdcPostMatches(Dc->Base, &Post, FALSE))
            return TRUE;
        if (LsdcRead(Pipe, LSDC_CONFIG) == Config)
            return FALSE;
    }
    return FALSE;
}

static BOOLEAN NTAPI
LsdcDisarm(PVOID Context)
{
    PLSDC_MAPPING Dc = Context;

    Dc->Armed = FALSE;
    return NT_SUCCESS(LsdcProgramVBlank(Dc, 0));
}

static BOOLEAN NTAPI
LsdcArm(PVOID Context)
{
    PLSDC_MAPPING Dc = Context;
    ULONG Bit = LsdcVSyncBit(Dc->InterruptPost.Mode.PipeIndex);

    if (!LsdcInterruptMatches(Dc) ||
        !NT_SUCCESS(LsdcProgramVBlank(Dc, Bit)) ||
        !LsdcInterruptMatches(Dc))
    {
        LsdcDisarm(Dc);
        return FALSE;
    }
    if (!Dc->Armed)
        Dc->LastVsync = KeQueryInterruptTime();
    Dc->Armed = TRUE;
    return TRUE;
}

static BOOLEAN NTAPI
LsdcWatchdog(PVOID Context)
{
    PSOFTGPU_DEVICE Device = Context;
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;

    if (Dc->Armed && KeQueryInterruptTime() - Dc->LastVsync < 3 * SOFTGPU_VSYNC_PERIOD_100NS)
        return TRUE;
    LsdcDisarm(Dc);
    SoftGpuNotifyVsync(Device);
    return FALSE;
}

static BOOLEAN
LsdcControlVsync(PSOFTGPU_DEVICE Device, SOFTGPU_VSYNC_ACTION Action)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;

    if (Action == SoftGpuVsyncWatchdog)
        return KeSynchronizeExecution(Device->VsyncInterrupt, LsdcWatchdog, Device);
    if (Action == SoftGpuVsyncDisarm)
        return KeSynchronizeExecution(Device->VsyncInterrupt, LsdcDisarm, Dc);
    if (Dc->Pairing || !Device->DxgkInterface.DxgkCbNotifyInterrupt || !Device->DxgkInterface.DxgkCbQueueDpc)
        return FALSE;
    return KeSynchronizeExecution(Device->VsyncInterrupt, LsdcArm, Dc);
}

static BOOLEAN NTAPI
LsdcInterrupt(PKINTERRUPT Interrupt, PVOID Context)
{
    PSOFTGPU_DEVICE Device = Context;
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    NTSTATUS Status = LsdcAckSource(Dc);

    UNREFERENCED_PARAMETER(Interrupt);
    if (Status == STATUS_NOT_FOUND)
        return FALSE;
    if (!NT_SUCCESS(Status) || !Dc->Armed || Device->Stopped || !Device->VsyncEnabled ||
        !LsdcInterruptMatches(Dc))
    {
        LsdcDisarm(Dc);
        return NT_SUCCESS(Status);
    }
    Dc->LastVsync = KeQueryInterruptTime();
    SoftGpuNotifyVsync(Device);
    return TRUE;
}

VOID
LsdcConnectVBlank(_Inout_ PSOFTGPU_DEVICE Device)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    PKINTERRUPT Interrupt;
    ULONGLONG Front;
    ULONG Pipe;
    NTSTATUS Status;

    PAGED_CODE();
    if (!Dc || Dc->CursorMirror.Mode.Config || !Dc->HasInterrupt || Device->VsyncInterrupt || !Device->PhysicalDeviceObject ||
        !Device->Scanout || Device->ScanoutPhys.QuadPart <= 0 || Device->ModeCount ||
        (Device->Format != D3DDDIFMT_X8R8G8B8 && Device->Format != D3DDDIFMT_A8R8G8B8) ||
        !NT_SUCCESS(LsdcGetActivePipe(Device, &Pipe)) ||
        !NT_SUCCESS(LsdcGetFrontAddress(Device, Pipe, &Front)) ||
        (Front != LSDC_VRAM_ROUTE && Front != (Device->ScanoutPhys.QuadPart & LSDC_BUS_MASK)) ||
        !LsdcTryEnter(Dc))
        return;

    if ((!Dc->Scanout.Acquired || (Device->PlatformFlipFrame && Dc->Scanout.HasBack &&
                                   !Dc->Scanout.FrontIndex && Dc->Scanout.Address[0] == Front &&
                                   Dc->Scanout.Mode.PipeIndex == Pipe)) &&
        !Dc->Scanout.Pending && !Dc->VBlankBit &&
        LsdcCapturePost(Device, Pipe, Front, &Dc->InterruptPost) && LsdcSyncValid(&Dc->InterruptPost.Mode) &&
        !(LsdcRead(Dc->Base, LSDC_INTERRUPT) & (LsdcVSyncBit(Pipe) << 16)))
    {
        Dc->InterruptBack = Dc->Scanout.Acquired ? Dc->Scanout.Address[1] : 0;
        /* DxgkpIsMiniportInterrupt excludes BasicDisplay from the port driver's interrupt connection. */
        Status = IoConnectInterrupt(&Interrupt, LsdcInterrupt, Device, NULL, Dc->Vector,
                                    Dc->Level, Dc->Level, LevelSensitive, Dc->Shared, Dc->Affinity, FALSE);
        if (NT_SUCCESS(Status))
        {
            KIRQL Irql;
            KeAcquireSpinLock(&Device->FenceLock, &Irql);
            if (!Dc->Pairing || (!Device->Stopped && !Device->VsyncSuspended))
            {
                Device->VsyncInterrupt = Interrupt;
                Device->PlatformVsync = LsdcControlVsync;
                Interrupt = NULL;
            }
            KeReleaseSpinLock(&Device->FenceLock, Irql);
            if (Interrupt)
                IoDisconnectInterrupt(Interrupt);
        }
        else
            DPRINT1("LSDC: VBlank vector %lu connection failed %08lx, using timer\n", Dc->Vector, Status);
    }
    LsdcLeave(Dc);
}

NTSTATUS
LsdcDisconnectVBlank(_Inout_ PSOFTGPU_DEVICE Device)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;

    PAGED_CODE();
    if (Device->VsyncInterrupt)
    {
        if (!KeSynchronizeExecution(Device->VsyncInterrupt, LsdcDisarm, Dc))
            return STATUS_DEVICE_DATA_ERROR;
        Device->PlatformVsync = NULL;
        IoDisconnectInterrupt(Device->VsyncInterrupt);
        Device->VsyncInterrupt = NULL;
    }
    return STATUS_SUCCESS;
}

static BOOLEAN
LsdcWaitInterval(_In_ ULONGLONG Start)
{
    LARGE_INTEGER Interval;

    if (KeQueryInterruptTime() - Start >= 3 * SOFTGPU_VSYNC_PERIOD_100NS)
        return FALSE;
    Interval.QuadPart = -10000;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
    return TRUE;
}

static NTSTATUS
LsdcWaitFront(_In_ PSOFTGPU_DEVICE Device, _Out_ PULONG Front)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    ULONGLONG Start = KeQueryInterruptTime();
    NTSTATUS Status;

    do
    {
        Status = LsdcPollFlip(Device, Front);
        if (NT_SUCCESS(Status) || (Status != STATUS_DEVICE_BUSY && !Dc->Scanout.Pending))
            return Status;
    } while (LsdcWaitInterval(Start));
    return Status == STATUS_DEVICE_BUSY ? STATUS_IO_TIMEOUT : Status;
}

static NTSTATUS
LsdcSwitchDesktop(_In_ PSOFTGPU_DEVICE Device, _In_ ULONG Target)
{
    ULONG Front;
    NTSTATUS Status;
    ULONGLONG Start = KeQueryInterruptTime();

    while ((Status = LsdcQueueFlip(Device, Target)) == STATUS_DEVICE_BUSY)
    {
        if (!LsdcWaitInterval(Start))
            return STATUS_IO_TIMEOUT;
    }
    if (!NT_SUCCESS(Status))
        return Status;
    Status = LsdcWaitFront(Device, &Front);
    if (!NT_SUCCESS(Status))
        return Status;
    return Front == Target ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

static VOID
LsdcFullDamage(_In_ PSOFTGPU_DEVICE Device, _Out_ RECT *Damage)
{
    Damage->left = Damage->top = 0;
    Damage->right = Device->Width;
    Damage->bottom = Device->Height;
}

static NTSTATUS
LsdcRestoreDesktop(_Inout_ PSOFTGPU_DEVICE Device, _In_ BOOLEAN Release)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    ULONG Front;
    NTSTATUS Status;

    PAGED_CODE();
    Status = LsdcWaitFront(Device, &Front);
    if (!NT_SUCCESS(Status))
        return Status;
    LsdcFullDamage(Device, &Dc->Damage);
    if (Front)
    {
        if (Device->BlankedScanout || !Device->Scanout)
            return STATUS_INVALID_DEVICE_STATE;
        Status = SoftGpu2dCopyRect(Dc->DesktopBack, Dc->DesktopBytes, Device->ScanoutPitch, &Dc->Damage,
                                   Device->Scanout, Dc->DesktopBytes, Device->ScanoutPitch, &Dc->Damage);
        if (!NT_SUCCESS(Status))
            return Status;
        Status = LsdcSwitchDesktop(Device, 0);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    Status = LsdcRestoreSlots(Device, Release);
    if (NT_SUCCESS(Status) && Release)
    {
        Device->PlatformActiveFrame = NULL;
        Device->PlatformBeginFrame = NULL;
        Device->PlatformFlipFrame = NULL;
        Device->PlatformRestoreFrame = NULL;
        Device->FrameSuspended = FALSE;
        MmUnmapIoSpace(Dc->DesktopBack, Dc->DesktopBytes);
        Dc->DesktopBack = NULL;
    }
    return Status;
}

NTSTATUS
LsdcStopDesktop(_Inout_ PSOFTGPU_DEVICE Device)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;

    if (!Dc || !Dc->DesktopBack)
        return STATUS_SUCCESS;
    return LsdcRestoreDesktop(Device, TRUE);
}

static PVOID
LsdcActiveFrame(_In_ PSOFTGPU_DEVICE Device)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    PLSDC_SCANOUT State = &Dc->Scanout;
    PUCHAR Pipe = LsdcPipeBase(Dc->Base, State->Mode.PipeIndex);
    ULONG Config = LsdcRead(Pipe, LSDC_CONFIG);
    ULONG Slot = !!(Config & LSDC_CONFIG_FB1);
    ULONG Front = Slot ^ State->InitialSlot;

    if ((Config ^ State->Mode.Config) & ~(LSDC_CONFIG_FB1 | LSDC_CONFIG_SWITCH) ||
        LsdcReadSlot(Pipe, Slot) != State->Address[Front])
        return NULL;
    return Front ? Dc->DesktopBack : Device->Scanout;
}

static NTSTATUS
LsdcBeginFrame(_Inout_ PSOFTGPU_DEVICE Device, _In_ BOOLEAN Preserve, _Out_ PVOID *Target)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    ULONG Front, Pitch = Device->ScanoutPitch;
    NTSTATUS Status;

    PAGED_CODE();
    *Target = NULL;
    if (Device->FrameSuspended || !Device->PlatformHardwarePointer || Device->BlankedScanout)
        return STATUS_DEVICE_NOT_READY;
    if (Dc->FlipFailed)
        return LsdcRestoreDesktop(Device, FALSE);
    Status = LsdcWaitFront(Device, &Front);
    if (!NT_SUCCESS(Status))
        return Status;
    *Target = Front ? Device->Scanout : Dc->DesktopBack;
    if (Preserve)
    {
        Status = SoftGpu2dCopyRect(Front ? Dc->DesktopBack : Device->Scanout,
                                   Dc->DesktopBytes, Pitch, &Dc->Damage,
                                   *Target, Dc->DesktopBytes, Pitch, &Dc->Damage);
    }
    LsdcFullDamage(Device, &Dc->Damage);
    return Status;
}

static NTSTATUS
LsdcFlipFrame(_Inout_ PSOFTGPU_DEVICE Device, _In_ const RECT *Damage)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    NTSTATUS Status;

    PAGED_CODE();
    Status = LsdcSwitchDesktop(Device, Dc->Scanout.FrontIndex ^ 1);
    if (NT_SUCCESS(Status))
        Dc->Damage = *Damage;
    else
        Dc->FlipFailed = TRUE;
    return Status;
}

VOID
LsdcStartDesktop(_Inout_ PSOFTGPU_DEVICE Device, _In_ PLSDC_STORAGE Storage,
                 _In_ ULONG Pipe, _In_ ULONGLONG Front)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    LG110_SCANOUT_LEASE Lease = {0};
    ULONGLONG Limit = Storage->Lease.VramBytes;
    ULONGLONG Cursor = Storage->Lease.Offset;
    ULONGLONG Bytes = (ULONGLONG)Device->ScanoutPitch * Device->Height;
    LSDC_BUFFER Primary = {Front, Bytes}, Back;
    LSDC_POST Post;
    LSDC_MODE Mode;
    PHYSICAL_ADDRESS Base = Device->ScanoutPhys;
    PVOID Mapping;

    PAGED_CODE();
    if (!Dc || Dc->DesktopBack || Dc->Scanout.Acquired || Dc->VBlankBit || (Device->VsyncInterrupt && !Dc->Pairing) ||
        Device->ModeCount || Device->PlatformDirectScanout || (!Device->PlatformHardwarePointer && !Dc->Pairing) ||
        Device->BlankedScanout || !Device->Scanout || !Device->PhysicalDeviceObject ||
        !Bytes || Bytes != Device->ScanoutSize || (Device->ScanoutPitch & (LSDC_DMA_ALIGNMENT - 1)) ||
        Limit > (256ull << 20) || Base.QuadPart <= 0 || (ULONGLONG)Base.QuadPart > MAXLONGLONG - Limit ||
        (Front != LSDC_VRAM_ROUTE && Front != (Base.QuadPart & LSDC_BUS_MASK)) ||
        (Front != LSDC_VRAM_ROUTE && Limit > LSDC_BUS_MASK + 1 - Front) ||
        !LsdcCursorsDisabled(Dc->Base) || !NT_SUCCESS(LsdcReadMode(Device, &Mode, NULL)) ||
        !LsdcCapturePost(Device, Pipe, Front, &Post) || Post.Origin ||
        !RtlEqualMemory(&Post.Mode, &Mode, sizeof(Mode)))
        return;

    if (LsdcRequestScanout(Storage, Device->PhysicalDeviceObject, (SIZE_T)Bytes, &Lease) != STATUS_SUCCESS ||
        (Lease.Offset & (LSDC_DMA_ALIGNMENT - 1)) || Lease.Offset < Bytes || Lease.Offset > Limit ||
        Lease.Bytes < Bytes || Lease.Bytes > Limit - Lease.Offset ||
        (Lease.Offset < Cursor + LG110_CURSOR_BYTES && Cursor < Lease.Offset + Lease.Bytes))
        return;
    Base.QuadPart += Lease.Offset;
    Mapping = MmMapIoSpace(Base, (SIZE_T)Bytes, MmWriteCombined);
    if (!Mapping)
        return;
    Back.DcAddress = Front + Lease.Offset;
    Back.Bytes = Bytes;
    if (!NT_SUCCESS(LsdcAcquireBuffers(Device, &Primary, &Back, &Post)))
    {
        MmUnmapIoSpace(Mapping, (SIZE_T)Bytes);
        return;
    }
    Dc->DesktopBack = Mapping;
    Dc->DesktopBytes = (SIZE_T)Bytes;
    Dc->FlipFailed = FALSE;
    LsdcFullDamage(Device, &Dc->Damage);
    if (Device->PlatformHardwarePointer)
        LsdcPublishDesktop(Device);
}

VOID
LsdcPublishDesktop(_Inout_ PSOFTGPU_DEVICE Device)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;

    ASSERT(Device->PlatformHardwarePointer);
    if (!Dc->DesktopBack)
        return;
    Device->PlatformBeginFrame = LsdcBeginFrame;
    Device->PlatformFlipFrame = LsdcFlipFrame;
    Device->PlatformRestoreFrame = LsdcRestoreDesktop;
    Device->PlatformActiveFrame = LsdcActiveFrame;
}
