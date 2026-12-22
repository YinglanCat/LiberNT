/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Route and update a leased LS7A2000 ARGB cursor plane
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "cursor.h"

#define CURSOR_FORMAT       0x3u
#define CURSOR_ARGB         0x2u
#define CURSOR_LARGE        (1u << 2)
#define CURSOR_PIPE         (1u << 4)
#define CURSOR_HOT_Y        (0x3fu << 8)
#define CURSOR_HOT_X        (0x3fu << 16)
#define CURSOR_FIELDS       (CURSOR_FORMAT | CURSOR_LARGE | CURSOR_PIPE | CURSOR_HOT_X | CURSOR_HOT_Y)
#define CURSOR_POSITION_FIELDS (0xfffu | (0xfffu << 16))
#define CURSOR_WINDOW       (1ULL << 48)
#define CURSOR_LIMIT        (1ULL << 40)
#define CURSOR_VRAM_MASK    ((256u << 20) - 1u)

C_ASSERT(SOFTGPU_POINTER_MAX_WIDTH == 64);
C_ASSERT(SOFTGPU_POINTER_MAX_HEIGHT == 64);
C_ASSERT(sizeof(((PSOFTGPU_DEVICE)0)->PointerPixels) == LG110_CURSOR_SLOT_BYTES);
C_ASSERT(LG110_CURSOR_BYTES == 2 * LG110_CURSOR_SLOT_BYTES);

typedef struct _LSDC_CURSOR_BANK
{
    ULONG Config;
    ULONG Low;
    ULONG High;
    ULONG Position;
} LSDC_CURSOR_BANK;

static const LSDC_CURSOR_BANK CursorBanks[] =
{
    {0x1520, 0x1530, 0x15e0, 0x1540},
    {0x1670, 0x1680, 0x16e0, 0x1690}
};

BOOLEAN
LsdcCursorsDisabled(_In_ PUCHAR Registers)
{
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(CursorBanks); ++Index)
    {
        if (READ_REGISTER_ULONG((PULONG)(Registers + CursorBanks[Index].Config)) & CURSOR_FORMAT)
            return FALSE;
    }
    return TRUE;
}

static ULONG
CursorRead(_In_ PLSDC_CURSOR Cursor, _In_ ULONG Offset)
{
    ASSERT(KeReadStateMutex(&Cursor->Mutex) == 0);
    ASSERT(Cursor->Registers != NULL);
    ASSERT(Offset <= LSDC_CURSOR_REGISTER_BYTES - sizeof(ULONG));
    return READ_REGISTER_ULONG((PULONG)(Cursor->Registers + Offset));
}

static BOOLEAN
CursorWrite(_In_ PLSDC_CURSOR Cursor, _In_ ULONG Offset, _In_ ULONG Value)
{
    ULONG Readback;

    ASSERT(KeReadStateMutex(&Cursor->Mutex) == 0);
    ASSERT(Cursor->Registers != NULL);
    ASSERT(Cursor->Pipe < RTL_NUMBER_OF(CursorBanks));
    ASSERT(Offset <= LSDC_CURSOR_REGISTER_BYTES - sizeof(ULONG));
    WRITE_REGISTER_ULONG((PULONG)(Cursor->Registers + Offset), Value);
    Readback = CursorRead(Cursor, Offset);
    if (Offset == CursorBanks[Cursor->Pipe].Position)
        return Readback != MAXULONG && !((Readback ^ Value) & CURSOR_POSITION_FIELDS);
    return Readback == Value;
}

static NTSTATUS
CursorLock(_Inout_ PLSDC_CURSOR Cursor)
{
    NTSTATUS Status;

    if (!Cursor || !Cursor->Initialized)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    Status = KeWaitForSingleObject(&Cursor->Mutex, Executive, KernelMode, FALSE, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    if (KeReadStateMutex(&Cursor->Mutex) < 0)
    {
        KeReleaseMutex(&Cursor->Mutex, FALSE);
        return STATUS_DEVICE_BUSY;
    }
    return STATUS_SUCCESS;
}

static BOOLEAN
CursorOverlapsLease(_In_ ULONG Config, _In_ ULONG Low, _In_ ULONGLONG Lease)
{
    ULONG Pixels, Bytes;

    if (!(Config & CURSOR_FORMAT))
        return FALSE;
    Pixels = (Config & CURSOR_LARGE) ? 64u * 64u : 32u * 32u;
    Bytes = (Config & CURSOR_FORMAT) == CURSOR_ARGB ? Pixels * sizeof(ULONG) : Pixels / 4u;

    /* BAR2 and bit-48 routing alias the same 256 MiB; test both distances across the aperture boundary. */
    return ((Low - (ULONG)Lease) & CURSOR_VRAM_MASK) < LG110_CURSOR_BYTES ||
           (((ULONG)Lease - Low) & CURSOR_VRAM_MASK) < Bytes;
}

static ULONG
CursorClearFormat(_In_ PLSDC_CURSOR Cursor)
{
    PULONG Register = (PULONG)(Cursor->Registers + CursorBanks[Cursor->Pipe].Config);
    ULONG Config = READ_REGISTER_ULONG(Register);

    if (Config != MAXULONG && (Config & CURSOR_FORMAT))
    {
        WRITE_REGISTER_ULONG(Register, Config & ~CURSOR_FORMAT);
        Config = READ_REGISTER_ULONG(Register);
    }
    return Config;
}

static VOID
CursorQuiesce(_In_ PVOID Context)
{
    PLSDC_CURSOR Cursor = Context;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    ASSERT(Cursor->Registers != NULL);
    ASSERT(Cursor->Surface.Gate->Context == Cursor);
    ASSERT(!Cursor->Surface.Gate->Ready);
    CursorClearFormat(Cursor);
}

NTSTATUS
LsdcCursorInitialize(_Inout_ PLSDC_CURSOR Cursor,
                     _In_ PVOID Registers,
                     _In_ SIZE_T RegisterBytes,
                     _In_ ULONG Pipe,
                     _In_ const LSDC_CURSOR_SURFACE *Surface)
{
    const LSDC_CURSOR_BANK *Bank;
    PLG110_CURSOR_GATE Gate;
    KIRQL Irql = PASSIVE_LEVEL;
    ULONG Config, Other, Low;
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Cursor || !Registers || ((ULONG_PTR)Registers & 3u) || RegisterBytes < LSDC_CURSOR_REGISTER_BYTES ||
        Pipe >= RTL_NUMBER_OF(CursorBanks) || !Surface || !Surface->Upload || Surface->Bytes < LG110_CURSOR_BYTES ||
        (Surface->DeviceAddress & 3u) ||
        (Surface->DeviceAddress & ~CURSOR_WINDOW) > CURSOR_LIMIT - LG110_CURSOR_BYTES)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (!Cursor->Initialized)
    {
        KeInitializeMutex(&Cursor->Mutex, 0);
        Cursor->Initialized = TRUE;
    }
    Status = CursorLock(Cursor);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Cursor->Registers)
    {
        KeReleaseMutex(&Cursor->Mutex, FALSE);
        return STATUS_DEVICE_BUSY;
    }

    Gate = Surface->Gate;
    if (Gate)
    {
        KeAcquireSpinLock(&Gate->Lock, &Irql);
        if (Gate->Context || Gate->Quiesce)
        {
            KeReleaseSpinLock(&Gate->Lock, Irql);
            KeReleaseMutex(&Cursor->Mutex, FALSE);
            return STATUS_DEVICE_BUSY;
        }
    }
    Cursor->Registers = Registers;
    Bank = &CursorBanks[Pipe];
    Config = CursorRead(Cursor, Bank->Config);
    Other = CursorRead(Cursor, CursorBanks[Pipe ^ 1].Config);
    Low = CursorRead(Cursor, Bank->Low);
    if ((Config & CURSOR_FORMAT) == CURSOR_FORMAT || (Other & CURSOR_FORMAT) == CURSOR_FORMAT)
        Status = STATUS_DEVICE_DATA_ERROR;
    else if (((Config & CURSOR_FORMAT) && (Config & CURSOR_PIPE) != (Pipe << 4)) ||
             ((Other & CURSOR_FORMAT) && (Other & CURSOR_PIPE) == (Pipe << 4)) ||
             CursorOverlapsLease(Config, Low, Surface->DeviceAddress) ||
             CursorOverlapsLease(Other, CursorRead(Cursor, CursorBanks[Pipe ^ 1].Low), Surface->DeviceAddress))
        Status = STATUS_DEVICE_BUSY;

    if (NT_SUCCESS(Status))
    {
        Cursor->Pipe = Pipe;
        Cursor->Surface = *Surface;
        Cursor->SavedConfig = Config;
        Cursor->SavedHigh = CursorRead(Cursor, Bank->High);
        Cursor->SavedLow = Low;
        Cursor->SavedPosition = CursorRead(Cursor, Bank->Position);
        Cursor->Generation = 0;
        Cursor->Slot = 0;
        Cursor->Restoring = FALSE;
        if (Gate)
        {
            Gate->Context = Cursor;
            Gate->Quiesce = CursorQuiesce;
        }
    }
    else
    {
        Cursor->Registers = NULL;
    }
    if (Gate)
        KeReleaseSpinLock(&Gate->Lock, Irql);
    KeReleaseMutex(&Cursor->Mutex, FALSE);
    return Status;
}

static NTSTATUS
CursorDisableLocked(_Inout_ PLSDC_CURSOR Cursor)
{
    ASSERT(KeReadStateMutex(&Cursor->Mutex) == 0);
    ASSERT(Cursor->Pipe < RTL_NUMBER_OF(CursorBanks));
    return (CursorClearFormat(Cursor) & CURSOR_FORMAT) ? STATUS_DEVICE_DATA_ERROR : STATUS_SUCCESS;
}

static NTSTATUS
CursorProgramLocked(_Inout_ PLSDC_CURSOR Cursor, _In_ ULONG High, _In_ ULONG Low,
                    _In_ ULONG Position, _In_ ULONG Config, _In_ BOOLEAN SetAddress)
{
    const LSDC_CURSOR_BANK *Bank;
    ULONG Current;

    ASSERT(Cursor->Pipe < RTL_NUMBER_OF(CursorBanks));
    Bank = &CursorBanks[Cursor->Pipe];
    Current = CursorRead(Cursor, Bank->Config);
    if (Current == MAXULONG)
        return STATUS_DEVICE_DATA_ERROR;
    if (SetAddress || !(Current & CURSOR_FORMAT))
    {
        if (((Current & CURSOR_FORMAT) && !CursorWrite(Cursor, Bank->Config, Current & ~CURSOR_FORMAT)) ||
            !CursorWrite(Cursor, Bank->High, High) || !CursorWrite(Cursor, Bank->Low, Low))
        {
            return STATUS_DEVICE_DATA_ERROR;
        }
        Current &= ~CURSOR_FORMAT;
    }
    if (!CursorWrite(Cursor, Bank->Position, Position))
        return STATUS_DEVICE_DATA_ERROR;
    if (Current != Config && !CursorWrite(Cursor, Bank->Config, Config))
    {
        CursorDisableLocked(Cursor);
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
CursorPlacement(_In_ PSOFTGPU_DEVICE Device, _Out_ PULONG Position, _Out_ PULONG Config)
{
    KIRQL OldIrql;
    ULONG Width, Height, Rotation;
    BOOLEAN Visible;
    LONGLONG X, Y;

    *Config = 0;
    *Position = 0;
    if (!Device->PointerShapeValid || !Device->PointerVisible)
        return STATUS_SUCCESS;
    if (!Device->PointerShapeGeneration || !Device->PointerWidth || !Device->PointerHeight ||
        Device->PointerWidth > SOFTGPU_POINTER_MAX_WIDTH || Device->PointerHeight > SOFTGPU_POINTER_MAX_HEIGHT ||
        Device->PointerHotX >= Device->PointerWidth || Device->PointerHotY >= Device->PointerHeight)
    {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLock(&Device->ScanoutLock, &OldIrql);
    Width = Device->Width;
    Height = Device->Height;
    Visible = Device->TimingActive && Device->ScanoutVisible && !Device->BlankedScanout;
    KeReleaseSpinLock(&Device->ScanoutLock, OldIrql);
    if (!Visible || !Width || !Height)
        return STATUS_SUCCESS;
    KeAcquireSpinLock(&Device->PointerLock, &OldIrql);
    Rotation = Device->PointerRotation;
    KeReleaseSpinLock(&Device->PointerLock, OldIrql);
    if ((Rotation != D3DKMDT_VPPR_UNINITIALIZED && Rotation != D3DKMDT_VPPR_IDENTITY) ||
        Width > 4096 || Height > 4096)
    {
        return STATUS_NOT_SUPPORTED;
    }

    X = (LONGLONG)Device->PointerX - Device->PointerHotX;
    Y = (LONGLONG)Device->PointerY - Device->PointerHotY;
    if (X >= Width || Y >= Height || X + Device->PointerWidth <= 0 || Y + Device->PointerHeight <= 0)
        return STATUS_SUCCESS;

    *Config = CURSOR_ARGB | CURSOR_LARGE;
    if (X < 0)
        *Config |= (ULONG)-X << 16;
    else
        *Position = (ULONG)X;
    if (Y < 0)
        *Config |= (ULONG)-Y << 8;
    else
        *Position |= (ULONG)Y << 16;
    return STATUS_SUCCESS;
}

static NTSTATUS
CursorUpdateLocked(_Inout_ PLSDC_CURSOR Cursor, _In_ PSOFTGPU_DEVICE Device)
{
    PLG110_CURSOR_GATE Gate = Cursor->Surface.Gate;
    KIRQL Irql = PASSIVE_LEVEL;
    ULONG Position, Config, Slot = Cursor->Slot;
    ULONGLONG Address;
    NTSTATUS Status;
    BOOLEAN Changed;

    ASSERT(KeReadStateMutex(&Cursor->Mutex) == 0);
    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(Slot < 2);
    if (!Cursor->Registers || Cursor->Restoring)
        return STATUS_DELETE_PENDING;
    Status = CursorPlacement(Device, &Position, &Config);
    if (Gate)
        KeAcquireSpinLock(&Gate->Lock, &Irql);
    Changed = Cursor->Generation != Device->PointerShapeGeneration || (Gate && !Gate->Ready);
    if (Config && Changed)
    {
        if (Cursor->Generation)
            Slot ^= 1;
        if (Gate)
        {
            if (!Gate->Ready)
                Cursor->Generation = 0;
            KeReleaseSpinLock(&Gate->Lock, Irql);
        }
        ASSERT(Cursor->Surface.Upload != NULL);
        ASSERT(!Cursor->Generation || Slot != Cursor->Slot);
        Status = Cursor->Surface.Upload(Cursor->Surface.Context, Slot, Device->PointerPixels);
        if (Status != STATUS_SUCCESS)
            return NT_SUCCESS(Status) ? STATUS_DEVICE_DATA_ERROR : Status;
        KeMemoryBarrier();
        Status = CursorPlacement(Device, &Position, &Config);
        if (Gate)
            KeAcquireSpinLock(&Gate->Lock, &Irql);
    }
    if (Config && Gate && !Gate->Ready)
    {
        Config = 0;
        Status = STATUS_DEVICE_NOT_READY;
    }
    if (!Config)
    {
        NTSTATUS HideStatus = CursorDisableLocked(Cursor);
        if (!NT_SUCCESS(HideStatus))
            Status = HideStatus;
    }
    else
    {
        Config |= (Cursor->SavedConfig & ~CURSOR_FIELDS) | (Cursor->Pipe << 4);
        Address = Cursor->Surface.DeviceAddress + Slot * LG110_CURSOR_SLOT_BYTES;
        Status = CursorProgramLocked(Cursor, (ULONG)(Address >> 32), (ULONG)Address, Position, Config, Changed);
        if (NT_SUCCESS(Status))
        {
            Cursor->Slot = Slot;
            Cursor->Generation = Device->PointerShapeGeneration;
        }
    }
    if (Gate)
        KeReleaseSpinLock(&Gate->Lock, Irql);
    return Status;
}

NTSTATUS
LsdcCursorUpdate(_Inout_ PLSDC_CURSOR Cursor, _In_ PSOFTGPU_DEVICE Device)
{
    NTSTATUS Status;

    if (!Device)
        return STATUS_INVALID_PARAMETER;
    Status = CursorLock(Cursor);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = CursorUpdateLocked(Cursor, Device);
    KeReleaseMutex(&Cursor->Mutex, FALSE);
    return Status;
}

NTSTATUS
LsdcCursorHide(_Inout_ PLSDC_CURSOR Cursor)
{
    PLG110_CURSOR_GATE Gate;
    KIRQL Irql = PASSIVE_LEVEL;
    NTSTATUS Status = CursorLock(Cursor);

    if (!NT_SUCCESS(Status))
        return Status;
    Gate = Cursor->Surface.Gate;
    if (Gate)
        KeAcquireSpinLock(&Gate->Lock, &Irql);
    Status = Cursor->Registers ? CursorDisableLocked(Cursor) : STATUS_DELETE_PENDING;
    if (Gate)
        KeReleaseSpinLock(&Gate->Lock, Irql);
    KeReleaseMutex(&Cursor->Mutex, FALSE);
    return Status;
}

static NTSTATUS
CursorFinish(_Inout_ PLSDC_CURSOR Cursor, _In_ BOOLEAN Retire)
{
    PLG110_CURSOR_GATE Gate;
    KIRQL Irql = PASSIVE_LEVEL;
    NTSTATUS Status = CursorLock(Cursor);

    if (!NT_SUCCESS(Status))
        return Status;
    if (Cursor->Registers)
    {
        Gate = Cursor->Surface.Gate;
        if (Gate)
            KeAcquireSpinLock(&Gate->Lock, &Irql);
        Cursor->Restoring = TRUE;
        Status = CursorProgramLocked(Cursor, Cursor->SavedHigh, Cursor->SavedLow, Cursor->SavedPosition,
                                     Cursor->SavedConfig, TRUE);
        if (Retire && !NT_SUCCESS(Status))
        {
            ULONG Config = CursorClearFormat(Cursor);
            if (Config == MAXULONG || !(Config & CURSOR_FORMAT))
                Status = STATUS_SUCCESS;
        }
        if (NT_SUCCESS(Status))
        {
            if (Gate)
            {
                ASSERT(Gate->Context == Cursor);
                Gate->Quiesce = NULL;
                Gate->Context = NULL;
            }
            Cursor->Registers = NULL;
            RtlZeroMemory(&Cursor->Surface, sizeof(Cursor->Surface));
        }
        if (Gate)
            KeReleaseSpinLock(&Gate->Lock, Irql);
    }
    KeReleaseMutex(&Cursor->Mutex, FALSE);
    return Status;
}

NTSTATUS
LsdcCursorRestore(_Inout_ PLSDC_CURSOR Cursor)
{
    return CursorFinish(Cursor, FALSE);
}

NTSTATUS
LsdcCursorRetire(_Inout_ PLSDC_CURSOR Cursor)
{
    return CursorFinish(Cursor, TRUE);
}
