/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Verify LoongArch64 HAL clock 64-bit TCFG writes, overflow-free conversion, and suspend/resume sync
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <hostcheck.h>

unsigned int HostChecks;
unsigned int HostCheckFailures;

typedef uint8_t BOOLEAN;
typedef uint32_t ULONG;
typedef uint64_t ULONG64;
typedef int64_t LONG64;
typedef void VOID;

#define TRUE 1
#define FALSE 0
#define NTAPI
#define _In_
#define _Inout_
#define _Out_
#define MAXULONG 0xFFFFFFFFu
#define MAXULONGLONG 0xFFFFFFFFFFFFFFFFULL
#define MAXIMUM_PROCESSORS 64
#define min(a, b) ((a) < (b) ? (a) : (b))

#define HALP_LA64_MAXIMUM_INCREMENT         156250u
#define HALP_LA64_DEFAULT_PROFILE_INTERVAL  10000u
#define HALP_LA64_TCFG_EN                   0x1ULL
#define HALP_LA64_TCFG_PERIODIC             0x2ULL
#define HALP_LA64_TICLR_CLR                 0x1ULL

#define EXPECTED_TCFG_MIN_COUNTDOWN         0x0000000000000600ULL
#define EXPECTED_TCFG_MAX_COUNTDOWN         0x0000FFFFFFFFFFFCULL
#define EXPECTED_TCFG_SYNC_TICKS            2ULL

static ULONG64 HalpLa64TimerFrequency = 100000000ULL;
static ULONG HalpLa64CurrentTimeIncrement = 156250u;
static ULONG FakeCpu = 0;
static ULONG64 FakeNow = 100000ULL;
static ULONG64 FakeTcfg = 0;
static ULONG64 LastTcfgWrite = 0;
static ULONG TcfgWriteCount = 0;
static ULONG TiclrWriteCount = 0;
static ULONG YieldCount = 0;

static ULONG KeGetCurrentProcessorNumber(void) { return FakeCpu; }
static ULONG64 HalpLa64ReadTime(void) { return FakeNow; }
static ULONG64 HalpLa64ReadTcfg(void) { return FakeTcfg; }
static VOID HalpLa64WriteTcfg(ULONG64 Value)
{
    FakeTcfg = Value;
    LastTcfgWrite = Value;
    TcfgWriteCount++;
}
static VOID HalpLa64WriteTiclr(ULONG64 Value)
{
    if (Value == HALP_LA64_TICLR_CLR)
        TiclrWriteCount++;
}
static VOID YieldProcessor(void)
{
    YieldCount++;
    FakeNow++;
}

#define __asm__
#define __volatile__(...) ((void)0)
#include "la64_clock_extracted.h"
#undef __volatile__
#undef __asm__

int main(void)
{
    ULONG Ticks;

    HalpLa64TimerFrequency = 100000000ULL;
    HOST_CHECK(HalpLa64IncrementToTicks(0) == EXPECTED_TCFG_MIN_COUNTDOWN);
    HOST_CHECK(HalpLa64IncrementToTicks(1) == EXPECTED_TCFG_MIN_COUNTDOWN);
    HOST_CHECK(HalpLa64IncrementToTicks(156250) == 1562500ULL);
    HOST_CHECK((HalpLa64IncrementToTicks(10001) & 3ULL) == 0);

    HalpLa64TimerFrequency = 0x0000100000000000ULL;
    HOST_CHECK(HalpLa64IncrementToTicks(10000000u) == 0x0000100000000000ULL);

    HalpLa64TimerFrequency = 0x0002000000000000ULL;
    HOST_CHECK(HalpLa64IncrementToTicks(10000000u) == EXPECTED_TCFG_MAX_COUNTDOWN);
    HalpLa64TimerFrequency = MAXULONGLONG;
    HOST_CHECK(HalpLa64IncrementToTicks(MAXULONG) == EXPECTED_TCFG_MAX_COUNTDOWN);

    TcfgWriteCount = 0;
    HalpLa64ProgramTimer(0x0000000200000000ULL, TRUE);
    HOST_CHECK(TcfgWriteCount == 1);
    HOST_CHECK(LastTcfgWrite == (0x0000000200000000ULL | HALP_LA64_TCFG_EN));

    HalpLa64ProgramTimer(0x0000000200000000ULL, FALSE);
    HOST_CHECK(LastTcfgWrite == (0x0000000200000000ULL | HALP_LA64_TCFG_EN | HALP_LA64_TCFG_PERIODIC));

    HalpLa64TimerFrequency = 100000000ULL;
    FakeCpu = 0;
    FakeNow = 500000ULL;
    TiclrWriteCount = 0;
    HalpLa64StartClock();
    HOST_CHECK(TiclrWriteCount == 1);
    TcfgWriteCount = 0;
    HalpLa64SuspendClockTick();
    HOST_CHECK(TcfgWriteCount == 0);
    HOST_CHECK(HalpLa64Clocks[0].Suspended == FALSE);

    FakeCpu = 1;
    FakeNow = 1000000ULL;
    TiclrWriteCount = 0;
    HalpLa64StartClock();
    HOST_CHECK(TiclrWriteCount == 1);
    HOST_CHECK(FakeTcfg == (1562500ULL | HALP_LA64_TCFG_EN | HALP_LA64_TCFG_PERIODIC));
    HalpLa64SuspendClockTick();
    HOST_CHECK(HalpLa64Clocks[1].Suspended == TRUE);
    HOST_CHECK((FakeTcfg & HALP_LA64_TCFG_EN) == 0);
    HOST_CHECK((FakeTcfg & ~3ULL) == 1562500ULL);
    HOST_CHECK(TiclrWriteCount == 2);

    YieldCount = 0;
    FakeNow = 1000000ULL + 1562500ULL - 10ULL;
    Ticks = HalpLa64ResumeClockTick();
    HOST_CHECK(Ticks == 0);
    HOST_CHECK(HalpLa64Clocks[1].OneShot == TRUE);
    HOST_CHECK((FakeTcfg & ~3ULL) == EXPECTED_TCFG_MIN_COUNTDOWN);
    HOST_CHECK((FakeTcfg & HALP_LA64_TCFG_EN) != 0);
    HOST_CHECK(TiclrWriteCount == 3);

    HalpLa64StartClock();
    HalpLa64SuspendClockTick();
    YieldCount = 0;
    Ticks = HalpLa64ResumeClockTick();
    HOST_CHECK(Ticks == 0);
    HOST_CHECK(YieldCount == EXPECTED_TCFG_SYNC_TICKS);

    HalpLa64StartClock();
    HalpLa64SuspendClockTick();
    FakeNow += 3ULL * 1562500ULL + 500000ULL;
    Ticks = HalpLa64ResumeClockTick();
    HOST_CHECK(Ticks == 3);
    HOST_CHECK(HalpLa64Clocks[1].Suspended == FALSE);

    FakeNow = MAXULONGLONG - 1ULL;
    HalpLa64StartClock();
    HalpLa64SuspendClockTick();
    YieldCount = 0;
    Ticks = HalpLa64ResumeClockTick();
    HOST_CHECK(Ticks == 0);
    HOST_CHECK(YieldCount == EXPECTED_TCFG_SYNC_TICKS);
    HOST_CHECK(FakeNow == 0ULL);

    FakeNow = MAXULONGLONG - 100000ULL;
    HalpLa64StartClock();
    HalpLa64SuspendClockTick();
    FakeNow += 2ULL * 1562500ULL + 250000ULL;
    Ticks = HalpLa64ResumeClockTick();
    HOST_CHECK(Ticks == 2);
    HOST_CHECK(HalpLa64Clocks[1].Suspended == FALSE);

    return HOST_CHECK_DONE();
}
