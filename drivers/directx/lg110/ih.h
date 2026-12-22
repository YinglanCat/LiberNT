/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     LG100 line interrupt and polling ring and fault diagnostics
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "boot.h"

#define LG110_IH_BYTES 4096u
#define LG110_IH_WORDS (LG110_IH_BYTES / sizeof(ULONG))

typedef struct _LG110_IH_EVENT
{
    UCHAR SourceId;
    UCHAR RingId;
    UCHAR Vmid;
    USHORT Pasid;
    ULONG Data0;
    ULONG Data1;
    USHORT FaultStatus;
} LG110_IH_EVENT;

/* Zero with the hardware pointers; serialize consumers and keep the coherent ring pinned. */
typedef struct _LG110_IH_STATE
{
    PVOID Context;
    PHYSICAL_ADDRESS Bar0;
    const volatile ULONG *Ring;
    ULONG ReadIndex;
    ULONG WriteIndex;
    ULONG RawWriteIndex;
    ULONG GfxEopCount;
    ULONG XdmaTrapCount;
    ULONG FaultCount;
    ULONG UnhandledCount;
    LG110_IH_EVENT LastEvent;
    LG110_IH_EVENT FirstFault;
    LG110_IH_EVENT FirstUnhandled;
    NTSTATUS Failure;
    BOOLEAN AckPending;
} LG110_IH_STATE;

/* LG100 non-MSI only. Hold the interrupt lock and use resident state, ring and ordered MMIO callbacks. */
BOOLEAN
Lg110ServiceIh(
    _In_ const LG110_CP_IO *Io,
    _In_reads_(LG110_IH_WORDS) const volatile ULONG *Ring,
    _Inout_ LG110_IH_STATE *State);

/* RPTR acknowledges consumed DWORDs only; the queue owner still retires fences from writeback. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110DrainIh(
    _In_ const LG110_CP_IO *Io,
    _In_reads_bytes_(RingBytes) const volatile ULONG *Ring,
    _In_ ULONG RingBytes,
    _Inout_ LG110_IH_STATE *State);
