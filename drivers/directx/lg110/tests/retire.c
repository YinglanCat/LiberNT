/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Exercise CreateAllocation2 aliases and VidMm retirement of resident allocations
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "../residency.h"
#include "../../../../dll/directx/lg110/lg110_packets.h"
#include <hostrt.h>

#define AUTO_VA (1ULL << 32u)
#define IB_VA (AUTO_VA + (ULONGLONG)LG110_COPY_IB_BYTES)
#define DST_VA (IB_VA + (ULONGLONG)LG110_COPY_IB_BYTES)
#define IB_OFFSET 0x4000u
#define DST_OFFSET (IB_OFFSET + LG110_COPY_IB_BYTES)

static LG110_COPY_ADAPTER Adapter;
static LG110_RESIDENCY State;
static ULONGLONG Vram[(1u << 20u) / 8];
static LG110_LAYOUT Layouts[] = {{LG110_LAYOUT_COPY_IB, 0, 0, 0, LG110_COPY_IB_BYTES},
                                 {LG110_LAYOUT_BGRA8, 64, 64, 256, LG110_LAYOUT_PAGE}};
static HANDLE Handles[2];
static ULONG Calls;

static NTSTATUS
Execute(PVOID Context, const LG110_XDMA_REQUEST *Request, LG110_COPY_RESULT *Result)
{
    HOST_CHECK(Context == &State && KeReadStateMutex(&State.Mutex) == 0);
    HOST_CHECK(Request->Operation == Lg110XdmaFill && Request->Bytes == LG110_LAYOUT_PAGE);
    HOST_CHECK(Request->Ib.Mapping->Backing == Handles[0] && !Request->Ib.Mapping->Writable);
    HOST_CHECK(Request->Destination.Mapping->Backing == Handles[1] && Request->Destination.Mapping->Writable);
    ++Calls;
    return STATUS_SUCCESS;
}

static NTSTATUS
Place(LG110_RESIDENCY *Owner, HANDLE Handle, ULONG Offset, BOOLEAN Resident)
{
    DXGKARG_BUILDPAGINGBUFFER Args = {0};
    Args.Operation = DXGK_OPERATION_NOTIFY_RESIDENCY;
    Args.NotifyResidency.hAllocation = Handle;
    Args.NotifyResidency.Resident = Resident;
    Args.NotifyResidency.PhysicalAddress.SegmentId = Resident ? 1 : 0;
    Args.NotifyResidency.PhysicalAddress.SegmentOffset = Offset;
    return Lg110BuildResidentPagingBuffer(Owner, &Args);
}

static NTSTATUS
Map(HANDLE Process, ULONG Slot, ULONGLONG Va, BOOLEAN ReadOnly)
{
    DXGKARG_BUILDPAGINGBUFFER Args = {0};
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update = &Args.UpdatePageTable;
    DXGK_PTE Entries[LG110_COPY_IB_BYTES / 4096] = {0};
    ULONG Packet[16], Offset = Slot ? DST_OFFSET : IB_OFFSET;
    NTSTATUS Status;

    Args.Operation = DXGK_OPERATION_UPDATE_PAGE_TABLE;
    Args.pDmaBuffer = Packet;
    Args.DmaSize = sizeof(Packet);
    Update->UpdateMode = DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;
    Update->PageTableAddress.GpuPhysical.SegmentId = 1;
    Update->PageTableAddress.GpuPhysical.SegmentOffset = 0x3000;
    Update->hProcess = Process;
    Update->hAllocation = Handles[Slot];
    Update->FirstPteVirtualAddress = Va;
    Update->StartIndex = (ULONG)(Va >> 12u) & 511u;
    Update->NumPageTableEntries = Layouts[Slot].Bytes / 4096;
    Update->pPageTableEntries = Entries;
    for (ULONG Index = 0; Index < Update->NumPageTableEntries; ++Index)
    {
        Entries[Index].Valid = 1;
        Entries[Index].Segment = 1;
        Entries[Index].PageAddress = Offset / 4096 + Index;
        Entries[Index].ReadOnly = ReadOnly;
    }
    Status = Lg110BuildResidentPagingBuffer(&State, &Args);
    if (Status == STATUS_SUCCESS)
    {
        HOST_CHECK(Args.pDmaBuffer == Packet + RTL_NUMBER_OF(Packet));
        for (ULONG Index = 0; Index < Update->NumPageTableEntries; ++Index)
            Vram[0x3000 / 8 + Update->StartIndex + Index] =
                Adapter.Segment.DcAddress + Offset + Index * 4096ULL + (ReadOnly ? 1 : 9);
    }
    return Status;
}

static NTSTATUS
Publish(HANDLE Process)
{
    DXGKARG_BUILDPAGINGBUFFER Args = {0};
    Args.Operation = DXGK_OPERATION_FLUSH_TLB;
    Args.FlushTlb.hProcess = Process;
    Args.FlushTlb.RootPageTableAddress.SegmentId = 1;
    return Lg110BuildResidentPagingBuffer(&State, &Args);
}

static NTSTATUS
Submit(ULONGLONG Va)
{
    LG110_COPY_SUBMISSION Copy = {0};
    LG110_COPY_RESULT Result;
    Copy.hKmdProcess = &State;
    Copy.RootEntries = 1024;
    Copy.RootAddress.SegmentId = 1;
    Copy.RootGpuAddress = Adapter.Segment.DcAddress;
    Copy.IbVa = Va;
    Copy.WordCount = 16;
    return Lg110ExecuteResidentCopy(&State, &Copy, &Result);
}

static VOID
CheckAliases(VOID)
{
    LG110_GPU_SPAN Destination = {DST_VA, LG110_LAYOUT_PAGE};
    uint32_t *Ib = (uint32_t *)&Vram[IB_OFFSET / 8];
    Vram[AUTO_VA >> 30u] = Adapter.Segment.DcAddress + 0x2001;
    Vram[0x2000 / 8] = Adapter.Segment.DcAddress + 0x3001;
    HOST_CHECK(Lg110BuildXdmaFill(Ib, 16, Destination, 0xaaff0011, LG110_LAYOUT_PAGE) == 16);
    HOST_CHECK(Map(&State, 0, AUTO_VA, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Map(&State, 1, DST_VA, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Publish(&State) == STATUS_SUCCESS);
    HOST_CHECK(Submit(AUTO_VA) == STATUS_INVALID_PARAMETER && Calls == 0);
    HOST_CHECK(Map(&State, 0, IB_VA, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Publish(&State) == STATUS_SUCCESS);
    HOST_CHECK(Submit(IB_VA) == STATUS_SUCCESS && Calls == 1);
    HOST_CHECK(Submit(AUTO_VA) == STATUS_INVALID_PARAMETER && Calls == 1);
    HOST_CHECK(Map(&State, 0, IB_VA, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Publish(&State) == STATUS_SUCCESS);
    HOST_CHECK(Submit(IB_VA) == STATUS_INVALID_PARAMETER && Calls == 1);
    HOST_CHECK(Map(&State, 0, IB_VA, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Publish(&State) == STATUS_SUCCESS);
    HOST_CHECK(Submit(IB_VA) == STATUS_SUCCESS && Calls == 2);
}

static PVOID APIENTRY
Lookup(const DXGKARGCB_GETHANDLEDATA *Request)
{
    HOST_CHECK(Request->Type == DXGK_HANDLE_ALLOCATION && Request->hObject == 71);
    return Handles[1];
}

static VOID
CheckRetirement(VOID)
{
    DXGKARG_DESTROYALLOCATION Destroy = {0};
    DXGKARG_OPENALLOCATION Open = {0};
    DXGK_OPENALLOCATIONINFO Info = {0};
    DXGKARG_CLOSEALLOCATION Close = {0};
    LG110_RESIDENCY Other;
    HANDLE List[] = {Handles[0], Handles[1]};

    Destroy.NumAllocations = RTL_NUMBER_OF(List);
    Destroy.pAllocationList = List;
    HOST_CHECK(Lg110InitializeResidency(&Other, &Adapter, (volatile ULONG *)Vram, Execute, &Other) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyResidentAllocation(NULL, &Destroy) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110DestroyResidentAllocation(&State, NULL) == STATUS_INVALID_PARAMETER);
    HostIrql = APC_LEVEL;
    HOST_CHECK(Lg110DestroyResidentAllocation(&State, &Destroy) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    List[1] = List[0];
    HOST_CHECK(Lg110DestroyResidentAllocation(&State, &Destroy) == STATUS_INVALID_PARAMETER);
    List[1] = Handles[1];
    HOST_CHECK(Lg110DestroyAllocation(&Destroy) == STATUS_DEVICE_BUSY);
    Open.NumAllocations = 1;
    Open.pOpenAllocation = &Info;
    Info.hAllocation = 71;
    Info.pPrivateDriverData = Layouts + 1;
    Info.PrivateDriverDataSize = sizeof(Layouts[1]);
    HOST_CHECK(Lg110OpenAllocation(Lookup, &Open) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyResidentAllocation(&State, &Destroy) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Submit(IB_VA) == STATUS_SUCCESS && Calls == 3);
    Close.NumAllocations = 1;
    Close.pOpenHandleList = &Info.hDeviceSpecificAllocation;
    HOST_CHECK(Lg110CloseAllocation(&Close) == STATUS_SUCCESS);
    HOST_CHECK(Place(&State, Handles[1], 0, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Place(&Other, Handles[1], DST_OFFSET, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Lg110DestroyResidentAllocation(&State, &Destroy) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Place(&Other, Handles[1], 0, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Place(&State, Handles[1], DST_OFFSET, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Map(&State, 1, DST_VA, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Publish(&State) == STATUS_SUCCESS);
    HOST_CHECK(Submit(IB_VA) == STATUS_SUCCESS && Calls == 4);
    HOST_CHECK(Map(&Other, 0, IB_VA, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(KeReadStateMutex(&State.Mutex) == 1);
    HostPoolFailAfter = 0;
    HOST_CHECK(Lg110DestroyResidentAllocation(&State, &Destroy) == STATUS_SUCCESS);
    HostPoolFailAfter = -1;
    HOST_CHECK(IsListEmpty(&State.Residents) && IsListEmpty(&State.Processes));
    HOST_CHECK(KeReadStateMutex(&State.Mutex) == 1);
    HOST_CHECK(Submit(IB_VA) == STATUS_INVALID_PARAMETER && Calls == 4);
}

static VOID
CreatePair(VOID)
{
    DXGK_ALLOCATIONINFO Infos[2] = {0};
    DXGKARG_CREATEALLOCATION Create = {0};
    Create.NumAllocations = RTL_NUMBER_OF(Infos);
    Create.pAllocationInfo = Infos;
    for (ULONG Index = 0; Index < Create.NumAllocations; ++Index)
    {
        Infos[Index].pPrivateDriverData = Layouts + Index;
        Infos[Index].PrivateDriverDataSize = sizeof(Layouts[Index]);
    }
    HOST_CHECK(Lg110CreateAllocation(1, sizeof(Vram), &Create) == STATUS_SUCCESS);
    Handles[0] = Infos[0].hAllocation;
    Handles[1] = Infos[1].hAllocation;
    HOST_CHECK(Place(&State, Handles[0], IB_OFFSET, TRUE) == STATUS_SUCCESS);
}

static VOID
CheckMixedBatch(VOID)
{
    DXGKARG_DESTROYALLOCATION Destroy = {0};
    CreatePair();
    HOST_CHECK(Map(&State, 0, IB_VA, TRUE) == STATUS_SUCCESS);
    Destroy.NumAllocations = RTL_NUMBER_OF(Handles);
    Destroy.pAllocationList = Handles;
    HOST_CHECK(Lg110DestroyResidentAllocation(&State, &Destroy) == STATUS_SUCCESS);
    HOST_CHECK(IsListEmpty(&State.Residents) && IsListEmpty(&State.Processes));
}

int main(void)
{
    Adapter.DeviceHandle = &Adapter;
    Adapter.Resources.Bar0.Base.QuadPart = 0x10000;
    Adapter.Resources.Bar0.Length = 256;
    Adapter.Resources.Bar4.Base.QuadPart = 0x20000;
    Adapter.Resources.Bar4.Length = 65536;
    Adapter.Resources.Vram.Base.QuadPart = 1ULL << 32u;
    Adapter.Resources.Vram.Length = 256u << 20u;
    Adapter.Gop = Adapter.Resources.Vram;
    Adapter.Gop.Length = 8u << 20u;
    Adapter.GpuPageBytes = 4096;
    HOST_CHECK(Lg110FindVram(&Adapter.Resources, &Adapter.Gop, NULL, 0, sizeof(Vram), LG110_LAYOUT_PAGE,
                            &Adapter.Segment) == STATUS_SUCCESS);
    HOST_CHECK(Lg110InitializeResidency(&State, &Adapter, (volatile ULONG *)Vram, Execute, &State) == STATUS_SUCCESS);
    CreatePair();
    HOST_CHECK(Place(&State, Handles[1], DST_OFFSET, TRUE) == STATUS_SUCCESS);
    CheckAliases();
    CheckRetirement();
    CheckMixedBatch();
    HOST_CHECK(HostPoolAllocations == HostPoolFrees);
    return HOST_CHECK_DONE();
}
