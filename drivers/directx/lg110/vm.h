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

#define LG110_VM_PAGE_BYTES 16384u

typedef struct _LG110_VM_RUN
{
    ULONGLONG GpuVa;
    ULONGLONG Dma;
    ULONG Bytes;
    BOOLEAN Writable;
} LG110_VM_RUN;

NTSTATUS
Lg110StageProcessVm(
    _Out_writes_bytes_(Bytes) PULONGLONG Staging,
    _In_ ULONG Bytes,
    _In_ ULONGLONG Root,
    _In_reads_(Count) const LG110_VM_RUN *Runs,
    _In_ ULONG Count);

NTSTATUS
Lg110StageProcessVmEx(
    _In_ ULONG PageBytes,
    _Out_writes_bytes_(Bytes) PULONGLONG Staging,
    _In_ ULONG Bytes,
    _In_ ULONGLONG Root,
    _In_reads_(Count) const LG110_VM_RUN *Runs,
    _In_ ULONG Count);

NTSTATUS
Lg110StageVramVm(
    _Out_writes_bytes_(Bytes) PULONGLONG Staging,
    _In_ ULONG Bytes,
    _In_ ULONGLONG Root,
    _In_reads_(Count) const LG110_VM_RUN *Runs,
    _In_ ULONG Count);

NTSTATUS
Lg110StagePagingVm(
    _Out_writes_bytes_to_(Bytes, *UsedBytes) PULONGLONG Staging,
    _In_ ULONG Bytes,
    _In_ ULONGLONG Root,
    _In_reads_(Count) const LG110_VM_RUN *Runs,
    _In_ ULONG Count,
    _Out_ PULONG UsedBytes);
