/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Validate private LG110 layouts and manage VidMm allocation handles
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "allocation.h"

#define LG110_OPEN_TAG       'o01L'

static BOOLEAN
Lg110ReadLayout(const VOID *Data, UINT Bytes, LG110_LAYOUT *Layout)
{
    if (!Data || Bytes != sizeof(*Layout))
        return FALSE;
    RtlCopyMemory(Layout, Data, sizeof(*Layout));
    return Lg110ValidLayout(Layout) != 0;
}

_IRQL_requires_(PASSIVE_LEVEL)
VOID
Lg110FreeAllocation(LG110_ALLOCATION *Allocation)
{
    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(Allocation->Magic == LG110_ALLOCATION_TAG);
    ASSERT(!Allocation->ResidentLink.Flink);
    ASSERT(!Allocation->ResidentLink.Blink);
    ASSERT(!Allocation->OpenCount);
    Allocation->Magic = 0;
    ExFreePoolWithTag(Allocation, LG110_ALLOCATION_TAG);
}

static VOID
Lg110FreeBinding(LG110_OPEN_ALLOCATION *Binding)
{
    Binding->Magic = 0;
    InterlockedDecrement(&Binding->Allocation->OpenCount);
    ExFreePoolWithTag(Binding, LG110_OPEN_TAG);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110CreateAllocation(ULONG SegmentId, ULONGLONG SegmentBytes, DXGKARG_CREATEALLOCATION *Args)
{
    DXGK_ALLOCATIONINFO *Infos;
    ULONG Index, Mask;
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Args || !Args->NumAllocations || !Args->pAllocationInfo || Args->Flags.Reserved ||
        Args->hResource || Args->PrivateDriverDataSize || !SegmentId || SegmentId > 31 || !SegmentBytes)
        return STATUS_INVALID_PARAMETER;

    Mask = 1u << (SegmentId - 1);
    Infos = Args->pAllocationInfo;
    for (Index = 0; Index < Args->NumAllocations; ++Index)
        Infos[Index].hAllocation = NULL;
    for (Index = 0; Index < Args->NumAllocations; ++Index)
    {
        LG110_ALLOCATION *Allocation;
        LG110_LAYOUT Layout;
        DXGK_ALLOCATIONINFO *Info = &Infos[Index];

        if (Info->FlagsWddm2.Value ||
            !Lg110ReadLayout(Info->pPrivateDriverData, Info->PrivateDriverDataSize, &Layout))
        {
            Status = STATUS_INVALID_PARAMETER;
            goto Rollback;
        }
        if (Layout.Bytes > SegmentBytes)
        {
            Status = STATUS_GRAPHICS_NO_VIDEO_MEMORY;
            goto Rollback;
        }
        Allocation = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*Allocation), LG110_ALLOCATION_TAG);
        if (!Allocation)
        {
            Status = STATUS_NO_MEMORY;
            goto Rollback;
        }
        Allocation->Magic = LG110_ALLOCATION_TAG;
        Allocation->Layout = Layout;
        Allocation->SegmentId = SegmentId;
        Info->hAllocation = Allocation;
    }

    for (Index = 0; Index < Args->NumAllocations; ++Index)
    {
        DXGK_ALLOCATIONINFO *Info = &Infos[Index];
        const LG110_ALLOCATION *Allocation = Info->hAllocation;
        DXGK_ALLOCATIONINFO Result = {0};

        Result.pPrivateDriverData = Info->pPrivateDriverData;
        Result.PrivateDriverDataSize = Info->PrivateDriverDataSize;
        Result.hAllocation = Info->hAllocation;
        Result.Size = Allocation->Layout.Bytes;
        Result.Alignment = LG110_LAYOUT_PAGE;
        Result.PreferredSegment.SegmentId0 = SegmentId;
        Result.SupportedReadSegmentSet = Mask;
        Result.SupportedWriteSegmentSet = Mask;
        Result.FlagsWddm2.CpuVisible = TRUE;
        Result.FlagsWddm2.ExplicitResidencyNotification = TRUE;
        Result.AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
        *Info = Result;
    }
    return STATUS_SUCCESS;

Rollback:
    while (Index)
    {
        --Index;
        Lg110FreeAllocation(Infos[Index].hAllocation);
        Infos[Index].hAllocation = NULL;
    }
    return Status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110OpenAllocation(DXGKCB_GETHANDLEDATA GetHandleData, const DXGKARG_OPENALLOCATION *Args)
{
    DXGK_OPENALLOCATIONINFO *Infos;
    ULONG Index;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Args || !GetHandleData || !Args->NumAllocations || !Args->pOpenAllocation ||
        Args->Flags.Reserved || Args->PrivateDriverSize || Args->SubresourceIndex)
        return STATUS_INVALID_PARAMETER;

    Infos = Args->pOpenAllocation;
    for (Index = 0; Index < Args->NumAllocations; ++Index)
        Infos[Index].hDeviceSpecificAllocation = NULL;
    for (Index = 0; Index < Args->NumAllocations; ++Index)
    {
        DXGK_OPENALLOCATIONINFO *Info = &Infos[Index];
        DXGKARGCB_GETHANDLEDATA Request = {0};
        LG110_ALLOCATION *Allocation;
        LG110_OPEN_ALLOCATION *Binding;
        LG110_LAYOUT Layout;

        if (!Info->hAllocation || !Lg110ReadLayout(Info->pPrivateDriverData, Info->PrivateDriverDataSize, &Layout))
            goto Rollback;
        Request.hObject = Info->hAllocation;
        Request.Type = DXGK_HANDLE_ALLOCATION;
        Allocation = GetHandleData(&Request);
        if (!Allocation || Allocation->Magic != LG110_ALLOCATION_TAG ||
            !RtlEqualMemory(&Allocation->Layout, &Layout, sizeof(Layout)))
            goto Rollback;
        Binding = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*Binding), LG110_OPEN_TAG);
        if (!Binding)
        {
            Status = STATUS_NO_MEMORY;
            goto Rollback;
        }
        Binding->Magic = LG110_OPEN_TAG;
        Binding->VidMmHandle = Info->hAllocation;
        Binding->ReadOnly = Args->Flags.ReadOnly;
        Binding->Allocation = Allocation;
        InterlockedIncrement(&Allocation->OpenCount);
        Info->hDeviceSpecificAllocation = Binding;
    }
    return STATUS_SUCCESS;

Rollback:
    while (Index)
    {
        --Index;
        Lg110FreeBinding(Infos[Index].hDeviceSpecificAllocation);
        Infos[Index].hDeviceSpecificAllocation = NULL;
    }
    return Status;
}

static BOOLEAN
Lg110DistinctHandles(const HANDLE *Handles, UINT Count)
{
    ULONG Index, Previous;

    if (Count && !Handles)
        return FALSE;
    for (Index = 0; Index < Count; ++Index)
    {
        if (!Handles[Index])
            return FALSE;
        for (Previous = 0; Previous < Index; ++Previous)
        {
            if (Handles[Previous] == Handles[Index])
                return FALSE;
        }
    }
    return TRUE;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110CloseAllocation(const DXGKARG_CLOSEALLOCATION *Args)
{
    ULONG Index;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Args || !Lg110DistinctHandles(Args->pOpenHandleList, Args->NumAllocations))
        return STATUS_INVALID_PARAMETER;
    for (Index = 0; Index < Args->NumAllocations; ++Index)
    {
        const LG110_OPEN_ALLOCATION *Binding = Args->pOpenHandleList[Index];
        if (Binding->Magic != LG110_OPEN_TAG)
            return STATUS_INVALID_PARAMETER;
    }
    for (Index = 0; Index < Args->NumAllocations; ++Index)
        Lg110FreeBinding(Args->pOpenHandleList[Index]);
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110ValidateDestroyAllocation(const DXGKARG_DESTROYALLOCATION *Args)
{
    ULONG Index;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Args || Args->Flags.Reserved || Args->hResource ||
        !Lg110DistinctHandles(Args->pAllocationList, Args->NumAllocations))
        return STATUS_INVALID_PARAMETER;
    for (Index = 0; Index < Args->NumAllocations; ++Index)
    {
        LG110_ALLOCATION *Allocation = Args->pAllocationList[Index];
        if (Allocation->Magic != LG110_ALLOCATION_TAG)
            return STATUS_INVALID_PARAMETER;
        if (InterlockedCompareExchange(&Allocation->OpenCount, 0, 0))
            return STATUS_DEVICE_BUSY;
    }
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110DestroyAllocation(const DXGKARG_DESTROYALLOCATION *Args)
{
    ULONG Index;
    NTSTATUS Status = Lg110ValidateDestroyAllocation(Args);

    if (Status != STATUS_SUCCESS)
        return Status;
    for (Index = 0; Index < Args->NumAllocations; ++Index)
    {
        const LG110_ALLOCATION *Allocation = Args->pAllocationList[Index];
        if (Allocation->ResidentLink.Flink)
            return STATUS_DEVICE_BUSY;
    }
    for (Index = 0; Index < Args->NumAllocations; ++Index)
        Lg110FreeAllocation(Args->pAllocationList[Index]);
    return STATUS_SUCCESS;
}
