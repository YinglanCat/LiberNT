/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Verify LoongArch64 HalStartNextProcessor cross-page flush under CCDMA and MBUF3..1 clearing
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <hostcheck.h>

#define ASSERT(x) assert(x)

unsigned int HostChecks;
unsigned int HostCheckFailures;

typedef uint8_t BOOLEAN, UCHAR;
typedef uint32_t ULONG;
typedef uint64_t ULONG64;
typedef uintptr_t ULONG_PTR;
typedef size_t SIZE_T;
typedef void VOID, *PVOID;

#define TRUE 1
#define FALSE 0
#define NTAPI
#define _In_
#define MAXULONG     0xFFFFFFFFu
#define MAXULONGLONG 0xFFFFFFFFFFFFFFFFULL
#define PAGE_SIZE    4096u
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define RtlCopyMemory(Dst, Src, Len) memcpy((Dst), (Src), (Len))

#define HALP_LA64_IPI_SEND         0x1040UL
#define HALP_LA64_MBOX_SEND        0x1048UL
#define HALP_LA64_MBOX_SLOT_SHIFT  2
#define HALP_LA64_MBOX_HIGH        (1UL << 2)
#define HALP_LA64_SEND_BLOCKING    (1UL << 31)
#define HALP_LA64_IPI_TARGET_SHIFT 16
#define HALP_LA64_IPI_TARGET_MASK  0x000003FFUL
#define HALP_LA64_IPI_VECTOR       0

typedef struct _HALP_LA64_PLATFORM
{
    BOOLEAN DmaCoherent;
} HALP_LA64_PLATFORM;

typedef struct _KSPECIAL_REGISTERS
{
    ULONG64 Dmw[4];
    ULONG64 Pgdl, Pgdh, Pwcl, Pwch, Stlbps, Eentry, Euen;
} KSPECIAL_REGISTERS, *PKSPECIAL_REGISTERS;

typedef struct _CONTEXT
{
    ULONG64 Pc, Sp, A0, A1;
} CONTEXT;

typedef struct _KPROCESSOR_STATE
{
    CONTEXT ContextFrame;
    KSPECIAL_REGISTERS SpecialRegisters;
} KPROCESSOR_STATE, *PKPROCESSOR_STATE;

typedef struct _LOADER_PARAMETER_BLOCK
{
    ULONG Dummy;
} LOADER_PARAMETER_BLOCK, *PLOADER_PARAMETER_BLOCK;

static HALP_LA64_PLATFORM HalpLa64Platform;
static ULONG64 HalpLa64DirectMapBase;
static ULONG64 HalpLa64PhysicalLimit = 0x0001000000000000ULL;

static ULONG64 FakeCpucfg[32];
static ULONG64 HalpLa64ReadCpucfg(ULONG Number)
{
    return Number < 32 ? FakeCpucfg[Number] : 0;
}

static ULONG InvalidateCount;
static ULONG InvalidateLevels[256];
static ULONG64 InvalidateAddrs[256];

static VOID HalpLa64InvalidateLevel(ULONG Level, ULONG64 Address)
{
    if (InvalidateCount < 256)
    {
        InvalidateLevels[InvalidateCount] = Level;
        InvalidateAddrs[InvalidateCount] = Address;
    }
    InvalidateCount++;
}

typedef struct _IOCSR_OP
{
    ULONG Address;
    ULONG Width;
    ULONG64 Value;
} IOCSR_OP;

static IOCSR_OP Ops[64];
static ULONG OpCount;

static VOID HalpLa64IocsrWrite32(ULONG Address, ULONG Value)
{
    if (OpCount < 64)
    {
        Ops[OpCount].Address = Address;
        Ops[OpCount].Width = 32;
        Ops[OpCount].Value = Value;
    }
    OpCount++;
}

static VOID HalpLa64IocsrWrite64(ULONG Address, ULONG64 Value)
{
    if (OpCount < 64)
    {
        Ops[OpCount].Address = Address;
        Ops[OpCount].Width = 64;
        Ops[OpCount].Value = Value;
    }
    OpCount++;
}

static VOID KeMemoryBarrier(VOID) {}

static ULONG FakeCpuCount = 4;
static ULONG FakeCpuIds[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
static ULONG HalpLa64QueryProcessorId(ULONG Number)
{
    return Number < FakeCpuCount ? FakeCpuIds[Number] : MAXULONG;
}

#define __asm__
#define __volatile__(...) ((void)0)
#include "la64_smp_cache_extracted.h"
#include "la64_smp_intc_extracted.h"

static ULONG HalpLa64StartedProcessors = 1;
static ULONG_PTR FakeEntryAddr;
static ULONG_PTR FakeEntryEndAddr;

#define HalpLa64ApEntry    ((VOID *)(FakeEntryAddr))
#define HalpLa64ApEntryEnd ((const UCHAR *)(FakeEntryEndAddr))
static struct _HALP_LA64_AP_STATE FakeApStateStorage;
#define HalpLa64ApState FakeApStateStorage

#include "la64_smp_start_extracted.h"

#undef HalpLa64ApState
#undef HalpLa64ApEntryEnd
#undef HalpLa64ApEntry
#undef __volatile__
#undef __asm__

static BOOLEAN SawFlushAddr(ULONG64 TargetVa)
{
    for (ULONG i = 0; i < InvalidateCount && i < 256; i++)
    {
        if (InvalidateAddrs[i] == TargetVa)
            return TRUE;
    }
    return FALSE;
}

int main(void)
{
    LOADER_PARAMETER_BLOCK LoaderBlock;
    KPROCESSOR_STATE State;
    ULONG64 EntryPa = 0x0000000000010FC0ULL;
    ULONG64 EntryLen = 0x110ULL;
    ULONG64 StatePa = 0x0000000000020000ULL;

    memset(&LoaderBlock, 0, sizeof(LoaderBlock));
    memset(&State, 0, sizeof(State));
    State.ContextFrame.Pc = 0xFFFFF80000100000ULL;
    State.ContextFrame.Sp = 0xFFFFF80000200000ULL;
    State.ContextFrame.A0 = 0x12345678ULL;

    HalpLa64DirectMapBase = (ULONG64)(ULONG_PTR)&FakeApStateStorage - StatePa;
    FakeEntryAddr = (ULONG_PTR)(HalpLa64DirectMapBase + EntryPa);
    FakeEntryEndAddr = (ULONG_PTR)(HalpLa64DirectMapBase + EntryPa + EntryLen);

    memset(&HalpLa64Cache, 0, sizeof(HalpLa64Cache));
    memset(FakeCpucfg, 0, sizeof(FakeCpucfg));
    FakeCpucfg[16] = 0x0004ULL | 0x0008ULL | 0x0400ULL;
    FakeCpucfg[18] = 6ULL << 24;
    FakeCpucfg[19] = 6ULL << 24;
    FakeCpucfg[20] = 6ULL << 24;
    HalpLa64Platform.DmaCoherent = TRUE;

    FakeCpuCount = 1;
    HalpLa64StartedProcessors = 1;
    InvalidateCount = 0;
    OpCount = 0;
    HOST_CHECK(HalStartNextProcessor(&LoaderBlock, &State) == FALSE);
    HOST_CHECK(InvalidateCount == 0 && OpCount == 0);

    FakeCpuCount = 4;
    FakeCpuIds[1] = HALP_LA64_IPI_TARGET_MASK + 1;
    HOST_CHECK(!HalStartNextProcessor(&LoaderBlock, &State));
    HOST_CHECK(HalpLa64StartedProcessors == 1 && OpCount == 0 && InvalidateCount == 0);
    FakeCpuIds[1] = 1;
    HOST_CHECK(!HalStartNextProcessor(&LoaderBlock, NULL));
    HOST_CHECK(HalpLa64StartedProcessors == 1 && OpCount == 0 && InvalidateCount == 0);
    FakeEntryEndAddr = FakeEntryAddr;
    HOST_CHECK(!HalStartNextProcessor(&LoaderBlock, &State));
    HOST_CHECK(HalpLa64StartedProcessors == 1 && OpCount == 0 && InvalidateCount == 0);
    FakeEntryEndAddr = FakeEntryAddr + EntryLen;
    HalpLa64StartedProcessors = 1;
    OpCount = InvalidateCount = 0;
    HalpLa64PhysicalLimit = StatePa + sizeof(FakeApStateStorage) - 1;
    HOST_CHECK(!HalStartNextProcessor(&LoaderBlock, &State));
    HOST_CHECK(HalpLa64StartedProcessors == 1 && OpCount == 0 && InvalidateCount == 0);
    HalpLa64StartedProcessors = 1;
    OpCount = InvalidateCount = 0;
    HalpLa64PhysicalLimit = StatePa + sizeof(FakeApStateStorage);
    FakeEntryEndAddr = HalpLa64DirectMapBase + HalpLa64PhysicalLimit + 1;
    HOST_CHECK(!HalStartNextProcessor(&LoaderBlock, &State));
    HOST_CHECK(HalpLa64StartedProcessors == 1 && OpCount == 0 && InvalidateCount == 0);
    FakeEntryAddr = HalpLa64DirectMapBase + HalpLa64PhysicalLimit - EntryLen;
    FakeEntryEndAddr = HalpLa64DirectMapBase + HalpLa64PhysicalLimit;
    HOST_CHECK(HalStartNextProcessor(&LoaderBlock, &State) == TRUE);
    HOST_CHECK(HalpLa64StartedProcessors == 2 && OpCount == 9 && InvalidateCount > 0);
    FakeEntryAddr = (ULONG_PTR)(HalpLa64DirectMapBase + EntryPa);
    FakeEntryEndAddr = FakeEntryAddr + EntryLen;
    HalpLa64PhysicalLimit = 0x0001000000000000ULL;
    OpCount = InvalidateCount = 0;

    FakeCpuCount = 4;
    HalpLa64StartedProcessors = 1;
    for (ULONG Cpu = 1; Cpu < 4; Cpu++)
    {
        ULONG64 Base = (ULONG64)HALP_LA64_SEND_BLOCKING |
                       ((ULONG64)FakeCpuIds[Cpu] << HALP_LA64_IPI_TARGET_SHIFT);
        InvalidateCount = 0;
        OpCount = 0;
        HOST_CHECK(HalStartNextProcessor(&LoaderBlock, &State) == TRUE);

        HOST_CHECK(SawFlushAddr(HalpLa64DirectMapBase + StatePa) == TRUE);
        HOST_CHECK(SawFlushAddr(HalpLa64DirectMapBase + 0x10FC0ULL) == TRUE);
        HOST_CHECK(SawFlushAddr(HalpLa64DirectMapBase + 0x11000ULL) == TRUE);
        HOST_CHECK(SawFlushAddr(HalpLa64DirectMapBase + 0x110C0ULL) == TRUE);

        HOST_CHECK(OpCount == 9);
        if (OpCount >= 9)
        {
            HOST_CHECK(Ops[0].Address == HALP_LA64_MBOX_SEND && Ops[0].Value == (Base | (7ULL << 2)));
            HOST_CHECK(Ops[1].Address == HALP_LA64_MBOX_SEND && Ops[1].Value == (Base | (6ULL << 2)));
            HOST_CHECK(Ops[2].Address == HALP_LA64_MBOX_SEND && Ops[2].Value == (Base | (5ULL << 2)));
            HOST_CHECK(Ops[3].Address == HALP_LA64_MBOX_SEND && Ops[3].Value == (Base | (4ULL << 2)));
            HOST_CHECK(Ops[4].Address == HALP_LA64_MBOX_SEND && Ops[4].Value == (Base | (3ULL << 2)));
            HOST_CHECK(Ops[5].Address == HALP_LA64_MBOX_SEND && Ops[5].Value == (Base | (2ULL << 2)));
            HOST_CHECK(Ops[6].Address == HALP_LA64_MBOX_SEND && Ops[6].Value == ((EntryPa & 0xFFFFFFFF00000000ULL) | Base | (1ULL << 2)));
            HOST_CHECK(Ops[7].Address == HALP_LA64_MBOX_SEND && Ops[7].Value == ((EntryPa << 32) | Base | (0ULL << 2)));
            HOST_CHECK(Ops[8].Address == HALP_LA64_IPI_SEND && Ops[8].Width == 32 && Ops[8].Value == (Base | HALP_LA64_IPI_VECTOR));
        }
    }
    HOST_CHECK(HalStartNextProcessor(&LoaderBlock, &State) == FALSE);

    InvalidateCount = 0;
    HalpLa64FlushDmaPhysical(0x10000ULL, 128);
    HOST_CHECK(InvalidateCount == 0);

    memset(&HalpLa64Cache, 0, sizeof(HalpLa64Cache));
    FakeCpucfg[16] = 0x0002ULL;
    HalpLa64InitializeCacheInfo();
    HOST_CHECK(HalpLa64Cache.Levels == 1 && HalpLa64Cache.Level[0] == 1);

    return HOST_CHECK_DONE();
}
