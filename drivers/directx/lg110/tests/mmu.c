/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Verify the LG100 MMU mailbox transcript and resource lifetime gates
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../mmu.h"
#include <hostrt.h>

typedef struct _EVENT
{
    char Kind;
    ULONG Offset;
    ULONG Value;
} EVENT;

static EVENT Script[128];
static ULONG Length, Position, FailAt, StallAt, Polls;
static NTSTATUS Failure;
static BOOLEAN DelayDue;
static LG110_RESOURCES Resources;
static LG110_CP_IO Io;
static LG110_MMU_CONFIG Config;
static LG110_MMU_STATE State;

static VOID
Expect(char Kind, ULONG Offset, ULONG Value)
{
    HOST_CHECK(Length < RTL_NUMBER_OF(Script));
    if (Length < RTL_NUMBER_OF(Script))
    {
        Script[Length].Kind = Kind;
        Script[Length].Offset = Offset;
        Script[Length++].Value = Value;
    }
}

static VOID
Command(ULONG Code, ULONG Low, ULONG High)
{
    Expect('R', 0x04, 0xd02ed02e);
    Expect('W', 0x04, 0);
    Expect('W', 0x00, Code);
    Expect('W', 0x08, Low);
    Expect('W', 0x0c, High);
    Expect('W', 0x84, 1);
    Expect('R', 0x04, 0xd02ed02e);
    Expect('R', 0x10, 0x1234);
    Expect('R', 0x14, 0x5678);
}

static VOID
Startup(ULONG SystemDir, ULONG OtherDir, ULONG SafeLow, ULONG SafeHigh)
{
    Command(0x508, 3, 0);
    Command(0x208, 0x02000000, 0x10000);
    Command(0x308, SafeLow, SafeHigh);
    Command(0x408, SystemDir, 0);
    Command(0x10408, OtherDir, 0);
    Command(0x20408, OtherDir, 0);
    Command(0x30408, OtherDir, 0);
    Command(0x108, 1, 0xfffffffe);
    Command(0x608, 3, 0);
}

static NTSTATUS
Step(PVOID Context, char Kind, ULONG Offset, PULONG Value)
{
    ULONG Index = Position;
    const EVENT *Event;

    if (Context != Script || Index >= Length)
        return STATUS_DATA_ERROR;
    if (Index == StallAt)
    {
        if (DelayDue)
        {
            if (Kind != 'D' || *Value != 100)
                return STATUS_DATA_ERROR;
            ++Polls;
        }
        else
        {
            if (Kind != 'R' || Offset != 4)
                return STATUS_DATA_ERROR;
            *Value = 0;
        }
        DelayDue = !DelayDue;
        return STATUS_SUCCESS;
    }
    ++Position;
    Event = &Script[Index];
    HOST_CHECK_MSG(Event->Kind == Kind && Event->Offset == Offset, "event %u", Index);
    if (Kind == 'R')
        *Value = Event->Value;
    else
        HOST_CHECK_MSG(Event->Value == *Value, "event %u", Index);
    return Index == FailAt ? Failure : STATUS_SUCCESS;
}

static NTSTATUS NTAPI
Read32(PVOID Context, ULONG Offset, PULONG Value)
{
    return Step(Context, 'R', Offset, Value);
}

static NTSTATUS NTAPI
Write32(PVOID Context, ULONG Offset, ULONG Value)
{
    return Step(Context, 'W', Offset, &Value);
}

static NTSTATUS NTAPI
DelayUs(PVOID Context, ULONG Microseconds)
{
    return Step(Context, 'D', 0, &Microseconds);
}

static VOID
Reset(VOID)
{
    Length = Position = Polls = 0;
    DelayDue = FALSE;
    FailAt = StallAt = MAXULONG;
    Failure = STATUS_DEVICE_REMOVED;
    RtlZeroMemory(&State, sizeof(State));
    Resources.Bar0.Base.QuadPart = 0xe481116d000LL;
    Resources.Bar0.Length = 256;
    Resources.Bar4.Base.QuadPart = 0xe4811100000LL;
    Resources.Bar4.Length = 65536;
    Resources.Vram.Base.QuadPart = 0xe4800000000LL;
    Resources.Vram.Length = 0x10000000;
    Io.Context = Script;
    Io.Read32 = Read32;
    Io.Write32 = Write32;
    Io.DelayUs = DelayUs;
    Io.Mapping = Resources.Bar0;
    Io.PowerState = PowerDeviceD0;
    Io.ExclusiveColdStart = Io.FirmwareDisplayReleased = Io.BothCrtcsDisabled = TRUE;
    Config.Cp.HardwareId = 0x110;
    Config.Gop.Base = Resources.Vram.Base;
    Config.Gop.Length = 0x1000000;
    Config.Table.Offset = 0x2000000;
    Config.Table.Cpu.Base.QuadPart = 0xe4802000000LL;
    Config.Table.Cpu.Length = 192ULL * 1024;
    Config.Table.DcAddress = 0x1000002000000ULL;
    Config.SafePageDma = 0x1234568000ULL;
    Config.GpuPageBytes = 16384;
    Config.DmaBits = 40;
    Config.TablePublished = Config.SafePagePinned = TRUE;
}

static VOID
TestStartup(VOID)
{
    Reset();
    Startup(0x380e038e, 0x124b66ce, 0x34568000, 0x12);
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_SUCCESS);
    HOST_CHECK(Position == Length && State.Phase == Lg110MmuEnabled);
    Reset();
    Config.GpuPageBytes = 4096;
    Config.Table.Cpu.Length = 320ULL * 1024;
    Startup(0x380e03cc, 0x29e9564c, 0x34568000, 0x12);
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_SUCCESS);
    HOST_CHECK(Position == Length && State.Phase == Lg110MmuEnabled);
}

static VOID
Reject(NTSTATUS Expected)
{
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == Expected);
    HOST_CHECK(State.Phase == Lg110MmuCold && Position == 0);
}

static VOID
TestGuards(VOID)
{
    Reset();
    HostIrql = APC_LEVEL;
    Reject(STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    Io.PowerState = PowerDeviceD3;
    Reject(STATUS_INVALID_DEVICE_STATE);
    Io.PowerState = PowerDeviceD0;
    Io.ExclusiveColdStart = FALSE;
    Reject(STATUS_INVALID_DEVICE_STATE);
    Io.ExclusiveColdStart = TRUE;
    Io.FirmwareDisplayReleased = FALSE;
    Reject(STATUS_INVALID_DEVICE_STATE);
    Io.FirmwareDisplayReleased = TRUE;
    Io.BothCrtcsDisabled = FALSE;
    Reject(STATUS_INVALID_DEVICE_STATE);
    Io.BothCrtcsDisabled = TRUE;
    Io.Mapping.Length = 0x84;
    Reject(STATUS_DEVICE_CONFIGURATION_ERROR);
    Io.Mapping = Resources.Bar0;
    Io.Mapping.Base.QuadPart += 256;
    Reject(STATUS_DEVICE_CONFIGURATION_ERROR);
    Io.Mapping = Resources.Bar0;
    Config.Cp.HardwareId = 0x210;
    Reject(STATUS_NOT_SUPPORTED);
    Config.Cp.HardwareId = 0x110;
    Config.TablePublished = FALSE;
    Reject(STATUS_INVALID_DEVICE_STATE);
    Config.TablePublished = TRUE;
    Config.SafePagePinned = FALSE;
    Reject(STATUS_INVALID_DEVICE_STATE);
    Config.SafePagePinned = TRUE;
    Config.DmaBits = 32;
    Reject(STATUS_INVALID_PARAMETER);
    Config.DmaBits = 64;
    Reject(STATUS_INVALID_PARAMETER);
    Config.DmaBits = 40;
    Config.SafePageDma = 1ULL << 40;
    Reject(STATUS_INVALID_PARAMETER);
    Config.SafePageDma = 0x1000;
    Reject(STATUS_INVALID_PARAMETER);
    Config.SafePageDma = 0;
    Reject(STATUS_INVALID_PARAMETER);
    Config.SafePageDma = 0x4000;
    Config.GpuPageBytes = 8192;
    Reject(STATUS_INVALID_PARAMETER);
    Config.GpuPageBytes = 4096;
    Reject(STATUS_BUFFER_TOO_SMALL);
    Config.GpuPageBytes = 16384;
    --Config.Table.Cpu.Length;
    Reject(STATUS_BUFFER_TOO_SMALL);
    ++Config.Table.Cpu.Length;
    Config.Gop.Length = 0x2000001;
    Reject(STATUS_INVALID_PARAMETER);
    Config.Gop.Length = 0x1000000;
    Config.Table.DcAddress = Config.Table.Cpu.Base.QuadPart;
    Reject(STATUS_INVALID_PARAMETER);
    Config.Table.DcAddress = 0x1000002001000ULL;
    Config.Table.Offset += 4096;
    Config.Table.Cpu.Base.QuadPart += 4096;
    Reject(STATUS_INVALID_PARAMETER);
    Reset();
    Io.Read32 = NULL;
    Reject(STATUS_INVALID_PARAMETER);
    Io.Read32 = Read32;
    Io.Write32 = NULL;
    Reject(STATUS_INVALID_PARAMETER);
    Io.Write32 = Write32;
    Io.DelayUs = NULL;
    Reject(STATUS_INVALID_PARAMETER);
    Io.DelayUs = DelayUs;
    Io.Context = NULL;
    Reject(STATUS_INVALID_PARAMETER);
    Io.Context = Script;
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, NULL, &State) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, NULL) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110EnableMmu(&Resources, NULL, &Config, &State) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110EnableMmu(NULL, &Io, &Config, &State) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Position == 0);
}

static VOID
TestLifecycle(VOID)
{
    Reset();
    HOST_CHECK(Lg110DisableZip(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110FlushGraphicsPipe(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110FlushMmu(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110DisableMmu(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Position == 0);
    Config.DmaBits = 32;
    Config.SafePageDma = 0xffffc000;
    Startup(0x380e038e, 0x124b66ce, 0xffffc000, 0);
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_SUCCESS);
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_INVALID_DEVICE_STATE);
    Io.Context = &Io;
    HOST_CHECK(Lg110DisableZip(&Io, &State) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(Lg110FlushGraphicsPipe(&Io, &State) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(Lg110FlushMmu(&Io, &State) == STATUS_DEVICE_CONFIGURATION_ERROR);
    Io.Context = Script;
    Io.Mapping.Base.QuadPart += 256;
    HOST_CHECK(Lg110DisableZip(&Io, &State) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(Lg110FlushGraphicsPipe(&Io, &State) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(Lg110DisableMmu(&Io, &State) == STATUS_DEVICE_CONFIGURATION_ERROR);
    Io.Mapping = Resources.Bar0;
    HOST_CHECK(Position == Length && State.Phase == Lg110MmuEnabled);
    Io.BothCrtcsDisabled = FALSE;
    HOST_CHECK(Lg110DisableZip(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110FlushGraphicsPipe(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    Io.BothCrtcsDisabled = TRUE;
    HOST_CHECK(Position == Length && State.Phase == Lg110MmuEnabled);
    Command(0x020b, 0, 0);
    HOST_CHECK(Lg110DisableZip(&Io, &State) == STATUS_SUCCESS);
    HOST_CHECK(Position == Length && State.Phase == Lg110MmuEnabled);
    Command(0x010a, 1, 0xfffffffe);
    HOST_CHECK(Lg110FlushGraphicsPipe(&Io, &State) == STATUS_SUCCESS);
    HOST_CHECK(Position == Length && State.Phase == Lg110MmuEnabled);
    Expect('R', 4, 0xffff0001);
    Expect('D', 0, 100);
    Command(0x608, 1, 0);
    HOST_CHECK(Lg110FlushMmu(&Io, &State) == STATUS_SUCCESS);
    HOST_CHECK(Position == Length && State.Phase == Lg110MmuEnabled);
    Command(0x508, 0, 0xfffffffe);
    HOST_CHECK(Lg110DisableMmu(&Io, &State) == STATUS_NOT_SUPPORTED);
    HOST_CHECK(State.Phase == Lg110MmuFaultsMasked);
    HOST_CHECK(Lg110DisableZip(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110FlushGraphicsPipe(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110FlushMmu(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110DisableMmu(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Position == Length);
}

static VOID
CheckUncertain(ULONG Stop)
{
    HOST_CHECK(State.Phase == Lg110MmuUncertain);
    HOST_CHECK(Lg110DisableZip(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110FlushGraphicsPipe(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110FlushMmu(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110DisableMmu(&Io, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Position == Stop);
}

static VOID
TestFailures(VOID)
{
    ULONG Index;

    Reset();
    Startup(0x380e038e, 0x124b66ce, 0x34568000, 0x12);
    for (Index = 0; Index < Length; ++Index)
    {
        Position = 0;
        RtlZeroMemory(&State, sizeof(State));
        FailAt = Index;
        HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_DEVICE_REMOVED);
        CheckUncertain(Index + 1);
    }

    Reset();
    Expect('R', 4, MAXULONG);
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_DEVICE_DATA_ERROR);
    CheckUncertain(1);
    Reset();
    Expect('R', 4, 0);
    Expect('D', 0, 100);
    FailAt = 1;
    Failure = STATUS_TIMEOUT;
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_IO_TIMEOUT);
    CheckUncertain(2);

    Reset();
    Startup(0x380e038e, 0x124b66ce, 0x34568000, 0x12);
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_SUCCESS);
    FailAt = Length + 5;
    Failure = STATUS_PENDING;
    Command(0x608, 1, 0);
    HOST_CHECK(Lg110FlushMmu(&Io, &State) == STATUS_IO_DEVICE_ERROR);
    CheckUncertain(FailAt + 1);
    Reset();
    Startup(0x380e038e, 0x124b66ce, 0x34568000, 0x12);
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_SUCCESS);
    Command(0x508, 0, 0xfffffffe);
    Script[Length - 1].Value = MAXULONG;
    HOST_CHECK(Lg110DisableMmu(&Io, &State) == STATUS_DEVICE_DATA_ERROR);
    CheckUncertain(Length);
}

static VOID
TestCommandFailures(NTSTATUS (*Operation)(const LG110_CP_IO *, LG110_MMU_STATE *),
                    ULONG Code, ULONG Low, ULONG High)
{
    LG110_MMU_STATE Enabled;
    ULONG Start, Index;

    Reset();
    Startup(0x380e038e, 0x124b66ce, 0x34568000, 0x12);
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_SUCCESS);
    Enabled = State;
    Start = Length;
    Command(Code, Low, High);
    for (Index = Start; Index < Length; ++Index)
    {
        State = Enabled;
        Position = Start;
        FailAt = Index;
        HOST_CHECK(Operation(&Io, &State) == STATUS_DEVICE_REMOVED);
        CheckUncertain(Index + 1);
    }

    State = Enabled;
    Position = Start;
    FailAt = MAXULONG;
    StallAt = Length - 3;
    HOST_CHECK(Operation(&Io, &State) == STATUS_IO_TIMEOUT);
    HOST_CHECK(Polls == 100000 && !DelayDue);
    CheckUncertain(StallAt);
}

static VOID
TestTimeouts(VOID)
{
    Reset();
    Startup(0x380e038e, 0x124b66ce, 0x34568000, 0x12);
    StallAt = 0;
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_IO_TIMEOUT);
    HOST_CHECK(Polls == 100000 && !DelayDue);
    CheckUncertain(StallAt);
    Reset();
    Startup(0x380e038e, 0x124b66ce, 0x34568000, 0x12);
    StallAt = Length - 3;
    HOST_CHECK(Lg110EnableMmu(&Resources, &Io, &Config, &State) == STATUS_IO_TIMEOUT);
    HOST_CHECK(Polls == 100000 && !DelayDue);
    CheckUncertain(StallAt);
}

int
main(void)
{
    TestStartup();
    TestGuards();
    TestLifecycle();
    TestFailures();
    TestCommandFailures(Lg110DisableZip, 0x020b, 0, 0);
    TestCommandFailures(Lg110FlushGraphicsPipe, 0x010a, 1, 0xfffffffe);
    TestTimeouts();
    return HOST_CHECK_DONE();
}
