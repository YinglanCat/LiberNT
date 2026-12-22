/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise WDDM object lifetimes and COPY submission snapshots
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../context.h"
#include <hostrt.h>

static LG110_CONTEXT_STATE State, Other;
static DXGKARG_CREATEPROCESS Process;
static DXGKARG_CREATEDEVICE Device;
static DXGKARG_CREATECONTEXT Context;
static DXGKARG_SETROOTPAGETABLE Root;
static DXGKARG_SUBMITCOMMANDVIRTUAL Submit;
static LG110_COPY_ADAPTER Adapter;

static VOID
Start(VOID)
{
    LG110_RESOURCES *Resources = &Adapter.Resources;

    RtlZeroMemory(&Adapter, sizeof(Adapter));
    Adapter.DeviceHandle = Resources;
    Resources->Bar0.Base.QuadPart = 0xe481116d000LL;
    Resources->Bar0.Length = 256;
    Resources->Bar4.Base.QuadPart = 0xe4811100000LL;
    Resources->Bar4.Length = 65536;
    Resources->Vram.Base.QuadPart = 0xe4800000000LL;
    Resources->Vram.Length = 256u << 20;
    Adapter.Gop = Resources->Vram;
    Adapter.Gop.Length = 8u << 20;
    HOST_CHECK(Lg110FindVram(Resources, &Adapter.Gop, NULL, 0, 64u << 20, 16384, &Adapter.Segment) == STATUS_SUCCESS);
    Adapter.DmaBits = 40;
    Adapter.PagingBufferBytes = 65536;
    Adapter.GpuPageBytes = 4096;
    Adapter.ProcessVmReady = Adapter.PhysicalPagingReady = TRUE;
    Adapter.VirtualSubmitReady = Adapter.FenceReady = TRUE;
    HOST_CHECK(Lg110InitializeContextState(&State, &Adapter, &Adapter) == STATUS_SUCCESS);
    HOST_CHECK(Lg110InitializeContextState(&Other, &Other, &Adapter) == STATUS_SUCCESS);
    RtlZeroMemory(&Process, sizeof(Process));
    RtlZeroMemory(&Device, sizeof(Device));
    RtlZeroMemory(&Context, sizeof(Context));
    Process.hDxgkProcess = &Process;
    Device.hDevice = &Device;
    Context.hContext = &Context;
    Context.EngineAffinity = 1;
    Context.Flags.VirtualAddressing = TRUE;
    RtlZeroMemory(&Root, sizeof(Root));
    Root.Address.SegmentId = 1;
    Root.NumEntries = 1024;
    RtlZeroMemory(&Submit, sizeof(Submit));
    Submit.DmaBufferVirtualAddress = 1ULL << 20;
    Submit.DmaBufferSize = 64;
    Submit.SubmissionFenceId = MAXULONG;
}

static VOID
CreateCopy(VOID)
{
    Start();
    HOST_CHECK(Lg110CreateProcess(&State, &Process) == STATUS_SUCCESS);
    Device.hKmdProcess = Process.hKmdProcess;
    HOST_CHECK(Lg110CreateDevice(&State, &Device) == STATUS_SUCCESS);
    HOST_CHECK(Lg110GetDeviceAdapter(Device.hDevice) == &Adapter);
    RtlFillMemory(&Context.ContextInfo, sizeof(Context.ContextInfo), 0xff);
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_SUCCESS);
    HOST_CHECK(Context.hContext && Context.hContext != &Context && Device.hDevice != &Device);
    HOST_CHECK(Context.ContextInfo.DmaBufferSize == LG110_COPY_IB_BYTES);
    HOST_CHECK(Context.ContextInfo.DmaBufferSegmentSet == 1 && !Context.ContextInfo.PagingCompanionNodeId);
    HOST_CHECK(!Context.ContextInfo.DmaBufferPrivateDataSize && !Context.ContextInfo.Reserved);
    HOST_CHECK(!Context.ContextInfo.AllocationListSize && !Context.ContextInfo.PatchLocationListSize);
    HOST_CHECK(Context.ContextInfo.Caps.NoPatchingRequired && Context.ContextInfo.Caps.Value == 1);
    Root.hContext = Submit.hContext = Context.hContext;
}

static VOID
CloseCopy(VOID)
{
    HOST_CHECK(Lg110DestroyContext(Context.hContext) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyDevice(Device.hDevice) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyProcess(&State, Process.hKmdProcess) == STATUS_SUCCESS);
    HOST_CHECK(IsListEmpty(&State.Objects));
}

static VOID
CheckSubmissionLifetime(VOID)
{
    LG110_COPY_SUBMISSION First, Second, Rejected;
    ULONG Freed;

    CreateCopy();
    Lg110SetRootPageTable(&State, &Root);
    HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Submit, &First) == STATUS_SUCCESS);
    HOST_CHECK(First.hKmdProcess == Process.hKmdProcess && First.hKmdDevice == Device.hDevice &&
               First.hKmdContext == Context.hContext);
    HOST_CHECK(First.hDxgkProcess == &Process && First.hDxgkDevice == &Device && First.hDxgkContext == &Context);
    HOST_CHECK(First.NodeOrdinal == 0 && !First.EngineOrdinal && First.SubmissionFenceId == MAXULONG);
    HOST_CHECK(First.IbVa == (1ULL << 20) && First.WordCount == 16 && !First.Resubmission);
    Root.Address.SegmentOffset = 4096;
    Lg110SetRootPageTable(&State, &Root);
    Submit.Flags.Resubmission = 1;
    Submit.DmaBufferSize = LG110_COPY_IB_BYTES;
    Submit.DmaBufferVirtualAddress = (1ULL << 40) - (1ULL << 20) - LG110_COPY_IB_BYTES;
    HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Submit, &Second) == STATUS_SUCCESS);
    HOST_CHECK(Second.Resubmission && Second.WordCount == LG110_COPY_IB_BYTES / 4);
    HOST_CHECK(First.RootGpuAddress == Adapter.Segment.DcAddress);
    HOST_CHECK(Second.RootAddress.SegmentOffset == 4096 && Second.RootGpuAddress == First.RootGpuAddress + 4096);
    HOST_CHECK(First.RootEntries == 1024 && First.RootAddress.SegmentId == 1 && !First.RootAddress.SegmentOffset);
    Freed = HostPoolFrees;
    CloseCopy();
    HOST_CHECK(State.ObjectCount == 3 && HostPoolFrees == Freed);
    HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Submit, &Rejected) == STATUS_INVALID_PARAMETER);
    HostIrql = DISPATCH_LEVEL;
    Lg110ReleaseCopySubmission(&Second);
    HOST_CHECK(!Second.hKmdContext && HostPoolFrees == Freed);
    Lg110ReleaseCopySubmission(&First);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(!State.ObjectCount && HostPoolFrees == Freed + 3);
    Lg110SetRootPageTable(&State, &Root);
    HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Submit, &Rejected) == STATUS_INVALID_PARAMETER);
}

static VOID
CheckPagingStartup(VOID)
{
    DXGKARG_CREATEDEVICE Scheduler;
    LG110_COPY_SUBMISSION Copy;
    static LG110_PAGING_PRIVATE Private;
    LG110_PAGING_IB Ib = {0};
    UINT Virtual;

    Start();
    Process.Flags.SystemProcess = 1;
    HOST_CHECK(Lg110CreateProcess(&State, &Process) == STATUS_SUCCESS);
    Device.hKmdProcess = Process.hKmdProcess;
    HOST_CHECK(Lg110CreateDevice(&State, &Device) == STATUS_INVALID_PARAMETER);
    Device.hDevice = NULL;
    Device.Flags.SystemDevice = 1;
    Scheduler = Device;
    HOST_CHECK(Lg110CreateDevice(&State, &Scheduler) == STATUS_SUCCESS);
    HOST_CHECK(Lg110CreateDevice(&State, &Device) == STATUS_SUCCESS);
    HOST_CHECK(Scheduler.hDevice && Device.hDevice && Scheduler.hDevice != Device.hDevice);
    HOST_CHECK(!Scheduler.pInfo && !Device.pInfo);
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_INVALID_PARAMETER);
    Context.Flags.SystemContext = 1;
    for (Virtual = 0; Virtual < 2; ++Virtual)
    {
        Context.Flags.VirtualAddressing = Virtual;
        Context.hContext = NULL;
        HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_SUCCESS);
        HOST_CHECK(Context.hContext && !Context.ContextInfo.Caps.Value && !Context.ContextInfo.DmaBufferSize);
        Root.hContext = Submit.hContext = Context.hContext;
        Lg110SetRootPageTable(&State, &Root);
        HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Submit, &Copy) == STATUS_INVALID_PARAMETER);
        Submit.Flags.Paging = 1;
        Submit.DmaBufferSize = 1024 * 1024;
        HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Submit, &Copy) == STATUS_INVALID_PARAMETER);
        Ib.Context = Context.hContext;
        Ib.Va = Submit.DmaBufferVirtualAddress;
        Ib.Physical = 0x300000;
        Ib.Bytes = Submit.DmaBufferSize;
        Private.Ib = Ib;
        Submit.pDmaBufferPrivateData = &Private;
        Submit.DmaBufferPrivateDataSize = sizeof(Private);
        HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Submit, &Copy) == STATUS_SUCCESS);
        HOST_CHECK(Copy.Paging && Copy.PagingPhysical == Ib.Physical);
        Submit.pDmaBufferPrivateData = NULL;
        Submit.DmaBufferPrivateDataSize = 0;
        if (Copy.hKmdContext)
            Lg110ReleaseCopySubmission(&Copy);
        Submit.Flags.Paging = 0;
        Submit.DmaBufferSize = 64;
        HOST_CHECK(Lg110DestroyContext(Context.hContext) == STATUS_SUCCESS);
    }
    HOST_CHECK(Lg110DestroyDevice(Device.hDevice) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyDevice(Scheduler.hDevice) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyProcess(&State, Process.hKmdProcess) == STATUS_SUCCESS);
    HOST_CHECK(!State.ObjectCount);
}

static VOID
CheckAdapterContract(VOID)
{
    DXGK_QUERYPAGETABLELEVELDESCIN LevelIn = {0};
    DXGK_PAGE_TABLE_LEVEL_DESC Level;
    DXGKARG_QUERYADAPTERINFO Query = {0};
    LG110_COPY_SUBMISSION Copy;

    CreateCopy();
    LevelIn.LevelIndex = 2;
    Query.Type = DXGKQAITYPE_PAGETABLELEVELDESC;
    Query.pInputData = &LevelIn;
    Query.InputDataSize = sizeof(LevelIn);
    Query.pOutputData = &Level;
    Query.OutputDataSize = sizeof(Level);
    HOST_CHECK(Lg110QueryAdapterInfo(&Adapter, &Query) == STATUS_SUCCESS);
    HOST_CHECK(Level.PageTableIndexBitCount == 10 && Level.PageTableSizeInBytes == 8192);
    HOST_CHECK(Level.PageTableSegmentId == 1 && Level.PageTableAlignmentInBytes == 4096);
    Root.Address.SegmentId = Level.PageTableSegmentId;
    Root.Address.SegmentOffset = Level.PageTableAlignmentInBytes;
    Root.NumEntries = 1u << Level.PageTableIndexBitCount;
    Lg110SetRootPageTable(&State, &Root);
    HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Submit, &Copy) == STATUS_SUCCESS);
    HOST_CHECK(Copy.RootGpuAddress == Adapter.Segment.DcAddress + 4096 && Copy.RootEntries == 1024);
    Lg110ReleaseCopySubmission(&Copy);
    CloseCopy();

    Start();
    Adapter.FenceReady = FALSE;
    HOST_CHECK(Lg110InitializeContextState(&State, &Adapter, &Adapter) == STATUS_SUCCESS);
    HOST_CHECK(!State.CopyReady);
    HOST_CHECK(Lg110CreateProcess(&State, &Process) == STATUS_SUCCESS);
    Device.hKmdProcess = Process.hKmdProcess;
    HOST_CHECK(Lg110CreateDevice(&State, &Device) == STATUS_SUCCESS);
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(Lg110DestroyDevice(Device.hDevice) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyProcess(&State, Process.hKmdProcess) == STATUS_SUCCESS);
    HOST_CHECK(!State.ObjectCount);
}

static VOID
CheckCreateFailures(VOID)
{
    Start();
    HOST_CHECK(Lg110InitializeContextState(&Other, NULL, &Adapter) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110InitializeContextState(&Other, &Adapter, NULL) == STATUS_INVALID_PARAMETER);
    Adapter.Segment.DcAddress += 4096;
    HOST_CHECK(Lg110InitializeContextState(&Other, &Adapter, &Adapter) == STATUS_DEVICE_CONFIGURATION_ERROR);
    Adapter.Segment.DcAddress -= 4096;
    Adapter.GpuPageBytes = 16384;
    HOST_CHECK(Lg110InitializeContextState(&Other, &Adapter, &Adapter) == STATUS_NOT_SUPPORTED);
    Adapter.GpuPageBytes = 4096;
    Process.NumPasid = 1;
    HOST_CHECK(Lg110CreateProcess(&State, &Process) == STATUS_NOT_SUPPORTED);
    Process.NumPasid = 0;
    Process.Flags.Value = 0x80000000u;
    HOST_CHECK(Lg110CreateProcess(&State, &Process) == STATUS_NOT_SUPPORTED);
    Process.Flags.Value = 0;
    Process.Flags.GdiProcess = 1;
    HostPoolFailAfter = 0;
    HOST_CHECK(Lg110CreateProcess(&State, &Process) == STATUS_NO_MEMORY);
    HOST_CHECK(!Process.hKmdProcess && !State.ObjectCount);
    HOST_CHECK(Lg110CreateProcess(&State, &Process) == STATUS_SUCCESS);
    Device.hKmdProcess = Process.hKmdProcess;
    HOST_CHECK(Lg110CreateDevice(&Other, &Device) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110DestroyProcess(&Other, Process.hKmdProcess) == STATUS_INVALID_PARAMETER);
    Device.Pasid = 1;
    HOST_CHECK(Lg110CreateDevice(&State, &Device) == STATUS_NOT_SUPPORTED);
    Device.Pasid = 0;
    Device.Flags.GdiDevice = 1;
    HOST_CHECK(Lg110CreateDevice(&State, &Device) == STATUS_NOT_SUPPORTED);
    Device.Flags.Value = 0;
    HostPoolFailAfter = 0;
    HOST_CHECK(Lg110CreateDevice(&State, &Device) == STATUS_NO_MEMORY);
    HOST_CHECK(Device.hDevice == &Device && State.ObjectCount == 1);
    HOST_CHECK(Lg110CreateDevice(&State, &Device) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyContext(Device.hDevice) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110CreateContext(Process.hKmdProcess, &Context) == STATUS_INVALID_PARAMETER);
    Context.Flags.VirtualAddressing = 0;
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_NOT_SUPPORTED);
    Context.Flags.VirtualAddressing = 1;
    Context.Flags.GdiContext = 1;
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_NOT_SUPPORTED);
    Context.Flags.GdiContext = 0;
    Context.Flags.HwQueueSupported = 1;
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_NOT_SUPPORTED);
    Context.Flags.HwQueueSupported = 0;
    Context.NodeOrdinal = 1;
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_INVALID_PARAMETER);
    Context.NodeOrdinal = 0;
    Context.EngineAffinity = 2;
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_INVALID_PARAMETER);
    Context.EngineAffinity = 1;
    Context.PrivateDriverDataSize = 4;
    Context.pPrivateDriverData = &Adapter;
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_GRAPHICS_DRIVER_MISMATCH);
    Context.PrivateDriverDataSize = 0;
    Context.pPrivateDriverData = NULL;
    Context.ContextInfo.DmaBufferSize = 17;
    HostPoolFailAfter = 0;
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_NO_MEMORY);
    HOST_CHECK(Context.hContext == &Context && Context.ContextInfo.DmaBufferSize == 17 && State.ObjectCount == 2);
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_SUCCESS);
    CloseCopy();
    HOST_CHECK(!State.ObjectCount);
}

static VOID
Reject(DXGKARG_SUBMITCOMMANDVIRTUAL Args)
{
    LG110_COPY_SUBMISSION Copy;
    RtlFillMemory(&Copy, sizeof(Copy), 0xff);
    HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Args, &Copy) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(!Copy.hKmdContext && !Copy.hKmdProcess && !Copy.IbVa);
}

static VOID
CheckSubmitFailures(VOID)
{
    LG110_COPY_SUBMISSION Copy;
    DXGKARG_SUBMITCOMMANDVIRTUAL Args;
    DXGKARG_SETROOTPAGETABLE Bad;
    UINT Index;
    const UINT Sizes[] = {0, 32, 63, 65, 68, 80, LG110_COPY_IB_BYTES + 32, MAXULONG};
    const ULONGLONG Addresses[] = {0, (1ULL << 20) - 256, (1ULL << 20) + 32,
                                  (1ULL << 40) - (1ULL << 20) - 256, MAXULONGLONG - 255};

    CreateCopy();
    Lg110SetRootPageTable(&Other, &Root);
    Reject(Submit);
    Lg110SetRootPageTable(&State, &Root);
    Bad = Root;
    Bad.Address.SegmentId = 0;
    Lg110SetRootPageTable(&State, &Bad);
    Reject(Submit);
    Bad.Address.SegmentId = 2;
    Lg110SetRootPageTable(&State, &Bad);
    Reject(Submit);
    Bad = Root;
    Bad.NumEntries = 16;
    Lg110SetRootPageTable(&State, &Bad);
    Reject(Submit);
    Bad.NumEntries = 1025;
    Lg110SetRootPageTable(&State, &Bad);
    Reject(Submit);
    Bad = Root;
    Bad.Address.SegmentOffset = Adapter.Segment.Cpu.Length - 8192;
    Lg110SetRootPageTable(&State, &Bad);
    HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Submit, &Copy) == STATUS_SUCCESS);
    HOST_CHECK(Copy.RootAddress.SegmentOffset == Bad.Address.SegmentOffset);
    HOST_CHECK(Copy.RootGpuAddress == Adapter.Segment.DcAddress + Adapter.Segment.Cpu.Length - 8192);
    Lg110ReleaseCopySubmission(&Copy);
    Bad.Address.SegmentOffset += 4096;
    Lg110SetRootPageTable(&State, &Bad);
    Reject(Submit);
    Bad.Address.SegmentOffset = MAXULONGLONG - 4095;
    Lg110SetRootPageTable(&State, &Bad);
    Reject(Submit);
    Bad.Address.SegmentOffset = 2048;
    Lg110SetRootPageTable(&State, &Bad);
    Reject(Submit);
    Lg110SetRootPageTable(&State, &Root);
    Bad = Root;
    Bad.NumEntries = 0;
    Lg110SetRootPageTable(&State, &Bad);
    Reject(Submit);
    Lg110SetRootPageTable(&State, &Root);
    HOST_CHECK(Lg110ReferenceCopySubmission(&Other, &Submit, &Copy) == STATUS_INVALID_PARAMETER);
    Args = Submit;
    Args.hContext = Device.hDevice;
    Reject(Args);
    Args.hContext = (HANDLE)(ULONG_PTR)1;
    Reject(Args);
    Args = Submit;
    Args.NodeOrdinal = 1;
    Reject(Args);
    Args = Submit;
    Args.EngineOrdinal = 1;
    Reject(Args);
    Args = Submit;
    Args.SubmissionFenceId = 0;
    Reject(Args);
    Args = Submit;
    Args.DmaBufferUmdPrivateDataSize = 1;
    Reject(Args);
    Args = Submit;
    Args.DmaBufferPrivateDataSize = 1;
    Reject(Args);
    Args = Submit;
    Args.pDmaBufferPrivateData = &Device;
    Reject(Args);
    Args = Submit;
    Args.Flags.Paging = 1;
    Reject(Args);
    Args.Flags.Value = 0;
    Args.Flags.NullRendering = 1;
    Reject(Args);
    Args.Flags.Value = 0;
    Args.Flags.RedirectedPresent = 1;
    Reject(Args);
    Args = Submit;
    for (Index = 0; Index < RTL_NUMBER_OF(Sizes); ++Index)
    {
        Args.DmaBufferSize = Sizes[Index];
        Reject(Args);
    }
    Args.DmaBufferSize = 288;
    for (Index = 0; Index < RTL_NUMBER_OF(Addresses); ++Index)
    {
        Args.DmaBufferVirtualAddress = Addresses[Index];
        Reject(Args);
    }
    HostIrql = APC_LEVEL;
    Reject(Submit);
    HOST_CHECK(Lg110DestroyDevice(Device.hDevice) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110DestroyContext(Context.hContext) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110DestroyProcess(&State, Process.hKmdProcess) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    CloseCopy();
    HOST_CHECK(!State.ObjectCount);
}

static VOID
CheckParentTeardown(VOID)
{
    DXGKARG_CREATECONTEXT Sibling;
    LG110_COPY_SUBMISSION Copy;

    CreateCopy();
    Sibling = Context;
    Sibling.hContext = &Sibling;
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Sibling) == STATUS_SUCCESS);
    Lg110SetRootPageTable(&State, &Root);
    Submit.hContext = Sibling.hContext;
    Reject(Submit);
    Submit.hContext = Context.hContext;
    HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Submit, &Copy) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyProcess(&State, Process.hKmdProcess) == STATUS_SUCCESS);
    HOST_CHECK(!Lg110GetDeviceAdapter(Device.hDevice));
    Reject(Submit);
    HOST_CHECK(Lg110CreateDevice(&State, &Device) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Context) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110DestroyDevice(Device.hDevice) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyContext(Sibling.hContext) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyContext(Context.hContext) == STATUS_SUCCESS);
    HOST_CHECK(State.ObjectCount == 3 && IsListEmpty(&State.Objects));
    Lg110ReleaseCopySubmission(&Copy);
    HOST_CHECK(!State.ObjectCount);
}

static VOID
CheckBulkRetirement(VOID)
{
    LG110_CONTEXT_STATE Empty = {0};
    LG110_COPY_SUBMISSION First, Second;
    DXGKARG_CREATECONTEXT Sibling;
    DXGKARG_CREATEPROCESS Extra = {0};
    ULONG Freed;

    HOST_CHECK(Lg110RetireContextState(&Empty) == STATUS_SUCCESS);
    CreateCopy();
    Sibling = Context;
    Sibling.hContext = &Sibling;
    HOST_CHECK(Lg110CreateContext(Device.hDevice, &Sibling) == STATUS_SUCCESS);
    Extra.hDxgkProcess = &Extra;
    HOST_CHECK(Lg110CreateProcess(&State, &Extra) == STATUS_SUCCESS);
    Lg110SetRootPageTable(&State, &Root);
    HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Submit, &First) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyContext(Context.hContext) == STATUS_SUCCESS);
    Root.hContext = Submit.hContext = Sibling.hContext;
    Lg110SetRootPageTable(&State, &Root);
    HostIrql = APC_LEVEL;
    HOST_CHECK(Lg110RetireContextState(&State) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Lg110ReferenceCopySubmission(&State, &Submit, &Second) == STATUS_SUCCESS);
    HOST_CHECK(State.ObjectCount == 5);
    Freed = HostPoolFrees;
    HostPoolFailAfter = 0;
    HOST_CHECK(Lg110RetireContextState(&State) == STATUS_DEVICE_BUSY);
    HOST_CHECK(!HostPoolFailAfter && HostPoolFrees == Freed + 1);
    HostPoolFailAfter = -1;
    HOST_CHECK(IsListEmpty(&State.Objects) && State.ObjectCount == 4);
    HOST_CHECK(!Lg110GetDeviceAdapter(Device.hDevice));
    Reject(Submit);
    HOST_CHECK(Lg110DestroyContext(Sibling.hContext) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110DestroyDevice(Device.hDevice) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110DestroyProcess(&State, Process.hKmdProcess) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110CreateProcess(&State, &Extra) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = DISPATCH_LEVEL;
    Lg110ReleaseCopySubmission(&Second);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(State.ObjectCount == 3 && HostPoolFrees == Freed + 2);
    HOST_CHECK(Lg110RetireContextState(&State) == STATUS_DEVICE_BUSY);
    HostIrql = DISPATCH_LEVEL;
    Lg110ReleaseCopySubmission(&First);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(!State.ObjectCount && HostPoolFrees == Freed + 5);
    HOST_CHECK(Lg110RetireContextState(&State) == STATUS_SUCCESS);
    HOST_CHECK(Lg110RetireContextState(&Other) == STATUS_SUCCESS);
    HOST_CHECK(Lg110CreateProcess(&Other, &Extra) == STATUS_INVALID_DEVICE_STATE);
    CreateCopy();
    HOST_CHECK(Lg110RetireContextState(&State) == STATUS_SUCCESS);
    HOST_CHECK(!State.ObjectCount && IsListEmpty(&State.Objects));
}

int main(void)
{
    CheckSubmissionLifetime();
    CheckPagingStartup();
    CheckAdapterContract();
    CheckCreateFailures();
    CheckSubmitFailures();
    CheckParentTeardown();
    CheckBulkRetirement();
    HOST_CHECK(HostPoolAllocations == HostPoolFrees);
    return HOST_CHECK_DONE();
}
