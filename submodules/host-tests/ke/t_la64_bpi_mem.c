/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Verify LoongArch64 UEFI BPI configuration-table lookup, linked-list traversal, strict validation, and SYSRAM merge
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <hostcheck.h>

unsigned int HostChecks;
unsigned int HostCheckFailures;

typedef uint8_t BOOLEAN;
typedef uint8_t UCHAR;
typedef uint16_t UINT16;
typedef uint32_t ULONG, UINT32, *PULONG;
typedef uint64_t ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef size_t UINTN;
typedef uint64_t PFN_NUMBER;
typedef void VOID;

#define TRUE 1
#define FALSE 0
#define _In_
#define _Inout_
#define _In_reads_(n)
#define _In_reads_bytes_(n)
#define _Inout_updates_(n)
#define MAXULONGLONG 0xFFFFFFFFFFFFFFFFULL
#define EFI_PAGE_SHIFT 12
#define EFI_PAGE_SIZE  4096ULL
#define RtlCopyMemory(Dst, Src, Len) memcpy((Dst), (Src), (Len))

typedef struct _EFI_GUID
{
    UINT32 Data1;
    UINT16 Data2;
    UINT16 Data3;
    UCHAR Data4[8];
} EFI_GUID;

typedef struct _EFI_CONFIGURATION_TABLE
{
    EFI_GUID VendorGuid;
    VOID *VendorTable;
} EFI_CONFIGURATION_TABLE;

typedef struct _EFI_SYSTEM_TABLE
{
    UINTN NumberOfTableEntries;
    EFI_CONFIGURATION_TABLE *ConfigurationTable;
} EFI_SYSTEM_TABLE;

static EFI_SYSTEM_TABLE *GlobalSystemTable;

typedef enum _TYPE_OF_MEMORY
{
    LoaderFree = 1,
    LoaderReserve = 2,
    LoaderFirmwarePermanent = 3,
    LoaderBad = 4
} TYPE_OF_MEMORY;

typedef struct _FW_MEMORY_DESCRIPTOR
{
    TYPE_OF_MEMORY MemoryType;
    PFN_NUMBER BasePage;
    PFN_NUMBER PageCount;
} FW_MEMORY_DESCRIPTOR;

#include "la64_bpi_mem_extracted.h"

static const EFI_GUID TestBpiGuid = {
    0x4660f721u, 0x2ec5u, 0x416au,
    { 0x89u, 0x9au, 0x43u, 0x18u, 0x02u, 0x50u, 0xa0u, 0xc9u }
};

static const EFI_GUID OtherGuid = {
    0x11111111u, 0x2222u, 0x3333u,
    { 0x44u, 0x55u, 0x66u, 0x77u, 0x88u, 0x99u, 0xaau, 0xbbu }
};

static VOID FinalizeExtChecksum(UCHAR *Buf, ULONG Length)
{
    ULONG i;
    UCHAR Sum = 0;

    Buf[offsetof(UEFI_LA64_BPI_EXT_HEADER, Checksum)] = 0;
    for (i = 0; i < Length; i++)
        Sum = (UCHAR)(Sum + Buf[i]);
    Buf[offsetof(UEFI_LA64_BPI_EXT_HEADER, Checksum)] = (UCHAR)(0u - Sum);
}

static ULONG BuildBpiMemExt(
    UCHAR *Buf,
    const UEFI_LA64_BPI_MEM_ENTRY *Entries,
    UCHAR EntryCount,
    ULONGLONG NextOffset)
{
    UEFI_LA64_BPI_EXT_HEADER Hdr;
    ULONG Total = (ULONG)(sizeof(Hdr) + 1u + EntryCount * sizeof(UEFI_LA64_BPI_MEM_ENTRY));

    memset(&Hdr, 0, sizeof(Hdr));
    Hdr.Signature[0] = 'M';
    Hdr.Signature[1] = 'E';
    Hdr.Signature[2] = 'M';
    Hdr.Length = Total;
    Hdr.Revision = 1;
    Hdr.NextOffset = NextOffset;
    memcpy(Buf, &Hdr, sizeof(Hdr));
    Buf[sizeof(Hdr)] = EntryCount;
    if (EntryCount > 0)
        memcpy(Buf + sizeof(Hdr) + 1u, Entries, EntryCount * sizeof(UEFI_LA64_BPI_MEM_ENTRY));
    FinalizeExtChecksum(Buf, Total);
    return Total;
}

static VOID BuildNonMemExt(
    UCHAR *Buf,
    const char *Sig8,
    ULONGLONG NextOffset)
{
    UEFI_LA64_BPI_EXT_HEADER Hdr;

    memset(&Hdr, 0, sizeof(Hdr));
    memcpy(Hdr.Signature, Sig8, 8);
    Hdr.Length = (ULONG)sizeof(Hdr);
    Hdr.Revision = 1;
    Hdr.NextOffset = NextOffset;
    memcpy(Buf, &Hdr, sizeof(Hdr));
    FinalizeExtChecksum(Buf, Hdr.Length);
}

typedef struct __attribute__((aligned(4096))) _TEST_BPI_ARENA
{
    UEFI_LA64_BPI_HEADER Bpi;
    UCHAR ExtA[64];
    UCHAR ExtB[4096];
    UCHAR Pad[4096];
} TEST_BPI_ARENA;

static VOID SeedUefiMap(FW_MEMORY_DESCRIPTOR *Map, ULONG *Count, const TEST_BPI_ARENA *Storage)
{
    ULONG_PTR ArenaAddr = (ULONG_PTR)Storage;
    PFN_NUMBER ArenaBasePage = (PFN_NUMBER)(ArenaAddr >> EFI_PAGE_SHIFT);
    PFN_NUMBER ArenaEndPage = (PFN_NUMBER)((ArenaAddr + sizeof(*Storage) + EFI_PAGE_SIZE - 1u) >> EFI_PAGE_SHIFT);

    memset(Map, 0, 32 * sizeof(Map[0]));
    Map[0].MemoryType = LoaderFree;
    Map[0].BasePage = 0x90000ULL;
    Map[0].PageCount = 0x30000ULL;
    Map[1].MemoryType = LoaderFirmwarePermanent;
    Map[1].BasePage = ArenaBasePage;
    Map[1].PageCount = ArenaEndPage - ArenaBasePage;
    *Count = 2;
}

int main(void)
{
    TEST_BPI_ARENA Arena;
    EFI_SYSTEM_TABLE SysTab;
    EFI_CONFIGURATION_TABLE Configs[2];
    FW_MEMORY_DESCRIPTOR Map[32];
    ULONG Count, Len;

    HOST_CHECK(LoongArch64ExtraMemoryMapDescriptors() == UEFI_LA64_MAX_BPI_RANGES);

    {
        UEFI_LA64_BPI_MEM_ENTRY Entries[4] = {
            { UEFI_LA64_BPI_MEM_SYSRAM, 0x0ULL, 0x10000000ULL },
            { UEFI_LA64_BPI_MEM_SYSRAM, 0x80000000ULL, 0x80000000ULL },
            { 2u, 0xD0000000ULL, 0x10000ULL },
            { UEFI_LA64_BPI_MEM_SYSRAM, 0xFFFFFFFFFFFF0000ULL, 0x20000ULL }
        };

        memset(&Arena, 0, sizeof(Arena));
        memcpy(Arena.Bpi.Signature, "BPI01001", 8);
        Arena.Bpi.ExtListOffset = (ULONGLONG)(ULONG_PTR)Arena.ExtA;
        BuildNonMemExt(Arena.ExtA, "VBIOS\0\0\0", (ULONGLONG)(ULONG_PTR)Arena.ExtB);
        Len = BuildBpiMemExt(Arena.ExtB, Entries, 4, 0);
        HOST_CHECK(LoongArch64BpiChecksumValid(Arena.ExtB, Len) == TRUE);

        Configs[0].VendorGuid = OtherGuid;
        Configs[0].VendorTable = NULL;
        Configs[1].VendorGuid = TestBpiGuid;
        Configs[1].VendorTable = &Arena.Bpi;
        SysTab.NumberOfTableEntries = 2;
        SysTab.ConfigurationTable = Configs;
        GlobalSystemTable = &SysTab;

        SeedUefiMap(Map, &Count, &Arena);
        LoongArch64AppendBpiSysram(Map, &Count, 32);

        HOST_CHECK(Count == 6);
        if (Count == 6)
        {
            HOST_CHECK(Map[2].MemoryType == LoaderFree && Map[2].BasePage == 1ULL && Map[2].PageCount == 0xFFFFULL);
            HOST_CHECK(Map[3].MemoryType == LoaderFree && Map[3].BasePage == 0x80000ULL && Map[3].PageCount == 0x10000ULL);
            HOST_CHECK(Map[4].MemoryType == LoaderFree && Map[4].BasePage == 0xC0000ULL && Map[4].PageCount == 0x10000ULL);
            HOST_CHECK(Map[5].MemoryType == LoaderFree && Map[5].BasePage == 0xD0010ULL && Map[5].PageCount == 0x2FFF0ULL);
        }

        SeedUefiMap(Map, &Count, &Arena);
        Map[1].MemoryType = LoaderReserve;
        LoongArch64AppendBpiSysram(Map, &Count, 32);
        HOST_CHECK(Count == 2);
        Map[1].MemoryType = LoaderBad;
        LoongArch64AppendBpiSysram(Map, &Count, 32);
        HOST_CHECK(Count == 2);

        {
            ULONG OddSize = Len + 1;
            memcpy(Arena.ExtB + offsetof(UEFI_LA64_BPI_EXT_HEADER, Length),
                   &OddSize, sizeof(OddSize));
            FinalizeExtChecksum(Arena.ExtB, OddSize);
            SeedUefiMap(Map, &Count, &Arena);
            LoongArch64AppendBpiSysram(Map, &Count, 32);
            HOST_CHECK(Count == 2);
            BuildBpiMemExt(Arena.ExtB, Entries, 4, 0);
        }

        memcpy(Arena.Bpi.Signature, "BPI01002", 8);
        SeedUefiMap(Map, &Count, &Arena);
        LoongArch64AppendBpiSysram(Map, &Count, 32);
        HOST_CHECK(Count == 2);

        memcpy(Arena.Bpi.Signature, "BPI01000", 8);
        Arena.Bpi.ExtListOffset = 0x20ULL;
        SeedUefiMap(Map, &Count, &Arena);
        LoongArch64AppendBpiSysram(Map, &Count, 32);
        HOST_CHECK(Count == 2);

        Arena.Bpi.ExtListOffset = (ULONGLONG)(ULONG_PTR)Arena.ExtA;
        BuildNonMemExt(Arena.ExtA, "VBIOS\0\0\0", (ULONGLONG)(ULONG_PTR)Arena.ExtB);
        BuildNonMemExt(Arena.ExtB, "SINFO\0\0\0", (ULONGLONG)(ULONG_PTR)Arena.ExtA);
        SeedUefiMap(Map, &Count, &Arena);
        LoongArch64AppendBpiSysram(Map, &Count, 32);
        HOST_CHECK(Count == 2);

        BuildNonMemExt(Arena.ExtA, "VBIOS\0\0\0", (ULONGLONG)(ULONG_PTR)Arena.ExtB);
        Len = BuildBpiMemExt(Arena.ExtB, Entries, 1, 0);
        Arena.ExtB[sizeof(UEFI_LA64_BPI_EXT_HEADER)] = 2u;
        FinalizeExtChecksum(Arena.ExtB, Len);
        SeedUefiMap(Map, &Count, &Arena);
        LoongArch64AppendBpiSysram(Map, &Count, 32);
        HOST_CHECK(Count == 2);

        Len = BuildBpiMemExt(Arena.ExtB, Entries, 1, 0);
        Arena.ExtB[Len - 1] ^= 0xFFu;
        SeedUefiMap(Map, &Count, &Arena);
        LoongArch64AppendBpiSysram(Map, &Count, 32);
        HOST_CHECK(Count == 2);

        GlobalSystemTable = NULL;
        SeedUefiMap(Map, &Count, &Arena);
        LoongArch64AppendBpiSysram(Map, &Count, 32);
        HOST_CHECK(Count == 2);
        {
            UEFI_LA64_BPI_MEM_ENTRY One[1] = {
                { UEFI_LA64_BPI_MEM_SYSRAM, 0x40000000ULL, 0x02000000ULL }
            };
            ULONG FixedLen = (ULONG)sizeof(UEFI_LA64_BPI_EXT_HEADER) + 1u +
                             UEFI_LA64_MAX_BPI_ENTRIES * (ULONG)sizeof(UEFI_LA64_BPI_MEM_ENTRY);
            UEFI_LA64_BPI_EXT_HEADER FixedHdr;

            memset(Arena.ExtB, 0, sizeof(Arena.ExtB));
            memset(&FixedHdr, 0, sizeof(FixedHdr));
            FixedHdr.Signature[0] = 'M';
            FixedHdr.Signature[1] = 'E';
            FixedHdr.Signature[2] = 'M';
            FixedHdr.Length = FixedLen;
            FixedHdr.Revision = 1;
            memcpy(Arena.ExtB, &FixedHdr, sizeof(FixedHdr));
            Arena.ExtB[sizeof(FixedHdr)] = 1u;
            memcpy(Arena.ExtB + sizeof(FixedHdr) + 1u, One, sizeof(One));
            FinalizeExtChecksum(Arena.ExtB, FixedLen);

            memcpy(Arena.Bpi.Signature, "BPI01001", 8);
            Arena.Bpi.ExtListOffset = (ULONGLONG)(ULONG_PTR)Arena.ExtB;
            GlobalSystemTable = &SysTab;
            SeedUefiMap(Map, &Count, &Arena);
            LoongArch64AppendBpiSysram(Map, &Count, 32);
            HOST_CHECK(Count == 3);
            if (Count == 3)
                HOST_CHECK(Map[2].BasePage == 0x40000ULL && Map[2].PageCount == 0x2000ULL);

            FixedHdr.Length = FixedLen + 4u;
            memcpy(Arena.ExtB, &FixedHdr, sizeof(FixedHdr));
            FinalizeExtChecksum(Arena.ExtB, FixedHdr.Length);
            SeedUefiMap(Map, &Count, &Arena);
            LoongArch64AppendBpiSysram(Map, &Count, 32);
            HOST_CHECK(Count == 2);
        }
    }

    {
        UEFI_LA64_BPI_MEM_ENTRY Dup[3] = {
            { UEFI_LA64_BPI_MEM_SYSRAM, 0x20000000ULL, 0x02000000ULL },
            { UEFI_LA64_BPI_MEM_SYSRAM, 0x20000000ULL, 0x02000000ULL },
            { UEFI_LA64_BPI_MEM_SYSRAM, 0x21000000ULL, 0x02000000ULL }
        };
        memcpy(Arena.Bpi.Signature, "BPI01000", 8);
        Arena.Bpi.ExtListOffset = (ULONGLONG)(ULONG_PTR)Arena.ExtB;
        BuildBpiMemExt(Arena.ExtB, Dup, 3, 0);
        GlobalSystemTable = &SysTab;
        SeedUefiMap(Map, &Count, &Arena);
        LoongArch64AppendBpiSysram(Map, &Count, 32);
        HOST_CHECK(Count == 4);
        if (Count == 4)
        {
            HOST_CHECK(Map[2].MemoryType == LoaderFree && Map[2].BasePage == 0x20000ULL && Map[2].PageCount == 0x2000ULL);
            HOST_CHECK(Map[3].MemoryType == LoaderFree && Map[3].BasePage == 0x22000ULL && Map[3].PageCount == 0x1000ULL);
        }
    }

    {
        UEFI_LA64_BPI_MEM_ENTRY Two[2] = {
            { UEFI_LA64_BPI_MEM_SYSRAM, 0x20000000ULL, 0x01000000ULL },
            { UEFI_LA64_BPI_MEM_SYSRAM, 0x30000000ULL, 0x01000000ULL }
        };
        memcpy(Arena.Bpi.Signature, "BPI01000", 8);
        Arena.Bpi.ExtListOffset = (ULONGLONG)(ULONG_PTR)Arena.ExtB;
        BuildBpiMemExt(Arena.ExtB, Two, 2, 0);
        GlobalSystemTable = &SysTab;
        SeedUefiMap(Map, &Count, &Arena);
        LoongArch64AppendBpiSysram(Map, &Count, 3);
        HOST_CHECK(Count == 3);
        HOST_CHECK(Map[2].BasePage == 0x20000ULL && Map[2].PageCount == 0x1000ULL);
    }

    GlobalSystemTable = NULL;
    return HOST_CHECK_DONE();
}
