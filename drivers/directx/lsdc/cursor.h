/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     LS7A2000 cursor plane backed by two leased VRAM slots
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "softgpu.h"
#include "lease.h"

#define LSDC_CURSOR_REGISTER_BYTES 0x16e4u

BOOLEAN
LsdcCursorsDisabled(_In_ PUCHAR Registers);

typedef struct _LSDC_CURSOR_SURFACE
{
    ULONGLONG DeviceAddress;
    SIZE_T Bytes;
    PVOID Context;
    NTSTATUS (*Upload)(PVOID Context, ULONG Slot, const ULONG *Pixels);
    PLG110_CURSOR_GATE Gate;
} LSDC_CURSOR_SURFACE, *PLSDC_CURSOR_SURFACE;

typedef struct _LSDC_CURSOR
{
    KMUTEX Mutex;
    PUCHAR Registers;
    LSDC_CURSOR_SURFACE Surface;
    ULONG Pipe;
    ULONG SavedConfig;
    ULONG SavedHigh;
    ULONG SavedLow;
    ULONG SavedPosition;
    ULONG Generation;
    ULONG Slot;
    BOOLEAN Initialized;
    BOOLEAN Restoring;
} LSDC_CURSOR, *PLSDC_CURSOR;

/* Initialize zeroed storage before publication; keep both slots and MMIO pinned through successful restore or retirement. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
LsdcCursorInitialize(_Inout_ PLSDC_CURSOR Cursor,
                     _In_ PVOID Registers,
                     _In_ SIZE_T RegisterBytes,
                     _In_ ULONG Pipe,
                     _In_ const LSDC_CURSOR_SURFACE *Surface);

/* Caller holds PointerMutex and scanout rundown; Upload completes synchronously with the slot visible to the DC. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
LsdcCursorUpdate(_Inout_ PLSDC_CURSOR Cursor, _In_ PSOFTGPU_DEVICE Device);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
LsdcCursorHide(_Inout_ PLSDC_CURSOR Cursor);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
LsdcCursorRestore(_Inout_ PLSDC_CURSOR Cursor);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
LsdcCursorRetire(_Inout_ PLSDC_CURSOR Cursor);
