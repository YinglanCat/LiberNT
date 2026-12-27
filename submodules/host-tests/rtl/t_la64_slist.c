/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Verify LoongArch64 SLIST_HEADER zero-init, corrupt-header rejection, and read-only queries
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define _GNU_SOURCE
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#ifndef TEST_KERNEL_CONTEXT
#include <pthread.h>
#include <sched.h>
#include <time.h>
#endif
#include <hostcheck.h>

unsigned int HostChecks;
unsigned int HostCheckFailures;

typedef uint8_t BOOLEAN, *PBOOLEAN;
typedef uint16_t USHORT, WORD;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef void VOID;

#define TRUE 1
#define FALSE 0
#define NTAPI
#define FASTCALL
#define DECLSPEC_NORETURN __attribute__((noreturn))
#define _In_
#define _Inout_
#define _Out_
#define __drv_aliasesMem
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define C_ASSERT(e) _Static_assert((e), #e)
#define FIELD_OFFSET(Type, Field) ((ULONG)offsetof(Type, Field))

#define FAST_FAIL_CORRUPT_LIST_ENTRY 3u
#define FAST_FAIL_INVALID_ARG        5u

typedef struct __attribute__((aligned(16))) _SLIST_ENTRY
{
    struct _SLIST_ENTRY *Next;
} SLIST_ENTRY, *PSLIST_ENTRY;

typedef union __attribute__((aligned(16))) _SLIST_HEADER
{
    struct
    {
        ULONGLONG Alignment;
        ULONGLONG Region;
    };
    struct
    {
        ULONGLONG Depth : 16;
        ULONGLONG Sequence : 48;
        ULONGLONG HeaderType : 1;
        ULONGLONG Init : 1;
        ULONGLONG Reserved : 2;
        ULONGLONG NextEntry : 60;
    } Header16;
} SLIST_HEADER, *PSLIST_HEADER;

static __thread sigjmp_buf FastFailEnv;
static __thread int FastFailArmed;
static __thread ULONG LastFastFailCode;

static DECLSPEC_NORETURN VOID __fastfail(ULONG Code)
{
    LastFastFailCode = Code;
    if (FastFailArmed)
        siglongjmp(FastFailEnv, 1);
    _exit(120 + (int)Code);
}

static VOID YieldProcessor(VOID)
{
    __asm__ __volatile__("" ::: "memory");
}

#ifdef RTL_KERNEL_CONTEXT
static BOOLEAN FakeIrqEnabled = TRUE;
static ULONG DisableIrqCount = 0;
static ULONG RestoreIrqCount = 0;

static BOOLEAN KeDisableInterrupts(VOID)
{
    BOOLEAN Prev = FakeIrqEnabled;
    FakeIrqEnabled = FALSE;
    DisableIrqCount++;
    return Prev;
}

static VOID KeRestoreInterrupts(BOOLEAN Enable)
{
    FakeIrqEnabled = Enable;
    RestoreIrqCount++;
}
#endif

static const volatile void *ObservedAlignment;
static int AlignmentOrder;

#define __atomic_store_n(Address, Value, Order) \
    do { \
        if ((Address) == ObservedAlignment) \
            AlignmentOrder = (Order); \
        __atomic_store_n(Address, Value, Order); \
    } while (0)
#include "la64_slist_extracted.h"
#undef __atomic_store_n

static sigjmp_buf SegvEnv;
static volatile sig_atomic_t SegvArmed;

static void SegvHandler(int Sig)
{
    (void)Sig;
    if (SegvArmed)
        siglongjmp(SegvEnv, 1);
    _exit(139);
}

#define EXPECT_FASTFAIL(Expr, ExpectedCode) \
    do { \
        ULONG _Caught = 0; \
        LastFastFailCode = 0; \
        FastFailArmed = 1; \
        if (sigsetjmp(FastFailEnv, 1) == 0) { \
            (void)(Expr); \
        } else { \
            _Caught = 1; \
        } \
        FastFailArmed = 0; \
        HOST_CHECK(_Caught == 1 && LastFastFailCode == (ExpectedCode)); \
    } while (0)

#ifndef TEST_KERNEL_CONTEXT
typedef struct _STRESS_CTX
{
    PSLIST_HEADER Head;
    PSLIST_ENTRY Items;
    ULONG Count;
} STRESS_CTX;

static void *StressWorker(void *Arg)
{
    STRESS_CTX *Ctx = (STRESS_CTX *)Arg;
    for (ULONG i = 0; i < Ctx->Count; i++)
    {
        RtlInterlockedPushEntrySList(Ctx->Head, &Ctx->Items[i]);
        (void)RtlFirstEntrySList(Ctx->Head);
        (void)RtlQueryDepthSList(Ctx->Head);
    }
    return NULL;
}

typedef struct _ZERO_RACE_CTX
{
    SLIST_HEADER *Heads;
    SLIST_ENTRY *Items;
    ULONG Count;
    volatile ULONG Stage;
    volatile ULONG PushStart;
    volatile ULONG EmptyAck[2];
    volatile ULONG PushAck[2];
    volatile int Abort;
    ULONG EmptyObserved[2];
    ULONG PopulatedObserved[2];
    ULONG BadReads;
    ULONG TimedOut;
} ZERO_RACE_CTX;

typedef struct _ZERO_READER_ARG
{
    ZERO_RACE_CTX *Ctx;
    int ReaderId;
} ZERO_READER_ARG;

static uint64_t MonotonicNs(void)
{
    struct timespec Ts;
    if (clock_gettime(CLOCK_MONOTONIC, &Ts) != 0)
        return 0;
    return (uint64_t)Ts.tv_sec * 1000000000ULL + (uint64_t)Ts.tv_nsec;
}

static int WaitForUlongGe(const volatile ULONG *Target, ULONG Want, const volatile int *Abort, uint64_t LimitNs)
{
    uint64_t Start = MonotonicNs();
    while (__atomic_load_n(Target, __ATOMIC_ACQUIRE) < Want)
    {
        if (__atomic_load_n(Abort, __ATOMIC_ACQUIRE))
            return -1;
        if (MonotonicNs() - Start > LimitNs)
            return 0;
        sched_yield();
    }
    return 1;
}

static void *ZeroHeadReaderWorker(void *Arg)
{
    ZERO_READER_ARG *Reader = (ZERO_READER_ARG *)Arg;
    ZERO_RACE_CTX *Ctx = Reader->Ctx;
    int Id = Reader->ReaderId;
    const uint64_t LimitNs = 5000000000ULL;

    FastFailArmed = 1;
    if (sigsetjmp(FastFailEnv, 1) != 0)
    {
        FastFailArmed = 0;
        __atomic_fetch_add(&Ctx->BadReads, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&Ctx->Abort, 1, __ATOMIC_RELEASE);
        return NULL;
    }

    for (ULONG i = 0; i < Ctx->Count; i++)
    {
        ULONG TargetStage = i + 1;
        int Ready = WaitForUlongGe(&Ctx->Stage, TargetStage, &Ctx->Abort, LimitNs);
        if (Ready <= 0)
        {
            if (Ready == 0)
                __atomic_fetch_add(&Ctx->TimedOut, 1, __ATOMIC_RELAXED);
            __atomic_store_n(&Ctx->Abort, 1, __ATOMIC_RELEASE);
            break;
        }

        PSLIST_ENTRY First = RtlFirstEntrySList(&Ctx->Heads[i]);
        WORD Depth = RtlQueryDepthSList(&Ctx->Heads[i]);
        if (First != NULL || Depth != 0)
        {
            __atomic_fetch_add(&Ctx->BadReads, 1, __ATOMIC_RELAXED);
            __atomic_store_n(&Ctx->Abort, 1, __ATOMIC_RELEASE);
            break;
        }
        Ctx->EmptyObserved[Id]++;
        __atomic_store_n(&Ctx->EmptyAck[Id], TargetStage, __ATOMIC_RELEASE);

        uint64_t PushDeadlineStart = MonotonicNs();
        int SawPopulated = 0;
        while (!__atomic_load_n(&Ctx->Abort, __ATOMIC_ACQUIRE))
        {
            First = RtlFirstEntrySList(&Ctx->Heads[i]);
            Depth = RtlQueryDepthSList(&Ctx->Heads[i]);
            if ((First != NULL && First != &Ctx->Items[i]) || Depth > 1)
            {
                __atomic_fetch_add(&Ctx->BadReads, 1, __ATOMIC_RELAXED);
                __atomic_store_n(&Ctx->Abort, 1, __ATOMIC_RELEASE);
                break;
            }
            if (First == &Ctx->Items[i] && Depth == 1 &&
                __atomic_load_n(&Ctx->PushStart, __ATOMIC_ACQUIRE) >= TargetStage)
            {
                SawPopulated = 1;
                break;
            }
            if (MonotonicNs() - PushDeadlineStart > LimitNs)
            {
                __atomic_fetch_add(&Ctx->TimedOut, 1, __ATOMIC_RELAXED);
                __atomic_store_n(&Ctx->Abort, 1, __ATOMIC_RELEASE);
                break;
            }
            sched_yield();
        }
        if (!SawPopulated)
            break;

        Ctx->PopulatedObserved[Id]++;
        __atomic_store_n(&Ctx->PushAck[Id], TargetStage, __ATOMIC_RELEASE);
    }

    FastFailArmed = 0;
    return NULL;
}
#endif

int main(void)
{
    SLIST_HEADER Head;
    SLIST_ENTRY Items[4];
    PSLIST_ENTRY Popped;

    memset(Items, 0, sizeof(Items));

    memset(&Head, 0, sizeof(Head));
    {
        ULONG Caught = 0;
        FastFailArmed = 1;
        if (sigsetjmp(FastFailEnv, 1) == 0)
        {
            HOST_CHECK(RtlFirstEntrySList(&Head) == NULL);
            HOST_CHECK(RtlQueryDepthSList(&Head) == 0);
            HOST_CHECK(RtlInterlockedPopEntrySList(&Head) == NULL);
            HOST_CHECK(RtlInterlockedFlushSList(&Head) == NULL);
            ObservedAlignment = &Head.Alignment;
            HOST_CHECK(RtlInterlockedPushEntrySList(&Head, &Items[0]) == NULL);
            ObservedAlignment = NULL;
            HOST_CHECK(AlignmentOrder == __ATOMIC_RELEASE || AlignmentOrder == __ATOMIC_SEQ_CST);
            HOST_CHECK(RtlFirstEntrySList(&Head) == &Items[0]);
            HOST_CHECK(RtlQueryDepthSList(&Head) == 1);
            Popped = RtlInterlockedPopEntrySList(&Head);
            HOST_CHECK(Popped == &Items[0]);
            HOST_CHECK(RtlQueryDepthSList(&Head) == 0);
        }
        else
        {
            Caught = 1;
        }
        FastFailArmed = 0;
        HOST_CHECK(Caught == 0);
    }

    memset(&Head, 0, sizeof(Head));
    Head.Region = (ULONGLONG)(ULONG_PTR)&Items[0];
    EXPECT_FASTFAIL(RtlFirstEntrySList(&Head), FAST_FAIL_CORRUPT_LIST_ENTRY);
    EXPECT_FASTFAIL(RtlQueryDepthSList(&Head), FAST_FAIL_CORRUPT_LIST_ENTRY);
    EXPECT_FASTFAIL(RtlInterlockedPopEntrySList(&Head), FAST_FAIL_CORRUPT_LIST_ENTRY);

    memset(&Head, 0, sizeof(Head));
    Head.Region = 0x2ULL;
    EXPECT_FASTFAIL(RtlFirstEntrySList(&Head), FAST_FAIL_CORRUPT_LIST_ENTRY);
    EXPECT_FASTFAIL(RtlQueryDepthSList(&Head), FAST_FAIL_CORRUPT_LIST_ENTRY);
    EXPECT_FASTFAIL(RtlInterlockedPushEntrySList(&Head, &Items[0]), FAST_FAIL_CORRUPT_LIST_ENTRY);

    memset(&Head, 0, sizeof(Head));
    Head.Region = LA64_SLIST_HEADER_TYPE | LA64_SLIST_RESERVED;
    EXPECT_FASTFAIL(RtlFirstEntrySList(&Head), FAST_FAIL_CORRUPT_LIST_ENTRY);
    EXPECT_FASTFAIL(RtlQueryDepthSList(&Head), FAST_FAIL_CORRUPT_LIST_ENTRY);
    EXPECT_FASTFAIL(RtlInterlockedPopEntrySList(&Head), FAST_FAIL_CORRUPT_LIST_ENTRY);

    memset(&Head, 0, sizeof(Head));
    Head.Alignment = 1ULL;
    EXPECT_FASTFAIL(RtlFirstEntrySList(&Head), FAST_FAIL_CORRUPT_LIST_ENTRY);
    EXPECT_FASTFAIL(RtlQueryDepthSList(&Head), FAST_FAIL_CORRUPT_LIST_ENTRY);
    EXPECT_FASTFAIL(RtlInterlockedPopEntrySList(&Head), FAST_FAIL_CORRUPT_LIST_ENTRY);

#ifdef RTL_KERNEL_CONTEXT
    HOST_CHECK(FakeIrqEnabled == TRUE);
    RtlInitializeSListHead(&Head);
    DisableIrqCount = 0;
    RestoreIrqCount = 0;
    RtlInterlockedPushEntrySList(&Head, &Items[0]);
    HOST_CHECK(DisableIrqCount == 1 && RestoreIrqCount == 1 && FakeIrqEnabled == TRUE);
#endif

    {
        size_t PgSize = (size_t)sysconf(_SC_PAGESIZE);
        void *Mem = mmap(NULL, PgSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        PSLIST_HEADER RoHead = (PSLIST_HEADER)Mem;
        struct sigaction Sa, OldSa;
        volatile int Faulted = 0;
        volatile PSLIST_ENTRY First = NULL;
        volatile WORD Depth = 0;

        HOST_CHECK(Mem != MAP_FAILED);
        if (Mem != MAP_FAILED)
        {
            RtlInitializeSListHead(RoHead);
            RtlInterlockedPushEntrySList(RoHead, &Items[1]);
            RtlInterlockedPushEntrySList(RoHead, &Items[2]);
            HOST_CHECK(mprotect(Mem, PgSize, PROT_READ) == 0);

            memset(&Sa, 0, sizeof(Sa));
            Sa.sa_handler = SegvHandler;
            sigaction(SIGSEGV, &Sa, &OldSa);

            SegvArmed = 1;
            if (sigsetjmp(SegvEnv, 1) == 0)
            {
                First = RtlFirstEntrySList(RoHead);
                Depth = RtlQueryDepthSList(RoHead);
            }
            else
            {
                Faulted = 1;
            }
            SegvArmed = 0;
            sigaction(SIGSEGV, &OldSa, NULL);

            HOST_CHECK(Faulted == 0);
            HOST_CHECK(First == &Items[2]);
            HOST_CHECK(Depth == 2);
            munmap(Mem, PgSize);
        }
    }

#ifndef TEST_KERNEL_CONTEXT
    {
        SLIST_HEADER ConcHead;
        static SLIST_ENTRY Pool[4][256];
        pthread_t Threads[4];
        STRESS_CTX Ctx[4];
        ULONG Total = 0;

        memset(&ConcHead, 0, sizeof(ConcHead));
        memset(Pool, 0, sizeof(Pool));
        for (int t = 0; t < 4; t++)
        {
            Ctx[t].Head = &ConcHead;
            Ctx[t].Items = Pool[t];
            Ctx[t].Count = 256;
            if (pthread_create(&Threads[t], NULL, StressWorker, &Ctx[t]) != 0)
            {
                HOST_CHECK(0);
                while (t > 0)
                    pthread_join(Threads[--t], NULL);
                return HOST_CHECK_DONE();
            }
        }
        for (int t = 0; t < 4; t++)
            HOST_CHECK(pthread_join(Threads[t], NULL) == 0);

        HOST_CHECK(RtlQueryDepthSList(&ConcHead) == 1024);
        while (RtlInterlockedPopEntrySList(&ConcHead) != NULL)
            Total++;
        HOST_CHECK(Total == 1024);
        HOST_CHECK(RtlFirstEntrySList(&ConcHead) == NULL);
        HOST_CHECK(RtlQueryDepthSList(&ConcHead) == 0);
    }

    {
        static SLIST_HEADER ZeroHeads[128];
        static SLIST_ENTRY ZeroItems[128];
        ZERO_RACE_CTX RaceCtx;
        ZERO_READER_ARG ReaderArgs[2];
        pthread_t Readers[2];
        const uint64_t LimitNs = 5000000000ULL;
        int Created = 0;

        memset(ZeroHeads, 0, sizeof(ZeroHeads));
        memset(ZeroItems, 0, sizeof(ZeroItems));
        memset(&RaceCtx, 0, sizeof(RaceCtx));
        RaceCtx.Heads = ZeroHeads;
        RaceCtx.Items = ZeroItems;
        RaceCtx.Count = 128;

        for (int r = 0; r < 2; r++)
        {
            ReaderArgs[r].Ctx = &RaceCtx;
            ReaderArgs[r].ReaderId = r;
            if (pthread_create(&Readers[r], NULL, ZeroHeadReaderWorker, &ReaderArgs[r]) != 0)
            {
                HOST_CHECK(0);
                __atomic_store_n(&RaceCtx.Abort, 1, __ATOMIC_RELEASE);
                while (Created > 0)
                    pthread_join(Readers[--Created], NULL);
                return HOST_CHECK_DONE();
            }
            Created++;
        }

        for (ULONG i = 0; i < 128; i++)
        {
            ULONG TargetStage = i + 1;
            __atomic_store_n(&RaceCtx.Stage, TargetStage, __ATOMIC_RELEASE);
            int E0 = WaitForUlongGe(&RaceCtx.EmptyAck[0], TargetStage, &RaceCtx.Abort, LimitNs);
            int E1 = (E0 > 0) ? WaitForUlongGe(&RaceCtx.EmptyAck[1], TargetStage, &RaceCtx.Abort, LimitNs) : E0;
            if (E0 <= 0 || E1 <= 0)
            {
                if (E0 == 0 || E1 == 0)
                    __atomic_fetch_add(&RaceCtx.TimedOut, 1, __ATOMIC_RELAXED);
                __atomic_store_n(&RaceCtx.Abort, 1, __ATOMIC_RELEASE);
                break;
            }

            __atomic_store_n(&RaceCtx.PushStart, TargetStage, __ATOMIC_RELEASE);
            HOST_CHECK(RtlInterlockedPushEntrySList(&ZeroHeads[i], &ZeroItems[i]) == NULL);

            int P0 = WaitForUlongGe(&RaceCtx.PushAck[0], TargetStage, &RaceCtx.Abort, LimitNs);
            int P1 = (P0 > 0) ? WaitForUlongGe(&RaceCtx.PushAck[1], TargetStage, &RaceCtx.Abort, LimitNs) : P0;
            if (P0 <= 0 || P1 <= 0)
            {
                if (P0 == 0 || P1 == 0)
                    __atomic_fetch_add(&RaceCtx.TimedOut, 1, __ATOMIC_RELAXED);
                __atomic_store_n(&RaceCtx.Abort, 1, __ATOMIC_RELEASE);
                break;
            }
        }

        __atomic_store_n(&RaceCtx.Abort, 1, __ATOMIC_RELEASE);
        for (int r = 0; r < 2; r++)
            HOST_CHECK(pthread_join(Readers[r], NULL) == 0);
        HOST_CHECK(RaceCtx.TimedOut == 0);
        HOST_CHECK(RaceCtx.BadReads == 0);
        HOST_CHECK(RaceCtx.EmptyObserved[0] == 128 && RaceCtx.EmptyObserved[1] == 128);
        HOST_CHECK(RaceCtx.PopulatedObserved[0] == 128 && RaceCtx.PopulatedObserved[1] == 128);
    }
#endif

    return HOST_CHECK_DONE();
}
