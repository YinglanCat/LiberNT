/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Verify LoongArch64 LA464 IMPCTL1.STFILL errata framework and BSP/AP paths
 * COPYRIGHT:   Copyright 2026 LiberNT Contributors
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <hostcheck.h>

unsigned int HostChecks;
unsigned int HostCheckFailures;

typedef uint8_t BOOLEAN;
typedef uint32_t ULONG;
typedef uint64_t ULONG64, KAFFINITY;
typedef int64_t LONG64, *PLONG64;
typedef void VOID, *PVOID;

#define TRUE 1
#define FALSE 0
#define NTAPI
#define _In_
#define _In_opt_
#define _Out_opt_
#define MAXIMUM_PROCESSORS 64
#define AFFINITY_MASK(n) (1ULL << (n))
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlZeroMemory(Dst, Len) memset((Dst), 0, (Len))
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define DPRINT1(...) do { FakeWarnCount++; } while (0)

#define LA64_CPUCFG1_ARCH_MASK  0x00000003u
#define LA64_CPUCFG1_ARCH_LA64  0x00000002u
#define LA64_CPUCFG1_VALEN_SHIFT 12
#define LA64_CPUCFG1_VALEN_MASK 0xFFu
#define LA64_CPUCFG1_VALEN_48   0x2Fu
#define LA64_CPUCFG2_LLFTP      (1u << 14)

#include "errata.h"

typedef struct _KI_LA64_PROCESSOR
{
    ULONG CpuId;
    ULONG ProcessorId;
    BOOLEAN Valid;
    ULONG CpuCfg1;
    ULONG CpuCfg2;
    ULONG CpuCfg3;
    ULONG CpuCfg4;
    ULONG CpuCfg5;
    ULONG64 CounterFrequency;
    KI_LA64_IMPCTL1_RESULT ImpCtl1;
    ULONG64 Dmw[4];
} KI_LA64_PROCESSOR, *PKI_LA64_PROCESSOR;

typedef struct _LOONGARCH64_LOADER_BLOCK
{
    ULONG Reserved;
} LOONGARCH64_LOADER_BLOCK, *PLOONGARCH64_LOADER_BLOCK;

typedef struct _LOADER_PARAMETER_BLOCK
{
    union
    {
        LOONGARCH64_LOADER_BLOCK LoongArch64;
    } u;
} LOADER_PARAMETER_BLOCK, *PLOADER_PARAMETER_BLOCK;

typedef struct _KPRCB
{
    ULONG Number;
} KPRCB, *PKPRCB;

static KI_LA64_PROCESSOR KiLa64Processor;
static KI_LA64_IMPCTL1_RESULT KiLa64CpuImpCtl1[MAXIMUM_PROCESSORS];
static volatile KAFFINITY KiLa64ErrataFailedMask;

typedef struct _FAKE_CPU_STATE
{
    ULONG Prid;
    ULONG64 ImpCtl1;
    BOOLEAN ForceStickyStfill;
    ULONG ReadCount;
    ULONG WriteCount;
    ULONG64 LastWritten;
} FAKE_CPU_STATE;

static FAKE_CPU_STATE FakeCpus[8];
static ULONG CurrentFakeCpu;
static ULONG FakeWarnCount;

static LONG64 InterlockedOr64(volatile LONG64 *Target, LONG64 Value)
{
    LONG64 Old = *Target;
    *Target = Old | Value;
    return Old;
}

static ULONG KiLa64ReadCpucfg(ULONG Word)
{
    if (Word == 0)
        return FakeCpus[CurrentFakeCpu].Prid;
    if (Word == 1)
        return LA64_CPUCFG1_ARCH_LA64 | (LA64_CPUCFG1_VALEN_48 << LA64_CPUCFG1_VALEN_SHIFT);
    if (Word == 2)
        return LA64_CPUCFG2_LLFTP;
    if (Word == 4)
        return 100000000u;
    if (Word == 5)
        return (1u << 16) | 1u;
    return 0;
}

static ULONG64 KiLa64ReadDmw(ULONG Index)
{
    (void)Index;
    return 0;
}

static ULONG64 KiLa64ReadImpCtl1(PVOID Context)
{
    FAKE_CPU_STATE *Cpu = Context ? (FAKE_CPU_STATE *)Context : &FakeCpus[CurrentFakeCpu];
    Cpu->ReadCount++;
    return Cpu->ImpCtl1;
}

static VOID KiLa64WriteImpCtl1(PVOID Context, ULONG64 Value)
{
    FAKE_CPU_STATE *Cpu = Context ? (FAKE_CPU_STATE *)Context : &FakeCpus[CurrentFakeCpu];
    Cpu->WriteCount++;
    Cpu->LastWritten = Value;
    Cpu->ImpCtl1 = Cpu->ForceStickyStfill ? (Value | LA64_IMPCTL1_STFILL) : Value;
}

#define __asm__
#define __volatile__(...) do { CpuId = CurrentFakeCpu; } while (0)
#include "la64_errata_features.h"
#undef __volatile__
#undef __asm__
#include "la64_errata_mproc.h"

int main(void)
{
    LOADER_PARAMETER_BLOCK LoaderBlock;
    KI_LA64_IMPCTL1_RESULT Result;
    KPRCB Prcb;
    ULONG Cpu;

    memset(&LoaderBlock, 0, sizeof(LoaderBlock));

    for (ULONG Rev = 0; Rev < 16; Rev++)
    {
        ULONG Prid = 0x0014C010UL + Rev;
        HOST_CHECK(KiLa64IsLa464Prid(Prid) == TRUE);
        HOST_CHECK(KiLa64NeedsImpctl1StfillClear(Prid) == TRUE);
    }
    HOST_CHECK(KiLa64IsLa464Prid(0x0014D000UL) == FALSE);
    HOST_CHECK(KiLa64IsLa464Prid(0x0014D010UL) == FALSE);
    HOST_CHECK(KiLa64IsLa464Prid(0x0014C000UL) == FALSE);
    HOST_CHECK(KiLa64IsLa464Prid(0x0014C020UL) == FALSE);
    HOST_CHECK(KiLa64IsLa464Prid(0x0015C011UL) == FALSE);
    HOST_CHECK(KiLa64NeedsImpctl1StfillClear(0x0014A000UL) == FALSE);
    HOST_CHECK(KiLa64NeedsImpctl1StfillClear(0x0014B000UL) == FALSE);
    HOST_CHECK(KiLa64NeedsImpctl1StfillClear(0x0015C011UL) == FALSE);
    HOST_CHECK(KiLa64NeedsImpctl1StfillClear(0x00000000UL) == FALSE);

    HOST_CHECK(KiLa64ComputeImpctl1Value(0x0014C011UL, 0xA5A5A5A5000343C3ULL) == 0xA5A5A5A5000342C3ULL);
    HOST_CHECK(KiLa64ComputeImpctl1Value(0x0014A000UL, 0xA5A5A5A5000343C3ULL) == 0xA5A5A5A5000343C3ULL);

    memset(FakeCpus, 0, sizeof(FakeCpus));
    FakeCpus[0].Prid = 0x0014C011UL;
    FakeCpus[0].ImpCtl1 = 0x55AA55AA000342C3ULL;
    HOST_CHECK(KiLa64ApplyImpctl1StfillWorkaround(FakeCpus[0].Prid, KiLa64ReadImpCtl1, KiLa64WriteImpCtl1, &FakeCpus[0], &Result) == TRUE);
    HOST_CHECK(Result.Matched == TRUE && Result.Wrote == FALSE && Result.Verified == TRUE);
    HOST_CHECK(FakeCpus[0].WriteCount == 0 && FakeCpus[0].ReadCount == 1);

    memset(FakeCpus, 0, sizeof(FakeCpus));
    FakeWarnCount = 0;
    for (Cpu = 0; Cpu < 4; Cpu++)
    {
        FakeCpus[Cpu].Prid = 0x0014C010UL + Cpu;
        FakeCpus[Cpu].ImpCtl1 = 0x12340000000343C3ULL | ((ULONG64)Cpu << 32);
    }
    CurrentFakeCpu = 0;
    KiLa64IdentifyProcessor(&LoaderBlock);
    HOST_CHECK(KiLa64Processor.ImpCtl1.Matched == TRUE);
    HOST_CHECK(KiLa64Processor.ImpCtl1.Wrote == TRUE);
    HOST_CHECK(KiLa64Processor.ImpCtl1.Verified == TRUE);
    HOST_CHECK(KiLa64Processor.ImpCtl1.Before == 0x12340000000343C3ULL);
    HOST_CHECK(KiLa64Processor.ImpCtl1.After == 0x12340000000342C3ULL);
    HOST_CHECK(FakeCpus[0].ImpCtl1 == 0x12340000000342C3ULL);
    HOST_CHECK(KiLa64ErrataFailedMask == 0);

    for (Cpu = 1; Cpu < 4; Cpu++)
    {
        CurrentFakeCpu = Cpu;
        Prcb.Number = Cpu;
        KiLa64ApplyApProcessorErrata(&Prcb);
        HOST_CHECK(KiLa64CpuImpCtl1[Cpu].Matched == TRUE);
        HOST_CHECK(KiLa64CpuImpCtl1[Cpu].Wrote == TRUE);
        HOST_CHECK(KiLa64CpuImpCtl1[Cpu].Verified == TRUE);
        HOST_CHECK(KiLa64CpuImpCtl1[Cpu].ProcessorId == (0x0014C010UL + Cpu));
        HOST_CHECK(FakeCpus[Cpu].ImpCtl1 == ((0x12340000000342C3ULL) | ((ULONG64)Cpu << 32)));
    }
    HOST_CHECK(KiLa64ErrataFailedMask == 0);
    HOST_CHECK(FakeWarnCount == 0);

    memset(FakeCpus, 0, sizeof(FakeCpus));
    FakeCpus[0].Prid = 0x0014A000UL;
    FakeCpus[0].ImpCtl1 = 0x0000000000000100ULL;
    FakeCpus[1].Prid = 0x0014C012UL;
    FakeCpus[1].ImpCtl1 = 0x0000000000000105ULL;
    CurrentFakeCpu = 0;
    KiLa64IdentifyProcessor(&LoaderBlock);
    HOST_CHECK(FakeCpus[0].WriteCount == 0 && FakeCpus[0].ReadCount == 0);
    HOST_CHECK(KiLa64Processor.ImpCtl1.Matched == FALSE);

    CurrentFakeCpu = 1;
    Prcb.Number = 1;
    KiLa64ApplyApProcessorErrata(&Prcb);
    HOST_CHECK(FakeCpus[1].WriteCount == 1 && FakeCpus[1].ImpCtl1 == 0x0000000000000005ULL);
    HOST_CHECK(KiLa64CpuImpCtl1[1].Verified == TRUE);

    memset(FakeCpus, 0, sizeof(FakeCpus));
    FakeWarnCount = 0;
    FakeCpus[2].Prid = 0x0014C011UL;
    FakeCpus[2].ImpCtl1 = 0x000343C3ULL;
    FakeCpus[2].ForceStickyStfill = TRUE;
    CurrentFakeCpu = 2;
    Prcb.Number = 2;
    KiLa64ApplyApProcessorErrata(&Prcb);
    HOST_CHECK(KiLa64CpuImpCtl1[2].Matched == TRUE);
    HOST_CHECK(KiLa64CpuImpCtl1[2].Wrote == TRUE);
    HOST_CHECK(KiLa64CpuImpCtl1[2].Verified == FALSE);
    HOST_CHECK((KiLa64ErrataFailedMask & AFFINITY_MASK(2)) != 0);
    HOST_CHECK(FakeWarnCount == 1);

    HOST_CHECK(KiLa64ApplyImpctl1StfillWorkaround(0x0014C011UL, NULL, KiLa64WriteImpCtl1, NULL, &Result) == FALSE);
    HOST_CHECK(Result.Matched == TRUE && Result.Verified == FALSE);

    return HOST_CHECK_DONE();
}
