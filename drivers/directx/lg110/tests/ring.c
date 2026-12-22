/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Check LG110 GFX and XDMA BAR0 transactions, command visibility and fence drain
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../ring.h"
#include <hostrt.h>

static LG110_RESOURCES Resources;
static LG110_CP_IO Io;
static LG110_CP_INFO Cp;
static LG110_RANGE Gop;
static LG110_PLACEMENT Source, Destination;
static LG110_XDMA_RING Ring;
static LG110_XDMA_MEMORY Memory;
static ULONG Buffer[513], Ib[17], Fence;
static ULONG Cursor[4096];
static ULONG ExpectedUpload;
static ULONG Wptr, Calls, FailAt, DelayTotal, CompleteAt, ExpectedSequence;
static NTSTATUS Failure;
static BOOLEAN DropPublish, LosePower, ExpectProbe;
static ULONG CpStatus, Hardware;

static NTSTATUS NTAPI
Read32(PVOID Context, ULONG Offset, PULONG Value)
{
    HOST_CHECK(Context == Buffer);
    ++Calls;
    HOST_CHECK(Offset == (Calls == 1 ? 0x04 : Calls == 2 ? 0x8c : 0x38));
    *Value = Offset == 0x04 ? CpStatus : Offset == 0x8c ? Hardware : Wptr;
    return Calls == FailAt ? Failure : STATUS_SUCCESS;
}

static NTSTATUS NTAPI
Write32(PVOID Context, ULONG Offset, ULONG Value)
{
    static const ULONG Registers[] = {0x38, 0x3c, 0x2c, 0x30};
    const ULONG ExpectedIb[] = {0x010801c0, 0x10008, 0x1000000, 0x30000, 0x2000000,
                                0x30000, 64, 64, 0, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    const ULONG ExpectedCursor[] = {0x010801c0, 0x10800, ExpectedUpload, 0, 0x2000000, 0x30000,
                                    16384, 16384, 0, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    const ULONG ExpectedRing[] = {0x30082, 0x8000, 0, 16, 0x30083, 0xc000, 0, ExpectedSequence,
                                  0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    const ULONG ExpectedWrite[] = {0x38181, Memory.Fence.GpuAddress, 0, 0xdeadbeef,
                                   0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    ULONG Index;

    HOST_CHECK(Context == Buffer);
    ++Calls;
    if (Calls >= 4 && Calls <= 7)
    {
        HOST_CHECK(Offset == Registers[Calls - 4] && Value == (Calls == 6 ? Memory.Ring.GpuAddress : 0));
        if (Calls == 4)
        {
            for (Index = 0; Index < 512 && Memory.Ring.Cpu[Index] == 0x80; ++Index)
                ;
            HOST_CHECK(Index == 512 && Buffer[512] == 0xdeadbeef);
        }
    }
    else
    {
        HOST_CHECK(Offset == 0x38 && Value == ((Wptr + 16) & 511));
        if (ExpectProbe)
        {
            HOST_CHECK(Wptr <= 496 && RtlEqualMemory(Buffer + Wptr, ExpectedWrite, sizeof(ExpectedWrite)));
            HOST_CHECK(Memory.Fence.Cpu[0] == 0xcafedead);
        }
        else
        {
            HOST_CHECK(Wptr <= 496 && RtlEqualMemory(Buffer + Wptr, ExpectedRing, sizeof(ExpectedRing)));
            HOST_CHECK(RtlEqualMemory(Ib, ExpectedUpload ? ExpectedCursor : ExpectedIb, sizeof(ExpectedIb)));
            HOST_CHECK(Ib[16] == 0xdeadbeef);
            HOST_CHECK(Memory.Fence.Cpu[0] != ExpectedSequence);
        }
        if (!DropPublish)
            Wptr = Value;
    }
    return Calls == FailAt ? Failure : STATUS_SUCCESS;
}

static NTSTATUS NTAPI
DelayUs(PVOID Context, ULONG Us)
{
    HOST_CHECK(Context == Buffer && Us > 0 && Us <= 5);
    if (ExpectProbe)
        HOST_CHECK(Us == 1);
    DelayTotal += Us;
    if (LosePower)
        Io.PowerState = PowerDeviceD3;
    if (CompleteAt && DelayTotal >= CompleteAt)
        Memory.Fence.Cpu[0] = ExpectedSequence;
    return ++Calls == FailAt ? Failure : STATUS_SUCCESS;
}

static VOID
Reset(VOID)
{
    RtlZeroMemory(&Ring, sizeof(Ring));
    RtlZeroMemory(Buffer, sizeof(Buffer));
    RtlZeroMemory(Ib, sizeof(Ib));
    Buffer[512] = Ib[16] = 0xdeadbeef;
    ExpectedUpload = 0;
    Wptr = Calls = FailAt = DelayTotal = CompleteAt = Fence = 0;
    Failure = STATUS_IO_DEVICE_ERROR;
    DropPublish = LosePower = ExpectProbe = FALSE;
    CpStatus = 0xd02ed02e;
    Hardware = 0x2110;
    Resources.Bar0.Base.QuadPart = 0xe481116d000LL;
    Resources.Bar0.Length = 256;
    Resources.Bar4.Base.QuadPart = 0xe4811100000LL;
    Resources.Bar4.Length = 65536;
    Resources.Vram.Base.QuadPart = 0xe4800000000LL;
    Resources.Vram.Length = 0x10000000;
    Gop.Base = Resources.Vram.Base;
    Gop.Length = 8294400;
    Source.Offset = 0x1000000;
    Source.Cpu.Base.QuadPart = Resources.Vram.Base.QuadPart + Source.Offset;
    Source.DcAddress = (1ULL << 48) | Source.Offset;
    Source.Cpu.Length = 4096;
    Destination.Offset = 0x2000000;
    Destination.Cpu.Base.QuadPart = Resources.Vram.Base.QuadPart + Destination.Offset;
    Destination.DcAddress = (1ULL << 48) | Destination.Offset;
    Destination.Cpu.Length = 4096;
    Io.Context = Buffer;
    Io.Read32 = Read32;
    Io.Write32 = Write32;
    Io.DelayUs = DelayUs;
    Io.Mapping = Resources.Bar0;
    Io.PowerState = PowerDeviceD0;
    Io.ExclusiveColdStart = Io.FirmwareDisplayReleased = Io.BothCrtcsDisabled = TRUE;
    Cp.HardwareId = 0x110;
    Memory.Ring = (LG110_XDMA_BUFFER){Buffer, 0x4000, 2048};
    Memory.Ib = (LG110_XDMA_BUFFER){Ib, 0x8000, 64};
    Memory.Fence = (LG110_XDMA_BUFFER){&Fence, 0xc000, 4};
    Memory.GartBytes = 256u << 20;
    Memory.GartFlushed = Memory.BusMasterEnabled = Memory.DmaCoherent = TRUE;
}

static NTSTATUS
Start(VOID)
{
    return Lg110StartXdmaRing(&Ring, &Resources, &Io, &Cp, &Memory);
}

static NTSTATUS
Submit(ULONG Sequence)
{
    ExpectedSequence = Sequence;
    return Lg110SubmitXdmaCopy(&Ring, &Gop, &Source, &Destination, 64, Sequence);
}

static VOID
CheckGates(VOID)
{
    Reset();
    HostIrql = APC_LEVEL;
    HOST_CHECK(Start() == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    Cp.HardwareId = 0x210;
    HOST_CHECK(Start() == STATUS_NOT_SUPPORTED);
    Cp.HardwareId = 0x110;
    Io.PowerState = PowerDeviceD3;
    HOST_CHECK(Start() == STATUS_INVALID_DEVICE_STATE);
    Io.PowerState = PowerDeviceD0;
    Io.BothCrtcsDisabled = FALSE;
    HOST_CHECK(Start() == STATUS_INVALID_DEVICE_STATE);
    Io.BothCrtcsDisabled = TRUE;
    Io.Mapping.Length--;
    HOST_CHECK(Start() == STATUS_DEVICE_CONFIGURATION_ERROR);
    Io.Mapping = Resources.Bar0;
    Memory.BusMasterEnabled = FALSE;
    HOST_CHECK(Start() == STATUS_INVALID_DEVICE_STATE);
    Memory.BusMasterEnabled = TRUE;
    Memory.GartFlushed = FALSE;
    HOST_CHECK(Start() == STATUS_INVALID_DEVICE_STATE);
    Memory.GartFlushed = TRUE;
    Memory.DmaCoherent = FALSE;
    HOST_CHECK(Start() == STATUS_INVALID_DEVICE_STATE);
    Memory.DmaCoherent = TRUE;
    Memory.Ring.Bytes--;
    HOST_CHECK(Start() == STATUS_INVALID_PARAMETER);
    Memory.Ring.Bytes++;
    Memory.Ring.GpuAddress += 4096;
    HOST_CHECK(Start() == STATUS_INVALID_PARAMETER);
    Memory.Ring.GpuAddress -= 4096;
    Memory.Ib.GpuAddress = 0x4100;
    HOST_CHECK(Start() == STATUS_INVALID_PARAMETER);
    Memory.Ib.GpuAddress = 0x8040;
    HOST_CHECK(Start() == STATUS_INVALID_PARAMETER);
    Memory.Ib.GpuAddress = 0x8000;
    Memory.Fence.GpuAddress = MAXULONG - 3;
    HOST_CHECK(Start() == STATUS_INVALID_PARAMETER);
    Memory.Fence.GpuAddress = 0xc000;
    Memory.Fence.Cpu = Ib + 15;
    HOST_CHECK(Start() == STATUS_INVALID_PARAMETER);
    Memory.Fence.Cpu = &Ring.Sequence;
    HOST_CHECK(Start() == STATUS_INVALID_PARAMETER);
    Memory.Fence.Cpu = &Cp.Features;
    HOST_CHECK(Start() == STATUS_INVALID_PARAMETER);
    Memory.Fence.Cpu = &Resources.Bar0.Base.LowPart;
    HOST_CHECK(Start() == STATUS_INVALID_PARAMETER);
    HOST_CHECK(!Calls && !Buffer[0] && Ring.Phase == Lg110RingCold);
}

static VOID
CheckQueue(VOID)
{
    ULONG Index, Before;

    Reset();
    Memory.GartBytes = 128u << 20;
    HOST_CHECK(Start() == STATUS_SUCCESS && Calls == 8 && Ring.Phase == Lg110RingReady);
    HOST_CHECK(!NT_SUCCESS(Start()));
    HOST_CHECK(Submit(0) == STATUS_INVALID_PARAMETER);
    Destination.DcAddress++;
    HOST_CHECK(Submit(1) == STATUS_INVALID_PARAMETER);
    Destination.DcAddress--;
    HOST_CHECK(Calls == 8 && Buffer[0] == 0x80 && Ib[0] == 0);
    for (Index = 1; Index <= 33; ++Index)
    {
        HOST_CHECK(Submit(Index) == STATUS_SUCCESS && Ring.Phase == Lg110RingPending);
        HOST_CHECK(Wptr == ((Index * 16) & 511) && Wptr == Ring.WriteIndex);
        Before = Calls;
        HOST_CHECK(Submit(Index) == STATUS_DEVICE_BUSY && Calls == Before);
        Fence = Index;
        HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingReady);
    }
    HOST_CHECK(Submit(MAXULONG) == STATUS_SUCCESS);
    Fence = MAXULONG;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS);
    HOST_CHECK(Submit(0) == STATUS_SUCCESS);
    CompleteAt = 12;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 12) == STATUS_SUCCESS && DelayTotal == 12);
    Before = Calls;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS);
    HOST_CHECK(!NT_SUCCESS(Submit(1)) && !NT_SUCCESS(Start()) && Calls == Before);
}

static VOID
CheckRestoredDisplay(VOID)
{
    ULONG Before;

    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS);
    Io.BothCrtcsDisabled = FALSE;
    Before = Calls;
    Io.ExclusiveColdStart = FALSE;
    HOST_CHECK(Submit(1) == STATUS_INVALID_DEVICE_STATE);
    Io.ExclusiveColdStart = TRUE;
    Io.FirmwareDisplayReleased = FALSE;
    HOST_CHECK(Submit(1) == STATUS_INVALID_DEVICE_STATE);
    Io.FirmwareDisplayReleased = TRUE;
    Io.Context = Ib;
    HOST_CHECK(Submit(1) == STATUS_INVALID_DEVICE_STATE);
    Io.Context = Buffer;
    Io.Mapping.Base.QuadPart += 256;
    HOST_CHECK(Submit(1) == STATUS_DEVICE_CONFIGURATION_ERROR);
    Io.Mapping = Resources.Bar0;
    Io.PowerState = PowerDeviceD3;
    HOST_CHECK(Submit(1) == STATUS_INVALID_DEVICE_STATE);
    Io.PowerState = PowerDeviceD0;
    HOST_CHECK(Calls == Before && !Ib[0] && Buffer[0] == 0x80);
    HOST_CHECK(Submit(1) == STATUS_SUCCESS && Wptr == 16);
    CompleteAt = 7;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 7) == STATUS_SUCCESS && Ring.Phase == Lg110RingReady);
    HOST_CHECK(Submit(2) == STATUS_SUCCESS && Wptr == 32);
    CompleteAt = 12;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 5) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);

    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS && Submit(3) == STATUS_SUCCESS);
    Io.BothCrtcsDisabled = FALSE;
    Fence = 3;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingReady);
    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS && Submit(4) == STATUS_SUCCESS);
    Io.BothCrtcsDisabled = FALSE;
    Io.FirmwareDisplayReleased = FALSE;
    Fence = 4;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_INVALID_DEVICE_STATE && Ring.Phase == Lg110RingDraining);
}

static VOID
CheckFailures(VOID)
{
    ULONG Index, Before;

    for (Index = 1; Index <= 8; ++Index)
    {
        Reset();
        FailAt = Index;
        Failure = STATUS_PENDING;
        HOST_CHECK(Start() == STATUS_IO_DEVICE_ERROR && Calls == Index);
        HOST_CHECK(Ring.Phase == (Index < 4 ? Lg110RingCold : Lg110RingUncertain));
        HOST_CHECK(!NT_SUCCESS(Submit(1)) && Calls == Index);
        if (Index >= 4)
            HOST_CHECK(!NT_SUCCESS(Lg110StopXdmaRing(&Ring, 0)) && !NT_SUCCESS(Start()) && Calls == Index);
    }
    Reset();
    CpStatus = 0;
    HOST_CHECK(Start() == STATUS_DEVICE_NOT_READY && Calls == 1 && !Buffer[0]);
    Reset();
    Hardware = 0x210;
    HOST_CHECK(Start() == STATUS_NOT_SUPPORTED && Calls == 2 && !Buffer[0]);
    Reset();
    Wptr = MAXULONG;
    HOST_CHECK(Start() == STATUS_DEVICE_DATA_ERROR && !Buffer[0]);
    Reset();
    Wptr = 16;
    HOST_CHECK(Start() == STATUS_DEVICE_BUSY && !Buffer[0]);
    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS);
    Wptr = 16;
    HOST_CHECK(Submit(1) == STATUS_DEVICE_DATA_ERROR && Ring.Phase == Lg110RingUncertain);
    HOST_CHECK(Buffer[0] == 0x80 && !Ib[0]);
    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS);
    DropPublish = TRUE;
    HOST_CHECK(Submit(3) == STATUS_DEVICE_DATA_ERROR && Ring.Phase == Lg110RingDraining);
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_IO_TIMEOUT);
    HOST_CHECK(!NT_SUCCESS(Submit(4)) && !Wptr);
    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS);
    FailAt = Calls + 2;
    Failure = STATUS_TIMEOUT;
    HOST_CHECK(Submit(5) == STATUS_IO_TIMEOUT && Wptr == 16 && Ring.Phase == Lg110RingDraining);
    Before = Calls;
    HOST_CHECK(!NT_SUCCESS(Submit(6)) && Calls == Before);
    Fence = 5;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);
}

static NTSTATUS
Probe(ULONG TimeoutUs)
{
    NTSTATUS Status;

    ExpectProbe = TRUE;
    ExpectedSequence = 0xdeadbeef;
    Status = Lg110ProbeXdmaWrite(&Ring, TimeoutUs);
    ExpectProbe = FALSE;
    return Status;
}

static VOID
CheckWriteProbe(VOID)
{
    ULONG Before, Index, SavedIb[17];

    Reset();
    HOST_CHECK(Probe(1) == STATUS_INVALID_DEVICE_STATE && !Calls);
    HOST_CHECK(Start() == STATUS_SUCCESS);
    Io.BothCrtcsDisabled = FALSE;
    Io.ExclusiveColdStart = FALSE;
    Before = Calls;
    HOST_CHECK(Probe(1) == STATUS_INVALID_DEVICE_STATE && Calls == Before && !Fence);
    Io.ExclusiveColdStart = TRUE;
    Fence = 0xdeadbeef;
    RtlCopyMemory(SavedIb, Ib, sizeof(Ib));
    CompleteAt = 3;
    HOST_CHECK(Probe(3) == STATUS_SUCCESS && DelayTotal == 3 && Fence == 0xdeadbeef);
    HOST_CHECK(Ring.Phase == Lg110RingReady && Wptr == 16 && Ring.WriteIndex == Wptr);
    HOST_CHECK(RtlEqualMemory(SavedIb, Ib, sizeof(Ib)) && Buffer[16] == 0x80);
    HOST_CHECK(Submit(1) == STATUS_SUCCESS && Wptr == 32 && Buffer[0] == 0x38181);
    Before = Calls;
    HOST_CHECK(Probe(2) == STATUS_DEVICE_BUSY && Calls == Before && Fence == 0xdeadbeef);
    Fence = 1;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS);
    RtlCopyMemory(SavedIb, Ib, sizeof(Ib));
    for (Index = 2; Index < 32; ++Index)
    {
        CompleteAt = DelayTotal + 1;
        HOST_CHECK(Probe(1) == STATUS_SUCCESS && Ring.Phase == Lg110RingReady);
    }
    HOST_CHECK(!Wptr && !Ring.WriteIndex && Buffer[512] == 0xdeadbeef);
    HOST_CHECK(RtlEqualMemory(SavedIb, Ib, sizeof(Ib)));
    HOST_CHECK(Submit(2) == STATUS_SUCCESS && Wptr == 16);
    Fence = 2;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS);
    HOST_CHECK(Probe(1) == STATUS_INVALID_DEVICE_STATE && Fence == 2);
}

static VOID
CheckWriteProbeFailures(VOID)
{
    Reset();
    Memory.Fence.GpuAddress = Memory.GartBytes - 4;
    HOST_CHECK(Start() == STATUS_SUCCESS);
    Fence = 0xdeadbeef;
    HOST_CHECK(Probe(4) == STATUS_IO_TIMEOUT && DelayTotal == 4 && Fence == 0xcafedead);
    HOST_CHECK(Ring.Phase == Lg110RingDraining && Wptr == 16 && Ring.WriteIndex == 16);
    HOST_CHECK(!NT_SUCCESS(Submit(1)) && !NT_SUCCESS(Probe(1)) && Wptr == 16);
    Fence = 0xdeadbeef;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);
    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS);
    HOST_CHECK(Probe(0) == STATUS_IO_TIMEOUT && !DelayTotal && Ring.Phase == Lg110RingPending);
    Fence = 0xdeadbeef;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingReady);
    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS);
    Wptr = 16;
    HOST_CHECK(Probe(5) == STATUS_DEVICE_DATA_ERROR && Ring.Phase == Lg110RingUncertain);
    HOST_CHECK(!Fence && Buffer[0] == 0x80 && !DelayTotal);
    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS);
    DropPublish = TRUE;
    HOST_CHECK(Probe(5) == STATUS_DEVICE_DATA_ERROR && Ring.Phase == Lg110RingDraining);
    HOST_CHECK(!Wptr && !DelayTotal && Ring.WriteIndex == 16);
}

static NTSTATUS
Upload(const LG110_XDMA_BUFFER *Page, ULONG Bytes, ULONG Sequence)
{
    NTSTATUS Status;

    ExpectedUpload = Page ? Page->GpuAddress : 0;
    ExpectedSequence = Sequence;
    Status = Lg110SubmitXdmaUpload(&Ring, &Gop, Page, &Destination, Bytes, Sequence);
    ExpectedUpload = 0;
    return Status;
}

static VOID
CheckUploadPlan(VOID)
{
    LG110_XDMA_QUEUE Queue = {0x10000000, 0x4000, 512, 480, 496, 0x8000, 0xc000, 17};
    LG110_XDMA_BUFFER Page = {Cursor, 0, sizeof(Cursor)};
    LG110_XDMA_PLAN Plan;

    Reset();
    HOST_CHECK(Lg110PlanUpload(&Resources, &Gop, &Page, &Destination, 64, &Queue, &Plan) == STATUS_SUCCESS);
    HOST_CHECK(!Plan.Ib[2] && !Plan.Ib[3] && Plan.Ib[5] == 0x30000 && !Plan.NextWriteIndex);
    Page.GpuAddress = Queue.FenceAddress;
    HOST_CHECK(Lg110PlanUpload(&Resources, &Gop, &Page, &Destination, 64, &Queue, &Plan) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(!Plan.Ib[0] && !Plan.Ring[0]);
    Page.GpuAddress = Queue.GartBytes - 64;
    HOST_CHECK(Lg110PlanUpload(&Resources, &Gop, &Page, &Destination, 64, &Queue, &Plan) == STATUS_INVALID_PARAMETER);
    Page.GpuAddress = 0x10000;
    Queue.ReadIndex = 0;
    HOST_CHECK(Lg110PlanUpload(&Resources, &Gop, &Page, &Destination, 64, &Queue, &Plan) == STATUS_DEVICE_BUSY);
}

static VOID
CheckUpload(VOID)
{
    LG110_XDMA_BUFFER Page = {Cursor, 0x10000, sizeof(Cursor)};
    ULONG Before;

    Reset();
    Destination.Cpu.Length = sizeof(Cursor);
    HOST_CHECK(Upload(&Page, sizeof(Cursor), 1) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Start() == STATUS_SUCCESS);
    Io.BothCrtcsDisabled = FALSE;
    CompleteAt = 1;
    HOST_CHECK(Probe(1) == STATUS_SUCCESS);
    Cursor[0] = 0x76543210;
    Cursor[4095] = 0xabcdef12;
    HOST_CHECK(Upload(&Page, sizeof(Cursor), 1) == STATUS_SUCCESS);
    HOST_CHECK(Wptr == 32 && Ring.Phase == Lg110RingPending && Ring.Sequence == 1);
    HOST_CHECK(Cursor[0] == 0x76543210 && Cursor[4095] == 0xabcdef12);
    Before = Calls;
    HOST_CHECK(Upload(&Page, sizeof(Cursor), 2) == STATUS_DEVICE_BUSY && Calls == Before);
    HOST_CHECK(Submit(2) == STATUS_DEVICE_BUSY && Calls == Before);
    Fence = 1;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS);
    HOST_CHECK(Upload(&Page, sizeof(Cursor), 1) == STATUS_INVALID_PARAMETER && Calls == Before);
    HOST_CHECK(Submit(2) == STATUS_SUCCESS && Wptr == 48);
    Fence = 2;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS);
    Page.GpuAddress = Memory.GartBytes - Page.Bytes;
    HOST_CHECK(Upload(&Page, sizeof(Cursor), 3) == STATUS_SUCCESS && Wptr == 64);
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_IO_TIMEOUT);
    Fence = 3;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS);
    HOST_CHECK(Upload(&Page, sizeof(Cursor), 4) == STATUS_INVALID_DEVICE_STATE);
}

static VOID
CheckUploadGates(VOID)
{
    const LG110_XDMA_BUFFER Page = {Cursor, 0x10000, sizeof(Cursor)};
    static ULONG Pages[3][4096];
    const LG110_XDMA_BUFFER *Buffers[] = {&Memory.Ring, &Memory.Ib, &Memory.Fence};
    LG110_XDMA_BUFFER Bad;
    ULONG Before, Index;

    Reset();
    Memory.Ring = (LG110_XDMA_BUFFER){Pages[0], 0x4000, sizeof(Pages[0])};
    Memory.Ib = (LG110_XDMA_BUFFER){Pages[1], 0x8000, sizeof(Pages[1])};
    Memory.Fence = (LG110_XDMA_BUFFER){Pages[2], 0xc000, sizeof(Pages[2])};
    HOST_CHECK(Start() == STATUS_SUCCESS);
    Before = Calls;
    HOST_CHECK(Upload(&Page, sizeof(Cursor), 1) == STATUS_INVALID_PARAMETER);
    Destination.Cpu.Length = sizeof(Cursor);
    HOST_CHECK(Upload(NULL, 64, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Upload(&Page, 0, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Upload(&Page, 65, 1) == STATUS_INVALID_PARAMETER);
    Bad = Page;
    Bad.Bytes--;
    HOST_CHECK(Upload(&Bad, sizeof(Cursor), 1) == STATUS_INVALID_PARAMETER);
    Bad = Page;
    Bad.GpuAddress++;
    HOST_CHECK(Upload(&Bad, 64, 1) == STATUS_INVALID_PARAMETER);
    Bad.GpuAddress = Memory.GartBytes - 64;
    HOST_CHECK(Upload(&Bad, 64, 1) == STATUS_INVALID_PARAMETER);
    Bad.GpuAddress = MAXULONG - 63;
    HOST_CHECK(Upload(&Bad, 64, 1) == STATUS_INVALID_PARAMETER);
    Bad = Page;
    Bad.Cpu = NULL;
    HOST_CHECK(Upload(&Bad, 64, 1) == STATUS_INVALID_PARAMETER);
    Bad.Cpu = (PULONG)(MAXULONG_PTR - 3);
    HOST_CHECK(Upload(&Bad, 64, 1) == STATUS_INVALID_PARAMETER);
    Bad.Cpu = &Ring.WriteIndex;
    HOST_CHECK(Upload(&Bad, 64, 1) == STATUS_INVALID_PARAMETER);
    for (Index = 0; Index < RTL_NUMBER_OF(Buffers); ++Index)
    {
        Bad = Page;
        Bad.GpuAddress = Buffers[Index]->GpuAddress - 64;
        HOST_CHECK(Upload(&Bad, 64, 1) == STATUS_INVALID_PARAMETER);
        Bad = Page;
        Bad.Bytes = 64;
        Bad.GpuAddress = Buffers[Index]->GpuAddress + 16384 - 64;
        HOST_CHECK(Upload(&Bad, 64, 1) == STATUS_INVALID_PARAMETER);
        Bad.GpuAddress = Page.GpuAddress;
        Bad.Cpu = Buffers[Index]->Cpu + 4096 - 16;
        HOST_CHECK(Upload(&Bad, 64, 1) == STATUS_INVALID_PARAMETER);
    }
    Destination.DcAddress++;
    HOST_CHECK(Upload(&Page, 64, 1) == STATUS_INVALID_PARAMETER);
    Destination.DcAddress--;
    Gop = Destination.Cpu;
    HOST_CHECK(Upload(&Page, 64, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Calls == Before && !Wptr && !Pages[1][0] && Pages[0][0] == 0x80 && Ring.Phase == Lg110RingReady);
}

static VOID
CheckDrain(VOID)
{
    ULONG Before;

    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS && Submit(7) == STATUS_SUCCESS);
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_IO_TIMEOUT && Ring.Phase == Lg110RingPending);
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 13) == STATUS_IO_TIMEOUT && DelayTotal == 13);
    HOST_CHECK(Ring.Phase == Lg110RingDraining && !NT_SUCCESS(Submit(8)));
    Before = Calls;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_IO_TIMEOUT && Calls == Before);
    Fence = 7;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);
    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS && Submit(9) == STATUS_SUCCESS);
    FailAt = Calls + 1;
    Failure = STATUS_PENDING;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 10) == STATUS_IO_DEVICE_ERROR && Ring.Phase == Lg110RingDraining);
    CompleteAt = 10;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 5) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);
    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS && Submit(10) == STATUS_SUCCESS);
    Io.PowerState = PowerDeviceD3;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 10) == STATUS_INVALID_DEVICE_STATE && !DelayTotal);
    HOST_CHECK(Ring.Phase == Lg110RingDraining);
    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS && Submit(11) == STATUS_SUCCESS);
    LosePower = TRUE;
    CompleteAt = 5;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 10) == STATUS_INVALID_DEVICE_STATE && DelayTotal == 5);
    HOST_CHECK(Ring.Phase == Lg110RingDraining);
    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS && Submit(12) == STATUS_SUCCESS);
    FailAt = Calls + 1;
    Failure = STATUS_TIMEOUT;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 5) == STATUS_IO_TIMEOUT && Ring.Phase == Lg110RingDraining);
    Fence = 12;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);
}

typedef struct _GFX_EVENT
{
    char Operation;
    ULONG Offset;
    ULONG Value;
    LG110_RING_PHASE FailurePhase;
} GFX_EVENT;

static const GFX_EVENT GfxEvents[] = {
    {'R', 0x04, 0, Lg110RingCold},
    {'R', 0x8c, 0, Lg110RingCold},
    {'R', 0x24, 0, Lg110RingCold},
    {'W', 0x24, 0, Lg110RingUncertain},
    {'W', 0x28, 0, Lg110RingUncertain},
    {'D', 0, 1000, Lg110RingUncertain},
    {'W', 0x18, 0x14000, Lg110RingUncertain},
    {'W', 0x1c, 0, Lg110RingUncertain},
    {'R', 0x24, 0, Lg110RingUncertain},
    {'R', 0x24, 0, Lg110RingUncertain},
    {'W', 0x24, 16, Lg110RingDraining},
    {'R', 0x24, 0, Lg110RingDraining},
    {'D', 0, 1, Lg110RingDraining},
    {'R', 0x24, 0, Lg110RingUncertain},
    {'W', 0x24, 32, Lg110RingDraining},
    {'R', 0x24, 0, Lg110RingDraining},
    {'D', 0, 5, Lg110RingDraining},
    {'D', 0, 2, Lg110RingDraining}
};

static struct
{
    ULONG Commands[1024];
    ULONG Indirect[1024];
    ULONG Writeback[1024];
    ULONG Wptr;
    BOOLEAN HoldDirect, HoldIb, HoldFence, RestoreDisplay;
} Gfx;

static NTSTATUS
GfxStep(PVOID Context, char Operation, ULONG Offset, ULONG Value)
{
    ULONG Index = Calls++;
    const GFX_EVENT *Event;

    HOST_CHECK_MSG(Offset < 0x2c || Offset > 0x3c, "GFX accessed XDMA register %#x", Offset);
    HOST_CHECK(Context == &Gfx && Index < RTL_NUMBER_OF(GfxEvents));
    if (Context != &Gfx || Index >= RTL_NUMBER_OF(GfxEvents))
        return STATUS_DATA_ERROR;
    Event = &GfxEvents[Index];
    HOST_CHECK_MSG(Operation == Event->Operation && Offset == Event->Offset && Value == Event->Value,
                   "GFX event %u: %c register %#x value %#x", Index + 1, Operation, Offset, Value);
    return Calls == FailAt ? Failure : STATUS_SUCCESS;
}

static NTSTATUS NTAPI
GfxRead(PVOID Context, ULONG Offset, PULONG Value)
{
    *Value = Offset == 0x04 ? CpStatus : Offset == 0x8c ? Hardware : Gfx.Wptr;
    return GfxStep(Context, 'R', Offset, 0);
}

static NTSTATUS NTAPI
GfxWrite(PVOID Context, ULONG Offset, ULONG Value)
{
    static const ULONG Direct[] = {0x38181, 0x16000, 0, 0xdeadbeef};
    static const ULONG Indirect[] = {0x38181, 0x16004, 0, 0xdeadbeef};
    static const ULONG Dispatch[] = {0x30082, 0x15000, 0, 4, 0x30083, 0x16000, 0, 1};
    ULONG Index;
    NTSTATUS Status = GfxStep(Context, 'W', Offset, Value);

    if (Status != STATUS_SUCCESS || Offset != 0x24)
        return Status;
    if (!Value)
    {
        for (Index = 0; Index < 512 && Gfx.Commands[Index] == 0x80; ++Index)
            ;
        HOST_CHECK(Index == 512);
    }
    else if (Value == 16)
    {
        HOST_CHECK(RtlEqualMemory(Gfx.Commands, Direct, sizeof(Direct)));
        HOST_CHECK(Gfx.Writeback[0] == 0xcafedead && Gfx.Writeback[1] == 0xdeadbeef);
        HOST_CHECK(Gfx.Indirect[0] == 0x5a5a5a5a);
        for (Index = 4; Index < 16; ++Index)
            HOST_CHECK(Gfx.Commands[Index] == 0x80);
    }
    else if (Value == 32)
    {
        HOST_CHECK(Gfx.Wptr == 16 && Gfx.Writeback[0] == 0xdeadbeef && Gfx.Writeback[1] == 0xcafedead);
        HOST_CHECK(RtlEqualMemory(Gfx.Indirect, Indirect, sizeof(Indirect)));
        HOST_CHECK(RtlEqualMemory(Gfx.Commands + 16, Dispatch, sizeof(Dispatch)));
        for (Index = 24; Index < 32; ++Index)
            HOST_CHECK(Gfx.Commands[Index] == 0x80);
    }
    if (!DropPublish || Value != 32)
        Gfx.Wptr = Value;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
GfxDelay(PVOID Context, ULONG Us)
{
    NTSTATUS Status = GfxStep(Context, 'D', 0, Us);
    if (Status != STATUS_SUCCESS)
        return Status;
    if (!Gfx.Wptr)
    {
        if (LosePower)
            Io.PowerState = PowerDeviceD3;
        if (Gfx.RestoreDisplay)
            Io.BothCrtcsDisabled = FALSE;
    }
    else if (Gfx.Wptr == 16 && !Gfx.HoldDirect)
        Gfx.Writeback[0] = Gfx.Commands[3];
    else if (Gfx.Wptr == 32)
    {
        if (!Gfx.HoldIb)
            Gfx.Writeback[1] = Gfx.Indirect[3];
        if (!Gfx.HoldFence && Us == 2)
            Gfx.Writeback[0] = Gfx.Commands[23];
    }
    return STATUS_SUCCESS;
}

static VOID
ResetGfx(VOID)
{
    Reset();
    RtlZeroMemory(&Gfx, sizeof(Gfx));
    RtlFillMemory(Gfx.Commands, sizeof(Gfx.Commands), 0x5a);
    RtlFillMemory(Gfx.Indirect, sizeof(Gfx.Indirect), 0x5a);
    Gfx.Writeback[0] = Gfx.Writeback[1] = 0xdeadbeef;
    Io.Context = &Gfx;
    Io.Read32 = GfxRead;
    Io.Write32 = GfxWrite;
    Io.DelayUs = GfxDelay;
    Memory.Ring = (LG110_XDMA_BUFFER){Gfx.Commands, 0x14000, 4096};
    Memory.Ib = (LG110_XDMA_BUFFER){Gfx.Indirect, 0x15000, 4096};
    Memory.Fence = (LG110_XDMA_BUFFER){Gfx.Writeback, 0x16000, 4096};
}

static NTSTATUS
ProbeGfx(ULONG TimeoutUs)
{
    NTSTATUS Status = Lg110ProbeGfxRing(&Ring, &Resources, &Io, &Cp, &Memory, TimeoutUs);
    HOST_CHECK(!Wptr && !Buffer[0] && !Ib[0] && !Fence);
    HOST_CHECK(Gfx.Commands[512] == 0x5a5a5a5a && Gfx.Indirect[16] == 0x5a5a5a5a && !Gfx.Writeback[2]);
    return Status;
}

static VOID
CheckGfxProbe(VOID)
{
    LG110_XDMA_BUFFER Page = {Cursor, 0x10000, sizeof(Cursor)};
    ULONG Before;

    ResetGfx();
    Memory.Fence.Bytes = 4;
    HOST_CHECK(ProbeGfx(7) == STATUS_INVALID_PARAMETER && !Calls);
    Memory.Fence.Bytes = 8;
    Io.BothCrtcsDisabled = FALSE;
    HOST_CHECK(ProbeGfx(7) == STATUS_INVALID_DEVICE_STATE && !Calls);
    Io.BothCrtcsDisabled = TRUE;
    HOST_CHECK(ProbeGfx(7) == STATUS_SUCCESS && Calls == RTL_NUMBER_OF(GfxEvents));
    HOST_CHECK(Ring.Graphics && Ring.Phase == Lg110RingReady && Ring.Sequence == 1);
    HOST_CHECK(Gfx.Wptr == 32 && Ring.WriteIndex == 32 && Gfx.Commands[32] == 0x80);
    HOST_CHECK(Gfx.Writeback[0] == 1 && Gfx.Writeback[1] == 0xdeadbeef);
    Before = Calls;
    HOST_CHECK(Submit(2) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Upload(&Page, 64, 2) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(ProbeGfx(7) == STATUS_INVALID_DEVICE_STATE && Calls == Before);
}

static VOID
CheckGfxFailures(VOID)
{
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(GfxEvents); ++Index)
    {
        ResetGfx();
        FailAt = Index + 1;
        Failure = STATUS_PENDING;
        HOST_CHECK_MSG(ProbeGfx(7) == STATUS_IO_DEVICE_ERROR && Calls == FailAt, "GFX event %u", FailAt);
        HOST_CHECK_MSG(Ring.Phase == GfxEvents[Index].FailurePhase, "GFX event %u", FailAt);
    }
    ResetGfx();
    Gfx.Wptr = 16;
    HOST_CHECK(ProbeGfx(7) == STATUS_DEVICE_BUSY && Calls == 3 && Ring.Phase == Lg110RingCold);
    ResetGfx();
    Gfx.Wptr = MAXULONG;
    HOST_CHECK(ProbeGfx(7) == STATUS_DEVICE_DATA_ERROR && Calls == 3 && Ring.Phase == Lg110RingCold);
    ResetGfx();
    FailAt = 6;
    Failure = STATUS_TIMEOUT;
    HOST_CHECK(ProbeGfx(7) == STATUS_IO_TIMEOUT && Calls == 6 && Ring.Phase == Lg110RingUncertain);
    ResetGfx();
    Gfx.HoldDirect = TRUE;
    HOST_CHECK(ProbeGfx(1) == STATUS_IO_TIMEOUT && Calls == 13 && Gfx.Wptr == 16);
    HOST_CHECK(Ring.Phase == Lg110RingDraining && Gfx.Indirect[0] == 0x5a5a5a5a);
    ResetGfx();
    Gfx.HoldFence = TRUE;
    HOST_CHECK(ProbeGfx(7) == STATUS_IO_TIMEOUT && Calls == 18 && Gfx.Wptr == 32);
    HOST_CHECK(Ring.Phase == Lg110RingDraining && Gfx.Writeback[1] == 0xdeadbeef);
    Gfx.Writeback[0] = 1;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);
    ResetGfx();
    Gfx.HoldIb = TRUE;
    HOST_CHECK(ProbeGfx(7) == STATUS_DEVICE_DATA_ERROR && Gfx.Writeback[0] == 1);
    HOST_CHECK(Ring.Phase == Lg110RingUncertain && Gfx.Writeback[1] == 0xcafedead);
    ResetGfx();
    DropPublish = TRUE;
    HOST_CHECK(ProbeGfx(7) == STATUS_DEVICE_DATA_ERROR && Ring.Phase == Lg110RingDraining);
    HOST_CHECK(Calls == 16 && Gfx.Wptr == 16 && Ring.WriteIndex == 32);
}

static VOID
CheckGfxSettle(BOOLEAN PowerLoss)
{
    NTSTATUS Status;

    ResetGfx();
    LosePower = PowerLoss;
    Gfx.RestoreDisplay = !PowerLoss;
    Status = ProbeGfx(7);
    HOST_CHECK_MSG(Status == STATUS_INVALID_DEVICE_STATE && Ring.Phase == Lg110RingUncertain && Calls == 6,
                   "%s during GFX settle: status %#x, phase %u, calls %u",
                   PowerLoss ? "D3" : "CRTC restore", (unsigned)Status, (unsigned)Ring.Phase, (unsigned)Calls);
}

static uint32_t KernelIb[1024];
static ULONG ExpectedWords, GfxAccesses;

static NTSTATUS NTAPI
GfxRunRead(PVOID Context, ULONG Offset, PULONG Value)
{
    HOST_CHECK(Context == &Gfx && Offset == 0x24 && GfxAccesses++ % 3 != 1);
    *Value = Gfx.Wptr;
    return ++Calls == FailAt ? Failure : STATUS_SUCCESS;
}

static NTSTATUS NTAPI
GfxRunWrite(PVOID Context, ULONG Offset, ULONG Value)
{
    const uint32_t Block[] = {0x30082, 0x15000, 0, ExpectedWords, 0x30083, 0x16000, 0, ExpectedSequence,
                              0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};

    HOST_CHECK(Context == &Gfx && Offset == 0x24 && GfxAccesses++ % 3 == 1);
    HOST_CHECK(Value == ((Gfx.Wptr + 16) & 511) && Ring.WriteIndex == Value);
    HOST_CHECK(Gfx.Wptr <= 496 && RtlEqualMemory(Gfx.Commands + Gfx.Wptr, Block, sizeof(Block)));
    HOST_CHECK(RtlEqualMemory(Gfx.Indirect, KernelIb, ExpectedWords * sizeof(uint32_t)));
    HOST_CHECK(Gfx.Writeback[0] != ExpectedSequence && Gfx.Writeback[1] == 0xdeadbeef);
    if (!DropPublish)
        Gfx.Wptr = Value;
    return ++Calls == FailAt ? Failure : STATUS_SUCCESS;
}

static NTSTATUS NTAPI
GfxRunDelay(PVOID Context, ULONG Us)
{
    HOST_CHECK(Context == &Gfx && Us > 0 && Us <= 5);
    DelayTotal += Us;
    if (LosePower)
        Io.PowerState = PowerDeviceD3;
    if (CompleteAt && DelayTotal >= CompleteAt)
        Gfx.Writeback[0] = ExpectedSequence;
    return ++Calls == FailAt ? Failure : STATUS_SUCCESS;
}

static VOID
StartGfx(VOID)
{
    ULONG Index;

    ResetGfx();
    HOST_CHECK(ProbeGfx(7) == STATUS_SUCCESS);
    Io.BothCrtcsDisabled = FALSE;
    Io.Read32 = GfxRunRead;
    Io.Write32 = GfxRunWrite;
    Io.DelayUs = GfxRunDelay;
    Calls = GfxAccesses = 0;
    for (Index = 0; Index < RTL_NUMBER_OF(KernelIb); ++Index)
        KernelIb[Index] = 0x81000000u + Index;
}

static NTSTATUS
SubmitGfx(ULONG Words, ULONG Sequence)
{
    ExpectedWords = Words;
    ExpectedSequence = Sequence;
    return Lg110SubmitGfxIb(&Ring, KernelIb, Words, Sequence);
}

static VOID
CheckGfxAsync(VOID)
{
    StartGfx();
    HOST_CHECK(SubmitGfx(144, 2) == STATUS_SUCCESS && Calls == 3 && !DelayTotal);
    HOST_CHECK(Ring.Phase == Lg110RingPending && Ring.WriteIndex == 48 && Ring.Sequence == 2);
    HOST_CHECK(Gfx.Indirect[144] == 0x5a5a5a5a && Gfx.Writeback[0] == 1);
    KernelIb[143] = 0;
    HOST_CHECK(Lg110SubmitGfxIb(&Ring, KernelIb, 144, 3) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Gfx.Indirect[143] == 0x8100008f && Calls == 3);
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_IO_TIMEOUT && Ring.Phase == Lg110RingPending);
    CompleteAt = 7;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 7) == STATUS_SUCCESS && DelayTotal == 7 && Calls == 5);
    HOST_CHECK(Ring.Phase == Lg110RingReady && Gfx.Writeback[0] == 2);
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(SubmitGfx(144, 3) == STATUS_SUCCESS && Ring.WriteIndex == 64);
    Gfx.Writeback[0] = 3;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 100000) == STATUS_SUCCESS && DelayTotal == 7);
}

static VOID
CheckGfxWrap(VOID)
{
    ULONG Index;

    StartGfx();
    for (Index = 2; Index <= 31; ++Index)
    {
        HOST_CHECK(SubmitGfx(1024, Index) == STATUS_SUCCESS);
        Gfx.Writeback[0] = Index;
        HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingReady);
    }
    HOST_CHECK(!Gfx.Wptr && !Ring.WriteIndex && Gfx.Commands[512] == 0x5a5a5a5a);
    HOST_CHECK(Gfx.Indirect[1023] == 0x810003ff && Gfx.Writeback[1] == 0xdeadbeef);
    HOST_CHECK(SubmitGfx(4, MAXULONG) == STATUS_SUCCESS && Gfx.Wptr == 16);
    Gfx.Writeback[0] = MAXULONG;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS);
    HOST_CHECK(SubmitGfx(4, 0) == STATUS_SUCCESS && Gfx.Wptr == 32);
    Gfx.Writeback[0] = 0;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS && !DelayTotal);
}

static VOID
CheckGfxIbGates(VOID)
{
    const uint32_t *Invalid[] = {NULL, (const uint32_t *)(ULONG_PTR)0x1000,
        (const uint32_t *)((PUCHAR)KernelIb + 1), (const uint32_t *)(MAXULONG_PTR - 3),
        (const uint32_t *)&Ring, (const uint32_t *)&Io, (const uint32_t *)Gfx.Commands,
        (const uint32_t *)Gfx.Indirect, (const uint32_t *)Gfx.Writeback};
    ULONG Index;

    Reset();
    HOST_CHECK(Lg110SubmitGfxIb(NULL, KernelIb, 4, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110WaitGfxFence(NULL, 0) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitGfx(4, 2) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Start() == STATUS_SUCCESS && SubmitGfx(4, 2) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Submit(2) == STATUS_SUCCESS && Lg110WaitGfxFence(&Ring, 0) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Ring.Phase == Lg110RingPending);

    ResetGfx();
    HOST_CHECK(ProbeGfx(0) == STATUS_IO_TIMEOUT && Ring.Phase == Lg110RingPending);
    Gfx.Writeback[0] = 0xdeadbeef;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingReady);
    HOST_CHECK(SubmitGfx(4, 2) == STATUS_INVALID_DEVICE_STATE && Calls == 12);

    StartGfx();
    HostIrql = APC_LEVEL;
    HOST_CHECK(SubmitGfx(4, 2) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    Io.FirmwareDisplayReleased = FALSE;
    HOST_CHECK(SubmitGfx(4, 2) == STATUS_INVALID_DEVICE_STATE);
    Io.FirmwareDisplayReleased = TRUE;
    HOST_CHECK(SubmitGfx(144, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitGfx(0, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitGfx(143, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitGfx(1025, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitGfx(0x01000004, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitGfx(MAXULONG, 2) == STATUS_INVALID_PARAMETER);
    for (Index = 0; Index < RTL_NUMBER_OF(Invalid); ++Index)
        HOST_CHECK(Lg110SubmitGfxIb(&Ring, Invalid[Index], 4, 2) == STATUS_INVALID_PARAMETER);
    Ring.Memory.Ib.GpuAddress++;
    HOST_CHECK(SubmitGfx(4, 2) == STATUS_INVALID_PARAMETER);
    Ring.Memory.Ib.GpuAddress = Memory.Fence.GpuAddress;
    HOST_CHECK(SubmitGfx(4, 2) == STATUS_INVALID_PARAMETER);
    Ring.Memory.Ib.GpuAddress = Memory.GartBytes;
    HOST_CHECK(SubmitGfx(4, 2) == STATUS_INVALID_PARAMETER);
    Ring.Memory = Memory;
    Ring.Memory.BusMasterEnabled = FALSE;
    HOST_CHECK(SubmitGfx(4, 2) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(!Calls && Gfx.Indirect[0] == 0x38181 && Gfx.Commands[32] == 0x80 && Gfx.Wptr == 32);
    HOST_CHECK(Ring.Phase == Lg110RingReady && Ring.Sequence == 1 && Gfx.Writeback[0] == 1);
}

static VOID
CheckGfxPublishFailures(VOID)
{
    ULONG Index;

    StartGfx();
    Gfx.Writeback[0] = 0;
    HOST_CHECK(SubmitGfx(144, 2) == STATUS_DEVICE_DATA_ERROR && !Calls);
    HOST_CHECK(Ring.Phase == Lg110RingUncertain && Gfx.Indirect[0] == 0x38181);
    StartGfx();
    Gfx.Wptr = 16;
    HOST_CHECK(SubmitGfx(144, 2) == STATUS_DEVICE_DATA_ERROR && Calls == 1);
    HOST_CHECK(Ring.Phase == Lg110RingUncertain && Gfx.Indirect[0] == 0x38181);
    for (Index = 2; Index <= 3; ++Index)
    {
        StartGfx();
        FailAt = Index;
        Failure = STATUS_PENDING;
        HOST_CHECK(SubmitGfx(144, 2) == STATUS_IO_DEVICE_ERROR && Calls == Index);
        HOST_CHECK(Ring.Phase == Lg110RingDraining && Ring.Sequence == 2 && Ring.WriteIndex == 48);
        HOST_CHECK(SubmitGfx(4, 3) == STATUS_INVALID_DEVICE_STATE && Calls == Index);
        Gfx.Writeback[0] = 2;
        HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);
    }
    StartGfx();
    DropPublish = TRUE;
    HOST_CHECK(SubmitGfx(144, 2) == STATUS_DEVICE_DATA_ERROR && Gfx.Wptr == 32);
    HOST_CHECK(Ring.Phase == Lg110RingDraining && Ring.WriteIndex == 48);
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_IO_TIMEOUT && Ring.Phase == Lg110RingDraining);
}

static VOID
CheckGfxWaitFailures(VOID)
{
    StartGfx();
    HOST_CHECK(SubmitGfx(144, 2) == STATUS_SUCCESS);
    HostIrql = APC_LEVEL;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 1) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 100001) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(!DelayTotal && Ring.Phase == Lg110RingPending);
    Gfx.Writeback[0] = 3;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 6) == STATUS_IO_TIMEOUT && DelayTotal == 6 && Calls == 5);
    HOST_CHECK(Ring.Phase == Lg110RingDraining && SubmitGfx(144, 4) == STATUS_INVALID_DEVICE_STATE);
    Gfx.Writeback[0] = 2;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);
    HOST_CHECK(SubmitGfx(144, 4) == STATUS_INVALID_DEVICE_STATE && Calls == 5);

    StartGfx();
    HOST_CHECK(SubmitGfx(144, 2) == STATUS_SUCCESS);
    FailAt = 4;
    Failure = STATUS_TIMEOUT;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 7) == STATUS_IO_TIMEOUT && DelayTotal == 5);
    HOST_CHECK(Ring.Phase == Lg110RingDraining);

    StartGfx();
    HOST_CHECK(SubmitGfx(144, 2) == STATUS_SUCCESS);
    LosePower = TRUE;
    CompleteAt = 5;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 7) == STATUS_INVALID_DEVICE_STATE && DelayTotal == 5);
    HOST_CHECK(Ring.Phase == Lg110RingDraining && Gfx.Writeback[0] == 2);
    Io.PowerState = PowerDeviceD0;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);
}

static const uint32_t *VmPacket;

static NTSTATUS NTAPI
GfxVmWrite(PVOID Context, ULONG Offset, ULONG Value)
{
    ULONG Index;

    HOST_CHECK(Context == &Gfx && Offset == 0x24 && GfxAccesses++ % 3 == 1);
    HOST_CHECK(Value == ((Gfx.Wptr + 32) & 511) && Ring.WriteIndex == Value);
    for (Index = 0; Index < 32; ++Index)
        HOST_CHECK_MSG(Gfx.Commands[(Gfx.Wptr + Index) & 511] == VmPacket[Index], "VM packet word %u", Index);
    HOST_CHECK(Gfx.Writeback[0] != VmPacket[24] && Gfx.Writeback[2] != VmPacket[16]);
    HOST_CHECK(Gfx.Writeback[1] == 0xdeadbeef && !Gfx.Writeback[3]);
    if (!DropPublish)
        Gfx.Wptr = Value;
    return ++Calls == FailAt ? Failure : STATUS_SUCCESS;
}

static NTSTATUS
SubmitVm(ULONG Vmid, ULONG Pasid, ULONGLONG Root, ULONGLONG Va, ULONG Count, ULONG Sequence)
{
    static const uint32_t Pgd[] = {0, 0x10028, 0x10030, 0x10038};
    ULONG Low = Vmid < RTL_NUMBER_OF(Pgd) ? Pgd[Vmid] : 0;
    const uint32_t Packet[] = {
        0x3008a, 0, Vmid, Pasid,
        0x28081, Low, (uint32_t)Root, 0x28081, Low + 4, 0x10000,
        0x28081, 0x10018, (Vmid << 8) | 1,
        0x30083, 0x16008, 0, Sequence,
        0x30082, (uint32_t)Va, (uint32_t)(Va >> 32), (Vmid << 24) | Count,
        0x30083, 0x16000, 0, Sequence,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    NTSTATUS Status;

    ExpectedSequence = Sequence;
    VmPacket = Packet;
    Io.Write32 = GfxVmWrite;
    Status = Lg110SubmitGfxVmIb(&Ring, Vmid, Pasid, Root, Va, Count, Sequence);
    Io.Write32 = GfxRunWrite;
    VmPacket = NULL;
    return Status;
}

static VOID
CheckGfxVm(VOID)
{
    const ULONGLONG Root = (1ULL << 48) | 0x1004000;
    uint32_t SavedIb[1024];

    StartGfx();
    RtlCopyMemory(SavedIb, Gfx.Indirect, sizeof(SavedIb));
    Gfx.Writeback[2] = 2;
    HOST_CHECK(SubmitVm(1, 0x8234, Root, 0x1234567800ULL, 144, 2) == STATUS_SUCCESS && Calls == 3);
    HOST_CHECK(Ring.Phase == Lg110RingPending && Ring.WriteIndex == 64 && Ring.Sequence == 2);
    HOST_CHECK(RtlEqualMemory(SavedIb, Gfx.Indirect, sizeof(SavedIb)) && Gfx.Writeback[0] == 1);
    HOST_CHECK(SubmitVm(1, 1, Root, 0x100000, 144, 3) == STATUS_DEVICE_BUSY && Calls == 3);
    Gfx.Writeback[2] = 2;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_IO_TIMEOUT && Ring.Phase == Lg110RingPending);
    CompleteAt = 7;
    ExpectedSequence = 2;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 7) == STATUS_SUCCESS && Ring.Phase == Lg110RingReady);
    HOST_CHECK(SubmitVm(3, 0xffff, Root, (1ULL << 40) - 0x100020, 8, 3) == STATUS_SUCCESS);
    Gfx.Writeback[0] = 3;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_IO_TIMEOUT && Ring.Phase == Lg110RingPending);
    Gfx.Writeback[2] = 3;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingReady);
    HOST_CHECK(SubmitGfx(144, 4) == STATUS_SUCCESS && Gfx.Wptr == 112);
    Gfx.Writeback[0] = 4;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS && Gfx.Writeback[2] == 3);
}

static VOID
CheckGfxVmGates(VOID)
{
    const ULONGLONG Root = (1ULL << 48) | 0x1000000;
    const ULONGLONG Limit = (1ULL << 40) - 0x100000;
    const ULONGLONG BadRoots[] = {0, 0x1000000, Root + 4096, Root | (1ULL << 32),
                                  (1ULL << 48) | 0xff00000, (1ULL << 48) | 0x10000000};
    const ULONGLONG BadVa[] = {0xfffe0, 0x100010, Limit - 32, Limit, 1ULL << 40, ~31ULL};
    ULONG Index;

    Reset();
    HOST_CHECK(Start() == STATUS_SUCCESS);
    HOST_CHECK(Lg110SubmitGfxVmIb(&Ring, 1, 1, Root, 0x100000, 144, 2) == STATUS_INVALID_DEVICE_STATE);
    StartGfx();
    HOST_CHECK(SubmitVm(0, 1, Root, 0x100000, 144, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitVm(4, 1, Root, 0x100000, 144, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitVm(1, 0, Root, 0x100000, 144, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitVm(1, 0x10000, Root, 0x100000, 144, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitVm(1, 1, Root, 0x100000, 144, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitVm(1, 1, Root, 0x100000, 0, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitVm(1, 1, Root, 0x100000, 143, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitVm(1, 1, Root, 0x100000, 0x1000000, 2) == STATUS_INVALID_PARAMETER);
    for (Index = 0; Index < RTL_NUMBER_OF(BadRoots); ++Index)
        HOST_CHECK(SubmitVm(1, 1, BadRoots[Index], 0x100000, 144, 2) == STATUS_INVALID_PARAMETER);
    for (Index = 0; Index < RTL_NUMBER_OF(BadVa); ++Index)
        HOST_CHECK(SubmitVm(1, 1, Root, BadVa[Index], 144, 2) == STATUS_INVALID_PARAMETER);
    Ring.Memory.GartBytes = 128u << 20;
    HOST_CHECK(SubmitVm(1, 1, Root + 2048, 0x100000, 144, 2) == STATUS_INVALID_PARAMETER);
    Ring.Memory = Memory;
    Ring.Memory.Fence.Bytes = 11;
    HOST_CHECK(SubmitVm(1, 1, Root, 0x100000, 144, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Ring.Phase == Lg110RingReady && !Calls && Gfx.Wptr == 32 && Gfx.Commands[32] == 0x80);
    HOST_CHECK(Gfx.Writeback[0] == 1 && !Gfx.Writeback[2] && Gfx.Indirect[0] == 0x38181);
    Ring.Memory.Fence.Bytes = 12;
    HOST_CHECK(SubmitVm(1, 1, Root, 0x100000, 0xfffffe, 2) == STATUS_SUCCESS);
    Gfx.Writeback[0] = Gfx.Writeback[2] = 2;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS);
    Ring.Memory.GartBytes = 128u << 20;
    HOST_CHECK(SubmitVm(1, 1, Root + 4096, 0x100000, 144, 3) == STATUS_SUCCESS);
    Gfx.Writeback[0] = 3;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_IO_TIMEOUT);
    Gfx.Writeback[2] = 3;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS);
}

static VOID
CheckGfxVmWrap(VOID)
{
    const ULONGLONG Root = (1ULL << 48) | 0x1000000;
    ULONG Sequence;

    StartGfx();
    HOST_CHECK(SubmitGfx(144, 2) == STATUS_SUCCESS);
    Gfx.Writeback[0] = 2;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS);
    for (Sequence = 3; Sequence <= 17; ++Sequence)
    {
        HOST_CHECK(SubmitVm(2, 1, Root, 0x100020, 144, Sequence) == STATUS_SUCCESS);
        Gfx.Writeback[0] = Gfx.Writeback[2] = Sequence;
        HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS);
    }
    HOST_CHECK(Gfx.Wptr == 16 && Gfx.Commands[496] == 0x3008a && Gfx.Commands[0] == 17);
    HOST_CHECK(Gfx.Commands[1] == 0x30082 && Gfx.Commands[15] == 0x80 && Gfx.Commands[512] == 0x5a5a5a5a);
    HOST_CHECK(Gfx.Indirect[143] == KernelIb[143] && Gfx.Indirect[144] == 0x5a5a5a5a);
}

static VOID
CheckGfxVmDrain(VOID)
{
    const ULONGLONG Root = (1ULL << 48) | 0x1000000;

    StartGfx();
    Gfx.Writeback[2] = 2;
    HOST_CHECK(SubmitVm(1, 1, Root, 0x100000, 144, 2) == STATUS_SUCCESS);
    Gfx.Writeback[0] = 2;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 7) == STATUS_IO_TIMEOUT && DelayTotal == 7);
    HOST_CHECK(Ring.Phase == Lg110RingDraining && Lg110StopXdmaRing(&Ring, 0) == STATUS_IO_TIMEOUT);
    HOST_CHECK(SubmitVm(1, 1, Root, 0x100000, 144, 3) == STATUS_INVALID_DEVICE_STATE);
    Gfx.Writeback[2] = 2;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);

    StartGfx();
    FailAt = 2;
    HOST_CHECK(SubmitVm(3, 1, Root, 0x100000, 144, 0) == STATUS_IO_DEVICE_ERROR);
    HOST_CHECK(Ring.Phase == Lg110RingDraining && Ring.WriteIndex == 64 && !Ring.Sequence);
    Gfx.Writeback[2] = 0;
    HOST_CHECK(Lg110WaitGfxFence(&Ring, 0) == STATUS_IO_TIMEOUT);
    Gfx.Writeback[0] = 0;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);

    StartGfx();
    Gfx.Wptr = 16;
    HOST_CHECK(SubmitVm(1, 1, Root, 0x100000, 144, 2) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(Ring.Phase == Lg110RingUncertain && !Gfx.Writeback[2] && Gfx.Commands[32] == 0x80);
}

static ULONG XdmaWb[4];
static const ULONGLONG XdmaRoot = (1ULL << 48) | 0x1004000;

static VOID
StartXdmaVm(ULONG GartMiB)
{
    Reset();
    XdmaWb[0] = XdmaWb[2] = 0;
    XdmaWb[1] = XdmaWb[3] = 0x5a5a5a5a;
    Memory.GartBytes = GartMiB << 20;
    if (GartMiB == 128)
    {
        Memory.Ring.GpuAddress = 0x1000;
        Memory.Ib.GpuAddress = 0x2000;
    }
    Memory.Fence = (LG110_XDMA_BUFFER){XdmaWb, GartMiB == 128 ? 0x3000u : 0xc000u, 12};
    HOST_CHECK(Start() == STATUS_SUCCESS);
    CompleteAt = 1;
    HOST_CHECK(Probe(1) == STATUS_SUCCESS && Wptr == 16 && XdmaWb[0] == 0xdeadbeef);
    CompleteAt = DelayTotal = 0;
    Io.BothCrtcsDisabled = FALSE;
}

static NTSTATUS NTAPI
XdmaVmWrite(PVOID Context, ULONG Offset, ULONG Value)
{
    ULONG Index;

    HOST_CHECK(Context == Buffer && Offset == 0x38 && Value == ((Wptr + 32) & 511));
    HOST_CHECK(Ring.WriteIndex == Value && Ring.Sequence == ExpectedSequence);
    HOST_CHECK(Ring.Phase == Lg110RingDraining && Ring.VmFlushPending);
    HOST_CHECK(XdmaWb[0] != ExpectedSequence && XdmaWb[2] == ~ExpectedSequence);
    HOST_CHECK(XdmaWb[1] == 0x5a5a5a5a && XdmaWb[3] == 0x5a5a5a5a);
    for (Index = 0; Index < 32; ++Index)
        HOST_CHECK_MSG(Buffer[(Wptr + Index) & 511] == VmPacket[Index], "XDMA VM word %u", Index);
    if (!DropPublish)
        Wptr = Value;
    return ++Calls == FailAt ? Failure : STATUS_SUCCESS;
}

static NTSTATUS
SubmitXdmaVm(ULONG Vmid, ULONG Pasid, ULONGLONG Root, ULONGLONG Va, ULONG Count, ULONG Sequence)
{
    static const uint32_t Pgd[] = {0, 0x10028, 0x10030, 0x10038};
    ULONG Low = Vmid < RTL_NUMBER_OF(Pgd) ? Pgd[Vmid] : 0;
    const uint32_t Packet[] = {
        0x3008a, 4, Vmid, Pasid,
        0x28081, Low, (uint32_t)Root, 0x28081, Low + 4, 0x10000,
        0x28081, 0x10018, (Vmid << 8) | 1,
        0x30083, Memory.Fence.GpuAddress + 8, 0, Sequence,
        0x30082, (uint32_t)Va, (uint32_t)(Va >> 32), (Vmid << 24) | Count,
        0x30083, Memory.Fence.GpuAddress, 0, Sequence,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    NTSTATUS Status;

    ExpectedSequence = Sequence;
    VmPacket = Packet;
    Io.Write32 = XdmaVmWrite;
    Status = Lg110SubmitXdmaVmIb(&Ring, Vmid, Pasid, Root, Va, Count, Sequence);
    Io.Write32 = Write32;
    VmPacket = NULL;
    return Status;
}

static VOID
CheckXdmaVm(VOID)
{
    LG110_XDMA_BUFFER Page = {Cursor, 0x10000, sizeof(Cursor)};
    ULONG SavedIb[17], Before;

    StartXdmaVm(256);
    HOST_CHECK(Submit(1) == STATUS_SUCCESS);
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 16, 2) == STATUS_DEVICE_BUSY);
    XdmaWb[0] = 1;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS);
    RtlCopyMemory(SavedIb, Ib, sizeof(Ib));
    XdmaWb[2] = MAXULONG;
    HOST_CHECK(SubmitXdmaVm(3, 0xffff, XdmaRoot, 0x1234567800ULL, 16, MAXULONG) == STATUS_SUCCESS);
    HOST_CHECK(XdmaWb[0] == 1 && !XdmaWb[2] && Wptr == 64 && Ring.Phase == Lg110RingPending);
    Before = Calls;
    XdmaWb[0] = MAXULONG;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_IO_TIMEOUT && Ring.Phase == Lg110RingPending);
    HOST_CHECK(Submit(2) == STATUS_DEVICE_BUSY && Upload(&Page, sizeof(Cursor), 2) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Probe(1) == STATUS_DEVICE_BUSY && Calls == Before);
    HOST_CHECK(RtlEqualMemory(SavedIb, Ib, sizeof(Ib)) && Ring.VmFlushPending);
    XdmaWb[2] = MAXULONG;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS && !Ring.VmFlushPending);
    HOST_CHECK(SubmitXdmaVm(2, 1, XdmaRoot, (1ULL << 40) - 0x100100, 64, 0) == STATUS_SUCCESS);
    XdmaWb[2] = 0;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_IO_TIMEOUT && !DelayTotal);
    CompleteAt = 7;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 7) == STATUS_SUCCESS && DelayTotal == 7 && Calls == Before + 5);
    HOST_CHECK(Ring.Phase == Lg110RingReady && !Ring.VmFlushPending && RtlEqualMemory(SavedIb, Ib, sizeof(Ib)));
    Destination.Cpu.Length = sizeof(Cursor);
    HOST_CHECK(Upload(&Page, sizeof(Cursor), 3) == STATUS_SUCCESS && Wptr == 112);
    XdmaWb[0] = 3;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS && !XdmaWb[2]);
    HOST_CHECK(Submit(4) == STATUS_SUCCESS && Wptr == 128);
    XdmaWb[0] = 4;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS && !XdmaWb[2]);
}

static VOID
CheckXdmaVmGates(VOID)
{
    const ULONGLONG BadRoots[] = {0, 0x1004000, XdmaRoot + 4096, XdmaRoot | (1ULL << 32),
                                  (1ULL << 48) | 0xff00000, 0xe4801004000ULL};
    const ULONGLONG BadVa[] = {0xfff00, 0x100020, (1ULL << 40) - 0x100100, 1ULL << 40, ~255ULL};
    const ULONG BadWords[] = {0, 7, 8, 12, 20, 0xffffff, 0x1000000, MAXULONG};
    ULONG Index, Before;

    StartGfx();
    HOST_CHECK(Lg110SubmitXdmaVmIb(&Ring, 1, 1, XdmaRoot, 0x100000, 16, 1) == STATUS_INVALID_DEVICE_STATE);
    StartXdmaVm(256);
    Before = Calls;
    HostIrql = APC_LEVEL;
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 16, 1) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Lg110SubmitGfxVmIb(&Ring, 1, 1, XdmaRoot, 0x100000, 16, 1) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(SubmitXdmaVm(0, 1, XdmaRoot, 0x100000, 16, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitXdmaVm(4, 1, XdmaRoot, 0x100000, 16, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitXdmaVm(1, 0, XdmaRoot, 0x100000, 16, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitXdmaVm(1, 0x10000, XdmaRoot, 0x100000, 16, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 16, 0xdeadbeef) == STATUS_INVALID_PARAMETER);
    for (Index = 0; Index < RTL_NUMBER_OF(BadRoots); ++Index)
        HOST_CHECK(SubmitXdmaVm(1, 1, BadRoots[Index], 0x100000, 16, 1) == STATUS_INVALID_PARAMETER);
    for (Index = 0; Index < RTL_NUMBER_OF(BadVa); ++Index)
        HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, BadVa[Index], 72, 1) == STATUS_INVALID_PARAMETER);
    for (Index = 0; Index < RTL_NUMBER_OF(BadWords); ++Index)
        HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, BadWords[Index], 1) == STATUS_INVALID_PARAMETER);
    Ring.Memory.GartBytes = 64u << 20;
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 16, 1) == STATUS_INVALID_PARAMETER);
    Ring.Memory = Memory;
    Ring.Memory.Fence.Bytes = 11;
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 16, 1) == STATUS_INVALID_PARAMETER);
    Ring.Memory = Memory;
    Ring.Memory.Fence.GpuAddress = 0x8000;
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 16, 1) == STATUS_INVALID_PARAMETER);
    Ring.Memory = Memory;
    Ring.Memory.DmaCoherent = FALSE;
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 16, 1) == STATUS_INVALID_DEVICE_STATE);
    Ring.Memory = Memory;
    HOST_CHECK(Calls == Before && Wptr == 16 && Buffer[16] == 0x80 && !Ib[0] && !XdmaWb[2]);
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 0xfffff8, 1) == STATUS_SUCCESS);
    XdmaWb[0] = XdmaWb[2] = 1;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS);
    XdmaWb[0] = 7;
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 16, 2) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(Ring.Phase == Lg110RingUncertain && Wptr == 48 && XdmaWb[2] == 1);
}

static VOID
CheckXdmaVmRoots(VOID)
{
    const ULONGLONG Tail = (1ULL << 48) | 0xff00000;
    ULONG Before;

    StartXdmaVm(128);
    Before = Calls;
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot + 0x800, 0x100000, 16, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitXdmaVm(1, 1, Tail - 4096, 0x100000, 16, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Calls == Before && Wptr == 16 && !XdmaWb[2]);
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot + 4096, 0x100000, 16, 1) == STATUS_SUCCESS);
    HOST_CHECK(Buffer[22] == 0x1005000 && Buffer[30] == 0x3008 && Buffer[38] == 0x3000);
    XdmaWb[2] = 1;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_IO_TIMEOUT);
    XdmaWb[0] = 1;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS);
    HOST_CHECK(SubmitXdmaVm(3, 0xffff, Tail - 8192, 0x100000, 24, 2) == STATUS_SUCCESS);
    XdmaWb[0] = XdmaWb[2] = 2;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS);

    StartXdmaVm(256);
    HOST_CHECK(SubmitXdmaVm(1, 1, Tail - 8192, 0x100000, 16, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(SubmitXdmaVm(1, 1, Tail - 16384, 0x100000, 16, 1) == STATUS_SUCCESS);
    XdmaWb[0] = XdmaWb[2] = 1;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS);
}

static VOID
CheckXdmaVmWrap(VOID)
{
    ULONG Sequence;

    StartXdmaVm(256);
    for (Sequence = 1; Sequence <= 16; ++Sequence)
    {
        HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 16, Sequence) == STATUS_SUCCESS);
        XdmaWb[0] = XdmaWb[2] = Sequence;
        HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS);
    }
    HOST_CHECK(Wptr == 16 && Buffer[496] == 0x3008a && Buffer[0] == 16 && Buffer[1] == 0x30082);
    HOST_CHECK(Buffer[15] == 0x80 && Buffer[512] == 0xdeadbeef && !Ib[0] && Ib[16] == 0xdeadbeef);
}

static VOID
CheckXdmaVmDrain(VOID)
{
    ULONG Index;

    StartXdmaVm(256);
    Wptr = 32;
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 16, 1) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(Ring.Phase == Lg110RingUncertain && Buffer[16] == 0x80 && !XdmaWb[2] && !Ring.VmFlushPending);
    for (Index = 0; Index < 3; ++Index)
    {
        StartXdmaVm(256);
        DropPublish = Index == 0;
        FailAt = Index ? Calls + Index + 1 : 0;
        HOST_CHECK(SubmitXdmaVm(2, 1, XdmaRoot, 0x100000, 16, 1) ==
                   (Index ? STATUS_IO_DEVICE_ERROR : STATUS_DEVICE_DATA_ERROR));
        HOST_CHECK(Ring.Phase == Lg110RingDraining && Ring.WriteIndex == 48 && Ring.VmFlushPending);
        XdmaWb[2] = 1;
        HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_IO_TIMEOUT && Ring.VmFlushPending);
        XdmaWb[0] = 1;
        HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);
    }
    StartXdmaVm(256);
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 16, 1) == STATUS_SUCCESS);
    XdmaWb[0] = 1;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 7) == STATUS_IO_TIMEOUT && DelayTotal == 7);
    HOST_CHECK(Ring.Phase == Lg110RingDraining && Submit(2) == STATUS_INVALID_DEVICE_STATE);
    XdmaWb[2] = 1;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);

    StartXdmaVm(256);
    HOST_CHECK(SubmitXdmaVm(1, 1, XdmaRoot, 0x100000, 16, 1) == STATUS_SUCCESS);
    LosePower = TRUE;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 7) == STATUS_INVALID_DEVICE_STATE && DelayTotal == 5);
    Io.PowerState = PowerDeviceD0;
    Ring.Memory.Fence.Bytes = 8;
    HOST_CHECK(Lg110PollXdmaFence(&Ring, 0) == STATUS_INVALID_PARAMETER);
    Ring.Memory = Memory;
    Ring.Memory.Fence.Cpu = NULL;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_INVALID_PARAMETER && Ring.VmFlushPending);
    Ring.Memory = Memory;
    XdmaWb[0] = XdmaWb[2] = 1;
    HOST_CHECK(Lg110StopXdmaRing(&Ring, 0) == STATUS_SUCCESS && Ring.Phase == Lg110RingStopped);
}

int main(void)
{
    PVOID SavedSystemStart = MmSystemRangeStart;

    CheckGates();
    CheckQueue();
    CheckRestoredDisplay();
    CheckFailures();
    CheckWriteProbe();
    CheckWriteProbeFailures();
    CheckUploadPlan();
    CheckUpload();
    CheckUploadGates();
    CheckDrain();
    CheckGfxProbe();
    CheckGfxFailures();
    CheckGfxSettle(TRUE);
    CheckGfxSettle(FALSE);
    MmSystemRangeStart = (PVOID)(ULONG_PTR)0x10000;
    CheckGfxAsync();
    CheckGfxWrap();
    CheckGfxIbGates();
    CheckGfxPublishFailures();
    CheckGfxWaitFailures();
    CheckGfxVm();
    CheckGfxVmGates();
    CheckGfxVmWrap();
    CheckGfxVmDrain();
    CheckXdmaVm();
    CheckXdmaVmGates();
    CheckXdmaVmRoots();
    CheckXdmaVmWrap();
    CheckXdmaVmDrain();
    MmSystemRangeStart = SavedSystemStart;
    return HOST_CHECK_DONE();
}
