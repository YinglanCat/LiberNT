/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Route WDDM adapter, allocation, context and COPY calls through one owner
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "render.h"

static NTSTATUS
ReadVram(LG110_RESIDENCY *State, ULONG Offset, ULONG Bytes, PVOID Output)
{
    LG110_RENDER *Render = CONTAINING_RECORD(State, LG110_RENDER, Residency);
    return Lg110ReadVram(Render->Queue, &Render->PagingDma, Offset, Bytes, Output);
}

static NTSTATUS
Execute(PVOID Context, const LG110_COPY_SUBMISSION *Submission, LG110_COPY_RESULT *Result)
{
    LG110_RENDER *Render = Context;
    if (Submission->Paging)
        return Lg110ExecutePaging(Render->Queue, &Render->Residency, Submission, &Render->PagingDma, Result);
    return Lg110ExecuteResidentCopy(&Render->Residency, Submission, Result);
}

NTSTATUS
Lg110InitializeRender(LG110_RENDER *Render, LG110_COPY_QUEUE *Queue, const volatile ULONG *Segment,
                      const DXGKRNL_INTERFACE *Dxgk, ULONG MessageNumber)
{
    NTSTATUS Status;
    if (!Render || !Queue || !Queue->Adapter || !Queue->Ring || !Queue->EngineMutex || !Queue->Cpu ||
        !Queue->Quiesce || !Queue->CheckInterrupts || !Dxgk ||
        Dxgk->Size < RTL_SIZEOF_THROUGH_FIELD(DXGKRNL_INTERFACE, DxgkCbGetHandleData) ||
        !Dxgk->DxgkCbGetHandleData || Dxgk->DeviceHandle != Queue->Adapter->DeviceHandle ||
        Queue->Ring->Phase != Lg110RingReady || Queue->Ring->Graphics ||
        Queue->Ring->Memory.GartBytes != (128u << 20) || Queue->Vmid != 2 || Queue->Pasid == 3 ||
        !Queue->Pasid || Queue->Pasid > MAXUSHORT)
        return STATUS_INVALID_PARAMETER;
    Status = Lg110InitializeContextState(&Render->Objects, Render, Queue->Adapter);
    if (Status != STATUS_SUCCESS)
        return Status;
    Status = Lg110InitializeResidency(&Render->Residency, Queue->Adapter, Segment, Lg110ExecutePrivateCopy, Queue);
    if (Status != STATUS_SUCCESS)
        return Status;
    Status = Lg110InitializeSubmitState(&Render->Submit, &Render->Objects, Dxgk, MessageNumber,
                                        Render, Execute, NULL);
    if (Status == STATUS_SUCCESS)
    {
        Render->Queue = Queue;
        Render->Residency.ExecuteRect = Lg110ExecutePrivateRect;
        Render->Residency.Read = ReadVram;
        Render->GetHandleData = Dxgk->DxgkCbGetHandleData;
    }
    return Status;
}

static NTSTATUS APIENTRY
QueryAdapter(HANDLE Handle, const DXGKARG_QUERYADAPTERINFO *Args)
{
    LG110_RENDER *Render = Handle;
    return Lg110QueryAdapterInfo((HANDLE)Render->Queue->Adapter, Args);
}

static NTSTATUS APIENTRY
GetMetadata(HANDLE Handle, UINT Node, DXGKARG_GETNODEMETADATA *Args)
{
    LG110_RENDER *Render = Handle;
    return Lg110GetNodeMetadata((HANDLE)Render->Queue->Adapter, Node, Args);
}

static NTSTATUS APIENTRY
CreateAllocation(HANDLE Handle, DXGKARG_CREATEALLOCATION *Args)
{
    LG110_RENDER *Render = Handle;
    return Lg110CreateAllocation(LG110_COPY_SEGMENT_ID, Render->Objects.SegmentBytes, Args);
}

static NTSTATUS APIENTRY
DestroyAllocation(HANDLE Handle, const DXGKARG_DESTROYALLOCATION *Args)
{
    LG110_RENDER *Render = Handle;
    return Lg110DestroyResidentAllocation(&Render->Residency, Args);
}

static NTSTATUS APIENTRY
OpenAllocation(HANDLE Device, const DXGKARG_OPENALLOCATION *Args)
{
    LG110_RENDER *Render = Lg110GetDeviceAdapter(Device);
    return Render ? Lg110OpenAllocation(Render->GetHandleData, Args) : STATUS_INVALID_PARAMETER;
}

static NTSTATUS APIENTRY
CloseAllocation(HANDLE Device, const DXGKARG_CLOSEALLOCATION *Args)
{
    return Device ? Lg110CloseAllocation(Args) : STATUS_INVALID_PARAMETER;
}

static NTSTATUS APIENTRY
CreateProcess(HANDLE Handle, DXGKARG_CREATEPROCESS *Args)
{
    LG110_RENDER *Render = Handle;
    return Lg110CreateProcess(&Render->Objects, Args);
}

static NTSTATUS APIENTRY
DestroyProcess(HANDLE Handle, HANDLE Process)
{
    LG110_RENDER *Render = Handle;
    NTSTATUS Status = Lg110ForgetProcess(&Render->Residency, Process);
    return Status == STATUS_SUCCESS ? Lg110DestroyProcess(&Render->Objects, Process) : Status;
}

static NTSTATUS APIENTRY
CreateDevice(HANDLE Handle, DXGKARG_CREATEDEVICE *Args)
{
    LG110_RENDER *Render = Handle;
    return Lg110CreateDevice(&Render->Objects, Args);
}

static SIZE_T APIENTRY
RootSize(HANDLE Handle, DXGKARG_GETROOTPAGETABLESIZE *Args)
{
    if (!Handle || !Args || Args->PhysicalAdapterIndex || !Args->NumberOfPte || Args->NumberOfPte > 1024)
        return 0;
    Args->NumberOfPte = 1024;
    return 1024 * sizeof(ULONGLONG);
}

static VOID APIENTRY
SetRoot(HANDLE Handle, const DXGKARG_SETROOTPAGETABLE *Args)
{
    LG110_RENDER *Render = Handle;
    Lg110SetRootPageTable(&Render->Objects, Args);
}

NTSTATUS APIENTRY
Lg110RenderBuildPaging(HANDLE Handle, DXGKARG_BUILDPAGINGBUFFER *Args)
{
    LG110_RENDER *Render = Handle;
    LG110_PAGING_IB Ib = {0};
    ULONG Offset;
    PUCHAR Cursor;
    NTSTATUS Status;

    if (!Args || !Args->DmaBufferGpuVirtualAddress)
        return Lg110BuildResidentPagingBuffer(&Render->Residency, Args);
    Offset = Args->DmaBufferWriteOffset;
    Cursor = Args->pDmaBuffer;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !Args->hSystemContext ||
        !Args->pDmaBufferPrivateData || Args->DmaBufferPrivateDataSize != sizeof(LG110_PAGING_PRIVATE) ||
        Offset > LG110_PAGING_IB_BYTES || Args->DmaSize > LG110_PAGING_IB_BYTES - Offset ||
        (ULONG_PTR)Cursor < (ULONG_PTR)MM_SYSTEM_RANGE_START + Offset ||
        (((ULONG_PTR)Cursor - Offset) & 4095) || (Args->DmaBufferGpuVirtualAddress & 4095))
        return STATUS_INVALID_PARAMETER;
    if (Offset)
    {
        RtlCopyMemory(&Ib, Args->pDmaBufferPrivateData, sizeof(Ib));
        if (Ib.Cpu != Cursor - Offset || Ib.Bytes != Offset || Ib.Va != Args->DmaBufferGpuVirtualAddress || Ib.Context != Args->hSystemContext)
            return STATUS_INVALID_PARAMETER;
    }
    else
    {
        Ib.Cpu = Cursor;
        Ib.Va = Args->DmaBufferGpuVirtualAddress;
        Ib.Physical = MmGetPhysicalAddress(Cursor).QuadPart;
        Ib.Context = Args->hSystemContext;
        if (!Ib.Physical || (Ib.Physical & 4095))
            return STATUS_INVALID_PARAMETER;
    }
    Status = Lg110BuildResidentPagingBuffer(&Render->Residency, Args);
    if ((Status == STATUS_SUCCESS || Status == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) && Args->pDmaBuffer != Cursor)
    {
        Ib.Bytes = Offset + (ULONG)((PUCHAR)Args->pDmaBuffer - Cursor);
        RtlCopyMemory(Args->pDmaBufferPrivateData, &Ib, sizeof(Ib));
    }
    return Status;
}

static NTSTATUS APIENTRY
SubmitVirtual(HANDLE Handle, const DXGKARG_SUBMITCOMMANDVIRTUAL *Args)
{
    LG110_RENDER *Render = Handle;
    return Lg110SubmitCommandVirtual(&Render->Submit, Args);
}

static NTSTATUS APIENTRY
QueryFence(HANDLE Handle, DXGKARG_QUERYCURRENTFENCE *Args)
{
    LG110_RENDER *Render = Handle;
    return Lg110QueryCurrentFence(&Render->Submit, Args);
}

static VOID APIENTRY
RenderDpc(PVOID Handle)
{
    LG110_RENDER *Render = Handle;
    Lg110SubmitDpcRoutine(&Render->Submit);
}

VOID
Lg110InstallRenderCallbacks(DRIVER_INITIALIZATION_DATA *Init)
{
    Init->DxgkDdiQueryAdapterInfo = QueryAdapter;
    Init->DxgkDdiGetNodeMetadata = GetMetadata;
    Init->DxgkDdiCreateAllocation = CreateAllocation;
    Init->DxgkDdiDestroyAllocation = DestroyAllocation;
    Init->DxgkDdiOpenAllocation = OpenAllocation;
    Init->DxgkDdiCloseAllocation = CloseAllocation;
    Init->DxgkDdiCreateProcess = CreateProcess;
    Init->DxgkDdiDestroyProcess = DestroyProcess;
    Init->DxgkDdiCreateDevice = CreateDevice;
    Init->DxgkDdiDestroyDevice = Lg110DestroyDevice;
    Init->DxgkDdiCreateContext = Lg110CreateContext;
    Init->DxgkDdiDestroyContext = Lg110DestroyContext;
    Init->DxgkDdiGetRootPageTableSize = RootSize;
    Init->DxgkDdiSetRootPageTable = SetRoot;
    Init->DxgkDdiBuildPagingBuffer = Lg110RenderBuildPaging;
    Init->DxgkDdiSubmitCommandVirtual = SubmitVirtual;
    Init->DxgkDdiQueryCurrentFence = QueryFence;
    Init->DxgkDdiDpcRoutine = RenderDpc;
}
