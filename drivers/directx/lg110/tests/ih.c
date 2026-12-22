/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Check LG100 IH vector decoding and BAR0 consumer transactions
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../ih.h"
#include <hostrt.h>

static ULONG Ring[1024];
static LG110_CP_IO Io;
static LG110_IH_STATE State;
static ULONG Producer, Acks, Reads, LastAck, Arrivals;
static NTSTATUS ReadStatus, WriteStatus, ClearStatus;
static ULONG Clears;
static BOOLEAN Cleared;

static NTSTATUS NTAPI
Read32(PVOID Context, ULONG Offset, PULONG Value)
{
    HOST_CHECK(Context == Ring && Offset == 0x4c);
    HOST_CHECK(Cleared == (HostIrql > DISPATCH_LEVEL));
    Cleared = FALSE;
    ++Reads;
    *Value = Producer;
    return ReadStatus;
}

static NTSTATUS NTAPI
Write32(PVOID Context, ULONG Offset, ULONG Value)
{
    if (Offset == 0x88)
    {
        HOST_CHECK(Context == Ring && Value == 0 && HostIrql > DISPATCH_LEVEL && !Cleared);
        ++Clears;
        Cleared = ClearStatus == STATUS_SUCCESS;
        return ClearStatus;
    }
    HOST_CHECK(Context == Ring && Offset == 0x50 && !Cleared);
    if (Value >= RTL_NUMBER_OF(Ring) || (Value & 3))
        return STATUS_INVALID_PARAMETER;
    HOST_CHECK(Value == State.WriteIndex);
    HOST_CHECK(State.ReadIndex == LastAck);
    ++Acks;
    if (WriteStatus != STATUS_SUCCESS)
        return WriteStatus;
    LastAck = Value;
    if (Arrivals)
    {
        --Arrivals;
        Ring[Value] = 0xe0;
        Producer = (Value + 4) % 1024;
    }
    return WriteStatus;
}

static VOID
Reset(VOID)
{
    RtlZeroMemory(&State, sizeof(State));
    RtlZeroMemory(Ring, sizeof(Ring));
    Producer = Acks = Reads = LastAck = Arrivals = 0;
    ReadStatus = WriteStatus = ClearStatus = STATUS_SUCCESS;
    Clears = 0;
    Cleared = FALSE;
    Io.Context = Ring;
    Io.Read32 = Read32;
    Io.Write32 = Write32;
    Io.Mapping.Base.QuadPart = 0xe481116d000LL;
    Io.Mapping.Length = 256;
    Io.PowerState = PowerDeviceD0;
    Io.ExclusiveColdStart = Io.FirmwareDisplayReleased = TRUE;
    Io.BothCrtcsDisabled = FALSE;
}

static NTSTATUS
Drain(VOID)
{
    return Lg110DrainIh(&Io, Ring, sizeof(Ring), &State);
}

static BOOLEAN
Service(VOID)
{
    BOOLEAN Handled;

    HostIrql = DISPATCH_LEVEL + 1;
    Handled = Lg110ServiceIh(&Io, Ring, &State);
    HostIrql = PASSIVE_LEVEL;
    return Handled;
}

static VOID
TestService(VOID)
{
    Reset();
    HOST_CHECK(!Service() && Clears == 1 && Reads == 1 && !Acks && !State.Failure);
    Ring[0] = 0x92;
    Ring[1] = 0x1234;
    Ring[4] = 0xb5;
    Producer = 8;
    Arrivals = 1;
    HOST_CHECK(Service() && Clears == 2 && Reads == 2 && Acks == 1 && LastAck == 8);
    HOST_CHECK(State.Failure == STATUS_IO_DEVICE_ERROR && State.FaultCount == 1);
    HOST_CHECK(State.GfxEopCount == 1 && !State.XdmaTrapCount && Producer == 12);
    HOST_CHECK(Service() && Clears == 3 && Reads == 3 && Acks == 2 && LastAck == 12);
    HOST_CHECK(State.XdmaTrapCount == 1 && State.Failure == STATUS_IO_DEVICE_ERROR);
    HOST_CHECK(!Service() && Clears == 4 && Reads == 4 && Acks == 2);
    Ring[12] = 0x93;
    Ring[16] = 0x20;
    Producer = 20;
    HOST_CHECK(Drain() == STATUS_IO_DEVICE_ERROR && LastAck == 20 && Clears == 4);
    HOST_CHECK(State.FirstFault.Data0 == 0x1234 && State.FaultCount == 2 && State.UnhandledCount == 1);
    HOST_CHECK(State.Failure == STATUS_IO_DEVICE_ERROR && State.ReadIndex == 20);

    Reset();
    ClearStatus = STATUS_PENDING;
    HOST_CHECK(!Service() && Clears == 1 && !Reads && !Acks && State.Failure == STATUS_IO_DEVICE_ERROR);
    ClearStatus = STATUS_SUCCESS;
    Producer = 4;
    Ring[0] = 0xe0;
    HOST_CHECK(Service() && Clears == 2 && Reads == 1 && LastAck == 4 && State.Failure == STATUS_IO_DEVICE_ERROR);
    Reset();
    ReadStatus = STATUS_DEVICE_REMOVED;
    HOST_CHECK(!Service() && Clears == 1 && Reads == 1 && !Acks && State.Failure == STATUS_DEVICE_REMOVED);
    Reset();
    Producer = 3;
    HOST_CHECK(!Service() && !Acks && State.Failure == STATUS_DEVICE_DATA_ERROR);
    Producer = 4;
    Ring[0] = 0xb5;
    HOST_CHECK(Service() && State.ReadIndex == 4 && State.Failure == STATUS_DEVICE_DATA_ERROR);
    Reset();
    Ring[0] = 0x93;
    Producer = 4;
    WriteStatus = STATUS_TIMEOUT;
    HOST_CHECK(!Service() && !State.ReadIndex && State.Failure == STATUS_IO_TIMEOUT);
    WriteStatus = STATUS_SUCCESS;
    Ring[4] = 0xe0;
    Producer = 8;
    HOST_CHECK(Service() && Acks == 2 && LastAck == 8 && State.ReadIndex == 8);
    HOST_CHECK(State.FaultCount == 1 && State.XdmaTrapCount == 1 && State.Failure == STATUS_IO_TIMEOUT);
}

static VOID
TestRetryAcrossWrap(VOID)
{
    Reset();
    State.ReadIndex = LastAck = 1020;
    Ring[1020] = 0x20;
    Ring[0] = 0x92;
    Producer = 4;
    WriteStatus = STATUS_TIMEOUT;
    HOST_CHECK(!Service() && State.AckPending && State.WriteIndex == 4 && State.ReadIndex == 1020);
    HOST_CHECK(State.UnhandledCount == 1 && State.FaultCount == 1 && Acks == 1);
    WriteStatus = STATUS_SUCCESS;
    Producer = 0;
    HOST_CHECK(!Service() && Acks == 1 && State.AckPending && State.WriteIndex == 4);
    Producer = MAXULONG;
    HOST_CHECK(!Service() && Acks == 1 && State.AckPending && State.WriteIndex == 4);
    Producer = 0x404;
    HOST_CHECK(Service() && Acks == 2 && LastAck == 4 && !State.AckPending);
    HOST_CHECK(State.UnhandledCount == 1 && State.FaultCount == 1 && State.Failure == STATUS_IO_TIMEOUT);
    HOST_CHECK(!Service() && Acks == 2 && Reads == 5 && Clears == 5);
}

static VOID
TestNotifications(VOID)
{
    Reset();
    HOST_CHECK(Drain() == STATUS_SUCCESS);
    HOST_CHECK(Reads == 1 && !Acks);
    Ring[0] = 0xb5;
    Ring[4] = 0x123456e0;
    Ring[5] = 0x87654321;
    Ring[6] = 0xabcd1203;
    Ring[7] = 0xfedcba98;
    Producer = 8;
    HOST_CHECK(Drain() == STATUS_SUCCESS);
    HOST_CHECK(Reads == 3 && Acks == 1 && LastAck == 8);
    HOST_CHECK(State.ReadIndex == 8 && State.WriteIndex == 8);
    HOST_CHECK(State.GfxEopCount == 1 && State.XdmaTrapCount == 1);
    HOST_CHECK(State.LastEvent.SourceId == 0xe0 && State.LastEvent.RingId == 3);
    HOST_CHECK(State.LastEvent.Vmid == 0x12 && State.LastEvent.Pasid == 0xabcd);
    HOST_CHECK(State.LastEvent.Data0 == 0x87654321 && State.LastEvent.Data1 == 0xfedcba98);
    HOST_CHECK(!State.LastEvent.FaultStatus && !State.FaultCount && !State.UnhandledCount);
    HOST_CHECK(Drain() == STATUS_SUCCESS && Acks == 1 && State.XdmaTrapCount == 1);
}

static VOID
TestFaults(VOID)
{
    Reset();
    Ring[0] = 0xe0;
    Ring[4] = 0x80000092;
    Ring[5] = 0x76543210;
    Ring[6] = 0xcafe0302;
    Ring[7] = 0x1234abcd;
    Ring[8] = 0x93;
    Ring[11] = 0x43210000;
    Ring[12] = 0xb5;
    Producer = 16;
    HOST_CHECK(Drain() == STATUS_IO_DEVICE_ERROR);
    HOST_CHECK(State.FaultCount == 2 && State.FirstFault.SourceId == 0x92);
    HOST_CHECK(State.FirstFault.RingId == 2 && State.FirstFault.Vmid == 3 && State.FirstFault.Pasid == 0xcafe);
    HOST_CHECK(State.FirstFault.Data0 == 0x76543210 && State.FirstFault.Data1 == 0x1234abcd);
    HOST_CHECK(State.FirstFault.FaultStatus == 0x1234 && State.LastEvent.SourceId == 0xb5);
    HOST_CHECK(State.XdmaTrapCount == 1 && State.GfxEopCount == 1);
    HOST_CHECK(Acks == 1 && LastAck == 16 && State.ReadIndex == 16);
    HOST_CHECK(Drain() == STATUS_IO_DEVICE_ERROR && Reads == 3 && Acks == 1);

    Reset();
    Ring[0] = 0x93;
    Ring[3] = 0x80000001;
    Producer = 4;
    HOST_CHECK(Drain() == STATUS_IO_DEVICE_ERROR);
    HOST_CHECK(State.FirstFault.SourceId == 0x93 && State.FirstFault.FaultStatus == 0x8000);
    HOST_CHECK(State.ReadIndex == 4 && LastAck == 4);

    Reset();
    Ring[0] = 0x20;
    Ring[4] = 0xb5;
    Producer = 8;
    HOST_CHECK(Drain() == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(State.FirstUnhandled.SourceId == 0x20 && State.UnhandledCount == 1 && !State.FaultCount);
    HOST_CHECK(State.GfxEopCount == 1 && State.ReadIndex == 8 && LastAck == 8);
}

static VOID
TestWrapAndBudget(VOID)
{
    ULONG Index;

    Reset();
    for (Index = 0; Index < 1024; Index += 4)
        Ring[Index] = 0xb5;
    Producer = 1020;
    HOST_CHECK(Drain() == STATUS_SUCCESS);
    HOST_CHECK(State.GfxEopCount == 255 && State.ReadIndex == 1020 && LastAck == 1020);
    Producer = 0x404;
    HOST_CHECK(Drain() == STATUS_SUCCESS);
    HOST_CHECK(State.RawWriteIndex == 0x404 && State.WriteIndex == 4);
    HOST_CHECK(State.GfxEopCount == 257 && State.ReadIndex == 4 && LastAck == 4);
    HOST_CHECK(Acks == 2 && Reads == 4);

    Reset();
    for (Index = 0; Index < 1020; Index += 4)
        Ring[Index] = 0xb5;
    Producer = 1020;
    Arrivals = 2;
    HOST_CHECK(Drain() == STATUS_DEVICE_BUSY);
    HOST_CHECK(Reads == 3 && Acks == 2 && LastAck == 0);
    HOST_CHECK(State.ReadIndex == 0 && State.WriteIndex == 4 && !State.Failure);
    HOST_CHECK(State.GfxEopCount == 255 && State.XdmaTrapCount == 1);
    HOST_CHECK(Drain() == STATUS_SUCCESS);
    HOST_CHECK(Reads == 5 && Acks == 3 && LastAck == 4 && State.XdmaTrapCount == 2);
}

static VOID
TestIoFailures(VOID)
{
    Reset();
    Producer = 6;
    HOST_CHECK(Drain() == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(State.RawWriteIndex == 6 && !State.ReadIndex && !Acks);
    Producer = 0;
    HOST_CHECK(Drain() == STATUS_DEVICE_DATA_ERROR && Reads == 2);
    Reset();
    Producer = MAXULONG;
    HOST_CHECK(Drain() == STATUS_DEVICE_DATA_ERROR && !Acks);
    Reset();
    ReadStatus = STATUS_DEVICE_REMOVED;
    HOST_CHECK(Drain() == STATUS_DEVICE_REMOVED && !Acks);
    Reset();
    ReadStatus = STATUS_PENDING;
    HOST_CHECK(Drain() == STATUS_IO_DEVICE_ERROR && !Acks);
    Reset();
    Ring[0] = 0xe0;
    Producer = 4;
    WriteStatus = STATUS_TIMEOUT;
    HOST_CHECK(Drain() == STATUS_IO_TIMEOUT && Reads == 1 && Acks == 1);
    HOST_CHECK(!State.ReadIndex && State.WriteIndex == 4 && LastAck == 0);
    WriteStatus = STATUS_SUCCESS;
    HOST_CHECK(Drain() == STATUS_IO_TIMEOUT && Reads == 3 && Acks == 2);
    HOST_CHECK(State.ReadIndex == 4 && State.XdmaTrapCount == 1 && LastAck == 4);
    Reset();
    Ring[0] = 0x93;
    Producer = 4;
    WriteStatus = STATUS_DEVICE_REMOVED;
    HOST_CHECK(Drain() == STATUS_DEVICE_REMOVED && !State.ReadIndex);
    HOST_CHECK(State.FaultCount == 1 && State.FirstFault.SourceId == 0x93);
    WriteStatus = STATUS_SUCCESS;
    HOST_CHECK(Service() && LastAck == 4 && State.FaultCount == 1 && State.Failure == STATUS_DEVICE_REMOVED);
}

static VOID
TestGuards(VOID)
{
    static ULONG Other[1024];

    Reset();
    HostIrql = APC_LEVEL;
    HOST_CHECK(Drain() == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Lg110DrainIh(NULL, Ring, 4096, &State) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110DrainIh(&Io, NULL, 4096, &State) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110DrainIh(&Io, Ring, 4096, NULL) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110DrainIh(&Io, Ring, 4095, &State) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110DrainIh(&Io, (PULONG)((PUCHAR)Ring + 1), 4096, &State) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110DrainIh(&Io, (PULONG)&State, 4096, &State) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110DrainIh(&Io, (PULONG)&Io, 4096, &State) == STATUS_INVALID_PARAMETER);
    State.ReadIndex = 1024;
    HOST_CHECK(Drain() == STATUS_INVALID_PARAMETER);
    State.ReadIndex = 2;
    HOST_CHECK(Drain() == STATUS_INVALID_PARAMETER);
    State.ReadIndex = 0;
    Io.Read32 = NULL;
    HOST_CHECK(Drain() == STATUS_INVALID_PARAMETER);
    Io.Read32 = Read32;
    Io.Write32 = NULL;
    HOST_CHECK(Drain() == STATUS_INVALID_PARAMETER);
    Io.Write32 = Write32;
    Io.PowerState = PowerDeviceD3;
    HOST_CHECK(Drain() == STATUS_INVALID_DEVICE_STATE);
    Io.PowerState = PowerDeviceD0;
    Io.ExclusiveColdStart = FALSE;
    HOST_CHECK(Drain() == STATUS_INVALID_DEVICE_STATE);
    Io.ExclusiveColdStart = TRUE;
    Io.FirmwareDisplayReleased = FALSE;
    HOST_CHECK(Drain() == STATUS_INVALID_DEVICE_STATE);
    Io.FirmwareDisplayReleased = TRUE;
    Io.Mapping.Length = 0x50;
    HOST_CHECK(Drain() == STATUS_DEVICE_CONFIGURATION_ERROR);
    Io.Mapping.Length = 256;
    HOST_CHECK(!Reads && !Acks);
    HOST_CHECK(Write32(Ring, 0x50, 1024) == STATUS_INVALID_PARAMETER && !Acks);
    HOST_CHECK(Drain() == STATUS_SUCCESS);
    HOST_CHECK(Lg110DrainIh(&Io, Other, 4096, &State) == STATUS_INVALID_DEVICE_STATE);
    Io.Context = Other;
    HOST_CHECK(Drain() == STATUS_INVALID_DEVICE_STATE);
    Io.Context = Ring;
    Io.Mapping.Base.QuadPart += 256;
    HOST_CHECK(Drain() == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Reads == 1 && !Acks);
}

int
main(void)
{
    TestService();
    TestRetryAcrossWrap();
    TestNotifications();
    TestFaults();
    TestWrapAndBudget();
    TestIoFailures();
    TestGuards();
    return HOST_CHECK_DONE();
}
