/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     LS7A2000 display mapping and scanout ownership
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "softgpu.h"

PVOID
LsdcGetDcBase(_In_opt_ PVOID Mapping);

/* Cursor routing uses the linear plane; scanline and flip callers require LsdcReadMode. */
NTSTATUS
LsdcReadCursorPlane(_In_ PSOFTGPU_DEVICE Device, _Out_ PULONG PipeIndex, _Out_opt_ PULONGLONG Address);

NTSTATUS
LsdcGetActivePipe(_In_ PSOFTGPU_DEVICE Device, _Out_ PULONG PipeIndex);

NTSTATUS
LsdcGetFrontAddress(_In_ PSOFTGPU_DEVICE Device,
                    _In_ ULONG PipeIndex,
                    _Out_ PULONGLONG Address);

typedef struct _LSDC_BUFFER
{
    ULONGLONG DcAddress;
    ULONGLONG Bytes;
} LSDC_BUFFER;

typedef struct _LSDC_VBLANK
{
    ULONG Counter;
    BOOLEAN Enabled;
    BOOLEAN Pending;
} LSDC_VBLANK, *PLSDC_VBLANK;

NTSTATUS
LsdcReadVBlank(_In_ PSOFTGPU_DEVICE Device, _Out_ PLSDC_VBLANK VBlank);

/* Keep the DC and both buffers pinned until release; synchronize with the ISR. */
NTSTATUS
LsdcAcquireScanout(_In_ PSOFTGPU_DEVICE Device,
                   _In_ const LSDC_BUFFER *OwnedFront,
                   _In_opt_ const LSDC_BUFFER *OwnedBack);

NTSTATUS
LsdcQueueFlip(_In_ PSOFTGPU_DEVICE Device, _In_ ULONG BufferIndex);

NTSTATUS
LsdcPollFlip(_In_ PSOFTGPU_DEVICE Device, _Out_ PULONG FrontIndex);

/* Disable uses the saved VBlank source even after mode loss; keep the mapping pinned through retry. */
NTSTATUS
LsdcSetVBlankInterrupt(_In_ PSOFTGPU_DEVICE Device, _In_ BOOLEAN Enable);

BOOLEAN
LsdcAcknowledgeVBlank(_In_ PSOFTGPU_DEVICE Device);

NTSTATUS
LsdcReleaseScanout(_In_ PSOFTGPU_DEVICE Device);

#define LSDC_PIPE_STEP          0x10
#define LSDC_CONFIG             0x1240
#define LSDC_CONFIG_SWITCH      (1u << 7)
#define LSDC_CONFIG_ENABLED     (1u << 8)
#define LSDC_CONFIG_FB1         (1u << 11)
#define LSDC_FB0_LOW            0x1260
#define LSDC_FB1_LOW            0x1580
#define LSDC_FB0_HIGH           0x15a0
#define LSDC_FB1_HIGH           0x15c0
#define LSDC_BUS_MASK           ((1ull << 40) - 1)
#define LSDC_VRAM_ROUTE         (1ull << 48)
#define LSDC_ADDRESS_LIMIT      (1ull << 49)
#define LSDC_VSYNC_COUNTER      0x1a00
#define LSDC_SYNC_DEVIATION     0x1b80
#define LSDC_HDMI_HPD           0x1ba0
#define LSDC_REGISTER_BYTES     (LSDC_HDMI_HPD + sizeof(ULONG))

typedef struct _LSDC_MODE
{
    ULONG PipeIndex;
    ULONG Config;
    ULONG Pitch;
    ULONG Horizontal;
    ULONG Vertical;
    ULONG Sync;
} LSDC_MODE, *PLSDC_MODE;

typedef struct _LSDC_POST
{
    LSDC_MODE Mode;
    ULONGLONG Front;
    ULONG Origin;
    ULONG Deviation;
} LSDC_POST, *PLSDC_POST;

typedef struct _LSDC_SCANOUT
{
    LSDC_MODE Mode;
    ULONGLONG Address[2];
    ULONGLONG SavedBack;
    ULONGLONG BackSlot;
    ULONG InitialSlot;
    ULONG FrontIndex;
    BOOLEAN Acquired;
    BOOLEAN HasBack;
    BOOLEAN Pending;
} LSDC_SCANOUT, *PLSDC_SCANOUT;

typedef struct _LSDC_MAPPING
{
    PUCHAR Base;
    BOOLEAN HasInterrupt;
    BOOLEAN Shared;
    KIRQL Level;
    ULONG Vector;
    KAFFINITY Affinity;
    UCHAR MirrorWrites;
    LSDC_POST CursorMirror;
    LSDC_POST InterruptPost;
    ULONGLONG InterruptBack;
    BOOLEAN Armed;
    BOOLEAN Pairing;
    BOOLEAN PairQueued;
    BOOLEAN PairAgain;
    UCHAR PairReports;
    BOOLEAN PairRetried;
    NTSTATUS EngineStatus;
    ULONGLONG LastVsync;
    volatile LONG Busy;
    volatile LONG VBlankBit;
    LSDC_SCANOUT Scanout;
    PVOID DesktopBack;
    SIZE_T DesktopBytes;
    RECT Damage;
    BOOLEAN FlipFailed;
    PVOID CursorContext;
} LSDC_MAPPING, *PLSDC_MAPPING;

static inline PUCHAR
LsdcPipeBase(_In_ PUCHAR Base, _In_ ULONG Index)
{
    ASSERT(Index < 2);
    return Base + (SIZE_T)Index * LSDC_PIPE_STEP;
}

static inline ULONG
LsdcRead(_In_ PUCHAR Base, _In_ ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Base + Offset));
}

static inline ULONGLONG
LsdcReadSlot(_In_ PUCHAR Pipe, _In_ ULONG Slot)
{
    ULONG Low, High;
    ASSERT(Slot < 2);
    Low = LsdcRead(Pipe, Slot ? LSDC_FB1_LOW : LSDC_FB0_LOW);
    High = LsdcRead(Pipe, Slot ? LSDC_FB1_HIGH : LSDC_FB0_HIGH);
    return ((ULONGLONG)High << 32) | Low;
}

static inline BOOLEAN
LsdcTryEnter(_Inout_ PLSDC_MAPPING Dc)
{
    return InterlockedCompareExchange(&Dc->Busy, 1, 0) == 0;
}

static inline VOID
LsdcLeave(_Inout_ PLSDC_MAPPING Dc)
{
    LONG Previous = InterlockedExchange(&Dc->Busy, 0);
    ASSERT(Previous == 1);
    UNREFERENCED_PARAMETER(Previous);
}

NTSTATUS
LsdcReadMode(_In_ PSOFTGPU_DEVICE Device, _Out_ PLSDC_MODE Mode, _Out_opt_ PULONG Y);

BOOLEAN
LsdcCapturePost(_In_ PSOFTGPU_DEVICE Device, _In_ ULONG Index, _In_ ULONGLONG Front,
                _Out_ PLSDC_POST Post);

BOOLEAN
LsdcPostMatches(_In_ PUCHAR Base, _In_ const LSDC_POST *Post, _In_ BOOLEAN Blanked);

BOOLEAN
LsdcSyncValid(_In_ const LSDC_MODE *Mode);

BOOLEAN
LsdcMirrorStable(_In_ PLSDC_MAPPING Dc, _In_ BOOLEAN Blanked);

VOID
LsdcSelectPostOutput(_In_ PSOFTGPU_DEVICE Device);
