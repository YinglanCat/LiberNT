/*
 * PROJECT:     LiberNT LoongArch64 HAL
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF
 * PURPOSE:     Timer line (ESTAT.IS[11]) clock tick and ProfileTime sampling
 *
 * The core timer counts down TVAL at the constant timer rate and raises the TI
 * line when it reaches zero [V1-7.6.2]. In periodic mode it reloads InitVal
 * itself, so the handler does not reprogram a deadline on every tick; it only
 * clears the pending TI through TICLR.TI [V1-7.6.5], which is the only way to
 * drop the level-triggered line.
 *
 * Provenance: structural port of hal/halriscv64/clock.c; timer/CSR facts only
 * from the LoongArch Vol1 manual; no code copied.
 */

#include <ntifs.h>
#include "halp.h"

typedef struct _HALP_LA64_CLOCK
{
    ULONG64 Period;         /* ticks programmed into TCFG.InitVal */
    ULONG64 DisabledAt;     /* RDTIME.D when TCFG.En was last cleared */
    ULONG Increment;        /* 100 ns units credited per tick */
    ULONG RunTimeElapsed;   /* non-boot CPUs accumulate to one increment */
    ULONG64 ProfileElapsed;
    BOOLEAN Suspended;
    BOOLEAN OneShot;
    ULONG64 PeriodStart;
} HALP_LA64_CLOCK;

#define HALP_LA64_TCFG_MIN_COUNTDOWN 0x0000000000000600ULL
#define HALP_LA64_TCFG_MAX_COUNTDOWN 0x0000FFFFFFFFFFFCULL
#define HALP_LA64_TCFG_SYNC_TICKS    2ULL

static HALP_LA64_CLOCK HalpLa64Clocks[MAXIMUM_PROCESSORS];
static BOOLEAN HalpProfileEnabled;
ULONG HalpLa64ProfileInterval = HALP_LA64_DEFAULT_PROFILE_INTERVAL;

static
ULONG64
HalpLa64ReadTcfg(VOID)
{
    ULONG64 Value;

    __asm__ __volatile__("csrrd %0, %1"
                         : "=r"(Value)
                         : "i"(HALP_LA64_CSR_TCFG)
                         : "memory");
    return Value;
}

static
VOID
HalpLa64WriteTcfg(
    _In_ ULONG64 Value)
{
    __asm__ __volatile__("csrwr %0, %1\n\tdbar 0"
                         : "+r"(Value)
                         : "i"(HALP_LA64_CSR_TCFG)
                         : "memory");
}

static
VOID
HalpLa64WriteTiclr(
    _In_ ULONG64 Value)
{
    __asm__ __volatile__("csrwr %0, %1\n\tdbar 0"
                         : "+r"(Value)
                         : "i"(HALP_LA64_CSR_TICLR)
                         : "memory");
}

static
ULONG64
HalpLa64ClampCountdown(
    _In_ ULONG64 Ticks)
{
    if (Ticks < HALP_LA64_TCFG_MIN_COUNTDOWN)
        return HALP_LA64_TCFG_MIN_COUNTDOWN;
    if (Ticks > HALP_LA64_TCFG_MAX_COUNTDOWN)
        return HALP_LA64_TCFG_MAX_COUNTDOWN;
    return (Ticks + 3ULL) & ~(ULONG64)3;
}

static
VOID
HalpLa64WaitTimerSync(
    _In_ ULONG64 Since)
{
    ULONG Spins;

    for (Spins = 0;
         Spins < 1024 && (HalpLa64ReadTime() - Since) < HALP_LA64_TCFG_SYNC_TICKS;
         Spins++)
    {
        YieldProcessor();
    }
}

static
ULONG64
HalpLa64IncrementToTicks(
    _In_ ULONG Increment)
{
    ULONG64 Quotient = HalpLa64TimerFrequency / 10000000ULL;
    ULONG64 Remainder = HalpLa64TimerFrequency % 10000000ULL;
    ULONG64 RemTicks = ((ULONG64)Increment * Remainder + 9999999ULL) / 10000000ULL;
    ULONG64 Ticks;

    if (Increment > 0 && Quotient > (HALP_LA64_TCFG_MAX_COUNTDOWN - RemTicks) / Increment)
        return HALP_LA64_TCFG_MAX_COUNTDOWN;

    Ticks = (ULONG64)Increment * Quotient + RemTicks;
    return HalpLa64ClampCountdown(Ticks);
}

static
VOID
HalpLa64ClearTimerInterrupt(VOID)
{
    HalpLa64WriteTiclr(HALP_LA64_TICLR_CLR);
}

static
VOID
HalpLa64ProgramTimer(
    _In_ ULONG64 Period,
    _In_ BOOLEAN OneShot)
{
    ULONG64 Countdown = HalpLa64ClampCountdown(Period);
    ULONG64 Value = Countdown | HALP_LA64_TCFG_EN | (OneShot ? 0ULL : HALP_LA64_TCFG_PERIODIC);

    HalpLa64WriteTcfg(Value);
}

VOID
HalpLa64StartClock(VOID)
{
    HALP_LA64_CLOCK *Clock = &HalpLa64Clocks[KeGetCurrentProcessorNumber()];

    Clock->Increment = HalpLa64CurrentTimeIncrement;
    Clock->Period = HalpLa64IncrementToTicks(Clock->Increment);
    Clock->Suspended = FALSE;
    Clock->OneShot = FALSE;
    HalpLa64ClearTimerInterrupt();
    Clock->PeriodStart = HalpLa64ReadTime();
    HalpLa64ProgramTimer(Clock->Period, FALSE);
}

VOID
NTAPI
HalpLa64SuspendClockTick(VOID)
{
    ULONG Number = KeGetCurrentProcessorNumber();
    HALP_LA64_CLOCK *Clock = &HalpLa64Clocks[Number];
    ULONG64 Value;

    /* The boot CPU's tick is the system time source and may not stop. */
    if ((Number == 0) || Clock->Suspended || HalpProfileEnabled)
        return;
    Clock->Suspended = TRUE;
    Value = HalpLa64ReadTcfg() & ~(ULONG64)HALP_LA64_TCFG_EN;
    HalpLa64WriteTcfg(Value);
    Clock->DisabledAt = HalpLa64ReadTime();
    HalpLa64ClearTimerInterrupt();
}

static
ULONG
HalpLa64ConsumeIdleTicks(
    _Inout_ HALP_LA64_CLOCK *Clock,
    _Out_ ULONG64 *Remaining)
{
    ULONG64 Elapsed = HalpLa64ReadTime() - Clock->PeriodStart;
    ULONG64 Periods, RunTime;
    ULONG Increment = HalpLa64CurrentTimeIncrement;

    if ((LONG64)Elapsed < 0)
        Elapsed = 0;
    Periods = Elapsed / Clock->Period;
    Elapsed %= Clock->Period;
    RunTime = Clock->RunTimeElapsed + Periods * Clock->Increment;
    Clock->PeriodStart += Periods * Clock->Period;
    if (Increment != Clock->Increment && Periods)
    {
        Clock->Increment = Increment;
        Clock->Period = HalpLa64IncrementToTicks(Increment);
        Periods = Elapsed / Clock->Period;
        Elapsed %= Clock->Period;
        RunTime += Periods * Increment;
        Clock->PeriodStart += Periods * Clock->Period;
    }
    Clock->RunTimeElapsed = (ULONG)(RunTime % HALP_LA64_MAXIMUM_INCREMENT);
    *Remaining = Clock->Period - Elapsed;
    return (ULONG)min(RunTime / HALP_LA64_MAXIMUM_INCREMENT, (ULONG64)MAXULONG);
}

ULONG
NTAPI
HalpLa64QuerySuspendedClockTicks(_In_ ULONG Number)
{
    ULONG64 Remaining;

    if (Number >= MAXIMUM_PROCESSORS || !HalpLa64Clocks[Number].Suspended)
        return 0;
    return HalpLa64ConsumeIdleTicks(&HalpLa64Clocks[Number], &Remaining);
}

ULONG
NTAPI
HalpLa64ResumeClockTick(VOID)
{
    HALP_LA64_CLOCK *Clock = &HalpLa64Clocks[KeGetCurrentProcessorNumber()];
    ULONG64 Delay;
    ULONG Ticks;

    if (!Clock->Suspended)
        return 0;
    Clock->Suspended = FALSE;
    Ticks = HalpLa64ConsumeIdleTicks(Clock, &Delay);
    Delay = HalpLa64ClampCountdown(Delay);
    Clock->OneShot = Delay != Clock->Period;
    HalpLa64WaitTimerSync(Clock->DisabledAt);
    HalpLa64ClearTimerInterrupt();
    HalpLa64ProgramTimer(Delay, Clock->OneShot);
    return Ticks;
}

/* ProfileTime samples the interrupted PC on the ordinary clock tick. The
 * PMU-based sources are not advertised: profile.c reports them unsupported. */
VOID
NTAPI
HalStartProfileInterrupt(
    _In_ KPROFILE_SOURCE Source)
{
    if (Source == ProfileTime)
    {
        HalpLa64Clocks[KeGetCurrentProcessorNumber()].ProfileElapsed = 0;
        HalpProfileEnabled = TRUE;
    }
}

VOID
NTAPI
HalStopProfileInterrupt(
    _In_ KPROFILE_SOURCE Source)
{
    if (Source == ProfileTime)
        HalpProfileEnabled = FALSE;
}

ULONG_PTR
NTAPI
HalSetProfileInterval(
    _In_ ULONG_PTR Interval)
{
    KIRQL OldIrql;

    /* The periodic clock cannot sample more often than one tick. */
    Interval = max(Interval, HALP_LA64_DEFAULT_PROFILE_INTERVAL);
    Interval = min(Interval, (ULONG_PTR)MAXULONG - 99999);
    Interval = ((Interval + 99999) / HALP_LA64_DEFAULT_PROFILE_INTERVAL) *
               HALP_LA64_DEFAULT_PROFILE_INTERVAL;
    KeRaiseIrql(HIGH_LEVEL, &OldIrql);
    HalpLa64ProfileInterval = (ULONG)Interval;
    HalpLa64Clocks[KeGetCurrentProcessorNumber()].ProfileElapsed = 0;
    KeLowerIrql(OldIrql);
    return Interval;
}

/* Called by the kernel's IS[11] path at CLOCK_LEVEL with interrupts masked.
 * The TI line is level-triggered and stays asserted until TICLR.TI is written;
 * that write must happen before the kernel re-enables interrupts or the same
 * tick is delivered again. */
VOID
NTAPI
HalpLa64ClockInterrupt(
    _In_ PKTRAP_FRAME TrapFrame)
{
    ULONG Number = KeGetCurrentProcessorNumber();
    HALP_LA64_CLOCK *Clock = &HalpLa64Clocks[Number];
    ULONG Increment = Clock->Increment;

    HalpLa64ClearTimerInterrupt();

    /* A HalSetTimeIncrement change applies to the period that starts now. */
    if (Clock->OneShot || HalpLa64CurrentTimeIncrement != Increment)
    {
        Clock->Increment = HalpLa64CurrentTimeIncrement;
        Clock->Period = HalpLa64IncrementToTicks(Clock->Increment);
        Clock->OneShot = FALSE;
        Clock->PeriodStart = HalpLa64ReadTime();
        HalpLa64ProgramTimer(Clock->Period, FALSE);
    }
    else
    {
        Clock->PeriodStart += Clock->Period;
    }

    if (HalpProfileEnabled)
    {
        Clock->ProfileElapsed += Increment;
        if (Clock->ProfileElapsed >= HalpLa64ProfileInterval)
        {
            KIRQL OldIrql;

            Clock->ProfileElapsed %= HalpLa64ProfileInterval;
            KeRaiseIrql(PROFILE_LEVEL, &OldIrql);
            KeProfileInterruptWithSource(TrapFrame, ProfileTime);
            KeLowerIrql(OldIrql);
        }
    }
    if (Number == 0)
    {
        KeUpdateSystemTime(TrapFrame, Increment, TrapFrame->PreviousIrql);
    }
    else
    {
        Clock->RunTimeElapsed += Increment;
        if (Clock->RunTimeElapsed >= HALP_LA64_MAXIMUM_INCREMENT)
        {
            Clock->RunTimeElapsed -= HALP_LA64_MAXIMUM_INCREMENT;
            KeUpdateRunTime(TrapFrame, TrapFrame->PreviousIrql);
        }
    }
}
