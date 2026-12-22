/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise the display, private COPY and VidMm BAR2 partition and lifetime
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "../segment.h"
#include "../../lg110/copy.h"
#include <hostrt.h>

static LG110_RESOURCES Resources;
static LG110_RANGE Gop;
static LG110_PLACEMENT Cursor;
static LG_ENGINE Engine;
static LG_SEGMENT State;
static const LG_SEGMENT Empty;
static ULONG Calls, FailCall, Live;
static struct
{
    PHYSICAL_ADDRESS Base;
    SIZE_T Bytes;
    ULONG Token;
} Maps[2];

PVOID NTAPI
MmMapIoSpace(PHYSICAL_ADDRESS Base, SIZE_T Bytes, MEMORY_CACHING_TYPE Cache)
{
    HOST_CHECK(KeGetCurrentIrql() == PASSIVE_LEVEL && Live < RTL_NUMBER_OF(Maps));
    HOST_CHECK(Cache == (Live ? MmWriteCombined : MmNonCached));
    HOST_CHECK(Bytes && !((Base.QuadPart | Bytes) & (LG_PAGE - 1)));
    HOST_CHECK(!memcmp(&State, &Empty, sizeof(State)));
    if (++Calls == FailCall || Live >= RTL_NUMBER_OF(Maps))
        return NULL;
    Maps[Live].Base = Base;
    Maps[Live].Bytes = Bytes;
    return &Maps[Live++].Token;
}

VOID NTAPI
MmUnmapIoSpace(PVOID Address, SIZE_T Bytes)
{
    HOST_CHECK(KeGetCurrentIrql() == PASSIVE_LEVEL && Live && !Engine.Copy.Queue);
    if (Live)
    {
        --Live;
        HOST_CHECK(Address == &Maps[Live].Token && Bytes == Maps[Live].Bytes);
    }
}

static VOID
Setup(ULONG GopBytes)
{
    HOST_CHECK(!Live && !memcmp(&State, &Empty, sizeof(State)));
    Calls = FailCall = 0;
    Resources.Bar0.Base.QuadPart = 0xe481116d000LL;
    Resources.Bar0.Length = 256;
    Resources.Bar4.Base.QuadPart = 0xe4811100000LL;
    Resources.Bar4.Length = 65536;
    Resources.Vram.Base.QuadPart = 0xe4800000000LL;
    Resources.Vram.Length = 256u << 20;
    Gop.Base = Resources.Vram.Base;
    Gop.Length = GopBytes;
    HOST_CHECK(Lg110FindVram(&Resources, &Gop, NULL, 0, LG110_CURSOR_BYTES, LG110_CURSOR_SLOT_BYTES,
                            &Cursor) == STATUS_SUCCESS);
    RtlZeroMemory(&Engine, sizeof(Engine));
    Engine.Cursor = Cursor.Cpu;
    HOST_CHECK(Lg110FindVram(&Resources, &Gop, &Engine.Cursor, 1, LG_LOCAL_BYTES, LG_PAGE,
                            &Engine.Local) == STATUS_SUCCESS);
    Engine.Config.Gop = Gop;
    Engine.Config.DmaBits = 32;
    Engine.Config.GpuPageBytes = LG_PAGE_4K;
    Engine.Io.PowerState = PowerDeviceD0;
    Engine.Attempted = Engine.Online = Engine.WriteVerified = Engine.VmVerified = TRUE;
    Engine.Mmu.Phase = Lg110MmuEnabled;
    Engine.Ring.Resources = Resources;
    Engine.Ring.Phase = Lg110RingReady;
    Engine.Ring.Memory.GartBytes = LG_GART_BYTES_4K;
}

static NTSTATUS
Map(const LG110_PLACEMENT *Scanout)
{
    return LgMapSegment(&State, &Resources, &Resources, &Gop, &Cursor, &Engine, Scanout);
}

static VOID
CheckQuery(VOID)
{
    DXGKARG_QUERYADAPTERINFO Args = {0};
    DXGK_QUERYSEGMENTIN4 Input = {0};
    DXGK_QUERYSEGMENTOUT4 Output = {0};
    DXGK_SEGMENTDESCRIPTOR4 Desc = {0};
    LG110_COPY_ADAPTER *Adapter = &State.Adapter;

    HOST_CHECK(Adapter->DeviceHandle == &Resources && Adapter->DmaBits == 32 && Adapter->GpuPageBytes == 4096);
    HOST_CHECK(!Adapter->ProcessVmReady && !Adapter->PhysicalPagingReady &&
               !Adapter->VirtualSubmitReady && !Adapter->FenceReady);
    Args.Type = DXGKQAITYPE_QUERYSEGMENT4;
    Args.pInputData = &Input;
    Args.InputDataSize = sizeof(Input);
    Args.pOutputData = &Output;
    Args.OutputDataSize = sizeof(Output);
    Output.NbSegment = 1;
    Output.pSegmentDescriptor = (BYTE *)&Desc;
    Output.SegmentDescriptorStride = sizeof(Desc);
    HOST_CHECK(Lg110QueryAdapterInfo(Adapter, &Args) == STATUS_SUCCESS);
    HOST_CHECK(Desc.Flags.CpuVisible && Desc.Flags.LocalBudgetGroup && !Desc.Flags.CacheCoherent);
    HOST_CHECK(Desc.CpuTranslatedAddress.QuadPart == Maps[1].Base.QuadPart && Desc.Size == Maps[1].Bytes);
    HOST_CHECK(Desc.BaseAddress.QuadPart == (1LL << 48) + 0x7ec000 && Desc.Size == 0xee00000);
    HOST_CHECK(Output.PagingBufferSegmentId == 1 && Output.PagingBufferSize == LG110_PAGING_IB_BYTES);
}

static VOID
CheckLeases(VOID)
{
    LG110_PLACEMENT Scanout = {0};
    LG110_RANGE Reserved[2];
    LG110_COPY_QUEUE Queue = {0};
    LG_SEGMENT Saved;

    Setup(8294400);
    HOST_CHECK(Map(NULL) == STATUS_SUCCESS && Live == 2);
    HOST_CHECK(Cursor.Offset == 0xfef8000 && Cursor.Offset + Cursor.Cpu.Length == Resources.Vram.Length - (1u << 20));
    HOST_CHECK(Engine.Local.Offset == 0xfe98000 && State.Scanout.Offset == 0xf6ac000);
    HOST_CHECK(State.Scratch.Offset == 0xf5ec000 && State.Scratch.Cpu.Length == 0xc0000);
    HOST_CHECK(State.Adapter.Segment.Offset == 0x7ec000 && State.Adapter.Segment.Cpu.Length == 0xee00000);
    HOST_CHECK(Lg110ValidPlacement(&Resources, &Gop, &State.Scratch));
    HOST_CHECK(State.ScratchCpu == &Maps[0].Token && State.SegmentCpu == &Maps[1].Token);
    HOST_CHECK(Maps[0].Base.QuadPart == State.Scratch.Cpu.Base.QuadPart && Maps[0].Bytes == State.Scratch.Cpu.Length);
    HOST_CHECK(Maps[1].Base.QuadPart + Maps[1].Bytes == Maps[0].Base.QuadPart);
    HOST_CHECK(Maps[0].Base.QuadPart + Maps[0].Bytes == State.Scanout.Cpu.Base.QuadPart);
    CheckQuery();
    Reserved[0] = Cursor.Cpu;
    Reserved[1] = Engine.Local.Cpu;
    HOST_CHECK(Lg110FindVram(&Resources, &Gop, Reserved, 2, (ULONG)Gop.Length, LG_PAGE, &Scanout) == STATUS_SUCCESS);
    HOST_CHECK(!memcmp(&State.Scanout, &Scanout, sizeof(Scanout)));
    RtlCopyMemory(&Saved, &State, sizeof(Saved));
    HOST_CHECK(Map(&Scanout) == STATUS_DEVICE_BUSY && Calls == 2);
    HostIrql = DISPATCH_LEVEL;
    LgUnmapSegment(&State);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Live == 2 && !memcmp(&State, &Saved, sizeof(State)));
    Engine.Copy.Queue = &Queue;
    Engine.Online = FALSE;
    Engine.HaltAttempted = TRUE;
    LgUnmapSegment(&State);
    HOST_CHECK(Live == 2 && !memcmp(&State, &Saved, sizeof(State)));
    Engine.Copy.Queue = NULL;
    LgUnmapSegment(&State);
    LgUnmapSegment(&State);
    Setup(8294400);
    HOST_CHECK(Map(&Scanout) == STATUS_SUCCESS && !memcmp(&Saved.Scratch, &State.Scratch, sizeof(State.Scratch)));
    LgUnmapSegment(&State);
    RtlZeroMemory(&Scanout, sizeof(Scanout));
    HOST_CHECK(Map(&Scanout) == STATUS_SUCCESS && !memcmp(&Saved.Scanout, &State.Scanout, sizeof(State.Scanout)));
    LgUnmapSegment(&State);
}

static VOID
CheckReject(VOID)
{
    LG110_PLACEMENT Bad = {0};
    LG110_COPY_QUEUE Queue = {0};

    Setup(8u << 20);
    HostIrql = DISPATCH_LEVEL;
    HOST_CHECK(Map(NULL) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(LgMapSegment(&State, NULL, &Resources, &Gop, &Cursor, &Engine, NULL) == STATUS_INVALID_PARAMETER);
    Engine.Copy.Queue = &Queue;
    HOST_CHECK(Map(NULL) == STATUS_DEVICE_BUSY);
    Engine.Copy.Queue = NULL;
    Engine.Io.PowerState = PowerDeviceD3;
    HOST_CHECK(Map(NULL) == STATUS_DEVICE_NOT_READY);
    Engine.Io.PowerState = PowerDeviceD0;
    Engine.Config.GpuPageBytes = LG_PAGE;
    HOST_CHECK(Map(NULL) == STATUS_DEVICE_NOT_READY);
    Engine.Config.GpuPageBytes = LG_PAGE_4K;
    Engine.VmVerified = FALSE;
    HOST_CHECK(Map(NULL) == STATUS_DEVICE_NOT_READY);
    Engine.VmVerified = TRUE;
    Engine.Ring.Phase = Lg110RingDraining;
    HOST_CHECK(Map(NULL) == STATUS_DEVICE_NOT_READY);
    Engine.Ring.Phase = Lg110RingReady;
    Engine.Config.Gop.Length++;
    HOST_CHECK(Map(NULL) == STATUS_DEVICE_CONFIGURATION_ERROR);
    Engine.Config.Gop = Gop;
    Engine.Ring.Resources.Vram.Base.QuadPart += 1LL << 32;
    HOST_CHECK(Map(NULL) == STATUS_DEVICE_CONFIGURATION_ERROR);
    Engine.Ring.Resources = Resources;
    Cursor.DcAddress ^= 1ULL << 48;
    HOST_CHECK(Map(NULL) == STATUS_DEVICE_CONFIGURATION_ERROR);
    Cursor.DcAddress ^= 1ULL << 48;
    Bad.Offset = LG_PAGE;
    HOST_CHECK(Map(&Bad) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(Map(&Engine.Local) == STATUS_DEVICE_CONFIGURATION_ERROR);
    Engine.Local = Cursor;
    HOST_CHECK(Map(NULL) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(!Calls);
}

static VOID
CheckCapacity(VOID)
{
    Setup(0x7ea8000);
    HOST_CHECK(Map(NULL) == STATUS_SUCCESS);
    HOST_CHECK(State.Scratch.Cpu.Length == 0x48000 && State.Adapter.Segment.Cpu.Length == LG110_PAGING_IB_BYTES);
    LgUnmapSegment(&State);
    Setup(0x7ea8001);
    HOST_CHECK(Map(NULL) == STATUS_INSUFFICIENT_RESOURCES && !Calls);
    Setup(128u << 20);
    HOST_CHECK(Map(NULL) == STATUS_INSUFFICIENT_RESOURCES && !Calls);
    Setup(8u << 20);
    Gop.Length = Engine.Config.Gop.Length = 1ULL << 32;
    HOST_CHECK(Map(NULL) == STATUS_INVALID_PARAMETER && !Calls);
}

static VOID
CheckRollback(VOID)
{
    Setup(8u << 20);
    FailCall = 1;
    HOST_CHECK(Map(NULL) == STATUS_INSUFFICIENT_RESOURCES && Calls == 1 && !Live);
    HOST_CHECK(!memcmp(&State, &Empty, sizeof(State)));
    FailCall = 3;
    HOST_CHECK(Map(NULL) == STATUS_INSUFFICIENT_RESOURCES && Calls == 3 && !Live);
    HOST_CHECK(!memcmp(&State, &Empty, sizeof(State)));
    HOST_CHECK(Map(NULL) == STATUS_SUCCESS && Live == 2 && State.Adapter.Segment.Offset == Gop.Length);
    State.Adapter.FenceReady = TRUE;
    LgUnmapSegment(&State);
    HOST_CHECK(!Live && !memcmp(&State, &Empty, sizeof(State)));
}

int main(void)
{
    CheckLeases();
    CheckReject();
    CheckCapacity();
    CheckRollback();
    return HOST_CHECK_DONE();
}
