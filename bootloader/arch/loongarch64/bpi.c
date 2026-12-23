/*
 * PROJECT:     LiberNT Boot Loader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     LoongArch64 Old-World UEFI BPI MEM SYSRAM range merging
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <blefi.h>
#include "../../winload/winload.h"
#include "loongarch64.h"

#define UEFI_LA64_MAX_BPI_EXTS     64u
#define UEFI_LA64_MAX_BPI_RANGES   64u
#define UEFI_LA64_MAX_BPI_ENTRIES  128u
#define UEFI_LA64_BPI_MEM_SYSRAM   1u

#pragma pack(push, 1)
typedef struct _UEFI_LA64_BPI_HEADER
{
    UCHAR Signature[8];
    ULONGLONG SystemTable;
    ULONGLONG ExtListOffset;
    ULONGLONG Flags;
} UEFI_LA64_BPI_HEADER;

typedef struct _UEFI_LA64_BPI_EXT_HEADER
{
    UCHAR Signature[8];
    ULONG Length;
    UCHAR Revision;
    UCHAR Checksum;
    ULONGLONG NextOffset;
} UEFI_LA64_BPI_EXT_HEADER;

typedef struct _UEFI_LA64_BPI_MEM_ENTRY
{
    ULONG MemType;
    ULONGLONG MemStart;
    ULONGLONG MemSize;
} UEFI_LA64_BPI_MEM_ENTRY;
#pragma pack(pop)

typedef struct _UEFI_LA64_PAGE_RANGE
{
    PFN_NUMBER Start;
    PFN_NUMBER End;
} UEFI_LA64_PAGE_RANGE;

static
BOOLEAN
LoongArch64BpiVersionSupported(
    _In_reads_bytes_(8) const UCHAR* Signature)
{
    return (memcmp(Signature, "BPI01000", 8) == 0) ||
           (memcmp(Signature, "BPI01001", 8) == 0);
}

static
BOOLEAN
LoongArch64BpiChecksumValid(
    _In_reads_bytes_(Length) const UCHAR* Data,
    _In_ ULONG Length)
{
    ULONG Index;
    UCHAR Sum = 0;

    for (Index = 0; Index < Length; Index++)
        Sum = (UCHAR)(Sum + Data[Index]);

    return (Sum == 0);
}

static
BOOLEAN
LoongArch64BpiRangeInUefiMap(
    _In_reads_(UefiCount) const FW_MEMORY_DESCRIPTOR* UefiMap,
    _In_ ULONG UefiCount,
    _In_ ULONGLONG Address,
    _In_ ULONG Length)
{
    ULONG Index;
    ULONGLONG EndAddress;

    if (Address < EFI_PAGE_SIZE || Length == 0 || Address > MAXULONGLONG - Length)
        return FALSE;

    EndAddress = Address + Length;
    for (Index = 0; Index < UefiCount; Index++)
    {
        ULONGLONG DescStart, DescEnd;

        if (UefiMap[Index].PageCount == 0 ||
            UefiMap[Index].MemoryType == LoaderBad ||
            UefiMap[Index].MemoryType == LoaderReserve)
        {
            continue;
        }
        if (UefiMap[Index].BasePage > (MAXULONGLONG >> EFI_PAGE_SHIFT))
            continue;
        DescStart = (ULONGLONG)UefiMap[Index].BasePage << EFI_PAGE_SHIFT;
        if (UefiMap[Index].PageCount > ((MAXULONGLONG - DescStart) >> EFI_PAGE_SHIFT))
            DescEnd = MAXULONGLONG;
        else
            DescEnd = DescStart + ((ULONGLONG)UefiMap[Index].PageCount << EFI_PAGE_SHIFT);

        if (Address >= DescStart && EndAddress <= DescEnd)
            return TRUE;
    }

    return FALSE;
}

static
VOID
LoongArch64BpiSubtractRange(
    _Inout_updates_(*RangeCount) UEFI_LA64_PAGE_RANGE* Ranges,
    _Inout_ ULONG* RangeCount,
    _In_ ULONG MaxRanges,
    _In_ PFN_NUMBER CutStart,
    _In_ PFN_NUMBER CutEnd)
{
    ULONG Index = 0;

    if (CutEnd <= CutStart)
        return;

    while (Index < *RangeCount)
    {
        PFN_NUMBER Start = Ranges[Index].Start;
        PFN_NUMBER End = Ranges[Index].End;

        if (CutEnd <= Start || CutStart >= End)
        {
            Index++;
            continue;
        }

        if (CutStart <= Start && CutEnd >= End)
        {
            Ranges[Index] = Ranges[*RangeCount - 1];
            (*RangeCount)--;
            continue;
        }

        if (CutStart <= Start)
        {
            Ranges[Index].Start = CutEnd;
            Index++;
            continue;
        }

        if (CutEnd >= End)
        {
            Ranges[Index].End = CutStart;
            Index++;
            continue;
        }

        Ranges[Index].End = CutStart;
        if (*RangeCount < MaxRanges)
        {
            Ranges[*RangeCount].Start = CutEnd;
            Ranges[*RangeCount].End = End;
            (*RangeCount)++;
        }
        Index++;
    }
}

static
BOOLEAN
LoongArch64MergeBpiMemExtension(
    _In_reads_bytes_(Length) const UCHAR* Raw,
    _In_ ULONG Length,
    _Inout_updates_(Capacity) FW_MEMORY_DESCRIPTOR* LoaderMap,
    _Inout_ PULONG Count,
    _In_ ULONG Capacity)
{
    ULONG MapCount, ExpectedLength, MaxLength, EntryIdx, CutIdx, PieceIdx, Index;
    const UCHAR* EntryBase;
    UEFI_LA64_PAGE_RANGE Pieces[UEFI_LA64_MAX_BPI_RANGES];

    if (Length < sizeof(UEFI_LA64_BPI_EXT_HEADER) + 1u ||
        !LoongArch64BpiChecksumValid(Raw, Length))
        return FALSE;

    MapCount = Raw[sizeof(UEFI_LA64_BPI_EXT_HEADER)];
    if (MapCount > UEFI_LA64_MAX_BPI_ENTRIES)
        return FALSE;

    ExpectedLength = (ULONG)sizeof(UEFI_LA64_BPI_EXT_HEADER) + 1u +
                     MapCount * (ULONG)sizeof(UEFI_LA64_BPI_MEM_ENTRY);
    MaxLength = (ULONG)sizeof(UEFI_LA64_BPI_EXT_HEADER) + 1u +
                UEFI_LA64_MAX_BPI_ENTRIES * (ULONG)sizeof(UEFI_LA64_BPI_MEM_ENTRY);
    if (Length != ExpectedLength && Length != MaxLength)
        return FALSE;

    EntryBase = Raw + sizeof(UEFI_LA64_BPI_EXT_HEADER) + 1u;

    for (EntryIdx = 0; EntryIdx < MapCount; EntryIdx++)
    {
        UEFI_LA64_BPI_MEM_ENTRY MemEntry;
        ULONGLONG StartAddr, EndAddr;
        PFN_NUMBER StartPage, EndPage;
        ULONG PieceCount = 0;

        RtlCopyMemory(&MemEntry, EntryBase + EntryIdx * sizeof(MemEntry), sizeof(MemEntry));
        if (MemEntry.MemType != UEFI_LA64_BPI_MEM_SYSRAM || MemEntry.MemSize == 0)
            continue;

        if (MemEntry.MemStart > MAXULONGLONG - MemEntry.MemSize)
            continue;
        EndAddr = MemEntry.MemStart + MemEntry.MemSize;

        if (MemEntry.MemStart > MAXULONGLONG - (EFI_PAGE_SIZE - 1u))
            continue;
        StartAddr = (MemEntry.MemStart + (EFI_PAGE_SIZE - 1u)) & ~(ULONGLONG)(EFI_PAGE_SIZE - 1u);
        EndAddr &= ~(ULONGLONG)(EFI_PAGE_SIZE - 1u);
        if (EndAddr <= StartAddr)
            continue;

        StartPage = (PFN_NUMBER)(StartAddr >> EFI_PAGE_SHIFT);
        EndPage = (PFN_NUMBER)(EndAddr >> EFI_PAGE_SHIFT);
        if (StartPage == 0)
        {
            StartPage = 1;
            if (EndPage <= StartPage)
                continue;
        }

        Pieces[0].Start = StartPage;
        Pieces[0].End = EndPage;
        PieceCount = 1;

        for (Index = 0; Index < *Count && PieceCount > 0; Index++)
        {
            PFN_NUMBER UStart = LoaderMap[Index].BasePage;
            PFN_NUMBER UEnd;

            if (LoaderMap[Index].PageCount == 0)
                continue;
            if (UStart > (PFN_NUMBER)-1 - LoaderMap[Index].PageCount)
                UEnd = (PFN_NUMBER)-1;
            else
                UEnd = UStart + LoaderMap[Index].PageCount;

            LoongArch64BpiSubtractRange(Pieces, &PieceCount, UEFI_LA64_MAX_BPI_RANGES, UStart, UEnd);
        }

        for (CutIdx = 0; CutIdx < MapCount && PieceCount > 0; CutIdx++)
        {
            UEFI_LA64_BPI_MEM_ENTRY Other;
            ULONGLONG OStart, OEnd;
            PFN_NUMBER CStart, CEnd;

            RtlCopyMemory(&Other, EntryBase + CutIdx * sizeof(Other), sizeof(Other));
            if (Other.MemType == UEFI_LA64_BPI_MEM_SYSRAM || Other.MemSize == 0)
                continue;

            OStart = Other.MemStart & ~(ULONGLONG)(EFI_PAGE_SIZE - 1u);
            CStart = (PFN_NUMBER)(OStart >> EFI_PAGE_SHIFT);
            if (Other.MemStart > MAXULONGLONG - Other.MemSize ||
                Other.MemStart + Other.MemSize > MAXULONGLONG - (EFI_PAGE_SIZE - 1u))
            {
                CEnd = (PFN_NUMBER)-1;
            }
            else
            {
                OEnd = (Other.MemStart + Other.MemSize + (EFI_PAGE_SIZE - 1u)) &
                       ~(ULONGLONG)(EFI_PAGE_SIZE - 1u);
                CEnd = (PFN_NUMBER)(OEnd >> EFI_PAGE_SHIFT);
            }
            LoongArch64BpiSubtractRange(Pieces, &PieceCount, UEFI_LA64_MAX_BPI_RANGES, CStart, CEnd);
        }

        for (PieceIdx = 0; PieceIdx < PieceCount && *Count < Capacity; PieceIdx++)
        {
            if (Pieces[PieceIdx].End <= Pieces[PieceIdx].Start)
                continue;
            LoaderMap[*Count].MemoryType = LoaderFree;
            LoaderMap[*Count].BasePage = Pieces[PieceIdx].Start;
            LoaderMap[*Count].PageCount = Pieces[PieceIdx].End - Pieces[PieceIdx].Start;
            (*Count)++;
        }
    }

    return TRUE;
}

ULONG
LoongArch64ExtraMemoryMapDescriptors(VOID)
{
    return UEFI_LA64_MAX_BPI_RANGES;
}

VOID
LoongArch64AppendBpiSysram(
    _Inout_updates_(Capacity) FW_MEMORY_DESCRIPTOR* LoaderMap,
    _Inout_ PULONG Count,
    _In_ ULONG Capacity)
{
    static const EFI_GUID BpiGuid = {
        0x4660f721u, 0x2ec5u, 0x416au,
        { 0x89u, 0x9au, 0x43u, 0x18u, 0x02u, 0x50u, 0xa0u, 0xc9u }
    };
    const UEFI_LA64_BPI_HEADER* Bpi = NULL;
    ULONGLONG ExtAddr;
    ULONGLONG Visited[UEFI_LA64_MAX_BPI_EXTS];
    ULONG Steps, Prev, UefiCount;
    UINTN Index;

    if (!LoaderMap || !Count || *Count > Capacity ||
        !GlobalSystemTable || !GlobalSystemTable->ConfigurationTable)
        return;

    UefiCount = *Count;

    for (Index = 0; Index < GlobalSystemTable->NumberOfTableEntries; Index++)
    {
        EFI_CONFIGURATION_TABLE* Config = &GlobalSystemTable->ConfigurationTable[Index];
        if (Config->VendorTable && !memcmp(&Config->VendorGuid, &BpiGuid, sizeof(BpiGuid)))
        {
            Bpi = (const UEFI_LA64_BPI_HEADER*)Config->VendorTable;
            break;
        }
    }

    if (!Bpi || !LoongArch64BpiRangeInUefiMap(LoaderMap, UefiCount,
                                              (ULONGLONG)(ULONG_PTR)Bpi,
                                              (ULONG)sizeof(*Bpi)))
        return;

    if (!LoongArch64BpiVersionSupported(Bpi->Signature))
        return;

    ExtAddr = Bpi->ExtListOffset;
    for (Steps = 0; ExtAddr != 0 && Steps < UEFI_LA64_MAX_BPI_EXTS; Steps++)
    {
        const UCHAR* Raw;
        UEFI_LA64_BPI_EXT_HEADER Hdr;

        for (Prev = 0; Prev < Steps; Prev++)
        {
            if (Visited[Prev] == ExtAddr)
                return;
        }
        Visited[Steps] = ExtAddr;

        if (!LoongArch64BpiRangeInUefiMap(LoaderMap, UefiCount, ExtAddr, (ULONG)sizeof(Hdr)))
            return;

        Raw = (const UCHAR*)(ULONG_PTR)ExtAddr;
        RtlCopyMemory(&Hdr, Raw, sizeof(Hdr));
        if (Hdr.Length < sizeof(Hdr) || Hdr.Length > 65536u)
            return;

        if (!LoongArch64BpiRangeInUefiMap(LoaderMap, UefiCount, ExtAddr, Hdr.Length))
            return;

        if (!LoongArch64BpiChecksumValid(Raw, Hdr.Length))
            return;

        if (memcmp(Hdr.Signature, "MEM\0\0\0\0\0", 8) == 0)
        {
            (VOID)LoongArch64MergeBpiMemExtension(Raw, Hdr.Length, LoaderMap, Count, Capacity);
            return;
        }

        ExtAddr = Hdr.NextOffset;
    }
}
