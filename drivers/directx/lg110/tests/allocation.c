/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Check VidMm allocation placement and device binding lifetime
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../allocation.h"
#include <hostrt.h>

static LG110_LAYOUT Layouts[2];
static DXGK_ALLOCATIONINFO Infos[2];
static DXGK_OPENALLOCATIONINFO Bindings[2];
static DXGKARG_CREATEALLOCATION Create;
static DXGKARG_OPENALLOCATION Open;
static ULONG Lookups;

static PVOID APIENTRY
Lookup(const DXGKARGCB_GETHANDLEDATA *Request)
{
    ++Lookups;
    HOST_CHECK(Request->Type == DXGK_HANDLE_ALLOCATION && !Request->Flags.Value);
    if (Request->hObject == 71 || Request->hObject == 72)
        return Infos[Request->hObject - 71].hAllocation;
    return NULL;
}

static VOID
Reset(VOID)
{
    ULONG Index;

    Lookups = 0;
    Layouts[0] = (LG110_LAYOUT){LG110_LAYOUT_COPY_IB, 0, 0, 0, LG110_COPY_IB_BYTES};
    Layouts[1] = (LG110_LAYOUT){LG110_LAYOUT_BGRA8, 1920, 1080, 7680, 8306688};
    RtlZeroMemory(Infos, sizeof(Infos));
    RtlZeroMemory(Bindings, sizeof(Bindings));
    RtlZeroMemory(&Create, sizeof(Create));
    RtlZeroMemory(&Open, sizeof(Open));
    Create.NumAllocations = Open.NumAllocations = 2;
    Create.pAllocationInfo = Infos;
    Create.Flags.Resource = TRUE;
    Open.pOpenAllocation = Bindings;
    Open.Flags.Create = TRUE;
    for (Index = 0; Index < 2; ++Index)
    {
        Infos[Index].pPrivateDriverData = Bindings[Index].pPrivateDriverData = Layouts + Index;
        Infos[Index].PrivateDriverDataSize = Bindings[Index].PrivateDriverDataSize = sizeof(LG110_LAYOUT);
        Bindings[Index].hAllocation = 71 + Index;
    }
}

static NTSTATUS
Destroy(VOID)
{
    HANDLE List[] = {Infos[0].hAllocation, Infos[1].hAllocation};
    DXGKARG_DESTROYALLOCATION Args = {0};

    Args.NumAllocations = 2;
    Args.pAllocationList = List;
    Args.Flags.DestroyResource = TRUE;
    return Lg110DestroyAllocation(&Args);
}

static NTSTATUS
Close(VOID)
{
    HANDLE List[] = {Bindings[0].hDeviceSpecificAllocation, Bindings[1].hDeviceSpecificAllocation};
    DXGKARG_CLOSEALLOCATION Args = {0};

    Args.NumAllocations = 2;
    Args.pOpenHandleList = List;
    return Lg110CloseAllocation(&Args);
}

static VOID
CheckLifetime(VOID)
{
    ULONG Index;

    Reset();
    Infos[1].Size = 518400;
    HOST_CHECK(Lg110CreateAllocation(2, Layouts[1].Bytes, &Create) == STATUS_SUCCESS);
    if (!Infos[0].hAllocation || !Infos[1].hAllocation)
    {
        HOST_CHECK(FALSE);
        return;
    }
    for (Index = 0; Index < 2; ++Index)
    {
        DXGK_ALLOCATIONINFO *Info = Infos + Index;
        LG110_ALLOCATION *Allocation = Info->hAllocation;
        HOST_CHECK(Info->Size == Layouts[Index].Bytes && Info->Alignment == 16384);
        HOST_CHECK(Info->SupportedReadSegmentSet == 2 && Info->SupportedWriteSegmentSet == 2);
        HOST_CHECK(Info->PreferredSegment.Value == 2 && !Info->EvictionSegmentSet);
        HOST_CHECK(Info->FlagsWddm2.CpuVisible && !Info->FlagsWddm2.AccessedPhysically);
        HOST_CHECK(Info->FlagsWddm2.ExplicitResidencyNotification && Info->Flags.ExplicitResidencyNotification);
        HOST_CHECK(Info->AllocationPriority == D3DDDI_ALLOCATIONPRIORITY_NORMAL);
        HOST_CHECK(Info->pPrivateDriverData == Layouts + Index && Info->PrivateDriverDataSize == sizeof(LG110_LAYOUT));
        HOST_CHECK(Allocation->SegmentId == 2 && RtlEqualMemory(&Allocation->Layout, Layouts + Index, sizeof(LG110_LAYOUT)));
    }
    HOST_CHECK(Lg110OpenAllocation(Lookup, &Open) == STATUS_SUCCESS && Lookups == 2);
    for (Index = 0; Index < 2; ++Index)
    {
        LG110_OPEN_ALLOCATION *Binding = Bindings[Index].hDeviceSpecificAllocation;
        HOST_CHECK(Binding && Binding->Allocation == Infos[Index].hAllocation);
        HOST_CHECK(Binding && Binding->VidMmHandle == 71 + Index && !Binding->ReadOnly);
    }
    HOST_CHECK(Destroy() == STATUS_DEVICE_BUSY);
    HOST_CHECK(Close() == STATUS_SUCCESS);
    HOST_CHECK(Destroy() == STATUS_SUCCESS);
}

static VOID
CheckCreateGates(VOID)
{
    LG110_LAYOUT Good;
    UCHAR Unaligned[sizeof(LG110_LAYOUT) + 1];

    Reset();
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, NULL) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110CreateAllocation(0, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110CreateAllocation(32, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110CreateAllocation(1, 0, &Create) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110CreateAllocation(1, Layouts[1].Bytes - 1, &Create) == STATUS_GRAPHICS_NO_VIDEO_MEMORY);
    HOST_CHECK(!Infos[0].hAllocation && !Infos[1].hAllocation && !Infos[0].Size);
    Create.NumAllocations = 0;
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    Create.NumAllocations = 2;
    Create.PrivateDriverDataSize = sizeof(LG110_LAYOUT);
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    Create.PrivateDriverDataSize = 0;
    Infos[0].FlagsWddm2.ExistingSysMem = TRUE;
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    Infos[0].FlagsWddm2.Value = 0;
    Infos[0].PrivateDriverDataSize--;
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    Infos[0].PrivateDriverDataSize += 2;
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    Infos[0].PrivateDriverDataSize--;
    Infos[1].pPrivateDriverData = NULL;
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    Infos[1].pPrivateDriverData = &Layouts[1];
    Layouts[0].Width = 1;
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    Layouts[0].Width = 0;
    Good = Layouts[1];
    Layouts[1].Kind = LG110_LAYOUT_BGRX8;
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_SUCCESS);
    HOST_CHECK(Destroy() == STATUS_SUCCESS);
    Reset();
    Layouts[1] = (LG110_LAYOUT){LG110_LAYOUT_RG32_FLOAT, 256, 2, 2048, LG110_LAYOUT_PAGE};
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_SUCCESS);
    HOST_CHECK(Destroy() == STATUS_SUCCESS);
    Layouts[1].Pitch = 1024;
    HOST_CHECK(!Lg110ValidLayout(&Layouts[1]));
    Layouts[1].Pitch = 2052;
    HOST_CHECK(!Lg110ValidLayout(&Layouts[1]));
    Layouts[1].Pitch = 2056;
    HOST_CHECK(Lg110ValidLayout(&Layouts[1]));
    Reset();
    Layouts[1].Height = MAXULONG;
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    Layouts[1] = Good;
    Layouts[1].Pitch -= 8;
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    Layouts[1] = Good;
    Layouts[1].Bytes += LG110_LAYOUT_PAGE;
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    Layouts[1].Kind = 0;
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(!Infos[0].hAllocation && !Infos[1].hAllocation && HostPoolAllocations == HostPoolFrees);

    RtlCopyMemory(Unaligned + 1, &Good, sizeof(Good));
    Infos[1].pPrivateDriverData = Unaligned + 1;
    Create.Flags.Value = 0;
    HOST_CHECK(Lg110CreateAllocation(31, 1ULL << 32, &Create) == STATUS_SUCCESS);
    HOST_CHECK(Infos[1].PreferredSegment.SegmentId0 == 31 && Infos[1].SupportedWriteSegmentSet == 0x40000000);
    HOST_CHECK(Infos[1].Size == Good.Bytes && !Infos[1].PitchAlignedSize && !Infos[1].pAllocationUsageHint);
    HOST_CHECK(Destroy() == STATUS_SUCCESS);
}

static VOID
CheckRollback(VOID)
{
    ULONG Index;

    Reset();
    for (Index = 0; Index < 2; ++Index)
    {
        HostPoolFailAfter = Index;
        HOST_CHECK(Lg110CreateAllocation(3, MAXULONG, &Create) == STATUS_NO_MEMORY);
        HOST_CHECK(!Infos[0].hAllocation && !Infos[1].hAllocation && !Infos[0].Size);
        HOST_CHECK(HostPoolAllocations == HostPoolFrees);
    }
    HOST_CHECK(Lg110CreateAllocation(3, MAXULONG, &Create) == STATUS_SUCCESS);
    HOST_CHECK(Infos[0].PreferredSegment.SegmentId0 == 3 && Infos[0].SupportedReadSegmentSet == 4);
    for (Index = 0; Index < 2; ++Index)
    {
        HostPoolFailAfter = Index;
        HOST_CHECK(Lg110OpenAllocation(Lookup, &Open) == STATUS_NO_MEMORY);
        HOST_CHECK(!Bindings[0].hDeviceSpecificAllocation && !Bindings[1].hDeviceSpecificAllocation);
        HOST_CHECK(HostPoolAllocations == HostPoolFrees + 2);
    }
    HOST_CHECK(Lg110OpenAllocation(NULL, &Open) == STATUS_INVALID_PARAMETER);
    Bindings[1].hAllocation = 73;
    HOST_CHECK(Lg110OpenAllocation(Lookup, &Open) == STATUS_INVALID_PARAMETER);
    Bindings[1].hAllocation = 72;
    Layouts[1].Width--;
    HOST_CHECK(Lg110ValidLayout(&Layouts[1]));
    HOST_CHECK(Lg110OpenAllocation(Lookup, &Open) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(!Bindings[0].hDeviceSpecificAllocation && !Bindings[1].hDeviceSpecificAllocation);
    Layouts[1].Width++;
    Bindings[1].PrivateDriverDataSize = 0;
    HOST_CHECK(Lg110OpenAllocation(Lookup, &Open) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Destroy() == STATUS_SUCCESS && HostPoolAllocations == HostPoolFrees);
}

static VOID
CheckBindingLists(VOID)
{
    DXGKARG_DESTROYALLOCATION Release = {0};
    DXGKARG_CLOSEALLOCATION Unbind = {0};
    DXGK_OPENALLOCATIONINFO Shared;
    LG110_OPEN_ALLOCATION *Binding;
    HANDLE List[2];

    Reset();
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_SUCCESS);
    HOST_CHECK(Lg110OpenAllocation(Lookup, &Open) == STATUS_SUCCESS);
    Shared = Bindings[1];
    Shared.hDeviceSpecificAllocation = NULL;
    Open.pOpenAllocation = &Shared;
    Open.NumAllocations = 1;
    Open.Flags.Create = FALSE;
    Open.Flags.ReadOnly = TRUE;
    HOST_CHECK(Lg110OpenAllocation(Lookup, &Open) == STATUS_SUCCESS);
    Binding = Shared.hDeviceSpecificAllocation;
    HOST_CHECK(Binding && Binding->ReadOnly && Binding->Allocation == Infos[1].hAllocation);
    HOST_CHECK(Binding && Binding != Bindings[1].hDeviceSpecificAllocation);
    Unbind.NumAllocations = Release.NumAllocations = 2;
    HOST_CHECK(Lg110CloseAllocation(&Unbind) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110DestroyAllocation(&Release) == STATUS_INVALID_PARAMETER);
    Unbind.pOpenHandleList = Release.pAllocationList = List;
    List[0] = List[1] = Bindings[0].hDeviceSpecificAllocation;
    HOST_CHECK(Lg110CloseAllocation(&Unbind) == STATUS_INVALID_PARAMETER);
    List[1] = Infos[1].hAllocation;
    HOST_CHECK(Lg110CloseAllocation(&Unbind) == STATUS_INVALID_PARAMETER);
    List[0] = Infos[0].hAllocation;
    List[1] = NULL;
    HOST_CHECK(Lg110DestroyAllocation(&Release) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Close() == STATUS_SUCCESS);
    List[1] = Infos[1].hAllocation;
    HOST_CHECK(Lg110ValidateDestroyAllocation(&Release) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Destroy() == STATUS_DEVICE_BUSY);
    HOST_CHECK(HostPoolAllocations - HostPoolFrees == 3);
    List[1] = Binding;
    HOST_CHECK(Lg110DestroyAllocation(&Release) == STATUS_INVALID_PARAMETER);
    Unbind.NumAllocations = 1;
    Unbind.pOpenHandleList = List + 1;
    HOST_CHECK(Lg110CloseAllocation(&Unbind) == STATUS_SUCCESS);
    List[1] = List[0];
    HOST_CHECK(Lg110DestroyAllocation(&Release) == STATUS_INVALID_PARAMETER);
    List[1] = Infos[1].hAllocation;
    HOST_CHECK(Lg110ValidateDestroyAllocation(&Release) == STATUS_SUCCESS);
    HOST_CHECK(HostPoolAllocations - HostPoolFrees == 2);
    HOST_CHECK(Destroy() == STATUS_SUCCESS);
    Release.NumAllocations = 0;
    Release.pAllocationList = NULL;
    Release.Flags.DestroyResource = TRUE;
    HOST_CHECK(Lg110DestroyAllocation(&Release) == STATUS_SUCCESS);
}

static VOID
CheckIrql(VOID)
{
    Reset();
    HostIrql = APC_LEVEL;
    HOST_CHECK(Lg110CreateAllocation(1, MAXULONG, &Create) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110OpenAllocation(Lookup, &Open) == STATUS_INVALID_DEVICE_STATE && !Lookups);
    HOST_CHECK(Close() == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Destroy() == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
}

int main(void)
{
    CheckLifetime();
    CheckCreateGates();
    CheckRollback();
    CheckBindingLists();
    CheckIrql();
    HOST_CHECK(HostPoolAllocations == HostPoolFrees);
    return HOST_CHECK_DONE();
}
