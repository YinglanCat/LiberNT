/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Submit virtual COPY work and publish verified dual-fence retirement to VidSch
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "submit.h"

NTSTATUS
Lg110InitializeSubmitState(LG110_SUBMIT_STATE *State, LG110_CONTEXT_STATE *ContextState,
                           const DXGKRNL_INTERFACE *Dxgk, ULONG MessageNumber, PVOID Context,
                           LG110_EXECUTE_SUBMISSION Execute, LG110_RETIRE_COPY Retire)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!State || !ContextState || !ContextState->Adapter || !Execute || !Dxgk ||
        Dxgk->Size < RTL_SIZEOF_THROUGH_FIELD(DXGKRNL_INTERFACE, DxgkCbNotifyDpc) ||
        Dxgk->Version < DXGKDDI_INTERFACE_VERSION_WDDM2_0 || !Dxgk->DeviceHandle ||
        !Dxgk->DxgkCbSynchronizeExecution || !Dxgk->DxgkCbNotifyInterrupt ||
        !Dxgk->DxgkCbQueueDpc || !Dxgk->DxgkCbNotifyDpc)
        return STATUS_INVALID_PARAMETER;
    if (!ContextState->CopyReady)
        return STATUS_DEVICE_NOT_READY;

    RtlZeroMemory(State, sizeof(*State));
    State->ContextState = ContextState;
    State->DeviceHandle = Dxgk->DeviceHandle;
    State->MessageNumber = MessageNumber;
    State->Synchronize = Dxgk->DxgkCbSynchronizeExecution;
    State->NotifyInterrupt = Dxgk->DxgkCbNotifyInterrupt;
    State->QueueDpc = Dxgk->DxgkCbQueueDpc;
    State->NotifyDpc = Dxgk->DxgkCbNotifyDpc;
    State->Context = Context;
    State->Execute = Execute;
    State->Retire = Retire;
    InterlockedExchange(&State->Phase, Lg110SubmitReady);
    return STATUS_SUCCESS;
}

static VOID
RetireCopy(LG110_SUBMIT_STATE *State, NTSTATUS Status)
{
    if (State->Retire)
        State->Retire(State->Context, &State->Submission, Status);
    Lg110ReleaseCopySubmission(&State->Submission);
}

static BOOLEAN NTAPI
PublishCompletion(PVOID Context)
{
    LG110_SUBMIT_STATE *State = Context;
    const LG110_COPY_SUBMISSION *Copy = &State->Submission;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data = {0};
    KIRQL Irql = KeGetCurrentIrql();

    if (Irql <= DISPATCH_LEVEL || Irql >= PROFILE_LEVEL)
        return FALSE;
    Data.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
    Data.DmaCompleted.SubmissionFenceId = Copy->SubmissionFenceId;
    Data.DmaCompleted.NodeOrdinal = Copy->NodeOrdinal;
    Data.DmaCompleted.EngineOrdinal = Copy->EngineOrdinal;
    InterlockedExchange(&State->CompletedFence, (LONG)Copy->SubmissionFenceId);
    State->NotifyInterrupt(State->DeviceHandle, &Data);
    InterlockedExchange(&State->DpcPending, 1);
    State->QueueDpc(State->DeviceHandle);
    return TRUE;
}

static NTSTATUS
NotifyCompletion(LG110_SUBMIT_STATE *State)
{
    BOOLEAN Delivered = FALSE;
    NTSTATUS Status;

    if (State->ParentInterrupt)
        Status = KeSynchronizeExecution(State->ParentInterrupt, PublishCompletion, State) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
    else
        Status = State->Synchronize(State->DeviceHandle, PublishCompletion, State, State->MessageNumber, &Delivered);
    if ((ULONG)InterlockedCompareExchange(&State->CompletedFence, 0, 0) != State->Submission.SubmissionFenceId)
    {
        State->Failure = NT_SUCCESS(Status) ? STATUS_UNSUCCESSFUL : Status;
        Status = State->Failure;
        InterlockedExchange(&State->Phase, Lg110SubmitNotifyPending);
        return Status;
    }
    State->Failure = STATUS_SUCCESS;
    RetireCopy(State, STATUS_SUCCESS);
    InterlockedExchange(&State->Phase, Lg110SubmitReady);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY
Lg110SubmitCommandVirtual(HANDLE Adapter, const DXGKARG_SUBMITCOMMANDVIRTUAL *Args)
{
    LG110_SUBMIT_STATE *State = Adapter;
    LG110_COPY_RESULT Result = {0};
    ULONG Completed, *Last;
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !State || !Args ||
        InterlockedCompareExchange(&State->Phase, Lg110SubmitExecuting, Lg110SubmitReady) != Lg110SubmitReady)
        return STATUS_INVALID_PARAMETER;
    Completed = (ULONG)InterlockedCompareExchange(&State->CompletedFence, 0, 0);
    if ((Completed && (LONG)(Args->SubmissionFenceId - Completed) <= 0) ||
        Lg110ReferenceCopySubmission(State->ContextState, Args, &State->Submission) != STATUS_SUCCESS)
    {
        InterlockedExchange(&State->Phase, Lg110SubmitReady);
        return STATUS_INVALID_PARAMETER;
    }

    Status = State->Execute(State->Context, &State->Submission, &Result);
    State->Submission.PagingData = NULL;
    if (Status == STATUS_INVALID_PARAMETER && !Result.Sequence && !Result.FlushFence && !Result.FinalFence)
    {
        RetireCopy(State, Status);
        InterlockedExchange(&State->Phase, Lg110SubmitReady);
        return STATUS_INVALID_PARAMETER;
    }
    Last = Result.Graphics ? &State->LastGraphicsSequence : &State->LastSequence;
    if (Status != STATUS_SUCCESS || !Result.Sequence || Result.Sequence == *Last ||
        Result.FlushFence != Result.Sequence || Result.FinalFence != Result.Sequence)
    {
        /* An accepted packet remains outstanding for reset; rejecting it would release its DMA backing. */
        State->Failure = NT_SUCCESS(Status) ? STATUS_DEVICE_DATA_ERROR : Status;
        InterlockedExchange(&State->Phase, Lg110SubmitNeedsReset);
        return STATUS_SUCCESS;
    }
    *Last = Result.Sequence;
    NotifyCompletion(State);
    return STATUS_SUCCESS;
}

NTSTATUS
Lg110RetrySubmitNotification(LG110_SUBMIT_STATE *State)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !State ||
        InterlockedCompareExchange(&State->Phase, Lg110SubmitExecuting, Lg110SubmitNotifyPending) != Lg110SubmitNotifyPending)
        return STATUS_INVALID_DEVICE_STATE;
    return NotifyCompletion(State);
}

VOID APIENTRY
Lg110SubmitDpcRoutine(PVOID Adapter)
{
    LG110_SUBMIT_STATE *State = Adapter;

    if (!State || KeGetCurrentIrql() != DISPATCH_LEVEL)
        return;
    InterlockedIncrement(&State->DpcActive);
    if (InterlockedExchange(&State->DpcPending, 0))
        State->NotifyDpc(State->DeviceHandle);
    InterlockedDecrement(&State->DpcActive);
}

NTSTATUS APIENTRY
Lg110QueryCurrentFence(HANDLE Adapter, DXGKARG_QUERYCURRENTFENCE *Args)
{
    LG110_SUBMIT_STATE *State = Adapter;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!State || !Args || Args->NodeOrdinal || Args->EngineOrdinal)
        return STATUS_INVALID_PARAMETER;
    if (InterlockedCompareExchange(&State->Phase, 0, 0) == Lg110SubmitStopped)
        return STATUS_DEVICE_NOT_READY;
    Args->CurrentFence = (UINT)InterlockedCompareExchange(&State->CompletedFence, 0, 0);
    return STATUS_SUCCESS;
}

NTSTATUS
Lg110StopSubmitStateAfterQuiesce(LG110_SUBMIT_STATE *State)
{
    LONG Phase;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!State)
        return STATUS_INVALID_PARAMETER;
    Phase = InterlockedCompareExchange(&State->Phase, 0, 0);
    if (Phase == Lg110SubmitExecuting ||
        InterlockedCompareExchange(&State->Phase, Lg110SubmitExecuting, Phase) != Phase)
        return STATUS_DEVICE_BUSY;
    if (Phase == Lg110SubmitNeedsReset || Phase == Lg110SubmitNotifyPending)
        RetireCopy(State, State->Failure);
    InterlockedExchange(&State->Phase, Lg110SubmitStopped);
    if (InterlockedCompareExchange(&State->DpcPending, 0, 0) || InterlockedCompareExchange(&State->DpcActive, 0, 0))
        return STATUS_DEVICE_BUSY;
    return STATUS_SUCCESS;
}
