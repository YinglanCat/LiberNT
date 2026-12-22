/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Paging process bootstrap and physical VidMm commands for LG110
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "adapter.h"

#define LG110_PAGING_WINDOW_PAGES 512u
#define LG110_PAGING_WINDOW_BYTES (LG110_PAGING_WINDOW_PAGES * 4096u)
#define LG110_PAGING_WINDOW_VA (126u << 20)
#define LG110_PAGING_LOCAL_VA (1ULL << 30)

typedef struct _LG110_PAGING_SOURCE
{
    PUCHAR Data;
    PUCHAR MdlBase;
    ULONG MdlBytes;
    USHORT Offset;
    USHORT Bytes;
} LG110_PAGING_SOURCE;

typedef struct _LG110_PAGING_PRIVATE
{
    LG110_PAGING_IB Ib;
    ULONG LocalStart;
    ULONG LocalEnd;
    ULONG PageCount;
    BOOLEAN WriteToSystem;
    ULONGLONG PhysicalPages[LG110_PAGING_WINDOW_PAGES];
    LG110_PAGING_SOURCE Sources[LG110_PAGING_WINDOW_PAGES];
} LG110_PAGING_PRIVATE;

/* VidMm holds all backing mappings: restore before submission, evict only after a successful fence. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110CopyPagingWindow(
    _In_ const LG110_PAGING_PRIVATE *Private,
    _Inout_updates_bytes_(LG110_PAGING_WINDOW_BYTES) PVOID CommonCpu,
    _In_ BOOLEAN ToCommon);

/* Reserve the window in the submitting VMID; publish and flush its leaf, keeping DMA mappings pinned through retirement. */
NTSTATUS
Lg110StagePagingWindow(
    _In_ const LG110_PAGING_PRIVATE *Private,
    _In_reads_(Private->PageCount) const ULONGLONG *DmaPages,
    _In_ ULONG DmaBits,
    _Out_writes_(LG110_PAGING_WINDOW_PAGES) PULONGLONG Leaf);

/* MultipassOffset counts completed bytes for fills/copies and completed entries for table updates. */
/* CPU_VIRTUAL is synchronous: VidMm owns the idle mapped table and stable PTE snapshot; the DMA cursor stays put. */
_IRQL_requires_(PASSIVE_LEVEL)
DXGKDDI_BUILDPAGINGBUFFER Lg110BuildPagingBuffer;
