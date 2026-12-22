/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Temporary draw-path timing counters written to the boot log
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "diag.h"

#ifdef LG110_DIAG

#include <windows.h>

#define LG110_DIAG_TAG "LG110DIAG"
#define LG110_DIAG_REPORT_EVERY 64u

ULONG __cdecl DbgPrintEx(ULONG ComponentId, ULONG Level, PCSTR Format, ...);

typedef struct _LG110_DIAG_COUNTER
{
    const char *Name;
    ULONG Count, Reported;
    ULONGLONG WindowTotalUs, WindowMaxUs, TotalUs, MaxUs;
} LG110_DIAG_COUNTER;

static LG110_DIAG_COUNTER Lg110DiagCounters[LG_DIAG_COUNT] =
{
    {"prepare"}, {"prepare.drain"}, {"prepare.source"}, {"prepare.target"},
    {"submit"}, {"submit.lock"}, {"submit.unlock"}, {"submit.cmd"},
    {"finish"}, {"finish.complete"}, {"finish.publish"}, {"finishcopy"},
    {"finishcopy.signal"}, {"finishcopy.wait"}, {"resolve"}, {"copymapped"},
};

static LARGE_INTEGER Lg110DiagFrequency;

LG110_DIAG_U64
Lg110DiagBegin(void)
{
    LARGE_INTEGER Counter;

    if (!Lg110DiagFrequency.QuadPart)
        QueryPerformanceFrequency(&Lg110DiagFrequency);
    QueryPerformanceCounter(&Counter);
    return (LG110_DIAG_U64)Counter.QuadPart;
}

void
Lg110DiagEnd(unsigned Id, LG110_DIAG_U64 Start)
{
    LG110_DIAG_COUNTER *C;
    LARGE_INTEGER Counter;
    ULONGLONG Us;

    if (Id >= LG_DIAG_COUNT)
        return;
    if (!Lg110DiagFrequency.QuadPart)
        QueryPerformanceFrequency(&Lg110DiagFrequency);
    QueryPerformanceCounter(&Counter);
    if ((LG110_DIAG_U64)Counter.QuadPart <= Start || !Lg110DiagFrequency.QuadPart)
        return;
    Us = ((LG110_DIAG_U64)Counter.QuadPart - Start) * 1000000ull / (LG110_DIAG_U64)Lg110DiagFrequency.QuadPart;
    C = &Lg110DiagCounters[Id];
    ++C->Count;
    C->TotalUs += Us;
    C->WindowTotalUs += Us;
    if (C->WindowMaxUs < Us)
        C->WindowMaxUs = Us;
    if (C->TotalUs > C->MaxUs)
        C->MaxUs = C->TotalUs;
    if (C->Count - C->Reported >= LG110_DIAG_REPORT_EVERY)
    {
        ULONG Delta = C->Count - C->Reported;
        DbgPrintEx(0, 0, "%s %s n=%lu avg=%llu us max=%llu us\n", LG110_DIAG_TAG, C->Name, Delta,
                   C->WindowTotalUs / Delta, C->WindowMaxUs);
        C->Reported = C->Count;
        C->WindowTotalUs = 0;
        C->WindowMaxUs = 0;
    }
}

#endif
