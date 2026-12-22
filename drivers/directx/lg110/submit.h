/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Virtual COPY execution and WDDM fence notification contracts
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "context.h"
#include <dispmprt.h>

typedef struct _LG110_COPY_RESULT
{
    ULONG Sequence;
    ULONG FlushFence;
    ULONG FinalFence;
    BOOLEAN Graphics;
} LG110_COPY_RESULT;

/* Only a pre-publication rejection may return STATUS_INVALID_PARAMETER with an empty result. */
_IRQL_requires_(PASSIVE_LEVEL)
typedef NTSTATUS (*LG110_EXECUTE_SUBMISSION)(
    _In_opt_ PVOID Context,
    _In_ const LG110_COPY_SUBMISSION *Submission,
    _Out_ LG110_COPY_RESULT *Result);

_IRQL_requires_(PASSIVE_LEVEL)
typedef VOID (*LG110_RETIRE_COPY)(
    _In_opt_ PVOID Context,
    _In_ const LG110_COPY_SUBMISSION *Submission,
    _In_ NTSTATUS Status);

typedef enum _LG110_SUBMIT_PHASE
{
    Lg110SubmitStopped,
    Lg110SubmitReady,
    Lg110SubmitExecuting,
    Lg110SubmitNotifyPending,
    Lg110SubmitNeedsReset
} LG110_SUBMIT_PHASE;

typedef struct _LG110_SUBMIT_STATE
{
    LG110_CONTEXT_STATE *ContextState;
    HANDLE DeviceHandle;
    PKINTERRUPT ParentInterrupt;
    ULONG MessageNumber;
    DXGKCB_SYNCHRONIZE_EXECUTION Synchronize;
    DXGKCB_NOTIFY_INTERRUPT NotifyInterrupt;
    DXGKCB_QUEUE_DPC QueueDpc;
    DXGKCB_NOTIFY_DPC NotifyDpc;
    PVOID Context;
    LG110_EXECUTE_SUBMISSION Execute;
    LG110_RETIRE_COPY Retire;
    volatile LONG Phase;
    volatile LONG CompletedFence;
    volatile LONG DpcPending;
    volatile LONG DpcActive;
    ULONG LastSequence;
    ULONG LastGraphicsSequence;
    NTSTATUS Failure;
    LG110_COPY_SUBMISSION Submission;
} LG110_SUBMIT_STATE;

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110InitializeSubmitState(
    _Out_ LG110_SUBMIT_STATE *State,
    _Inout_ LG110_CONTEXT_STATE *ContextState,
    _In_ const DXGKRNL_INTERFACE *Dxgk,
    _In_ ULONG MessageNumber,
    _In_opt_ PVOID Context,
    _In_ LG110_EXECUTE_SUBMISSION Execute,
    _In_opt_ LG110_RETIRE_COPY Retire);

DXGKDDI_SUBMITCOMMANDVIRTUAL Lg110SubmitCommandVirtual;
DXGKDDI_QUERYCURRENTFENCE Lg110QueryCurrentFence;
DXGKDDI_DPC_ROUTINE Lg110SubmitDpcRoutine;

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110RetrySubmitNotification(_Inout_ LG110_SUBMIT_STATE *State);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110StopSubmitStateAfterQuiesce(_Inout_ LG110_SUBMIT_STATE *State);
