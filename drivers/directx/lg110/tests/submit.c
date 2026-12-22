/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise COPY admission, dual writeback, interrupt delivery and reset lifetime
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../submit.h"
#include <hostrt.h>

static LG110_SUBMIT_STATE State;
static LG110_CONTEXT_STATE Objects;
static DXGKRNL_INTERFACE Dxgk;
static DXGKARG_CREATEPROCESS Process;
static DXGKARG_CREATEDEVICE Device;
static DXGKARG_CREATECONTEXT Context;
static DXGKARG_SUBMITCOMMANDVIRTUAL Args;
static LG110_COPY_RESULT Writeback;
static NTSTATUS ExecuteStatus, RetiredStatus, SyncStatus;
static BOOLEAN SkipSync, CloseInExecute, Reenter, DpcQueued;
static KIRQL SyncIrql;
static ULONG Executions, Retirements, SyncCalls, Interrupts, Queues, Dpcs, LastFence;
static DXGKDDI_SUBMITCOMMANDVIRTUAL *Submit = Lg110SubmitCommandVirtual;
static DXGKDDI_QUERYCURRENTFENCE *Query = Lg110QueryCurrentFence;
static DXGKDDI_DPC_ROUTINE *Dpc = Lg110SubmitDpcRoutine;

static ULONG
Current(VOID)
{
    DXGKARG_QUERYCURRENTFENCE Fence = {0};
    HOST_CHECK(Query(&State, &Fence) == STATUS_SUCCESS);
    return Fence.CurrentFence;
}

static VOID
Close(VOID)
{
    HOST_CHECK(Lg110DestroyContext(Context.hContext) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyDevice(Device.hDevice) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyProcess(&Objects, Process.hKmdProcess) == STATUS_SUCCESS);
    HOST_CHECK(IsListEmpty(&Objects.Objects));
}

static NTSTATUS
Execute(PVOID Cookie, const LG110_COPY_SUBMISSION *Copy, LG110_COPY_RESULT *Result)
{
    HOST_CHECK(Cookie == &Objects && KeGetCurrentIrql() == PASSIVE_LEVEL);
    HOST_CHECK(Copy->hKmdProcess == Process.hKmdProcess && Copy->hKmdContext == Args.hContext);
    HOST_CHECK(Copy->RootGpuAddress == Objects.SegmentBase + 4096 && Copy->RootEntries == 1024);
    HOST_CHECK(Copy->SubmissionFenceId == Args.SubmissionFenceId && Copy->IbVa == Args.DmaBufferVirtualAddress);
    HOST_CHECK(Copy->WordCount == 16 && !Result->Sequence && !Result->FlushFence && !Result->FinalFence);
    HOST_CHECK(Current() == LastFence);
    ++Executions;
    if (Reenter)
    {
        Reenter = FALSE;
        HOST_CHECK(Submit(&State, &Args) == STATUS_INVALID_PARAMETER);
        HOST_CHECK(Lg110StopSubmitStateAfterQuiesce(&State) == STATUS_DEVICE_BUSY);
        HOST_CHECK(Lg110RetrySubmitNotification(&State) == STATUS_INVALID_DEVICE_STATE);
    }
    if (CloseInExecute)
    {
        Close();
        HOST_CHECK(Objects.ObjectCount == 3);
    }
    *Result = Writeback;
    return ExecuteStatus;
}

static VOID
Retire(PVOID Cookie, const LG110_COPY_SUBMISSION *Copy, NTSTATUS Status)
{
    HOST_CHECK(Cookie == &Objects && KeGetCurrentIrql() == PASSIVE_LEVEL);
    HOST_CHECK(Copy->hKmdProcess == Process.hKmdProcess && Objects.ObjectCount == 3);
    HOST_CHECK(Copy->hKmdContext == Context.hContext && Copy->SubmissionFenceId == Args.SubmissionFenceId);
    RetiredStatus = Status;
    ++Retirements;
}

static VOID APIENTRY
Notify(HANDLE Handle, IN_CONST_PDXGKARGCB_NOTIFY_INTERRUPT_DATA Data)
{
    HOST_CHECK(Handle == &Dxgk && KeGetCurrentIrql() == SyncIrql);
    HOST_CHECK(Data->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED && !Data->Flags.Value);
    HOST_CHECK(!Data->DmaCompleted.NodeOrdinal && !Data->DmaCompleted.EngineOrdinal);
    HOST_CHECK(Data->DmaCompleted.SubmissionFenceId == Args.SubmissionFenceId);
    HOST_CHECK(Interrupts == Queues && (ULONG)State.CompletedFence == Args.SubmissionFenceId);
    LastFence = Data->DmaCompleted.SubmissionFenceId;
    ++Interrupts;
}

static BOOLEAN APIENTRY
Queue(HANDLE Handle)
{
    BOOLEAN Fresh = !DpcQueued;
    HOST_CHECK(Handle == &Dxgk && KeGetCurrentIrql() == SyncIrql);
    HOST_CHECK(Queues + 1 == Interrupts);
    ++Queues;
    DpcQueued = TRUE;
    return Fresh;
}

static VOID APIENTRY
NotifyDpc(HANDLE Handle)
{
    HOST_CHECK(Handle == &Dxgk && KeGetCurrentIrql() == DISPATCH_LEVEL);
    HOST_CHECK(DpcQueued && Queues == Interrupts);
    ++Dpcs;
    DpcQueued = FALSE;
}

static VOID
Drain(VOID)
{
    HostIrql = DISPATCH_LEVEL;
    Dpc(&State);
    Dpc(&State);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(!DpcQueued && !State.DpcPending);
}

static NTSTATUS APIENTRY
Synchronize(HANDLE Handle, PKSYNCHRONIZE_ROUTINE Routine, PVOID Data, ULONG Message, PBOOLEAN Result)
{
    HOST_CHECK(Handle == &Dxgk && Message == 0 && KeGetCurrentIrql() == PASSIVE_LEVEL);
    ++SyncCalls;
    if (!SkipSync)
    {
        HostIrql = SyncIrql;
        *Result = Routine(Data);
        HostIrql = PASSIVE_LEVEL;
    }
    return SyncStatus;
}

static NTSTATUS
Initialize(VOID)
{
    return Lg110InitializeSubmitState(&State, &Objects, &Dxgk, 0, &Objects, Execute, Retire);
}

static VOID
Start(VOID)
{
    LG110_COPY_ADAPTER Adapter = {0};
    LG110_RESOURCES *Resources = &Adapter.Resources;
    DXGKARG_SETROOTPAGETABLE Root = {0};

    Resources->Bar0.Base.QuadPart = 0xe481116d000LL;
    Resources->Bar0.Length = 256;
    Resources->Bar4.Base.QuadPart = 0xe4811100000LL;
    Resources->Bar4.Length = 65536;
    Resources->Vram.Base.QuadPart = 0xe4800000000LL;
    Resources->Vram.Length = 256u << 20;
    Adapter.Gop = Resources->Vram;
    Adapter.Gop.Length = 8u << 20;
    HOST_CHECK(Lg110FindVram(Resources, &Adapter.Gop, NULL, 0, 64u << 20, LG110_LAYOUT_PAGE,
                             &Adapter.Segment) == STATUS_SUCCESS);
    Adapter.DeviceHandle = &Dxgk;
    Adapter.DmaBits = 40;
    Adapter.PagingBufferBytes = 65536;
    Adapter.GpuPageBytes = 4096;
    Adapter.ProcessVmReady = Adapter.PhysicalPagingReady = TRUE;
    Adapter.VirtualSubmitReady = Adapter.FenceReady = TRUE;
    HOST_CHECK(Lg110InitializeContextState(&Objects, &State, &Adapter) == STATUS_SUCCESS);
    RtlZeroMemory(&Process, sizeof(Process));
    RtlZeroMemory(&Device, sizeof(Device));
    RtlZeroMemory(&Context, sizeof(Context));
    Process.hDxgkProcess = &Process;
    HOST_CHECK(Lg110CreateProcess(&Objects, &Process) == STATUS_SUCCESS);
    Device.hDevice = &Device;
    Device.hKmdProcess = Process.hKmdProcess;
    HOST_CHECK(Lg110CreateDevice(&Objects, &Device) == STATUS_SUCCESS);
    Context.hContext = &Context;
    Context.Flags.VirtualAddressing = TRUE;
    Context.EngineAffinity = 1;
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_SUCCESS);
    Root.hContext = Context.hContext;
    Root.Address.SegmentId = LG110_COPY_SEGMENT_ID;
    Root.Address.SegmentOffset = 4096;
    Root.NumEntries = 1024;
    Lg110SetRootPageTable(&Objects, &Root);
    RtlZeroMemory(&Args, sizeof(Args));
    Args.hContext = Context.hContext;
    Args.DmaBufferVirtualAddress = 1ULL << 20;
    Args.DmaBufferSize = 64;
    Args.SubmissionFenceId = 71;
    RtlZeroMemory(&Dxgk, sizeof(Dxgk));
    Dxgk.Size = sizeof(Dxgk);
    Dxgk.Version = DXGKDDI_INTERFACE_VERSION_WDDM2_0;
    Dxgk.DeviceHandle = &Dxgk;
    Dxgk.DxgkCbNotifyInterrupt = Notify;
    Dxgk.DxgkCbQueueDpc = Queue;
    Dxgk.DxgkCbNotifyDpc = NotifyDpc;
    Dxgk.DxgkCbSynchronizeExecution = Synchronize;
    Executions = Retirements = SyncCalls = Interrupts = Queues = Dpcs = LastFence = 0;
    DpcQueued = SkipSync = CloseInExecute = Reenter = FALSE;
    ExecuteStatus = SyncStatus = STATUS_SUCCESS;
    SyncIrql = DISPATCH_LEVEL + 1;
    Writeback = (LG110_COPY_RESULT){9, 9, 9, FALSE};
    HOST_CHECK(Initialize() == STATUS_SUCCESS);
}

static VOID
CheckCompletion(VOID)
{
    Start();
    HOST_CHECK(!Current());
    Reenter = TRUE;
    HOST_CHECK(Submit(&State, &Args) == STATUS_SUCCESS);
    HOST_CHECK(Executions == 1 && SyncCalls == 1 && Interrupts == 1 && Queues == 1 && !Dpcs);
    HOST_CHECK(Current() == 71 && Retirements == 1 && RetiredStatus == STATUS_SUCCESS);
    HOST_CHECK(Submit(&State, &Args) == STATUS_INVALID_PARAMETER && Executions == 1);
    Args.SubmissionFenceId = 72;
    Writeback = (LG110_COPY_RESULT){10, 10, 10, FALSE};
    CloseInExecute = TRUE;
    HOST_CHECK(Submit(&State, &Args) == STATUS_SUCCESS);
    HOST_CHECK(!Objects.ObjectCount && Current() == 72 && Retirements == 2);
    HOST_CHECK(Interrupts == 2 && Queues == 2 && !Dpcs);
    Dpc(&State);
    HOST_CHECK(!Dpcs && Lg110StopSubmitStateAfterQuiesce(&State) == STATUS_DEVICE_BUSY);
    Drain();
    HOST_CHECK(Dpcs == 1 && Lg110StopSubmitStateAfterQuiesce(&State) == STATUS_SUCCESS);
    HOST_CHECK(Submit(&State, &Args) == STATUS_INVALID_PARAMETER && Executions == 2);
}

static VOID
CheckAdmission(VOID)
{
    DXGKARG_QUERYCURRENTFENCE Fence = {0};
    DXGKARG_SUBMITCOMMANDVIRTUAL Bad;

    Start();
    HOST_CHECK(Submit(NULL, &Args) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Submit(&State, NULL) == STATUS_INVALID_PARAMETER);
    Fence.NodeOrdinal = 1;
    Fence.CurrentFence = 0xabcdef;
    HOST_CHECK(Query(&State, &Fence) == STATUS_INVALID_PARAMETER && Fence.CurrentFence == 0xabcdef);
    Fence.NodeOrdinal = 0;
    Fence.EngineOrdinal = 1;
    HOST_CHECK(Query(&State, &Fence) == STATUS_INVALID_PARAMETER);
    Fence.EngineOrdinal = 0;
    HostIrql = APC_LEVEL;
    HOST_CHECK(Submit(&State, &Args) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Query(&State, &Fence) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110StopSubmitStateAfterQuiesce(&State) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    Bad = Args;
    Bad.hContext = (HANDLE)(ULONG_PTR)1;
    HOST_CHECK(Submit(&State, &Bad) == STATUS_INVALID_PARAMETER);
    Bad = Args;
    Bad.Flags.Paging = 1;
    HOST_CHECK(Submit(&State, &Bad) == STATUS_INVALID_PARAMETER);
    Bad = Args;
    Bad.DmaBufferVirtualAddress++;
    HOST_CHECK(Submit(&State, &Bad) == STATUS_INVALID_PARAMETER);
    Bad = Args;
    Bad.SubmissionFenceId = 0;
    HOST_CHECK(Submit(&State, &Bad) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(!Executions && !Retirements && !SyncCalls);
    ExecuteStatus = STATUS_INVALID_PARAMETER;
    Writeback = (LG110_COPY_RESULT){0};
    HOST_CHECK(Submit(&State, &Args) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(State.Phase == Lg110SubmitReady && !State.Submission.hKmdContext);
    HOST_CHECK(Executions == 1 && Retirements == 1 && RetiredStatus == STATUS_INVALID_PARAMETER);
    HOST_CHECK(!Current() && !SyncCalls && !Interrupts && !Queues && !Dpcs);
    Close();
    HOST_CHECK(!Objects.ObjectCount);
    HOST_CHECK(Lg110StopSubmitStateAfterQuiesce(&State) == STATUS_SUCCESS);
    HOST_CHECK(Query(&State, &Fence) == STATUS_DEVICE_NOT_READY);
}

static VOID
CheckFailures(VOID)
{
    static const struct
    {
        NTSTATUS Status;
        LG110_COPY_RESULT Result;
    } Cases[] = {
        {STATUS_SUCCESS, {0, 0, 0}},
        {STATUS_SUCCESS, {17, 0, 17}},
        {STATUS_SUCCESS, {17, 17, 0}},
        {STATUS_SUCCESS, {17, 16, 16}},
        {STATUS_IO_TIMEOUT, {17, 17, 17}},
        {STATUS_TIMEOUT, {17, 17, 17}},
        {STATUS_PENDING, {17, 17, 17}},
        {STATUS_DEVICE_DATA_ERROR, {0, 0, 0}},
        {STATUS_INVALID_PARAMETER, {17, 0, 0}}
    };
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Cases); ++Index)
    {
        Start();
        ExecuteStatus = Cases[Index].Status;
        Writeback = Cases[Index].Result;
        HOST_CHECK(Submit(&State, &Args) == STATUS_SUCCESS);
        HOST_CHECK(State.Phase == Lg110SubmitNeedsReset && !NT_SUCCESS(State.Failure));
        HOST_CHECK(!Current() && !SyncCalls && !Interrupts && !Queues && !Retirements);
        HOST_CHECK(Lg110RetrySubmitNotification(&State) == STATUS_INVALID_DEVICE_STATE);
        HOST_CHECK(Submit(&State, &Args) == STATUS_INVALID_PARAMETER && Executions == 1);
        Close();
        HOST_CHECK(Objects.ObjectCount == 3 && State.Submission.hKmdContext == Context.hContext);
        HOST_CHECK(Lg110StopSubmitStateAfterQuiesce(&State) == STATUS_SUCCESS);
        HOST_CHECK(!Objects.ObjectCount && Retirements == 1 && RetiredStatus == State.Failure);
        HOST_CHECK(Lg110StopSubmitStateAfterQuiesce(&State) == STATUS_SUCCESS && Retirements == 1);
        HOST_CHECK(!Interrupts && !Queues && !Dpcs);
    }
}

static VOID
CheckNotificationRetry(VOID)
{
    Start();
    SkipSync = TRUE;
    SyncStatus = STATUS_UNSUCCESSFUL;
    HOST_CHECK(Submit(&State, &Args) == STATUS_SUCCESS);
    HOST_CHECK(State.Phase == Lg110SubmitNotifyPending && State.Failure == SyncStatus);
    HOST_CHECK(!Current() && !Retirements && !Interrupts && !DpcQueued);
    HOST_CHECK(Submit(&State, &Args) == STATUS_INVALID_PARAMETER && Executions == 1);
    SyncStatus = STATUS_SUCCESS;
    HOST_CHECK(Lg110RetrySubmitNotification(&State) == STATUS_UNSUCCESSFUL);
    SkipSync = FALSE;
    SyncIrql = DISPATCH_LEVEL;
    HOST_CHECK(Lg110RetrySubmitNotification(&State) == STATUS_UNSUCCESSFUL);
    HOST_CHECK(!Current() && !Retirements && !Interrupts && !DpcQueued);
    Close();
    HOST_CHECK(Objects.ObjectCount == 3);
    SyncIrql = DISPATCH_LEVEL + 1;
    HOST_CHECK(Lg110RetrySubmitNotification(&State) == STATUS_SUCCESS);
    HOST_CHECK(Current() == 71 && SyncCalls == 4 && Executions == 1 && Interrupts == 1);
    HOST_CHECK(!Objects.ObjectCount && Retirements == 1 && RetiredStatus == STATUS_SUCCESS);
    HOST_CHECK(Lg110RetrySubmitNotification(&State) == STATUS_INVALID_DEVICE_STATE);
    Drain();
    HOST_CHECK(Dpcs == 1 && Lg110StopSubmitStateAfterQuiesce(&State) == STATUS_SUCCESS);

    Start();
    SkipSync = TRUE;
    HOST_CHECK(Submit(&State, &Args) == STATUS_SUCCESS);
    HOST_CHECK(!Current() && !Interrupts);
    HOST_CHECK(Lg110StopSubmitStateAfterQuiesce(&State) == STATUS_SUCCESS);
    HOST_CHECK(Retirements == 1 && RetiredStatus == STATUS_UNSUCCESSFUL);
    Close();
    HOST_CHECK(!Objects.ObjectCount);
}

static VOID
CheckFenceWrap(VOID)
{
    Start();
    Args.SubmissionFenceId = MAXULONG;
    HOST_CHECK(Submit(&State, &Args) == STATUS_SUCCESS && Current() == MAXULONG);
    Drain();
    Args.SubmissionFenceId = 1;
    Writeback = (LG110_COPY_RESULT){11, 11, 11, FALSE};
    HOST_CHECK(Submit(&State, &Args) == STATUS_SUCCESS && Current() == 1);
    Drain();
    Args.SubmissionFenceId = MAXULONG;
    HOST_CHECK(Submit(&State, &Args) == STATUS_INVALID_PARAMETER && Executions == 2);
    Args.SubmissionFenceId = 2;
    HOST_CHECK(Submit(&State, &Args) == STATUS_SUCCESS && State.Phase == Lg110SubmitNeedsReset);
    HOST_CHECK(Current() == 1 && Interrupts == 2 && Dpcs == 2 && Executions == 3);
    HOST_CHECK(Lg110StopSubmitStateAfterQuiesce(&State) == STATUS_SUCCESS);
    Close();
    HOST_CHECK(!Objects.ObjectCount);
}

static VOID
CheckInterface(VOID)
{
    Start();
    HOST_CHECK(Lg110StopSubmitStateAfterQuiesce(&State) == STATUS_SUCCESS);
    HOST_CHECK(Lg110InitializeSubmitState(&State, &Objects, &Dxgk, 0, NULL, NULL, NULL) == STATUS_INVALID_PARAMETER);
    Dxgk.Size = RTL_SIZEOF_THROUGH_FIELD(DXGKRNL_INTERFACE, DxgkCbNotifyDpc) - 1;
    HOST_CHECK(Initialize() == STATUS_INVALID_PARAMETER);
    Dxgk.Size++;
    Dxgk.Version = DXGKDDI_INTERFACE_VERSION_WIN8;
    HOST_CHECK(Initialize() == STATUS_INVALID_PARAMETER);
    Dxgk.Version = DXGKDDI_INTERFACE_VERSION_WDDM2_0;
    Dxgk.DxgkCbSynchronizeExecution = NULL;
    HOST_CHECK(Initialize() == STATUS_INVALID_PARAMETER);
    Dxgk.DxgkCbSynchronizeExecution = Synchronize;
    Dxgk.DxgkCbNotifyInterrupt = NULL;
    HOST_CHECK(Initialize() == STATUS_INVALID_PARAMETER);
    Dxgk.DxgkCbNotifyInterrupt = Notify;
    Dxgk.DxgkCbQueueDpc = NULL;
    HOST_CHECK(Initialize() == STATUS_INVALID_PARAMETER);
    Dxgk.DxgkCbQueueDpc = Queue;
    Dxgk.DxgkCbNotifyDpc = NULL;
    HOST_CHECK(Initialize() == STATUS_INVALID_PARAMETER);
    Dxgk.DxgkCbNotifyDpc = NotifyDpc;
    Objects.CopyReady = FALSE;
    HOST_CHECK(Initialize() == STATUS_DEVICE_NOT_READY);
    Objects.CopyReady = TRUE;
    HOST_CHECK(Lg110InitializeSubmitState(&State, &Objects, &Dxgk, 0, &Objects, Execute, NULL) == STATUS_SUCCESS);
    RtlZeroMemory(&Dxgk, sizeof(Dxgk));
    HOST_CHECK(Submit(&State, &Args) == STATUS_SUCCESS);
    Drain();
    HOST_CHECK(!Retirements && Interrupts == 1 && Dpcs == 1);
    HOST_CHECK(Lg110StopSubmitStateAfterQuiesce(&State) == STATUS_SUCCESS);
    Close();
    HOST_CHECK(!Objects.ObjectCount);
}

int main(void)
{
    CheckCompletion();
    CheckAdmission();
    CheckFailures();
    CheckNotificationRetry();
    CheckFenceWrap();
    CheckInterface();
    HOST_CHECK(HostPoolAllocations == HostPoolFrees);
    return HOST_CHECK_DONE();
}
