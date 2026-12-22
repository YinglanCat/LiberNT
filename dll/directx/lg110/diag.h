/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Temporary draw-path timing counters written to the boot log
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#pragma once

/* Diagnostic only: LG110_DIAG enables the counters; without it all macros are no-ops. */
#ifdef LG110_DIAG

#define LG_DIAG_PREPARE        0
#define LG_DIAG_PREPARE_DRAIN  1
#define LG_DIAG_PREPARE_SOURCE 2
#define LG_DIAG_PREPARE_TARGET 3
#define LG_DIAG_SUBMIT         4
#define LG_DIAG_SUBMIT_LOCK    5
#define LG_DIAG_SUBMIT_UNLOCK  6
#define LG_DIAG_SUBMIT_CMD     7
#define LG_DIAG_FINISH         8
#define LG_DIAG_FINISH_COMPLETE 9
#define LG_DIAG_FINISH_PUBLISH 10
#define LG_DIAG_FINISHCOPY     11
#define LG_DIAG_FINISHCOPY_SIGNAL 12
#define LG_DIAG_FINISHCOPY_WAIT 13
#define LG_DIAG_RESOLVE        14
#define LG_DIAG_COPYMAPPED     15
#define LG_DIAG_COUNT          16

typedef unsigned long long LG110_DIAG_U64;
LG110_DIAG_U64 Lg110DiagBegin(void);
void Lg110DiagEnd(unsigned Id, LG110_DIAG_U64 Start);

#define LG_DIAG_BEGIN() Lg110DiagBegin()
#define LG_DIAG_END(Id, Start) Lg110DiagEnd((Id), (Start))

#else

#define LG_DIAG_BEGIN() 0
#define LG_DIAG_END(Id, Start) ((void)0)

#endif
