/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise LS7A2000 cursor transactions through the SoftGPU pointer DDIs
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "sdk/lib/drivers/softgpu/pointer.c"
#include "drivers/directx/lsdc/cursor.h"
#include <hostrt.h>

static SOFTGPU_DEVICE Device;
static LSDC_CURSOR Cursor;
static ULONG Registers[0x1700 / 4], Slots[2][4096];
static ULONG Reads, Writes, Uploads, LastSlot, DropOffset;
static NTSTATUS UploadStatus;
static BOOLEAN RetireBeforeLock, BlankDuringUpload, RevokeDuringUpload, Quiescing;
static LG110_CURSOR_GATE Gate;

#define REG(Offset) Registers[(Offset) / 4]

static ULONG
ReadRegister(PULONG Address)
{
    if (Cursor.Surface.Gate)
        HOST_CHECK(HostIrql == DISPATCH_LEVEL && Gate.Lock);
    if (Quiescing)
        HOST_CHECK(Address == &REG(0x1670));
    Reads++;
    return *Address;
}

static VOID
WriteRegister(PULONG Address, ULONG Value)
{
    ULONG Offset = (ULONG)(Address - Registers) * 4;
    if (Cursor.Surface.Gate)
    {
        HOST_CHECK(HostIrql == DISPATCH_LEVEL && Gate.Lock);
        if (Quiescing)
            HOST_CHECK(Offset == 0x1670 && Value == (*Address & ~3u));
        if ((Offset == 0x1520 || Offset == 0x1670) && (Value & 3))
            HOST_CHECK(Gate.Ready || (Cursor.Restoring && Value == Cursor.SavedConfig));
    }
    else
        HOST_CHECK(HostIrql == PASSIVE_LEVEL);
    if (!Quiescing)
        HOST_CHECK(KeReadStateMutex(&Cursor.Mutex) == 0);
    HOST_CHECK(Offset == 0x1520 || Offset == 0x1530 || Offset == 0x1540 || Offset == 0x15e0 ||
               Offset == 0x1670 || Offset == 0x1680 || Offset == 0x1690 || Offset == 0x16e0);
    Writes++;
    if (Offset != DropOffset)
        *Address = Value;
}

static NTSTATUS
WaitForCursor(PVOID Object, KWAIT_REASON Reason, KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    HOST_CHECK(!Quiescing && !Gate.Lock);
    if (RetireBeforeLock)
    {
        RetireBeforeLock = FALSE;
        HOST_CHECK(LsdcCursorRestore(&Cursor) == STATUS_SUCCESS);
    }
    return KeWaitForSingleObject(Object, Reason, Mode, Alertable, Timeout);
}

#undef READ_REGISTER_ULONG
#define READ_REGISTER_ULONG ReadRegister
#undef WRITE_REGISTER_ULONG
#define WRITE_REGISTER_ULONG WriteRegister
#define KeWaitForSingleObject WaitForCursor
#include "drivers/directx/lsdc/cursor.c"
#undef KeWaitForSingleObject
#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG

NTSTATUS
SoftGpuPlatformUpdatePointer(PSOFTGPU_DEVICE Display)
{
    return LsdcCursorUpdate(&Cursor, Display);
}

VOID
SoftGpuPlatformScanoutWritten(PSOFTGPU_DEVICE Display, const RECT *Rect)
{
    HostFail("unexpected software cursor");
}

static VOID
Revoke(VOID)
{
    KIRQL Irql;

    KeAcquireSpinLock(&Gate.Lock, &Irql);
    Gate.Ready = FALSE;
    if (Gate.Quiesce)
    {
        Quiescing = TRUE;
        Gate.Quiesce(Gate.Context);
        Quiescing = FALSE;
    }
    KeReleaseSpinLock(&Gate.Lock, Irql);
}

static NTSTATUS
Upload(PVOID Context, ULONG Slot, const ULONG *Pixels)
{
    KIRQL Irql;

    HOST_CHECK(Context == Slots);
    HOST_CHECK(!Gate.Lock);
    HOST_CHECK(HostIrql == PASSIVE_LEVEL);
    HOST_CHECK(KeReadStateMutex(&Cursor.Mutex) == 0);
    HOST_CHECK(KeReadStateMutex(&Device.PointerMutex) == 0);
    HOST_CHECK(Device.ScanoutRundown.Count != 0);
    HOST_CHECK(Slot < 2);
    HOST_CHECK(!Cursor.Generation || Cursor.Slot != Slot);
    if (Slot >= 2)
        return STATUS_INVALID_PARAMETER;
    Uploads++;
    LastSlot = Slot;
    RtlCopyMemory(Slots[Slot], Pixels, sizeof(Slots[Slot]));
    if (Cursor.Surface.Gate && UploadStatus == STATUS_SUCCESS)
    {
        KeAcquireSpinLock(&Gate.Lock, &Irql);
        Gate.Ready = TRUE;
        KeReleaseSpinLock(&Gate.Lock, Irql);
        if (RevokeDuringUpload)
            Revoke();
    }
    if (BlankDuringUpload)
        Device.ScanoutVisible = FALSE;
    return UploadStatus;
}

static LSDC_CURSOR_SURFACE Surface = {0, sizeof(Slots), Slots, Upload, NULL};

static NTSTATUS
Move(LONG X, LONG Y, BOOLEAN Visible)
{
    DXGKARG_SETPOINTERPOSITION Position = {0};
    Position.X = X;
    Position.Y = Y;
    Position.Flags.Visible = Visible;
    return SoftGpuDdiSetPointerPosition(&Device, &Position);
}

static NTSTATUS
Shape(ULONG Pixel)
{
    ULONG Source[8] = {Pixel, 0x80112233, 0, 0xdeadbeef, 4, 5, 6, 0xbadbeef};
    DXGKARG_SETPOINTERSHAPE Shape = {0};
    Shape.Flags.Value = 2;
    Shape.Width = 3;
    Shape.Height = 2;
    Shape.XHot = 2;
    Shape.YHot = 1;
    Shape.Pitch = 16;
    Shape.pPixels = Source;
    return SoftGpuDdiSetPointerShape(&Device, &Shape);
}

static VOID
Start(VOID)
{
    Device.Magic = SOFTGPU_DEVICE_MAGIC;
    Device.Width = 1920;
    Device.Height = 1080;
    Device.ScanoutVisible = TRUE;
    Device.TimingActive = TRUE;
    Device.PlatformHardwarePointer = TRUE;
    KeInitializeMutex(&Device.PointerMutex, 0);
    KeInitializeSpinLock(&Device.PointerLock);
    KeInitializeSpinLock(&Device.ScanoutLock);
    ExInitializeRundownProtection(&Device.ScanoutRundown);
}

static VOID
CheckInputs(VOID)
{
    LSDC_CURSOR_SURFACE Bad = Surface;
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, 0x16e3, 1, &Bad) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 2, &Bad) == STATUS_INVALID_PARAMETER);
    HostIrql = DISPATCH_LEVEL;
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 0, &Bad) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    Bad.Bytes--;
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 0, &Bad) == STATUS_INVALID_PARAMETER);
    Bad = Surface;
    Bad.Upload = NULL;
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 0, &Bad) == STATUS_INVALID_PARAMETER);
    Bad = Surface;
    Bad.DeviceAddress = 0xe4800000000ULL;
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 0, &Bad) == STATUS_INVALID_PARAMETER);
    Bad.DeviceAddress = 0xfffffffffcULL;
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 0, &Bad) == STATUS_INVALID_PARAMETER);
    Bad.DeviceAddress = 1;
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 0, &Bad) == STATUS_INVALID_PARAMETER);
    REG(0x1670) = 6;
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 0, &Surface) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 1, &Surface) == STATUS_DEVICE_BUSY);
    REG(0x1670) = MAXULONG;
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 1, &Surface) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(Writes == 0 && Uploads == 0);
}

static VOID
CheckFirmwareRange(ULONG Pipe, ULONG Bank, ULONG Format, ULONGLONG Firmware, ULONGLONG Lease,
                   NTSTATUS Expected)
{
    LSDC_CURSOR_SURFACE Candidate = Surface;
    ULONG Count = Writes;
    NTSTATUS Status;

    RtlZeroMemory(Registers, sizeof(Registers));
    REG(Bank ? 0x1670 : 0x1520) = (Bank << 4) | Format;
    REG(Bank ? 0x1680 : 0x1530) = (ULONG)Firmware;
    REG(Bank ? 0x16e0 : 0x15e0) = (ULONG)(Firmware >> 32);
    Candidate.DeviceAddress = Lease;
    Status = LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), Pipe, &Candidate);
    HOST_CHECK(Status == Expected);
    HOST_CHECK(Writes == Count && Uploads == 0);
    if (NT_SUCCESS(Status))
        HOST_CHECK(LsdcCursorRestore(&Cursor) == STATUS_SUCCESS);
    HOST_CHECK(!Cursor.Registers && !Cursor.Surface.Upload);
}

static VOID
CheckFirmwareAliases(VOID)
{
    const ULONGLONG Bar = 0x480fef8000ULL, Routed = 0x100000fef8000ULL;

    CheckFirmwareRange(0, 0, 6, Bar, Bar, STATUS_DEVICE_BUSY);
    CheckFirmwareRange(1, 1, 6, Routed + 0x4000, Bar, STATUS_DEVICE_BUSY);
    CheckFirmwareRange(0, 1, 6, Bar + 0x7ffc, Routed, STATUS_DEVICE_BUSY);
    CheckFirmwareRange(1, 0, 6, Routed - 0x3ffc, Bar, STATUS_DEVICE_BUSY);
    CheckFirmwareRange(1, 0, 6, Routed - 0x4000, Bar, STATUS_SUCCESS);
    CheckFirmwareRange(0, 1, 2, Bar - 0x1000, Routed, STATUS_SUCCESS);
    CheckFirmwareRange(0, 0, 2, Bar - 0xffc, Routed, STATUS_DEVICE_BUSY);
    CheckFirmwareRange(0, 0, 1, Routed - 0x100, Bar, STATUS_SUCCESS);
    CheckFirmwareRange(0, 1, 5, Bar - 0x3fc, Routed, STATUS_DEVICE_BUSY);
    CheckFirmwareRange(1, 1, 6, Bar + 0x8000, Routed, STATUS_SUCCESS);
    CheckFirmwareRange(1, 1, 4, Bar, Routed, STATUS_SUCCESS);
    CheckFirmwareRange(0, 1, 6, 0x480ffff000ULL, 1ULL << 48, STATUS_DEVICE_BUSY);
    CheckFirmwareRange(1, 0, 6, 0, 0x10000ffffc000ULL, STATUS_DEVICE_BUSY);
    RtlZeroMemory(Registers, sizeof(Registers));
}

static VOID
CheckPipeZero(VOID)
{
    static const ULONG Expected[4096] = {0xff123456, 0x80112233, [64] = 4, 5, 6};
    ULONG Before[RTL_NUMBER_OF(Registers)], Count;

    REG(0x1670) = 0x16;
    REG(0x1680) = 0x20000;
    REG(0x1520) = 0x003f3f14;
    REG(0x1530) = 0x12340000;
    REG(0x15e0) = 0x47;
    REG(0x1540) = 0x01000200;
    RtlCopyMemory(Before, Registers, sizeof(Before));
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, 0x16e4, 0, &Surface) == STATUS_SUCCESS);
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, 0x16e4, 0, &Surface) == STATUS_DEVICE_BUSY);
    HostIrql = APC_LEVEL;
    HOST_CHECK(LsdcCursorUpdate(&Cursor, &Device) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(LsdcCursorHide(&Cursor) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(LsdcCursorRestore(&Cursor) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(LsdcCursorRetire(&Cursor) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Move(0, 0, TRUE) == STATUS_SUCCESS && Uploads == 0);
    RtlFillMemory(Slots, sizeof(Slots), 0xcc);
    HOST_CHECK(Shape(0xff123456) == STATUS_SUCCESS);
    HOST_CHECK(Uploads == 1 && LastSlot == 0);
    HOST_CHECK(REG(0x1520) == 0x00020106 && REG(0x1540) == 0);
    HOST_CHECK(REG(0x1530) == 0 && REG(0x15e0) == 0);
    HOST_CHECK(RtlCompareMemory(Slots[0], Expected, sizeof(Expected)) == sizeof(Expected));
    HOST_CHECK(Move(-1, 0, TRUE) == STATUS_SUCCESS && !(REG(0x1520) & 3));
    HOST_CHECK(Move(101, 81, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(REG(0x1520) == 6 && REG(0x1540) == (80u << 16) + 99);
    Count = Writes;
    HOST_CHECK(Move(102, 81, TRUE) == STATUS_SUCCESS && Writes == Count + 1 && Uploads == 1);
    HOST_CHECK(Move(1921, 1080, TRUE) == STATUS_SUCCESS && REG(0x1540) == (1079u << 16) + 1919);
    HOST_CHECK(Move(1922, 1080, TRUE) == STATUS_SUCCESS && !(REG(0x1520) & 3));
    HOST_CHECK(Move(MINLONG, MAXLONG, TRUE) == STATUS_SUCCESS && !(REG(0x1520) & 3));
    HOST_CHECK(Move(3, 3, FALSE) == STATUS_SUCCESS && !(REG(0x1520) & 3));
    HOST_CHECK(Move(3, 3, TRUE) == STATUS_SUCCESS && Uploads == 1);
    UploadStatus = STATUS_IO_DEVICE_ERROR;
    Count = Writes;
    HOST_CHECK(Shape(0xffaaaaaa) == STATUS_IO_DEVICE_ERROR);
    HOST_CHECK(LastSlot == 1 && Writes == Count && Slots[0][0] == 0xff123456);
    UploadStatus = STATUS_SUCCESS;
    HOST_CHECK(Move(3, 3, TRUE) == STATUS_SUCCESS && LastSlot == 1 && Uploads == 3);
    HOST_CHECK(REG(0x1530) == 0x4000 && Slots[1][0] == 0xffaaaaaa);
    HOST_CHECK(LsdcCursorHide(&Cursor) == STATUS_SUCCESS && !(REG(0x1520) & 3));
    REG(0x1530) = 0;
    REG(0x15e0) = 0x48;
    HOST_CHECK(Move(3, 3, TRUE) == STATUS_SUCCESS && REG(0x1520) == 6);
    HOST_CHECK(REG(0x1530) == 0x4000 && REG(0x15e0) == 0);
    Device.PointerRotation = D3DKMDT_VPPR_ROTATE90;
    HOST_CHECK(Move(3, 3, TRUE) == STATUS_NOT_SUPPORTED && !(REG(0x1520) & 3));
    Device.PointerRotation = D3DKMDT_VPPR_IDENTITY;
    HOST_CHECK(Move(3, 3, TRUE) == STATUS_SUCCESS);
    DropOffset = 0x1520;
    HOST_CHECK(LsdcCursorHide(&Cursor) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(LsdcCursorRestore(&Cursor) == STATUS_DEVICE_DATA_ERROR);
    DropOffset = 0x1530;
    HOST_CHECK(LsdcCursorRestore(&Cursor) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(!(REG(0x1520) & 3) && REG(0x15e0) == 0x47);
    HOST_CHECK(Move(3, 3, TRUE) == STATUS_DELETE_PENDING && !(REG(0x1520) & 3));
    DropOffset = 0;
    HOST_CHECK(LsdcCursorRestore(&Cursor) == STATUS_SUCCESS);
    HOST_CHECK(RtlCompareMemory(Before, Registers, sizeof(Before)) == sizeof(Before));
    Count = Writes;
    HOST_CHECK(Move(3, 3, TRUE) == STATUS_DELETE_PENDING && Writes == Count);
    HOST_CHECK(LsdcCursorRestore(&Cursor) == STATUS_SUCCESS && Writes == Count);
}

static VOID
CheckPipeOne(VOID)
{
    DXGKARG_SETPOINTERSHAPE Full = {0};
    ULONG Count;

    REG(0x1670) = 0x11;
    Surface.DeviceAddress = (1ULL << 48) + 0xffffc000;
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 1, &Surface) == STATUS_SUCCESS);
    HOST_CHECK(Shape(7) == STATUS_SUCCESS && REG(0x1670) == 0x16);
    HOST_CHECK(REG(0x16e0) == 0x10000 && REG(0x1680) == 0xffffc000);
    HOST_CHECK(Shape(8) == STATUS_SUCCESS && REG(0x16e0) == 0x10001 && REG(0x1680) == 0);
    HOST_CHECK(REG(0x1690) == 0x20001);
    UploadStatus = STATUS_PENDING;
    HOST_CHECK(Shape(9) == STATUS_DEVICE_DATA_ERROR && REG(0x16e0) == 0x10001);
    UploadStatus = STATUS_SUCCESS;
    DropOffset = 0x16e0;
    HOST_CHECK(Move(3, 3, TRUE) == STATUS_DEVICE_DATA_ERROR && !(REG(0x1670) & 3));
    DropOffset = 0;
    HOST_CHECK(Move(3, 3, TRUE) == STATUS_SUCCESS && REG(0x16e0) == 0x10000);
    Full.Flags.Value = 2;
    Full.Width = Full.Height = 64;
    Full.XHot = Full.YHot = 63;
    Full.Pitch = 255;
    Full.pPixels = Slots[0];
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Device, &Full) == STATUS_INVALID_PARAMETER);
    Full.Pitch = 256;
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Device, &Full) == STATUS_SUCCESS);
    HOST_CHECK(Move(0, 0, TRUE) == STATUS_SUCCESS && REG(0x1670) == 0x3f3f16);
    Device.Width = Device.Height = 4096;
    HOST_CHECK(Move(4158, 4158, TRUE) == STATUS_SUCCESS && REG(0x1690) == 0x0fff0fff);
    Device.Width++;
    HOST_CHECK(Move(4159, 4158, TRUE) == STATUS_NOT_SUPPORTED && !(REG(0x1670) & 3));
    Device.Width = 1920;
    Device.Height = 1080;
    Device.PointerHotY = 64;
    HOST_CHECK(Move(0, 0, TRUE) == STATUS_INVALID_PARAMETER && !(REG(0x1670) & 3));
    BlankDuringUpload = TRUE;
    HOST_CHECK(Shape(9) == STATUS_SUCCESS && !(REG(0x1670) & 3));
    BlankDuringUpload = FALSE;
    Device.ScanoutVisible = TRUE;
    DropOffset = 0x1690;
    HOST_CHECK(Move(52, 70, TRUE) == STATUS_DEVICE_DATA_ERROR && !(REG(0x1670) & 3));
    DropOffset = 0;
    HOST_CHECK(Move(52, 70, TRUE) == STATUS_SUCCESS && REG(0x1690) == 0x450032);
    Device.TimingActive = FALSE;
    HOST_CHECK(Move(52, 70, TRUE) == STATUS_SUCCESS && !(REG(0x1670) & 3));
    Device.TimingActive = TRUE;
    RetireBeforeLock = TRUE;
    Count = Uploads;
    HOST_CHECK(Shape(10) == STATUS_DELETE_PENDING && !RetireBeforeLock && Uploads == Count);
    HOST_CHECK(REG(0x1670) == 0x11 && REG(0x1690) == 0 && REG(0x16e0) == 0 && REG(0x1680) == 0x20000);
    HOST_CHECK(KeReadStateMutex(&Cursor.Mutex) == 1 && KeReadStateMutex(&Device.PointerMutex) == 1);
    HOST_CHECK(Device.ScanoutRundown.Count == 0 && HostIrql == PASSIVE_LEVEL);
}

static VOID
StartGated(VOID)
{
    RtlZeroMemory(Registers, sizeof(Registers));
    REG(0x1670) = 0x12;
    REG(0x1680) = 0x8000;
    REG(0x16e0) = 0x48;
    REG(0x1690) = 0x70008;
    Surface.DeviceAddress = 0x100000fef8000ULL;
    Surface.Gate = &Gate;
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 1, &Surface) == STATUS_SUCCESS);
    HOST_CHECK(Gate.Context == &Cursor && Gate.Quiesce && !Gate.Ready);
    HOST_CHECK(Shape(0xff223344) == STATUS_SUCCESS && Gate.Ready && REG(0x1670) == 0x16);
}

static VOID
CheckGate(VOID)
{
    LSDC_CURSOR Competitor = {0};
    ULONG Count, Before;

    KeInitializeSpinLock(&Gate.Lock);
    Surface.Gate = &Gate;
    REG(0x1670) = 0x16;
    Surface.DeviceAddress = 0x20000;
    HOST_CHECK(LsdcCursorInitialize(&Cursor, Registers, sizeof(Registers), 1, &Surface) == STATUS_DEVICE_BUSY);
    HOST_CHECK(!Gate.Context && !Gate.Quiesce && !Gate.Lock);
    StartGated();
    HOST_CHECK(LsdcCursorInitialize(&Competitor, Registers, sizeof(Registers), 1, &Surface) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Gate.Context == &Cursor && Gate.Quiesce && Gate.Ready && !Gate.Lock);
    Count = Uploads;
    Revoke();
    HOST_CHECK(REG(0x1670) == 0x14 && KeReadStateMutex(&Cursor.Mutex) == 1);
    UploadStatus = STATUS_DEVICE_NOT_READY;
    HOST_CHECK(Move(61, 71, TRUE) == STATUS_DEVICE_NOT_READY && Uploads == Count + 1);
    HOST_CHECK(!(REG(0x1670) & 3) && !Gate.Ready);
    UploadStatus = STATUS_SUCCESS;
    RevokeDuringUpload = TRUE;
    HOST_CHECK(Move(62, 72, TRUE) == STATUS_DEVICE_NOT_READY && Uploads == Count + 2);
    HOST_CHECK(!(REG(0x1670) & 3) && !Gate.Ready);
    RevokeDuringUpload = FALSE;
    BlankDuringUpload = TRUE;
    HOST_CHECK(Move(63, 73, TRUE) == STATUS_SUCCESS && Uploads == Count + 3);
    HOST_CHECK(!(REG(0x1670) & 3) && Gate.Ready);
    BlankDuringUpload = FALSE;
    Device.ScanoutVisible = TRUE;
    HOST_CHECK(Move(64, 74, TRUE) == STATUS_SUCCESS && Uploads == Count + 4);
    HOST_CHECK(REG(0x1670) == 0x16 && REG(0x1680) == 0xfef8000 + LastSlot * 0x4000);
    HOST_CHECK(Move(65, 75, TRUE) == STATUS_SUCCESS && Uploads == Count + 4);
    HOST_CHECK(LsdcCursorHide(&Cursor) == STATUS_SUCCESS && !(REG(0x1670) & 3));
    HOST_CHECK(Move(66, 76, TRUE) == STATUS_SUCCESS && Uploads == Count + 4);
    RevokeDuringUpload = TRUE;
    HOST_CHECK(Shape(11) == STATUS_DEVICE_NOT_READY && !(REG(0x1670) & 3));
    RevokeDuringUpload = FALSE;
    HOST_CHECK(Move(67, 77, TRUE) == STATUS_SUCCESS && Uploads == Count + 6);
    HOST_CHECK(LsdcCursorRetire(&Cursor) == STATUS_SUCCESS);
    HOST_CHECK(REG(0x1670) == 0x12 && REG(0x1680) == 0x8000 && REG(0x16e0) == 0x48 && REG(0x1690) == 0x70008);
    HOST_CHECK(!Gate.Quiesce && !Gate.Context && !Cursor.Registers && !Cursor.Surface.Gate);
    Count = Writes;
    Before = Reads;
    Revoke();
    HOST_CHECK(Move(10, 10, TRUE) == STATUS_DELETE_PENDING && Writes == Count);
    HOST_CHECK(LsdcCursorRetire(&Cursor) == STATUS_SUCCESS && Writes == Count);
    HOST_CHECK(Reads == Before);
}

static VOID
CheckRetirement(VOID)
{
    ULONG Count;

    StartGated();
    DropOffset = 0x1680;
    HOST_CHECK(LsdcCursorRestore(&Cursor) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(Cursor.Registers && Gate.Quiesce && Gate.Context == &Cursor);
    HOST_CHECK(LsdcCursorRetire(&Cursor) == STATUS_SUCCESS && !(REG(0x1670) & 3));
    HOST_CHECK(!Cursor.Registers && !Gate.Quiesce && !Gate.Context);
    DropOffset = 0;
    Revoke();

    StartGated();
    DropOffset = 0x1670;
    HOST_CHECK(LsdcCursorRetire(&Cursor) == STATUS_DEVICE_DATA_ERROR && REG(0x1670) == 0x16);
    HOST_CHECK(Cursor.Registers && Gate.Quiesce && Gate.Context == &Cursor);
    HOST_CHECK(Move(11, 11, TRUE) == STATUS_DELETE_PENDING);
    DropOffset = 0;
    Revoke();
    HOST_CHECK(!(REG(0x1670) & 3));
    HOST_CHECK(LsdcCursorRestore(&Cursor) == STATUS_SUCCESS && REG(0x1670) == 0x12);
    HOST_CHECK(!Gate.Quiesce && !Gate.Context);

    StartGated();
    REG(0x1670) = MAXULONG;
    Count = Writes;
    HOST_CHECK(LsdcCursorRestore(&Cursor) == STATUS_DEVICE_DATA_ERROR && Cursor.Registers);
    HOST_CHECK(LsdcCursorRetire(&Cursor) == STATUS_SUCCESS && Writes == Count);
    HOST_CHECK(!Cursor.Registers && !Gate.Quiesce && !Gate.Context);
    Revoke();
    HOST_CHECK(!Gate.Lock && HostIrql == PASSIVE_LEVEL && Writes == Count);
}

int
main(void)
{
    Start();
    CheckInputs();
    CheckFirmwareAliases();
    CheckPipeZero();
    CheckPipeOne();
    CheckGate();
    CheckRetirement();
    return HOST_CHECK_DONE();
}
