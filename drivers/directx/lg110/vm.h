/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     VMID 0 GART staging for LG110 system DMA pages
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include <ntddk.h>

typedef struct _LG110_GART_STAGING
{
    _Field_size_(Capacity) ULONGLONG *Entries;
    ULONG Capacity;
    ULONG GpuPageBytes;
    ULONG DmaBits;
} LG110_GART_STAGING;

/* Supply stable device DMA bases, one per GPU page, and an exclusively owned RAM staging table. */
NTSTATUS
Lg110StageGartPtes(
    _In_ const LG110_GART_STAGING *Table,
    _In_ ULONGLONG GartByteOffset,
    _In_reads_(PageCount) const ULONGLONG *DmaPages,
    _In_ ULONG PageCount,
    _In_ BOOLEAN Writable);
