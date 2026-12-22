/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Check the LG110 cold boot transcript against the AOSC firmware
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../boot.h"
#include <hostrt.h>
#include <stdlib.h>

typedef struct _BOOT_EVENT
{
    char Kind;
    ULONG Offset;
    ULONG Value;
} BOOT_EVENT;

static UCHAR Image[41601];
static ULONG Staging[10400];
static BOOT_EVENT Script[10400 + 2 * 100000 + 18];
static const ULONG QueuePointers[] = {0x24, 0x28, 0x38, 0x3c, 0x4c, 0x50};
static ULONG Length, Position;
static NTSTATUS LastStatus;
static BOOLEAN ChangeInput;
static LG110_RESOURCES Resources;
static LG110_CP_IO Io;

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

static NTSTATUS
Step(PVOID Context, char Kind, ULONG Offset, PULONG Data)
{
    ULONG Index = Position++;
    const BOOT_EVENT *Event;

    HOST_CHECK(Context == Script && Index < Length);
    if (Context != Script || Index >= Length)
        return STATUS_DATA_ERROR;
    if (Index == 0 && ChangeInput)
        Image[0] ^= 1;
    Event = &Script[Index];
    HOST_CHECK_MSG(Event->Kind == Kind && Event->Offset == Offset, "event %u", Index);
    if (Kind == 'R')
        *Data = Event->Value;
    else
        HOST_CHECK_MSG(Event->Value == *Data, "event %u", Index);
    return Position == Length ? LastStatus : STATUS_SUCCESS;
}

static NTSTATUS NTAPI
Read32(PVOID Context, ULONG Offset, PULONG Data)
{
    return Step(Context, 'R', Offset, Data);
}

static NTSTATUS NTAPI
Write32(PVOID Context, ULONG Offset, ULONG Data)
{
    return Step(Context, 'W', Offset, &Data);
}

static NTSTATUS NTAPI
DelayUs(PVOID Context, ULONG Microseconds)
{
    return Step(Context, 'D', 0, &Microseconds);
}

static VOID
CheckBoot(NTSTATUS Expected, SIZE_T Bytes, ULONG Capacity)
{
    LG110_CP_INFO Info = {1, 2, 3};
    NTSTATUS Status;

    Position = 0;
    Status = Lg110BootCp(&Resources, &Io, Image, Bytes, Staging, Capacity, &Info);
    HOST_CHECK(Status == Expected);
    HOST_CHECK(Position == Length);
    if (Expected == STATUS_SUCCESS)
    {
        HOST_CHECK(Info.FirmwareVersion == 0x12345678 && Info.Features == 0 && Info.HardwareId == 0x110);
    }
    else if (KeGetCurrentIrql() == PASSIVE_LEVEL)
    {
        HOST_CHECK(!Info.FirmwareVersion && !Info.Features && !Info.HardwareId);
    }
}

static VOID
TestPreconditions(VOID)
{
    Length = 0;
    Io.Context = Script;
    Io.Read32 = Read32;
    Io.Write32 = Write32;
    Io.DelayUs = DelayUs;
    Resources.Bar0.Base.QuadPart = 0xe481116d000LL;
    Resources.Bar0.Length = 256;
    Io.Mapping = Resources.Bar0;
    Io.PowerState = PowerDeviceD0;
    Io.ExclusiveColdStart = TRUE;
    Io.FirmwareDisplayReleased = TRUE;
    Io.BothCrtcsDisabled = TRUE;
    HostIrql = APC_LEVEL;
    CheckBoot(STATUS_INVALID_DEVICE_STATE, 41600, 10400);
    HostIrql = PASSIVE_LEVEL;
    Io.PowerState = PowerDeviceD3;
    CheckBoot(STATUS_INVALID_DEVICE_STATE, 41600, 10400);
    Io.PowerState = PowerDeviceD0;
    Io.ExclusiveColdStart = FALSE;
    CheckBoot(STATUS_INVALID_DEVICE_STATE, 41600, 10400);
    Io.ExclusiveColdStart = TRUE;
    Io.FirmwareDisplayReleased = FALSE;
    CheckBoot(STATUS_INVALID_DEVICE_STATE, 41600, 10400);
    Io.FirmwareDisplayReleased = TRUE;
    Io.BothCrtcsDisabled = FALSE;
    CheckBoot(STATUS_INVALID_DEVICE_STATE, 41600, 10400);
    Io.BothCrtcsDisabled = TRUE;
    Io.Mapping.Length = 0xf4;
    CheckBoot(STATUS_DEVICE_CONFIGURATION_ERROR, 41600, 10400);
    Io.Mapping = Resources.Bar0;
    Io.Mapping.Base.QuadPart += 256;
    CheckBoot(STATUS_DEVICE_CONFIGURATION_ERROR, 41600, 10400);
    Io.Mapping = Resources.Bar0;
    Io.Context = NULL;
    CheckBoot(STATUS_INVALID_PARAMETER, 41600, 10400);
    Io.Context = Script;
    Io.DelayUs = NULL;
    CheckBoot(STATUS_INVALID_PARAMETER, 41600, 10400);
    Io.DelayUs = DelayUs;
    Io.Read32 = NULL;
    CheckBoot(STATUS_INVALID_PARAMETER, 41600, 10400);
    Io.Read32 = Read32;
    Io.Write32 = NULL;
    CheckBoot(STATUS_INVALID_PARAMETER, 41600, 10400);
    Io.Write32 = Write32;
    CheckBoot(STATUS_INVALID_IMAGE_FORMAT, 41599, 10400);
    CheckBoot(STATUS_BUFFER_TOO_SMALL, 41600, 10399);
    Image[41599] ^= 1;
    CheckBoot(STATUS_INVALID_IMAGE_HASH, 41600, 10400);
    Image[41599] ^= 1;
}

static VOID
ExpectStop(ULONG Readback)
{
    Length = 0;
    Expect('R', 0x80, 0x8021);
    Expect('W', 0x80, 0x8020);
    Expect('D', 0, 100000);
    Expect('R', 0x80, Readback);
}

static VOID
CheckStop(const LG110_CP_IO *Access, NTSTATUS Expected)
{
    Position = 0;
    HOST_CHECK(Lg110StopCp(Access) == Expected);
    HOST_CHECK(Position == Length);
}

static VOID
TestStop(VOID)
{
    LG110_CP_IO Access = Io;

    Access.FirmwareDisplayReleased = FALSE;
    Access.BothCrtcsDisabled = FALSE;
    CheckStop(NULL, STATUS_INVALID_PARAMETER);
    HostIrql = APC_LEVEL;
    CheckStop(&Access, STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    Access.PowerState = PowerDeviceD3;
    CheckStop(&Access, STATUS_INVALID_DEVICE_STATE);
    Access.PowerState = PowerDeviceD0;
    Access.ExclusiveColdStart = FALSE;
    CheckStop(&Access, STATUS_INVALID_DEVICE_STATE);
    Access.ExclusiveColdStart = TRUE;
    Access.Mapping.Length = 0x80;
    CheckStop(&Access, STATUS_DEVICE_CONFIGURATION_ERROR);
    Access.Mapping = Io.Mapping;
    ++Access.Mapping.Base.QuadPart;
    CheckStop(&Access, STATUS_DEVICE_CONFIGURATION_ERROR);
    Access.Mapping = Io.Mapping;
    ExpectStop(0x4002);
    CheckStop(&Access, STATUS_SUCCESS);
    Script[0].Value = 0x8020;
    CheckStop(&Access, STATUS_SUCCESS);
    ExpectStop(0x8021);
    CheckStop(&Access, STATUS_DEVICE_DATA_ERROR);
    ExpectStop(MAXULONG);
    CheckStop(&Access, STATUS_DEVICE_DATA_ERROR);
    LastStatus = STATUS_DEVICE_REMOVED;
    for (; Length; --Length)
        CheckStop(&Access, STATUS_DEVICE_REMOVED);
    LastStatus = STATUS_SUCCESS;
}

static VOID
TestColdQueues(VOID)
{
    ULONG Index;

    ExpectStop(0x8021);
    CheckBoot(STATUS_DEVICE_DATA_ERROR, 41600, 10400);
    ExpectStop(0x8020);
    for (Index = 0; Index < RTL_NUMBER_OF(QueuePointers); ++Index)
    {
        Expect('R', QueuePointers[Index], 1);
        CheckBoot(STATUS_DEVICE_BUSY, 41600, 10400);
        Script[Length - 1].Value = MAXULONG;
        CheckBoot(STATUS_DEVICE_DATA_ERROR, 41600, 10400);
        Script[Length - 1].Value = 0;
    }
    Length = 0;
}

static VOID
TestTranscript(VOID)
{
    ULONG Index, FirstWord, LastWord, PollStart, FullLength;

    Expect('R', 0x80, MAXULONG);
    CheckBoot(STATUS_DEVICE_DATA_ERROR, 41600, 10400);
    ExpectStop(0x8020);
    for (Index = 0; Index < RTL_NUMBER_OF(QueuePointers); ++Index)
        Expect('R', QueuePointers[Index], 0);
    FirstWord = Length + 1;
    for (Index = 0; Index < 41600; Index += 4)
    {
        const UCHAR *P = Image + Index;
        Expect('W', 0xf0, P[0] | (P[1] << 8) | (P[2] << 16) | ((ULONG)P[3] << 24));
    }
    LastWord = Length;
    Expect('R', 0xf4, 10400);
    CheckBoot(STATUS_DEVICE_DATA_ERROR, 41600, 10400);
    Script[Length - 1].Value = 41600;
    Expect('R', 0x80, 0x4002);
    Expect('W', 0x80, 0x4003);
    Expect('D', 0, 100000);
    PollStart = Length;
    Expect('R', 0x04, 0xd02ed02e);
    Expect('R', 0x78, 0x12345678);
    Expect('R', 0x7c, 0);
    Expect('R', 0x8c, 0x110);
    ChangeInput = TRUE;
    CheckBoot(STATUS_SUCCESS, 41600, 10400);
    ChangeInput = FALSE;
    Image[0] ^= 1;
    Length = PollStart;
    Expect('R', 0x04, 0xb007b007);
    Expect('D', 0, 100);
    Expect('R', 0x04, 0xd02ed02e);
    Expect('R', 0x78, 0x12345678);
    Expect('R', 0x7c, 0);
    Expect('R', 0x8c, 0xabc00110);
    CheckBoot(STATUS_SUCCESS, 41600, 10400);
    Script[Length - 1].Value = 0x200;
    CheckBoot(STATUS_NOT_SUPPORTED, 41600, 10400);
    FullLength = Length;
    LastStatus = STATUS_DEVICE_REMOVED;
    for (Length = 1; Length <= FirstWord; ++Length)
        CheckBoot(STATUS_DEVICE_REMOVED, 41600, 10400);
    Length = (FirstWord + LastWord) / 2;
    CheckBoot(STATUS_DEVICE_REMOVED, 41600, 10400);
    for (Length = LastWord; Length <= FullLength; ++Length)
        CheckBoot(STATUS_DEVICE_REMOVED, 41600, 10400);
    Length = 3;
    LastStatus = STATUS_TIMEOUT;
    CheckBoot(STATUS_IO_TIMEOUT, 41600, 10400);
    LastStatus = STATUS_PENDING;
    CheckBoot(STATUS_IO_DEVICE_ERROR, 41600, 10400);
    LastStatus = STATUS_SUCCESS;
    Length = PollStart;
    for (Index = 0; Index < 100000; ++Index)
    {
        Expect('R', 0x04, 0xd02ed02f);
        Expect('D', 0, 100);
    }
    CheckBoot(STATUS_IO_TIMEOUT, 41600, 10400);
    Length -= 2;
    Expect('R', 0x04, 0xd02ed02e);
    Expect('R', 0x78, 0x12345678);
    Expect('R', 0x7c, 0);
    Expect('R', 0x8c, 0x110);
    CheckBoot(STATUS_SUCCESS, 41600, 10400);
}

int
main(int Argc, char **Argv)
{
    FILE *File;
    SIZE_T Bytes;
    int Error;

    const char *Path = Argc == 2 ? Argv[1] : getenv("LG110_CP_IMAGE");
    if (!Path)
        return 77;
    File = fopen(Path, "rb");
    if (!File)
    {
        fprintf(stderr, "Pass the path to AOSC lg100_cp.bin\n");
        return 1;
    }
    Bytes = fread(Image, 1, sizeof(Image), File);
    Error = ferror(File);
    if (fclose(File) || Error || Bytes != 41600)
        return 1;
    TestPreconditions();
    TestStop();
    TestColdQueues();
    TestTranscript();
    return HOST_CHECK_DONE();
}
