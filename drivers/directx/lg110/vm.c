/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Encode ordinary LG110 GART leaves for a validated DMA page list
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "vm.h"

#define LG110_PTE_PRESENT  (1ULL << 0)
#define LG110_PTE_WRITABLE (1ULL << 3)

NTSTATUS
Lg110StageGartPtes(const LG110_GART_STAGING *Table, ULONGLONG GartByteOffset,
                   const ULONGLONG *DmaPages, ULONG PageCount, BOOLEAN Writable)
{
    ULONG ApertureBytes, First, Index;
    ULONG_PTR Source, Destination;
    ULONGLONG *Entries;
    ULONGLONG Flags = LG110_PTE_PRESENT;

    if (!Table || !Table->Entries || !DmaPages || !PageCount || Writable > TRUE ||
        ((ULONG_PTR)Table->Entries | (ULONG_PTR)DmaPages) % sizeof(ULONGLONG) ||
        (Table->DmaBits != 32 && Table->DmaBits != 40))
        return STATUS_INVALID_PARAMETER;

    if (Table->GpuPageBytes == 4096)
        ApertureBytes = 128u << 20;
    else if (Table->GpuPageBytes == 16384)
        ApertureBytes = 256u << 20;
    else
        return STATUS_INVALID_PARAMETER;

    if (GartByteOffset >= ApertureBytes || (ULONG)GartByteOffset % Table->GpuPageBytes)
        return STATUS_INVALID_PARAMETER;

    First = (ULONG)GartByteOffset / Table->GpuPageBytes;
    if (PageCount > ApertureBytes / Table->GpuPageBytes - First)
        return STATUS_INVALID_PARAMETER;
    if (First >= Table->Capacity || PageCount > Table->Capacity - First)
        return STATUS_BUFFER_TOO_SMALL;

    Entries = Table->Entries + First;
    Source = (ULONG_PTR)DmaPages;
    Destination = (ULONG_PTR)Entries;
    if ((Source < Destination ? Destination - Source : Source - Destination) < PageCount * sizeof(*Entries))
        return STATUS_INVALID_PARAMETER;

    for (Index = 0; Index < PageCount; ++Index)
    {
        if ((DmaPages[Index] >> Table->DmaBits) || (DmaPages[Index] & (Table->GpuPageBytes - 1)))
            return STATUS_INVALID_PARAMETER;
    }

    if (Writable)
        Flags |= LG110_PTE_WRITABLE;
    for (Index = 0; Index < PageCount; ++Index)
        Entries[Index] = DmaPages[Index] | Flags;

    return STATUS_SUCCESS;
}
