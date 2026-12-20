/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     LS7A2000 owned double-buffer scanout and per-pipe VBlank
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "scanout.h"

#define LSDC_INTERRUPT          0x1570
#define LSDC_INTERRUPT_ENABLES  0xffff0000u
#define LSDC_VSYNC0             (1u << 2)
#define LSDC_VSYNC1             (1u << 0)
#define LSDC_DMA_ALIGNMENT      256u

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
    PUCHAR Base, Pipe;
    ULONG Bit, Counter, Interrupt;
    NTSTATUS Status;

    if (!Device || !VBlank)
        return STATUS_INVALID_PARAMETER;
    Status = LsdcReadMode(Device, &Mode, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Base = LsdcGetDcBase(Device->PlatformServicesContext);
    Pipe = LsdcPipeBase(Base, Mode.PipeIndex);
    Bit = LsdcVSyncBit(Mode.PipeIndex);
    Counter = LsdcRead(Pipe, LSDC_VSYNC_COUNTER);
    Interrupt = LsdcRead(Base, LSDC_INTERRUPT);
    if (Counter != LsdcRead(Pipe, LSDC_VSYNC_COUNTER) || LsdcRead(Pipe, LSDC_CONFIG) != Mode.Config)
        return STATUS_RETRY;
    VBlank->Counter = Counter;
    VBlank->Enabled = !!(Interrupt & (Bit << 16));
    VBlank->Pending = !!(Interrupt & Bit);
    return STATUS_SUCCESS;
}

static BOOLEAN
LsdcBufferValid(_In_ const LSDC_BUFFER *Buffer, _In_ ULONGLONG FrameBytes)
{
    return Buffer->Bytes >= FrameBytes && Buffer->DcAddress < LSDC_ADDRESS_LIMIT &&
           !(Buffer->DcAddress & (LSDC_DMA_ALIGNMENT - 1)) &&
           Buffer->Bytes <= LSDC_VRAM_ROUTE - (Buffer->DcAddress & (LSDC_VRAM_ROUTE - 1));
}

NTSTATUS
LsdcAcquireScanout(_In_ PSOFTGPU_DEVICE Device,
                   _In_ const LSDC_BUFFER *OwnedFront,
                   _In_opt_ const LSDC_BUFFER *OwnedBack)
{
    PLSDC_MAPPING Dc;
    LSDC_SCANOUT State = {0};
    LSDC_MODE Check;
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
    if (Dc->Scanout.Acquired)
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
        if (State.SavedBack && State.SavedBack != State.Address[0] && State.SavedBack != State.Address[1])
        {
            Status = STATUS_DEVICE_BUSY;
            goto Exit;
        }
    }
    if (LsdcReadSlot(Pipe, State.InitialSlot) != State.Address[0] ||
        !NT_SUCCESS(LsdcReadMode(Device, &Check, NULL)) ||
        !RtlEqualMemory(&Check, &State.Mode, sizeof(Check)))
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

    Pipe = LsdcPipeBase(Dc->Base, Live.PipeIndex);
    Index = !!(*Config & LSDC_CONFIG_FB1) ^ State->InitialSlot;
    if ((!State->Pending && (Index != State->FrontIndex || (*Config & LSDC_CONFIG_SWITCH))) ||
        LsdcReadSlot(Pipe, State->InitialSlot) != State->Address[0] ||
        (State->HasBack && LsdcReadSlot(Pipe, State->InitialSlot ^ 1) != State->BackSlot) ||
        LsdcRead(Pipe, LSDC_CONFIG) != *Config)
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

NTSTATUS
LsdcSetVBlankInterrupt(_In_ PSOFTGPU_DEVICE Device, _In_ BOOLEAN Enable)
{
    PLSDC_MAPPING Dc;
    ULONG Config, Bit, Mask, Value, Write, Owned;
    NTSTATUS Status = Enable ? LsdcEnterOwned(Device, &Dc, &Config) : LsdcEnterScanout(Device, &Dc);
    if (!NT_SUCCESS(Status))
        return Status;
    if (!Dc->HasInterrupt)
    {
        Status = STATUS_NOT_SUPPORTED;
        goto Exit;
    }
    Owned = (ULONG)InterlockedCompareExchange(&Dc->VBlankBit, 0, 0);
    if (!Enable && !Owned)
        goto Exit;
    if (Owned && Owned != LSDC_VSYNC0 && Owned != LSDC_VSYNC1)
    {
        Status = STATUS_DEVICE_DATA_ERROR;
        goto Exit;
    }
    Bit = Enable ? LsdcVSyncBit(Dc->Scanout.Mode.PipeIndex) : Owned;
    Mask = Bit << 16;
    Value = LsdcRead(Dc->Base, LSDC_INTERRUPT);
    if (Enable && (Value & Mask) != (Owned << 16))
    {
        Status = STATUS_DEVICE_BUSY;
        goto Exit;
    }
    if (!!Enable != !!(Value & Mask))
    {
        Write = Value & LSDC_INTERRUPT_ENABLES;
        Write = Enable ? (Write | Mask) : (Write & ~Mask);
        LsdcWrite(Dc->Base, LSDC_INTERRUPT, Write | (Value & Bit));
        if (!!(LsdcRead(Dc->Base, LSDC_INTERRUPT) & Mask) != !!Enable)
        {
            Status = STATUS_DEVICE_DATA_ERROR;
            goto Exit;
        }
    }
    InterlockedExchange(&Dc->VBlankBit, Enable ? (LONG)Bit : 0);
Exit:
    LsdcLeave(Dc);
    return Status;
}

BOOLEAN
LsdcAcknowledgeVBlank(_In_ PSOFTGPU_DEVICE Device)
{
    PLSDC_MAPPING Dc;
    ULONG Bit, Value;

    if (!Device || !Device->PlatformServicesContext)
        return FALSE;
    Dc = Device->PlatformServicesContext;
    Bit = (ULONG)InterlockedCompareExchange(&Dc->VBlankBit, 0, 0);
    if (!Bit)
        return FALSE;
    ASSERT(Bit == LSDC_VSYNC0 || Bit == LSDC_VSYNC1);
    Value = LsdcRead(Dc->Base, LSDC_INTERRUPT);
    if (!(Value & Bit) || !(Value & (Bit << 16)))
        return FALSE;
    LsdcWrite(Dc->Base, LSDC_INTERRUPT, (Value & LSDC_INTERRUPT_ENABLES) | Bit);
    (VOID)LsdcRead(Dc->Base, LSDC_INTERRUPT);
    return TRUE;
}

NTSTATUS
LsdcReleaseScanout(_In_ PSOFTGPU_DEVICE Device)
{
    PLSDC_MAPPING Dc;
    PLSDC_SCANOUT State;
    ULONG Config;
    NTSTATUS Status = LsdcEnterOwned(Device, &Dc, &Config);
    if (!NT_SUCCESS(Status))
        return Status;
    State = &Dc->Scanout;
    if (State->Pending || State->FrontIndex || InterlockedCompareExchange(&Dc->VBlankBit, 0, 0))
        Status = STATUS_DEVICE_BUSY;
    else
    {
        if (State->BackSlot != State->SavedBack)
            Status = LsdcWriteBackSlot(Device, Dc, State->SavedBack);
        if (NT_SUCCESS(Status))
            RtlZeroMemory(State, sizeof(*State));
    }
    LsdcLeave(Dc);
    return Status;
}
