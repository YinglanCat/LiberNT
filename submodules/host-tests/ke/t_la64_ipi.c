/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Verify LoongArch64 IPI doorbell delivery and freeze-only polling entry points
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <hostcheck.h>

unsigned int HostChecks;
unsigned int HostCheckFailures;

typedef uint8_t BOOLEAN, UCHAR, KIRQL;
typedef uint32_t ULONG;
typedef int32_t LONG, *PLONG;
typedef uint64_t ULONG64, KAFFINITY;
typedef uintptr_t ULONG_PTR;
typedef void VOID, *PVOID;

#define TRUE 1
#define FALSE 0
#define NTAPI
#define FASTCALL
#define _In_
#define _In_opt_
#define ASSERT assert
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define AFFINITY_MASK(n) (1ULL << (n))

#define PASSIVE_LEVEL 0
#define APC_LEVEL     1
#define DISPATCH_LEVEL 2
#define IPI_LEVEL     14

#define IPI_APC           1u
#define IPI_DPC           2u
#define IPI_SYNCH_REQUEST 4u

#define IPI_FROZEN_STATE_RUNNING       0u
#define IPI_FROZEN_STATE_TARGET_FREEZE 1u
#define IPI_FROZEN_STATE_FROZEN        2u

#define LA64_IRQ_IPI    12
#define LA64_IRQ_BIT(n) (1ULL << (n))
#define SMPDBG_SOURCE_UNKNOWN 0

typedef struct _KTRAP_FRAME { ULONG Dummy; } KTRAP_FRAME, *PKTRAP_FRAME;
typedef struct _KEXCEPTION_FRAME { ULONG Dummy; } KEXCEPTION_FRAME, *PKEXCEPTION_FRAME;
typedef ULONG_PTR (NTAPI *PKIPI_BROADCAST_WORKER)(ULONG_PTR Argument);

typedef struct _KPRCB
{
    ULONG Number;
    KAFFINITY SetMember;
    volatile LONG RequestSummary;
    volatile ULONG IpiFrozen;
} KPRCB, *PKPRCB;

typedef struct _KAFFINITY_EX
{
    KAFFINITY Bitmap[1];
} KAFFINITY_EX;

static KAFFINITY_EX KeActiveProcessors;
static PKPRCB KiProcessorBlock[4];
static KPRCB FakePrcbs[4];
static ULONG CurrentCpu;
static KIRQL CurrentIrql = PASSIVE_LEVEL;
static BOOLEAN FakeIrqEnabled = TRUE;
static ULONG64 FakeEstat;
static ULONG FakeIpiSendCount;
static KAFFINITY FakeLastIpiMask;
static ULONG FakeAckCount;
static BOOLEAN FakeAckResult = TRUE;
static ULONG FakeFreezeCount;
static ULONG FakeTrapFreezeCount;
static ULONG FakeApcCount;
static ULONG FakeDpcCount;
static BOOLEAN SmpDbgEnabled = FALSE;
static ULONG YieldHookCalls;
static BOOLEAN FrozeDuringArriving;
static VOID (*OnYieldHook)(VOID);

static BOOLEAN KeDisableInterrupts(VOID)
{
    BOOLEAN Prev = FakeIrqEnabled;
    FakeIrqEnabled = FALSE;
    return Prev;
}
static VOID KeRestoreInterrupts(BOOLEAN Enable) { FakeIrqEnabled = Enable; }
static VOID _disable(VOID) { FakeIrqEnabled = FALSE; }
static VOID _enable(VOID) { FakeIrqEnabled = TRUE; }
static VOID KeMemoryBarrier(VOID) {}
static PKPRCB KeGetCurrentPrcb(VOID) { return &FakePrcbs[CurrentCpu]; }
static KIRQL KeGetCurrentIrql(VOID) { return CurrentIrql; }
static KIRQL KfRaiseIrql(KIRQL NewIrql) { KIRQL Old = CurrentIrql; CurrentIrql = NewIrql; return Old; }
static VOID KfLowerIrql(KIRQL NewIrql) { CurrentIrql = NewIrql; }
static ULONG64 KiLa64ReadEstat(VOID) { return FakeEstat; }

static BOOLEAN BitScanForwardAffinity(ULONG *Index, KAFFINITY Mask)
{
    if (!Mask)
        return FALSE;
    *Index = (ULONG)__builtin_ctzll(Mask);
    return TRUE;
}

static LONG ReadNoFence(const volatile LONG *Ptr) { return *Ptr; }
static LONG ReadAcquire(const volatile LONG *Ptr) { return *Ptr; }
static LONG InterlockedOr(volatile LONG *Target, LONG Value)
{
    LONG Old = *Target;
    *Target = Old | Value;
    return Old;
}
static LONG InterlockedExchange(volatile LONG *Target, LONG Value)
{
    LONG Old = *Target;
    *Target = Value;
    return Old;
}
static LONG InterlockedCompareExchange(volatile LONG *Target, LONG Exchange, LONG Comparand)
{
    LONG Old = *Target;
    if (Old == Comparand)
        *Target = Exchange;
    return Old;
}
static LONG InterlockedDecrement(volatile LONG *Target) { return --(*Target); }

static VOID HalpLa64IpiSend(KAFFINITY Targets)
{
    FakeIpiSendCount++;
    FakeLastIpiMask = Targets;
}

static BOOLEAN HalpLa64IpiAcknowledge(VOID)
{
    FakeAckCount++;
    FakeEstat &= ~LA64_IRQ_BIT(LA64_IRQ_IPI);
    return FakeAckResult;
}

static VOID KiFreezeIfRequested(VOID)
{
    if (FakePrcbs[CurrentCpu].IpiFrozen == IPI_FROZEN_STATE_TARGET_FREEZE)
    {
        FakeFreezeCount++;
        FakePrcbs[CurrentCpu].IpiFrozen = IPI_FROZEN_STATE_FROZEN;
    }
}

static VOID KiProcessorFreezeHandler(PKTRAP_FRAME TrapFrame, PKEXCEPTION_FRAME ExceptionFrame)
{
    (void)TrapFrame;
    (void)ExceptionFrame;
    FakeTrapFreezeCount++;
    FakePrcbs[CurrentCpu].IpiFrozen = IPI_FROZEN_STATE_FROZEN;
}

static VOID HalRequestSoftwareInterrupt(KIRQL Irql)
{
    if (Irql == APC_LEVEL)
        FakeApcCount++;
    else if (Irql == DISPATCH_LEVEL)
        FakeDpcCount++;
}

static VOID KiSetDpcInterruptRequested(PKPRCB Prcb) { (void)Prcb; }
static VOID SmpDbgIpi(ULONG Cpu) { (void)Cpu; }
static VOID SmpDbgRemoteDpc(ULONG Cpu, ULONG Src) { (void)Cpu; (void)Src; }
static VOID SmpDbgGenericCallIpi(ULONG Cpu) { (void)Cpu; }

static VOID YieldProcessor(VOID)
{
    YieldHookCalls++;
    if (OnYieldHook)
        OnYieldHook();
}

#include "la64_ipi_extracted.h"

static VOID RunExtractedIdlePoll(PKPRCB Prcb)
{
#include "la64_ipi_idle_poll.h"
        }
}

static VOID ResetState(VOID)
{
    memset(FakePrcbs, 0, sizeof(FakePrcbs));
    memset(&KiLa64GenericCall, 0, sizeof(KiLa64GenericCall));
    KeActiveProcessors.Bitmap[0] = 0xFULL;
    for (ULONG i = 0; i < 4; i++)
    {
        FakePrcbs[i].Number = i;
        FakePrcbs[i].SetMember = AFFINITY_MASK(i);
        KiProcessorBlock[i] = &FakePrcbs[i];
    }
    CurrentCpu = 0;
    CurrentIrql = PASSIVE_LEVEL;
    FakeIrqEnabled = TRUE;
    FakeEstat = 0;
    FakeIpiSendCount = 0;
    FakeLastIpiMask = 0;
    FakeAckCount = 0;
    FakeAckResult = TRUE;
    FakeFreezeCount = 0;
    FakeTrapFreezeCount = 0;
    FakeApcCount = 0;
    FakeDpcCount = 0;
    YieldHookCalls = 0;
    FrozeDuringArriving = FALSE;
    OnYieldHook = NULL;
}

static ULONG_PTR DummyWorker(ULONG_PTR Arg) { return Arg + 1; }

static VOID ReleaseBusyOnYield(VOID)
{
    if (YieldHookCalls == 2)
        KiLa64GenericCall.Busy = 0;
}

static VOID CompleteArrivingOnYield(VOID)
{
    if (YieldHookCalls == 1)
    {
        FakePrcbs[0].IpiFrozen = IPI_FROZEN_STATE_TARGET_FREEZE;
    }
    else if (YieldHookCalls == 2)
    {
        if (FakePrcbs[0].IpiFrozen == IPI_FROZEN_STATE_FROZEN)
            FrozeDuringArriving = TRUE;
    }
    else if (YieldHookCalls == 3)
    {
        KiLa64GenericCall.Arriving = 0;
    }
    else if (KiLa64GenericCall.Release != 0)
    {
        KiLa64GenericCall.Remaining = 0;
    }
}

int main(void)
{
    ResetState();
    FakePrcbs[1].RequestSummary = IPI_DPC;
    KiIpiSend(AFFINITY_MASK(1) | AFFINITY_MASK(2), IPI_SYNCH_REQUEST);
    HOST_CHECK(FakeIpiSendCount == 1);
    HOST_CHECK(FakeLastIpiMask == (AFFINITY_MASK(1) | AFFINITY_MASK(2)));
    HOST_CHECK(FakePrcbs[1].RequestSummary == (LONG)(IPI_DPC | IPI_SYNCH_REQUEST));
    HOST_CHECK(FakePrcbs[2].RequestSummary == (LONG)IPI_SYNCH_REQUEST);

    ResetState();
    CurrentCpu = 1;
    CurrentIrql = IPI_LEVEL;
    FakePrcbs[1].RequestSummary = IPI_APC | IPI_DPC;
    FakeEstat = 0;
    KiIpiProcessRequests();
    HOST_CHECK(FakeAckCount == 0);
    HOST_CHECK(FakePrcbs[1].RequestSummary == 0);
    HOST_CHECK(FakeApcCount == 1 && FakeDpcCount == 1);

    ResetState();
    CurrentCpu = 1;
    CurrentIrql = IPI_LEVEL;
    FakePrcbs[1].RequestSummary = IPI_DPC;
    FakeEstat = LA64_IRQ_BIT(LA64_IRQ_IPI);
    KiIpiProcessRequests();
    HOST_CHECK(FakeAckCount == 1);
    HOST_CHECK((FakeEstat & LA64_IRQ_BIT(LA64_IRQ_IPI)) == 0);
    HOST_CHECK(FakeDpcCount == 1);

    ResetState();
    CurrentCpu = 1;
    CurrentIrql = IPI_LEVEL;
    FakePrcbs[1].IpiFrozen = IPI_FROZEN_STATE_TARGET_FREEZE;
    {
        KTRAP_FRAME Tf = {0};
        KEXCEPTION_FRAME Ef = {0};
        KiIpiServiceRoutine(&Tf, &Ef);
        HOST_CHECK(FakeTrapFreezeCount == 1 && FakeFreezeCount == 0);
        HOST_CHECK(FakePrcbs[1].IpiFrozen == IPI_FROZEN_STATE_FROZEN);
    }

    ResetState();
    CurrentCpu = 2;
    CurrentIrql = DISPATCH_LEVEL;
    FakePrcbs[2].RequestSummary = 0;
    FakePrcbs[2].IpiFrozen = IPI_FROZEN_STATE_TARGET_FREEZE;
    RunExtractedIdlePoll(&FakePrcbs[2]);
    HOST_CHECK(FakeIrqEnabled == FALSE);
    HOST_CHECK(FakeFreezeCount == 1);
    HOST_CHECK(FakePrcbs[2].IpiFrozen == IPI_FROZEN_STATE_FROZEN);

    ResetState();
    CurrentCpu = 0;
    FakeIrqEnabled = FALSE;
    KiLa64GenericCall.Busy = 1;
    FakePrcbs[0].RequestSummary = 0;
    FakePrcbs[0].IpiFrozen = IPI_FROZEN_STATE_TARGET_FREEZE;
    OnYieldHook = ReleaseBusyOnYield;
    HOST_CHECK(KiLa64IpiCall(DummyWorker, 41, 0, TRUE) == 42);
    HOST_CHECK(FakeFreezeCount == 1);
    HOST_CHECK(FakePrcbs[0].IpiFrozen == IPI_FROZEN_STATE_FROZEN);

    ResetState();
    CurrentCpu = 0;
    FakeIrqEnabled = FALSE;
    OnYieldHook = CompleteArrivingOnYield;
    HOST_CHECK(KiLa64IpiCall(DummyWorker, 99, AFFINITY_MASK(1), TRUE) == 100);
    HOST_CHECK(FakeLastIpiMask == AFFINITY_MASK(1));
    HOST_CHECK(FrozeDuringArriving == TRUE);
    HOST_CHECK(FakeFreezeCount == 1);
    HOST_CHECK(FakePrcbs[0].IpiFrozen == IPI_FROZEN_STATE_FROZEN);

    return HOST_CHECK_DONE();
}
