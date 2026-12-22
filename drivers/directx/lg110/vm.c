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

static NTSTATUS
StageVm(ULONG PageBytes, PULONGLONG Staging, ULONG Bytes, ULONGLONG Root,
        const LG110_VM_RUN *Runs, ULONG Count, ULONG FirstLocal, PULONG UsedBytes)
{
    const ULONGLONG Limit = 1ULL << 40;
    const ULONGLONG Reserved = 1ULL << 20;
    const ULONGLONG Window = 1ULL << 48;
    const ULONG Entries = PageBytes / sizeof(ULONGLONG);
    const ULONG PageShift = PageBytes == 4096 ? 12 : 14;
    const ULONG DirectoryShift = PageBytes == 4096 ? 21 : 25;
    const ULONG RootShift = PageBytes == 4096 ? 30 : 36;
    ULONG_PTR A = (ULONG_PTR)Staging, B = (ULONG_PTR)Runs;
    ULONGLONG End = 0;
    ULONG Index, Pages = PageBytes == 4096 ? 2 : 1, Next = Pages;
    PULONGLONG Directory = NULL, Leaves = NULL;

    if ((PageBytes != 4096 && PageBytes != LG110_VM_PAGE_BYTES) ||
        !A || !B || ((A | B) & 7) || !Count || Count > MAXULONG / sizeof(*Runs) ||
        !Bytes || ((Root | Bytes) & (PageBytes - 1)) ||
        Root < Window || Root > Window + (1ULL << 32) - Bytes ||
        A > MAXULONG_PTR - Bytes || B > MAXULONG_PTR - Count * sizeof(*Runs) ||
        (A < B ? B - A < Bytes : A - B < Count * sizeof(*Runs)))
        return STATUS_INVALID_PARAMETER;

    for (Index = 0; Index < Count; ++Index)
    {
        const LG110_VM_RUN *Run = &Runs[Index];
        ULONG Previous;
        ULONGLONG Last;
        if (Run->GpuVa < Reserved || Run->GpuVa < End || !Run->Bytes || !Run->Dma || Run->Writable > TRUE ||
            ((Run->GpuVa | Run->Dma | Run->Bytes) & (PageBytes - 1)) ||
            Run->GpuVa > Limit - Reserved - Run->Bytes)
            return STATUS_INVALID_PARAMETER;
        if (Index >= FirstLocal ?
            (Run->Dma < Window || Run->Dma > Window + (1ULL << 32) - Run->Bytes ||
             (Run->Dma < Root + Bytes && Root < Run->Dma + Run->Bytes)) :
            (Run->Dma > Limit - Run->Bytes))
            return STATUS_INVALID_PARAMETER;
        for (Previous = 0; Previous < Index; ++Previous)
        {
            if (Run->Dma < Runs[Previous].Dma + Runs[Previous].Bytes &&
                Runs[Previous].Dma < Run->Dma + Run->Bytes)
                return STATUS_INVALID_PARAMETER;
        }
        Last = Run->GpuVa + Run->Bytes - 1;
        Pages += (ULONG)((Last >> RootShift) - (Run->GpuVa >> RootShift));
        Pages += (ULONG)((Last >> DirectoryShift) - (Run->GpuVa >> DirectoryShift));
        Pages += !End || ((End - 1) >> RootShift) != (Run->GpuVa >> RootShift);
        Pages += !End || ((End - 1) >> DirectoryShift) != (Run->GpuVa >> DirectoryShift);
        End = Last + 1;
    }
    if (Pages > Bytes / PageBytes)
        return STATUS_BUFFER_TOO_SMALL;

    if (UsedBytes)
    {
        Bytes = Pages * PageBytes;
        *UsedBytes = Bytes;
    }
    RtlZeroMemory(Staging, Bytes);
    for (Index = 0; Index < Count; ++Index)
    {
        const LG110_VM_RUN *Run = &Runs[Index];
        ULONGLONG Flags = LG110_PTE_PRESENT | (Run->Writable ? LG110_PTE_WRITABLE : 0);
        ULONG Offset;
        for (Offset = 0; Offset < Run->Bytes; Offset += PageBytes)
        {
            ULONGLONG Va = Run->GpuVa + Offset;
            ULONG Top = (ULONG)(Va >> RootShift), Middle = (ULONG)(Va >> DirectoryShift) & (Entries - 1);
            ULONG Leaf = (ULONG)(Va >> PageShift) & (Entries - 1);
            if (!Staging[Top])
            {
                Directory = Staging + Next * Entries;
                Staging[Top] = (Root + Next * PageBytes) | LG110_PTE_PRESENT;
                ++Next;
            }
            if (!Directory[Middle])
            {
                Leaves = Staging + Next * Entries;
                Directory[Middle] = (Root + Next * PageBytes) | LG110_PTE_PRESENT;
                ++Next;
            }
            Leaves[Leaf] = (Run->Dma + Offset) | Flags;
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS
Lg110StageVramVm(PULONGLONG Staging, ULONG Bytes, ULONGLONG Root, const LG110_VM_RUN *Runs, ULONG Count)
{
    return StageVm(4096, Staging, Bytes, Root, Runs, Count, 0, NULL);
}

NTSTATUS
Lg110StagePagingVm(PULONGLONG Staging, ULONG Bytes, ULONGLONG Root, const LG110_VM_RUN *Runs,
                   ULONG Count, PULONG UsedBytes)
{
    if (!UsedBytes || (Count != 2 && Count != 3))
        return STATUS_INVALID_PARAMETER;
    return StageVm(4096, Staging, Bytes, Root, Runs, Count, Count - 1, UsedBytes);
}

NTSTATUS
Lg110StageProcessVmEx(ULONG PageBytes, PULONGLONG Staging, ULONG Bytes, ULONGLONG Root,
                      const LG110_VM_RUN *Runs, ULONG Count)
{
    return StageVm(PageBytes, Staging, Bytes, Root, Runs, Count, Count, NULL);
}

NTSTATUS
Lg110StageProcessVm(PULONGLONG Staging, ULONG Bytes, ULONGLONG Root,
                    const LG110_VM_RUN *Runs, ULONG Count)
{
    return Lg110StageProcessVmEx(LG110_VM_PAGE_BYTES, Staging, Bytes, Root, Runs, Count);
}
