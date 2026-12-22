/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Check firmware display ownership and the GPU cursor lease across start and stop
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "sdk/lib/drivers/softgpu/softgpu.c"
#include "sdk/lib/drivers/softgpu/dma.c"
#include "sdk/lib/drivers/softgpu/pointer.c"
static VOID WaitForScanout(PEX_RUNDOWN_REF Rundown);
#define ExWaitForRundownProtectionRelease WaitForScanout
#include "sdk/lib/drivers/softgpu/vidpn.c"
#undef ExWaitForRundownProtectionRelease
#include "drivers/directx/softgpu/platform_root.c"
#include <hostrt.h>

static ULONG Registers[0x1c00 / 4];
static ULONG Pipe, ConfigWrites;
static BOOLEAN ReadbackDue;
static ULONG Desktop[1920 * 1080], Gop[1920 * 1080], Back[1920 * 1080];
static ULONG Switches, Maps, Unmaps;
static BOOLEAN Stall, RejectMap, ShortResult, ChangePost, DropSwitch;
static ULONG DropSlot, Reservations, GopUnmaps;
static ULONGLONG GrantBytes = sizeof(Gop);
static ULONGLONG Grant = 0x1000000;
static enum { Normal, PreparationFailed, ChangedFront, ChangedMode, OtherEnabled, CursorStarted,
              FlipStarted, DropBlank, DropRestore, StuckDisabled, LostOwner, EngineFailed, MissingRestore } Fault;

static ULONG
ReadDc(PULONG Address)
{
    if (ReadbackDue)
    {
        HOST_CHECK(Address == Registers + 0x1240 / 4 + Pipe * 4);
        ReadbackDue = FALSE;
    }
    return *Address;
}

static VOID
WriteDc(PULONG Address, ULONG Value)
{
    if (Address == Registers + 0x1240 / 4 || Address == Registers + 0x1250 / 4)
    {
        HOST_CHECK(Address == Registers + 0x1240 / 4 + Pipe * 4);
        if (Value & 0x80)
        {
            HOST_CHECK((*Address ^ Value) == 0x80 && !ReadbackDue);
            HOST_CHECK(KeGetCurrentIrql() == PASSIVE_LEVEL);
            ReadbackDue = TRUE;
            Switches++;
            if (!DropSwitch)
                *Address = Stall ? Value : (*Address ^ 0x800);
            return;
        }
        HOST_CHECK((*Address ^ Value) == 0x100);
        HOST_CHECK(!ReadbackDue);
        ReadbackDue = TRUE;
        ConfigWrites++;
        if (Fault == DropBlank || (Fault == DropRestore && ConfigWrites == 2) ||
            (Fault == StuckDisabled && (Value & 0x100)))
            return;
    }
    if (!DropSlot || Address != Registers + DropSlot / 4)
        *Address = Value;
}

#undef READ_REGISTER_ULONG
#define READ_REGISTER_ULONG ReadDc
#undef WRITE_REGISTER_ULONG
#define WRITE_REGISTER_ULONG WriteDc
#include "drivers/directx/lsdc/timing.c"
#include "drivers/directx/lsdc/scanout.c"
#include "drivers/directx/lsdc/planes.c"
#include "drivers/directx/lsdc/cursor.c"
#define LsdcOpenStorage RealOpenStorage
#define LsdcCloseStorage RealCloseStorage
#define LsdcUploadSlot RealUploadSlot
#include "drivers/directx/lsdc/storage.c"
#undef LsdcOpenStorage
#undef LsdcCloseStorage
#undef LsdcUploadSlot

static SOFTGPU_DEVICE Display;
static LSDC_MAPPING Mapping;
static ULONG Acquired, Released, Uploads;
static NTSTATUS OpenStatus;
static ULONGLONG Offset;
static FILE_OBJECT Owner;
static DRIVER_OBJECT Driver;
static DEVICE_OBJECT Gpu, Pdo;
static ULONG Requests, Bindings;
static BOOLEAN EngineStarted;
static LG110_ENGINE_REQUEST Recovery;
static BOOLEAN Late;
static enum { UploadNormal, UploadFail, UploadMove, UploadShape, UploadStop, UploadHide, UploadRevoke } DuringUpload;
static ULONG FirmwareCursor;
static ULONG Connects, Disconnects;
static BOOLEAN StopOnConnect;

static VOID
WaitForScanout(PEX_RUNDOWN_REF Rundown)
{
    if (HostQueuedWorkItems())
    {
        HOST_CHECK(Display.Stopped && Display.Scanout == Gop && Display.PlatformServicesContext);
        HOST_CHECK(Rundown == &Display.ScanoutRundown && Rundown->Count == 2);
        HOST_CHECK(HostRunWorkItems() == 1 && !Rundown->Count && !Requests);
    }
    ExWaitForRundownProtectionRelease(Rundown);
}

NTSTATUS NTAPI
IoConnectInterrupt(PKINTERRUPT *Object, PKSERVICE_ROUTINE Routine, PVOID Context, PKSPIN_LOCK Lock,
                   ULONG Vector, KIRQL Level, KIRQL Sync, KINTERRUPT_MODE Mode, BOOLEAN Shared,
                   KAFFINITY Affinity, BOOLEAN Float)
{
    KIRQL Irql;

    HOST_CHECK(KeGetCurrentIrql() == PASSIVE_LEVEL && KeReadStateMutex(&Display.PointerMutex));
    HOST_CHECK(Context == &Display && Mapping.Pairing && !Mapping.Armed && !Mapping.VBlankBit);
    *Object = (PKINTERRUPT)&Mapping;
    Irql = KeAcquireInterruptSpinLock(*Object);
    HOST_CHECK(!Routine(*Object, Context));
    KeReleaseInterruptSpinLock(*Object, Irql);
    if (StopOnConnect)
        InterlockedExchange(&Display.Stopped, 1);
    Connects++;
    return STATUS_SUCCESS;
}

VOID NTAPI IoDisconnectInterrupt(PKINTERRUPT Object)
{
    HOST_CHECK(KeGetCurrentIrql() == PASSIVE_LEVEL && Object == (PKINTERRUPT)&Mapping);
    HOST_CHECK(!Mapping.Armed && !Mapping.VBlankBit);
    Disconnects++;
}

PDEVICE_OBJECT NTAPI IoGetRelatedDeviceObject(PFILE_OBJECT File)
{
    HOST_CHECK(File == &Owner);
    return &Gpu;
}

PIRP NTAPI IoBuildDeviceIoControlRequest(ULONG Code, PDEVICE_OBJECT Target, PVOID Input, ULONG Bytes,
                                        PVOID Output, ULONG Length, BOOLEAN Internal, PKEVENT Event,
                                        PIO_STATUS_BLOCK Result)
{
    PIRP Irp = IoAllocateIrp(1, FALSE);
    PIO_STACK_LOCATION Stack = IoGetNextIrpStackLocation(Irp);

    HOST_CHECK(Target == &Gpu && Internal);
    Stack->Parameters.DeviceIoControl.IoControlCode = Code;
    Stack->Parameters.DeviceIoControl.InputBufferLength = Bytes;
    Irp->UserBuffer = Output;
    if (Code == IOCTL_LG110_START_ENGINE || Code == IOCTL_LG110_BIND_RECOVERY)
        HOST_CHECK(Input && Bytes == sizeof(LG110_ENGINE_REQUEST) && !Output && !Length);
    else
    {
        HOST_CHECK(Code == IOCTL_LG110_ACQUIRE_SCANOUT);
        HOST_CHECK(Input && Bytes == sizeof(LG110_SCANOUT_REQUEST) && Output && Length == sizeof(LG110_SCANOUT_LEASE));
    }
    HOST_CHECK(Event && Result && KeGetCurrentIrql() == PASSIVE_LEVEL);
    Irp->AssociatedIrp.SystemBuffer = Input;
    Irp->UserIosb = Result;
    Irp->UserEvent = Event;
    Stack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    return Irp;
}

static NTSTATUS NTAPI
StartEngine(PDEVICE_OBJECT Target, PIRP Irp)
{
    LG110_ENGINE_REQUEST *Request = Irp->AssociatedIrp.SystemBuffer;
    PULONG Base = Registers + Pipe * 4;
    ULONG Config = Base[0x1240 / 4], Active;
    DXGKARG_GETSCANLINE Query = {0};
    LSDC_VBLANK VBlank;
    NTSTATUS Status;

    if (IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.IoControlCode == IOCTL_LG110_BIND_RECOVERY)
    {
        HOST_CHECK(EngineStarted && !Recovery.Context && Request->Context == Mapping.CursorContext);
        HOST_CHECK(Request->Rundown && !Request->Rundown->Count && Request->DisplayPdo == &Pdo);
        HOST_CHECK(Request->Blank && Request->Restore && Display.PlatformHardwarePointer);
        HOST_CHECK(!Mapping.Pairing && !Mapping.Busy && KeReadStateMutex(&Display.PointerMutex));
        HOST_CHECK(IoGetCurrentIrpStackLocation(Irp)->FileObject == &Owner);
        Recovery = *Request;
        ++Bindings;
        Status = STATUS_SUCCESS;
        goto Done;
    }
    if (IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.IoControlCode != IOCTL_LG110_START_ENGINE)
    {
        LG110_SCANOUT_REQUEST *Scanout = Irp->AssociatedIrp.SystemBuffer;
        LG110_SCANOUT_LEASE *Lease = Irp->UserBuffer;
        Reservations++;
        HOST_CHECK(IoGetCurrentIrpStackLocation(Irp)->FileObject == &Owner);
        HOST_CHECK(Scanout->DisplayPdo == &Pdo && Scanout->Bytes == sizeof(Gop));
        HOST_CHECK(Requests == 1 && KeReadStateMutex(&Display.PointerMutex));
        HOST_CHECK(Late ? Mapping.Pairing && !Display.PlatformHardwarePointer :
                          Mapping.CursorContext && Display.PlatformHardwarePointer);
        Lease->Offset = Grant;
        Lease->Bytes = GrantBytes;
        Irp->IoStatus.Information = sizeof(*Lease) - ShortResult;
        if (ChangePost)
            Base[0x1300 / 4] = 0xe;
        Status = Grant ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_REQUEST;
        goto Done;
    }
    Requests++;
    if (Late)
    {
        KIRQL Irql;

        HOST_CHECK(KeReadStateMutex(&Display.PointerMutex) && !KeReadStateMutex(&Display.ScanoutMutex));
        HOST_CHECK(Mapping.Pairing && !Mapping.VBlankBit && !Mapping.Armed);
        if (Display.PlatformVsync)
        {
            Irql = KeAcquireInterruptSpinLock(Display.VsyncInterrupt);
            HOST_CHECK(!LsdcInterrupt(Display.VsyncInterrupt, &Display));
            KeReleaseInterruptSpinLock(Display.VsyncInterrupt, Irql);
            KeAcquireSpinLock(&Display.FenceLock, &Irql);
            HOST_CHECK(!Display.PlatformVsync(&Display, SoftGpuVsyncArm));
            KeReleaseSpinLock(&Display.FenceLock, Irql);
        }
    }
    HOST_CHECK(Target == &Gpu && IoGetCurrentIrpStackLocation(Irp)->FileObject == &Owner);
    HOST_CHECK(!Request->Rundown && !Recovery.Context && !EngineStarted);
    HOST_CHECK(Request->Context && Request->Blank && Request->Restore && Request->DisplayPdo == &Pdo);
    HOST_CHECK(Acquired == Released + 1 && !Mapping.CursorContext && !Display.PlatformHardwarePointer);
    HOST_CHECK(!ConfigWrites && (Config & 0x100));
    if (Fault == PreparationFailed)
    {
        Status = STATUS_NOT_SUPPORTED;
        goto Done;
    }
    if (Fault == ChangedFront) Base[0x1260 / 4] ^= 0x1000;
    if (Fault == ChangedMode) Base[0x1300 / 4] ^= 1;
    if (Fault == OtherEnabled) Registers[0x1250 / 4] |= 0x100;
    if (Fault == CursorStarted) Registers[0x1670 / 4] = 0x12;
    if (Fault == FlipStarted) Base[0x1240 / 4] |= 0x80;
    Status = Request->Blank(Request->Context);
    if (Fault >= ChangedFront && Fault <= DropBlank)
    {
        HOST_CHECK(!NT_SUCCESS(Status) && (Base[0x1240 / 4] & 0x100));
        HOST_CHECK(ConfigWrites == (Fault == DropBlank));
        goto Done;
    }
    HOST_CHECK(NT_SUCCESS(Status) && ConfigWrites == 1 && Base[0x1240 / 4] == (Config & ~0x100u));
    HOST_CHECK(LsdcGetActivePipe(&Display, &Active) == STATUS_DEVICE_BUSY);
    HOST_CHECK(SoftGpuQueryFirmwareTiming(&Display, &Query) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LsdcReadVBlank(&Display, &VBlank) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_DEVICE_BUSY && Display.PlatformAcquirePointer);
    HOST_CHECK(LsdcQueueFlip(&Display, 1) == STATUS_DEVICE_BUSY);
    HOST_CHECK(!NT_SUCCESS(Request->Blank(Request->Context)) && ConfigWrites == 1);
    if (Fault == MissingRestore)
    {
        Status = STATUS_UNSUCCESSFUL;
        goto Done;
    }
    if (Fault == LostOwner) Base[0x1260 / 4] ^= 0x1000;
    Status = Request->Restore(Request->Context);
    if (Fault == LostOwner || Fault == DropRestore || Fault == StuckDisabled)
        HOST_CHECK(!NT_SUCCESS(Status) && !(Base[0x1240 / 4] & 0x100));
    else
        HOST_CHECK(NT_SUCCESS(Status) && ConfigWrites == 2 && Base[0x1240 / 4] == Config);
    if (Fault == EngineFailed) Status = STATUS_UNSUCCESSFUL;
    EngineStarted = Status == STATUS_SUCCESS;
Done:
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    IoFreeIrp(Irp);
    return Fault == EngineFailed ? STATUS_PENDING : Status;
}

NTSTATUS LsdcOpenStorage(PLSDC_STORAGE Storage, PHYSICAL_ADDRESS Base, SIZE_T Bytes)
{
    HOST_CHECK(KeReadStateMutex(&Display.PointerMutex) && KeGetCurrentIrql() == PASSIVE_LEVEL);
    HOST_CHECK(Base.QuadPart == 0xe4800000000ull && Bytes == 8294400);
    if (NT_SUCCESS(OpenStatus))
    {
        KeInitializeSpinLock(&Storage->Gate.Lock);
        Storage->File = &Owner;
        Storage->Lease.EngineStarted = EngineStarted;
        Storage->Lease.Offset = Offset;
        Storage->Lease.VramBytes = 0x10000000;
        Acquired++;
    }
    return OpenStatus;
}

VOID LsdcCloseStorage(PLSDC_STORAGE Storage)
{
    HOST_CHECK(KeReadStateMutex(&Display.PointerMutex));
    HOST_CHECK(Registers[0x1520 / 4] == FirmwareCursor);
    HOST_CHECK(Storage->File == &Owner && !Storage->Gate.Context && !Storage->Gate.Quiesce);
    HOST_CHECK(!Recovery.Context || !Recovery.Rundown->Count);
    RtlZeroMemory(&Recovery, sizeof(Recovery));
    Released++;
}

NTSTATUS LsdcUploadSlot(PVOID Context, ULONG Slot, const ULONG *Pixels)
{
    HOST_CHECK(Slot < 2 && Pixels[0] == Display.PointerPixels[0]);
    Uploads++;
    if (Late && !Display.PlatformHardwarePointer)
    {
        DXGKARG_SETPOINTERPOSITION Position = {0};
        DXGKARG_SETPOINTERSHAPE Shape = {0};
        ULONG Pixel = 0xff776655;

        HOST_CHECK(KeReadStateMutex(&Display.PointerMutex) && !KeReadStateMutex(&Display.ScanoutMutex));
        HOST_CHECK(KeGetCurrentIrql() == PASSIVE_LEVEL && Mapping.Pairing && !Mapping.Armed);
        HOST_CHECK(!Slot && Pixels != Display.PointerPixels && !Mapping.CursorContext);
        if (DuringUpload == UploadFail)
            return STATUS_DEVICE_DATA_ERROR;
        if (DuringUpload == UploadRevoke)
        {
            PLG110_CURSOR_GATE Gate = &((PLSDC_STORAGE)Context)->Gate;
            KIRQL Irql;

            KeAcquireSpinLock(&Gate->Lock, &Irql);
            Gate->Ready = FALSE;
            Gate->Quiesce(Gate->Context);
            KeReleaseSpinLock(&Gate->Lock, Irql);
            return STATUS_SUCCESS;
        }
        if (DuringUpload == UploadMove || DuringUpload == UploadHide)
        {
            Position.Flags.Visible = DuringUpload == UploadMove;
            Position.X = 214;
            Position.Y = 27;
            HOST_CHECK(SoftGpuDdiSetPointerPosition(&Display, &Position) == STATUS_SUCCESS);
            HOST_CHECK(!HostQueuedWorkItems());
        }
        if (DuringUpload == UploadShape)
        {
            Shape.Flags.Value = 2;
            Shape.Width = Shape.Height = 1;
            Shape.Pitch = sizeof(Pixel);
            Shape.pPixels = &Pixel;
            HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
            HOST_CHECK(!HostQueuedWorkItems() && Pixels[0] == 0xff112233);
        }
        if (DuringUpload == UploadStop)
            InterlockedExchange(&Display.Stopped, 1);
        DuringUpload = UploadNormal;
    }
    ((PLSDC_STORAGE)Context)->Gate.Ready = TRUE;
    return STATUS_SUCCESS;
}

PVOID NTAPI MmMapIoSpace(PHYSICAL_ADDRESS Base, SIZE_T Length, MEMORY_CACHING_TYPE Cache)
{
    HOST_CHECK(Base.QuadPart == 0xe4800000000ull + Grant && Length == sizeof(Back) && Cache == MmWriteCombined);
    if (RejectMap)
        return NULL;
    Maps++;
    return Back;
}

VOID NTAPI MmUnmapIoSpace(PVOID Address, SIZE_T Length)
{
    if (Address == Gop)
    {
        HOST_CHECK(Length == sizeof(Gop) && Maps == Unmaps && !Mapping.Scanout.Acquired);
        GopUnmaps++;
        return;
    }
    if (Address == Back)
    {
        HOST_CHECK(Length == sizeof(Back) && !Mapping.Scanout.Acquired && !Mapping.Scanout.Pending);
        Unmaps++;
        return;
    }
    HOST_CHECK(Address == Registers && Length == LSDC_REGISTER_BYTES);
}

static VOID
SetPost(ULONG Index)
{
    PULONG Base = Registers + Index * 4;

    Pipe = Index;
    ConfigWrites = Requests = FirmwareCursor = Bindings = 0;
    EngineStarted = FALSE;
    RtlZeroMemory(Registers, sizeof(Registers));
    Base[0x1240 / 4] = Index ? 0x100904 : 0x100104;
    Base[0x1280 / 4] = 7680;
    Base[0x1300 / 4] = 0xe;
    Base[0x1400 / 4] = 0x08980780;
    Base[0x1480 / 4] = 0x04650438;
    Base[0x14a0 / 4] = 0x4441043c;
    Base[0x1b80 / 4] = 0x80000000;
    Base[(Index ? 0x15c0 : 0x15a0) / 4] = Index ? 0x48 : 0x10000;
}

static VOID
CheckColdStart(VOID)
{
    ULONG Index;
    NTSTATUS Status;

    Display.PhysicalDeviceObject = &Pdo;
    Gpu.DriverObject = &Driver;
    Driver.MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = StartEngine;
    for (Fault = Normal; Fault <= MissingRestore; Fault++)
    {
        SetPost(0);
        Status = SoftGpuPlatformStartScanout(&Display);
        HOST_CHECK(Requests == 1 && !Mapping.Busy && !ReadbackDue);
        if (Fault == EngineFailed || Fault == MissingRestore)
            HOST_CHECK(Mapping.EngineStatus == STATUS_UNSUCCESSFUL);
        if (Fault == PreparationFailed)
            HOST_CHECK(Mapping.EngineStatus == STATUS_NOT_SUPPORTED);
        if (Fault == Normal)
            HOST_CHECK(Mapping.EngineStatus == STATUS_SUCCESS);
        if (Fault == LostOwner || Fault == StuckDisabled)
        {
            HOST_CHECK(Status == STATUS_DEVICE_DATA_ERROR && ConfigWrites == (Fault == LostOwner ? 1 : 3));
            HOST_CHECK(!Mapping.CursorContext && !Display.PlatformHardwarePointer);
        }
        else if (Fault >= ChangedFront && Fault <= FlipStarted)
            HOST_CHECK(!ConfigWrites && !Display.PlatformHardwarePointer);
        else
        {
            HOST_CHECK(Status == STATUS_SUCCESS && Display.PlatformHardwarePointer);
            HOST_CHECK(Registers[0x1240 / 4] == 0x100104);
            if (Fault == PreparationFailed || Fault == DropBlank)
                HOST_CHECK(ConfigWrites == (Fault == DropBlank));
            else
                HOST_CHECK(ConfigWrites == (Fault == DropRestore ? 3 : 2));
        }
        HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && Acquired == Released);
    }
    Fault = Normal;
    SetPost(1);
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_SUCCESS);
    HOST_CHECK(Requests == 1 && ConfigWrites == 2 && Registers[0x1250 / 4] == 0x100904);
    HOST_CHECK(Bindings == 1 && Recovery.Context && Recovery.Blank && Recovery.Restore && Recovery.DisplayPdo == &Pdo);
    if (Recovery.Context && Recovery.Blank && Recovery.Restore)
    {
        HOST_CHECK(Recovery.Restore(Recovery.Context) == STATUS_INVALID_DEVICE_STATE);
        Mapping.Scanout.Pending = TRUE;
        HOST_CHECK(Recovery.Blank(Recovery.Context) == STATUS_DEVICE_BUSY && ConfigWrites == 2);
        Mapping.Scanout.Pending = FALSE;
        Registers[0x1310 / 4] ^= 1;
        HOST_CHECK(Recovery.Blank(Recovery.Context) == STATUS_DEVICE_BUSY && ConfigWrites == 2);
        Registers[0x1310 / 4] ^= 1;
        HOST_CHECK(!Mapping.Busy && !Mapping.Pairing && !Display.ScanoutRundown.Count);
        HOST_CHECK(Recovery.Blank(Recovery.Context) == STATUS_SUCCESS && ConfigWrites == 3);
        HOST_CHECK(Mapping.Busy && Mapping.Pairing && Display.ScanoutRundown.Count);
        HOST_CHECK(Registers[0x1250 / 4] == 0x100804);
        HOST_CHECK(Recovery.Blank(Recovery.Context) == STATUS_DEVICE_BUSY && ConfigWrites == 3);
        HOST_CHECK(Recovery.Restore(Recovery.Context) == STATUS_SUCCESS && ConfigWrites == 4);
        HOST_CHECK(Registers[0x1250 / 4] == 0x100904);
        HOST_CHECK(!Mapping.Busy && !Mapping.Pairing && !Display.ScanoutRundown.Count);
        HOST_CHECK(KeReadStateMutex(&Display.PointerMutex) && KeReadStateMutex(&Display.ScanoutMutex));
    }
    HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && Acquired == Released);
    HOST_CHECK(EngineStarted && !Recovery.Context && !Mapping.CursorContext);
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_SUCCESS);
    HOST_CHECK(Requests == 1 && Bindings == 2 && ConfigWrites == 4);
    HOST_CHECK(Recovery.Context == Mapping.CursorContext && Recovery.Rundown && Display.PlatformHardwarePointer);
    HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && Acquired == Released && !Recovery.Context);
    for (Index = 0; Index < 6; ++Index)
    {
        SetPost(0);
        if (Index == 0) Registers[0x1520 / 4] = FirmwareCursor = 2;
        if (Index == 1) Registers[0x1670 / 4] = 0x12;
        if (Index == 2) Registers[0x1250 / 4] = 0x80;
        if (Index == 3) Mapping.Scanout.Acquired = TRUE;
        if (Index == 4) Display.BlankedScanout = Registers;
        if (Index == 5) Display.PhysicalDeviceObject = NULL;
        HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_SUCCESS);
        HOST_CHECK(!Requests && !ConfigWrites && Display.PlatformHardwarePointer);
        if (Mapping.Scanout.Acquired)
            HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_DEVICE_BUSY && Display.PlatformHardwarePointer);
        Mapping.Scanout.Acquired = FALSE;
        Display.BlankedScanout = NULL;
        HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && Acquired == Released);
    }
    SetPost(0);
}

static VOID
CheckDesktop(ULONG Index)
{
    DXGKARG_PRESENT_DISPLAYONLY Args = {0};
    D3DKMT_MOVE_RECT Move = {0};
    RECT Rect = {0, 0, 1, 1};
    PULONG Base = Registers + Index * 4;
    ULONG Initial = Index ? 0x100904 : 0x100104;

    SetPost(Index);
    Display.Scanout = Gop;
    Display.FrameBuffer = Desktop;
    Display.FrameBufferSize = sizeof(Desktop);
    Display.PhysicalDeviceObject = &Pdo;
    Base[0x1300 / 4] = Base[0x1b80 / 4] = 0;
    Switches = 0;
    Gop[0] = 10;
    Gop[1] = 11;
    Desktop[0] = 20;
    Desktop[1] = 21;
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_SUCCESS);
    HOST_CHECK(Mapping.Scanout.Acquired && Maps == Unmaps + 1);
    Args.pSource = Desktop;
    Args.Pitch = 7680;
    Args.BytesPerPixel = 4;
    Args.pDirtyRect = &Rect;
    Args.NumDirtyRects = 1;
    if (!Index)
    {
        HostPoolFailAfter = 0;
        HOST_CHECK(SoftGpuDdiPresentDisplayOnly(&Display, &Args) == STATUS_INSUFFICIENT_RESOURCES);
        HOST_CHECK(!Switches && Gop[0] == 10 && !Mapping.Scanout.Pending);
        HostPoolFailAfter = -1;
    }
    HOST_CHECK(SoftGpuDdiPresentDisplayOnly(&Display, &Args) == STATUS_SUCCESS);
    HOST_CHECK(Switches == 1 && Base[0x1240 / 4] == (Initial ^ 0x800));
    HOST_CHECK(Back[0] == 20 && Back[1] == 11 && Gop[0] == 10);
    HOST_CHECK(Base[(Index ? 0x1260 : 0x1580) / 4] == Grant);
    HOST_CHECK(Base[(Index ? 0x15a0 : 0x15c0) / 4] == (Index ? 0x48 : 0x10000));
    Args.NumDirtyRects = 0;
    Args.NumMoves = 1;
    Args.pMoves = &Move;
    Move.DestRect = Rect;
    Move.DestRect.left++;
    Move.DestRect.right++;
    Desktop[0] = 99;
    HOST_CHECK(SoftGpuDdiPresentDisplayOnly(&Display, &Args) == STATUS_SUCCESS);
    HOST_CHECK(Switches == 2 && Base[0x1240 / 4] == Initial);
    HOST_CHECK(Gop[0] == 20 && Gop[1] == 21 && Back[1] == 11);
    Move.DestRect.right = 0;
    HOST_CHECK(SoftGpuDdiPresentDisplayOnly(&Display, &Args) == STATUS_SUCCESS && Switches == 2);
    Display.PlatformSystemDisplay = TRUE;
    HOST_CHECK(SoftGpuSystemDisplayScanout(&Display) == (PUCHAR)Gop);
    Move.DestRect = Rect;
    Display.ScanoutRotation = D3DKMDT_VPPR_ROTATE180;
    HOST_CHECK(SoftGpuDdiPresentDisplayOnly(&Display, &Args) == STATUS_SUCCESS && Switches == 3);
    HOST_CHECK(Back[RTL_NUMBER_OF(Back) - 1] == 99 && Back[1] == 21);
    Display.ScanoutRotation = D3DKMDT_VPPR_IDENTITY;
    HOST_CHECK(SoftGpuSystemDisplayScanout(&Display) == (PUCHAR)Back);
    HOST_CHECK(SoftGpuScanoutSetBlank(&Display, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Display.BlankedScanout == Gop && Switches == 4 && !Gop[1] && Base[0x1240 / 4] == Initial);
    HOST_CHECK(SoftGpuDdiPresentDisplayOnly(&Display, &Args) == STATUS_SUCCESS && Switches == 4);
    HOST_CHECK(SoftGpuScanoutSetBlank(&Display, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Gop[0] == 99 && Gop[1] == 21 && Gop[RTL_NUMBER_OF(Gop) - 1] == 99);
    HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && Acquired == Released && Maps == Unmaps);
    HOST_CHECK(!Base[(Index ? 0x1260 : 0x1580) / 4] && !Base[(Index ? 0x15a0 : 0x15c0) / 4]);
}

static VOID
CheckLease(VOID)
{
    ULONG Test;

    for (Test = 0; Test < 12; Test++)
    {
        ULONG Before = Maps;
        SetPost(0);
        Registers[0x1300 / 4] = Registers[0x1b80 / 4] = 0;
        Grant = 0x1000000;
        GrantBytes = sizeof(Gop);
        ShortResult = ChangePost = RejectMap = FALSE;
        Reservations = 0;
        switch (Test)
        {
            case 0: Grant = 0; break;
            case 1: Grant = sizeof(Gop) - 256; break;
            case 2: Grant = Offset - 256; break;
            case 3: Grant = Offset + LG110_CURSOR_SLOT_BYTES; break;
            case 4: Grant = 0xff00000; break;
            case 5: Grant++; break;
            case 6: GrantBytes--; break;
            case 7: ShortResult = TRUE; break;
            case 8: RejectMap = TRUE; break;
            case 9: ChangePost = TRUE; break;
            case 10: Registers[0x1300 / 4] = 0xe; break;
            case 11: Registers[0x1b80 / 4] = 0x80000000; break;
        }
        HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_SUCCESS);
        HOST_CHECK(!Display.PlatformBeginFrame && !Mapping.Scanout.Acquired && Display.PlatformHardwarePointer);
        HOST_CHECK(Reservations == (Test < 10) && Maps == Unmaps && Maps == Before + ChangePost);
        HOST_CHECK(Registers[0x1300 / 4] == ((Test == 9 || Test == 10) ? 0xe : 0));
        HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && Acquired == Released);
    }
}

static VOID
CheckRollback(VOID)
{
    SOFTGPU_ALLOC Allocation = {0};
    DXGKARG_SETVIDPNSOURCEADDRESS Address = {0};
    ULONG Test;

    Display.FrameBufferPhys.QuadPart = 0x200000;
    Address.PrimaryAddress = Display.FrameBufferPhys;
    Address.hAllocation = &Allocation;
    Allocation.Magic = SOFTGPU_ALLOC_MAGIC;
    Allocation.Size = sizeof(Desktop);
    for (Test = 0; Test < 5; Test++)
    {
        ULONG Previous = Display.ScanoutPresentedGeneration;
        SetPost(0);
        Registers[0x1300 / 4] = Registers[0x1b80 / 4] = 0;
        Switches = 0;
        HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_SUCCESS && Mapping.Scanout.Acquired);
        Gop[1] = 17;
        Desktop[1] = 28;
        if (Test == 0)
        {
            DropSlot = 0x15c0;
            HOST_CHECK(SoftGpuDdiSetVidPnSourceAddress(&Display, &Address) == STATUS_DEVICE_DATA_ERROR);
            HOST_CHECK(!Switches && Display.ScanoutPresentedGeneration == Previous && Gop[1] == 17);
            DropSlot = 0;
            HOST_CHECK(SoftGpuDdiSetVidPnSourceAddress(&Display, &Address) == STATUS_SUCCESS);
            HOST_CHECK(!Switches && !Registers[0x1580 / 4] && Gop[1] == 28);
        }
        else if (Test <= 2)
        {
            ULONGLONG Start = HostGetInterruptTime();
            Stall = Test == 1;
            DropSwitch = Test == 2;
            HOST_CHECK(SoftGpuDdiSetVidPnSourceAddress(&Display, &Address) == STATUS_IO_TIMEOUT);
            HOST_CHECK(HostGetInterruptTime() - Start >= 3 * SOFTGPU_VSYNC_PERIOD_100NS);
            HOST_CHECK(Display.ScanoutPresentedGeneration == Previous && Mapping.Scanout.Pending && Switches == 1);
            Desktop[1] = 29;
            Registers[0x1a00 / 4]++;
            HOST_CHECK(SoftGpuDdiSetVidPnSourceAddress(&Display, &Address) == STATUS_IO_TIMEOUT);
            HOST_CHECK(Gop[1] == 17 && Back[1] == 28 && Switches == 1);
            HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_IO_TIMEOUT && Acquired == Released + 1 && Maps == Unmaps + 1);
            Stall = DropSwitch = FALSE;
            Registers[0x1240 / 4] = 0x100904;
            HOST_CHECK(SoftGpuDdiSetVidPnSourceAddress(&Display, &Address) == STATUS_SUCCESS);
            HOST_CHECK(Gop[1] == 29 && Back[1] == 28 && Switches == 2 && !Mapping.Scanout.Pending);
        }
        else
        {
            HOST_CHECK(SoftGpuDdiSetVidPnSourceAddress(&Display, &Address) == STATUS_SUCCESS);
            HOST_CHECK(Display.ScanoutPresentedGeneration == Display.ScanoutGeneration && Switches == 1);
            HOST_CHECK(Gop[1] == 17 && Back[1] == 28);
            Registers[0x1300 / 4] = 0xe;
            HOST_CHECK(!NT_SUCCESS(LsdcStopPlanes(&Display)) && Acquired == Released + 1 && Switches == 1);
            HOST_CHECK(Registers[0x1300 / 4] == 0xe && Gop[1] == 17);
            Registers[0x1300 / 4] = 0;
            if (Test == 3)
            {
                DropSlot = 0x1580;
                HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_DEVICE_DATA_ERROR && Switches == 2);
                HOST_CHECK(Acquired == Released + 1 && Maps == Unmaps + 1 && Gop[1] == 28);
                DropSlot = 0;
            }
            else
            {
                Stall = TRUE;
                HOST_CHECK(SoftGpuScanoutStop(&Display) == STATUS_IO_TIMEOUT && Switches == 2);
                HOST_CHECK(Display.Scanout == Gop && !GopUnmaps && Maps == Unmaps + 1 && Mapping.Scanout.Pending);
                Stall = FALSE;
                Registers[0x1240 / 4] = 0x100104;
                HOST_CHECK(SoftGpuScanoutStop(&Display) == STATUS_SUCCESS && Switches == 2);
                HOST_CHECK(!Display.Scanout && GopUnmaps == 1 && Maps == Unmaps && Gop[1] == 28);
            }
        }
        HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && Acquired == Released && Maps == Unmaps);
        HOST_CHECK(!Display.PlatformBeginFrame && !Registers[0x1580 / 4] && !Registers[0x15c0 / 4]);
        HOST_CHECK(Registers[0x1240 / 4] == 0x100104);
    }
}

static VOID
CheckQueuedStop(DXGKARG_SETPOINTERSHAPE *Shape)
{
    PLSDC_MAPPING Dc = ExAllocatePoolZero(NonPagedPool, sizeof(*Dc), SOFTGPU_POOL_TAG);

    SetPost(0);
    Dc->Base = (PUCHAR)Registers;
    Display.PlatformServicesContext = Dc;
    Display.Scanout = Gop;
    Display.ScanoutSize = sizeof(Gop);
    Display.ScanoutPitch = 7680;
    Display.ScanoutPhys.QuadPart = 0xe4800000000ull;
    Display.ScanoutVisible = Display.TimingActive = TRUE;
    Display.FrameBuffer = NULL;
    Display.ScanoutRundownCompleted = FALSE;
    ExReInitializeRundownProtection(&Display.ScanoutRundown);
    InitializeListHead(&Display.ApertureRanges);
    OpenStatus = STATUS_NO_SUCH_DEVICE;
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_NOT_SUPPORTED);
    OpenStatus = STATUS_SUCCESS;
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, Shape) == STATUS_SUCCESS && HostQueuedWorkItems() == 1);
    HOST_CHECK(SoftGpuDdiStopDevice(&Display) == STATUS_SUCCESS);
    HOST_CHECK(!HostQueuedWorkItems() && !Display.PlatformServicesContext && !Display.PlatformAcquirePointer);
    HOST_CHECK(!Display.Scanout && Display.ScanoutRundownCompleted && GopUnmaps == 2);
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, Shape) == STATUS_DELETE_PENDING);
}

int main(void)
{
    KeInitializeMutex(&Display.PointerMutex, 0);
    KeInitializeMutex(&Display.ScanoutMutex, 0);
    KeInitializeSpinLock(&Display.FenceLock);
    KeInitializeSpinLock(&Display.PointerLock);
    Display.Magic = SOFTGPU_DEVICE_MAGIC;
    Display.Width = 1920;
    Display.Height = 1080;
    Display.ScanoutPitch = 7680;
    Display.ScanoutSize = 8294400;
    Display.ScanoutPhys.QuadPart = 0xe4800000000ull;
    Display.Scanout = Registers;
    Display.ScanoutVisible = Display.TimingActive = TRUE;
    Display.Format = SOFTGPU_DEFAULT_FORMAT;
    KeInitializeSpinLock(&Display.ScanoutLock);
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_NOT_SUPPORTED);
    Mapping.Base = (PUCHAR)Registers;
    Display.PlatformServicesContext = &Mapping;
    Registers[0x1240 / 4] = 0x100104;
    Registers[0x1280 / 4] = 7680;
    Registers[0x1400 / 4] = (2200u << 16) | 1920;
    Registers[0x1480 / 4] = (1125u << 16) | 1080;
    Registers[0x14a0 / 4] = (1u << 30) | (1089u << 16) | 1084;
    Registers[0x15a0 / 4] = 0x10000;
    OpenStatus = STATUS_NO_SUCH_DEVICE;
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_NOT_SUPPORTED);
    HOST_CHECK(!Display.PlatformHardwarePointer && !Mapping.CursorContext);
    HOST_CHECK(Display.PlatformSwitchablePointer && Display.PlatformAcquirePointer);
    HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && !Display.PlatformAcquirePointer);
    OpenStatus = STATUS_SUCCESS;
    Offset = 0x4000;
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_NOT_SUPPORTED);
    HOST_CHECK(!Display.PlatformHardwarePointer && Acquired == Released);
    Offset = 0xfffc000;
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_NOT_SUPPORTED);
    HOST_CHECK(!Display.PlatformHardwarePointer && Acquired == Released);
    Offset = 0xfef8000;
    Registers[0x1260 / 4] = 0x8000;
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_NOT_SUPPORTED);
    HOST_CHECK(!Display.PlatformHardwarePointer && Acquired == Released);
    Registers[0x1260 / 4] = 0;
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_SUCCESS);
    HOST_CHECK(Display.PlatformHardwarePointer && Mapping.CursorContext && Acquired == Released + 1);
    Display.PointerVisible = Display.PointerShapeValid = TRUE;
    Display.PointerWidth = Display.PointerHeight = Display.PointerShapeGeneration = 1;
    Display.PointerPixels[0] = 0xff112233;
    HOST_CHECK(SoftGpuPlatformUpdatePointer(&Display) == STATUS_SUCCESS && Uploads == 1);
    HOST_CHECK(Registers[0x1530 / 4] == Offset && Registers[0x15e0 / 4] == 0x10000);
    Display.PointerX = 321;
    HOST_CHECK(SoftGpuPlatformUpdatePointer(&Display) == STATUS_SUCCESS && Uploads == 1);
    HOST_CHECK(Registers[0x1540 / 4] == 321);
    Display.BlankedScanout = Registers;
    LsdcRefreshVisibility(&Display);
    HOST_CHECK(!(Registers[0x1520 / 4] & 3));
    Display.BlankedScanout = NULL;
    LsdcRefreshVisibility(&Display);
    HOST_CHECK((Registers[0x1520 / 4] & 3) == 2 && Uploads == 1);
    HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS);
    HOST_CHECK(!Display.PlatformHardwarePointer && !Mapping.CursorContext && Acquired == Released);
    HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && Acquired == Released);
    CheckColdStart();
    Display.PhysicalDeviceObject = &Pdo;
    Display.Scanout = Gop;
    Registers[0x15a0 / 4] = 0x48;
    Display.Format = D3DDDIFMT_X8R8G8B8;
    OpenStatus = STATUS_NO_SUCH_DEVICE;
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_NOT_SUPPORTED);
    OpenStatus = STATUS_SUCCESS;
    ExInitializeRundownProtection(&Display.ScanoutRundown);
    DXGKARG_SETPOINTERSHAPE Shape = {0};
    ULONG Pixel = 0xff112233;
    Shape.Flags.Value = 2;
    Shape.Width = Shape.Height = 1;
    Shape.Pitch = sizeof(Pixel);
    Shape.pPixels = &Pixel;
    Late = TRUE;
    HOST_CHECK(SoftGpuDdiSetPowerState(&Display, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, PowerActionNone) == STATUS_SUCCESS);
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    HOST_CHECK(!Display.PlatformHardwarePointer && !Requests && !ConfigWrites && !HostQueuedWorkItems());
    HOST_CHECK(SoftGpuDdiSetPowerState(&Display, DISPLAY_ADAPTER_HW_ID, PowerDeviceD0, PowerActionNone) == STATUS_SUCCESS);
    HostPoolFailAfter = 0;
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    HostPoolFailAfter = -1;
    HOST_CHECK(!HostQueuedWorkItems() && !Display.ScanoutRundown.Count && Display.PointerBackingValid);
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    HOST_CHECK(HostQueuedWorkItems() == 1 && Display.ScanoutRundown.Count == 2);
    HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_DEVICE_BUSY && Display.PlatformAcquirePointer);
    Display.Stopped = TRUE;
    HOST_CHECK(HostRunWorkItems() == 1 && !Display.ScanoutRundown.Count && !Requests);
    ExWaitForRundownProtectionRelease(&Display.ScanoutRundown);
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_DELETE_PENDING);
    ExReInitializeRundownProtection(&Display.ScanoutRundown);
    Display.Stopped = FALSE;
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    HOST_CHECK(SoftGpuDdiSetPowerState(&Display, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, PowerActionNone) == STATUS_SUCCESS);
    HOST_CHECK(HostRunWorkItems() == 1 && !Display.ScanoutRundown.Count && !Requests);
    HOST_CHECK(SoftGpuDdiSetPowerState(&Display, DISPLAY_ADAPTER_HW_ID, PowerDeviceD0, PowerActionNone) == STATUS_SUCCESS);
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    HOST_CHECK(SoftGpuScanoutSetBlank(&Display, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(HostRunWorkItems() == 1 && !Requests && !Display.ScanoutRundown.Count);
    HOST_CHECK(SoftGpuScanoutSetBlank(&Display, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    HOST_CHECK(HostQueuedWorkItems() == 1 && !Requests && !Display.PlatformHardwarePointer);
    DuringUpload = UploadFail;
    HOST_CHECK(HostRunWorkItems() == 1 && !Display.ScanoutRundown.Count);
    HOST_CHECK(!Display.PlatformHardwarePointer && Display.PointerBackingValid && Gop[321] == Pixel);
    HOST_CHECK(!Mapping.CursorContext && !Mapping.Pairing && Acquired == Released);
    HOST_CHECK(Requests == 1 && ConfigWrites == 2);
    HOST_CHECK(EngineStarted && !Bindings && !Recovery.Context);
    DuringUpload = UploadMove;
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    HOST_CHECK(HostRunWorkItems() == 1 && Display.PlatformHardwarePointer && !Display.PointerBackingValid);
    HOST_CHECK(Bindings == 1 && Recovery.Context == Mapping.CursorContext && Recovery.Rundown);
    HOST_CHECK(Registers[0x1540 / 4] == ((27u << 16) | 214) && !Gop[321] && !Gop[27 * 1920 + 214]);
    HOST_CHECK(Requests == 1 && ConfigWrites == 2);
    HOST_CHECK(ExAcquireRundownProtection(Recovery.Rundown));
    HOST_CHECK(Recovery.Blank(Recovery.Context) == STATUS_SUCCESS && ConfigWrites == 3);
    HOST_CHECK(Mapping.Busy && Mapping.Pairing && Display.ScanoutRundown.Count);
    HOST_CHECK(Recovery.Restore(Recovery.Context) == STATUS_SUCCESS && ConfigWrites == 4);
    ExReleaseRundownProtection(Recovery.Rundown);
    HOST_CHECK(!Mapping.Busy && !Mapping.Pairing && !Display.ScanoutRundown.Count);
    HOST_CHECK(KeReadStateMutex(&Display.PointerMutex) && KeReadStateMutex(&Display.ScanoutMutex));
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS && Requests == 1);
    Display.FrameBuffer = Registers;
    DXGKARG_SETVIDPNSOURCEVISIBILITY Visibility = {0};
    HOST_CHECK(SoftGpuDdiSetVidPnSourceVisibility(&Display, &Visibility) == STATUS_SUCCESS);
    HOST_CHECK(!Display.CurrentPrimaryValid && !(Registers[0x1520 / 4] & 3));
    Visibility.Visible = TRUE;
    HOST_CHECK(SoftGpuDdiSetVidPnSourceVisibility(&Display, &Visibility) == STATUS_SUCCESS);
    HOST_CHECK((Registers[0x1520 / 4] & 3) == 2);
    HOST_CHECK(SoftGpuPlatformUpdatePointer(&Display) == STATUS_SUCCESS && Registers[0x15e0 / 4] == 0x48);
    HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && Acquired == Released);
    DXGKARG_SETPOINTERPOSITION Position = {0};
    HOST_CHECK(SoftGpuDdiSetPointerPosition(&Display, &Position) == STATUS_SUCCESS);
    SetPost(0);
    Registers[0x1250 / 4] = 0x100104;
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_NOT_SUPPORTED);
    HOST_CHECK(!Display.PlatformSwitchablePointer && !Display.PlatformAcquirePointer);
    Registers[0x1250 / 4] = 0;
    Registers[0x1240 / 4] |= LSDC_CONFIG_SWITCH;
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_NOT_SUPPORTED);
    HOST_CHECK(Display.PlatformSwitchablePointer && Display.PlatformAcquirePointer);
    HOST_CHECK(!Display.PlatformHardwarePointer && Acquired == Released);
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS && !Display.PlatformHardwarePointer);
    HOST_CHECK(HostRunWorkItems() == 1 && !Requests);
    Registers[0x1240 / 4] &= ~LSDC_CONFIG_SWITCH;
    Position.Flags.Visible = TRUE;
    Position.X = 137;
    HOST_CHECK(SoftGpuDdiSetPointerPosition(&Display, &Position) == STATUS_SUCCESS);
    HOST_CHECK(!Display.PlatformHardwarePointer && HostQueuedWorkItems() == 1);
    DuringUpload = UploadShape;
    HOST_CHECK(HostRunWorkItems() == 2 && !Display.ScanoutRundown.Count && Display.PointerPixels[0] == 0xff776655);
    HOST_CHECK(Display.PlatformHardwarePointer && Acquired == Released + 1);
    HOST_CHECK((Registers[0x1520 / 4] & 3) == 2 && Registers[0x1540 / 4] == 137);
    HOST_CHECK(Requests == 1 && ConfigWrites == 2);
    HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && Acquired == Released);
    SetPost(0);
    Display.Scanout = Gop;
    Registers[0x1300 / 4] = Registers[0x1b80 / 4] = 0;
    OpenStatus = STATUS_DEVICE_BUSY;
    HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_NOT_SUPPORTED);
    OpenStatus = STATUS_SUCCESS;
    Display.VsyncInterrupt = (PKINTERRUPT)&Mapping;
    Display.PlatformVsync = LsdcControlVsync;
    HOST_CHECK(LsdcCapturePost(&Display, 0, LSDC_VRAM_ROUTE, &Mapping.InterruptPost));
    Display.DxgkInterface.DxgkCbNotifyInterrupt = (PVOID)1;
    Display.DxgkInterface.DxgkCbQueueDpc = (PVOID)1;
    Display.VsyncEnabled = TRUE;
    Mapping.Armed = TRUE;
    Mapping.VBlankBit = LSDC_VSYNC0;
    Registers[LSDC_INTERRUPT / 4] = LSDC_VSYNC0 << 16;
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    HOST_CHECK(Mapping.Armed && !Mapping.Pairing && !Requests);
    DropSlot = LSDC_INTERRUPT;
    HOST_CHECK(HostRunWorkItems() == 1 && !Mapping.Pairing && !Requests && Acquired == Released);
    DropSlot = 0;
    HOST_CHECK(Display.PlatformVsync(&Display, SoftGpuVsyncArm));
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    DuringUpload = UploadFail;
    HOST_CHECK(HostRunWorkItems() == 1 && Mapping.Armed && !Mapping.Pairing && Mapping.VBlankBit == LSDC_VSYNC0);
    HOST_CHECK(!Mapping.Scanout.Acquired && Maps == Unmaps && Acquired == Released);
    DuringUpload = UploadRevoke;
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    HOST_CHECK(HostRunWorkItems() == 1 && Mapping.Armed && !Mapping.Pairing && !Mapping.InterruptBack);
    HOST_CHECK(!Mapping.Scanout.Acquired && Maps == Unmaps && Acquired == Released && Display.PointerBackingValid);
    HOST_CHECK(!Display.PlatformHardwarePointer && !Display.PlatformBeginFrame && !Display.PlatformRestoreFrame);
    DuringUpload = UploadStop;
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    HOST_CHECK(HostRunWorkItems() == 1 && !Display.ScanoutRundown.Count && !Mapping.Pairing);
    HOST_CHECK(!Mapping.Armed && !Mapping.VBlankBit && !Mapping.CursorContext && Acquired == Released);
    HOST_CHECK(!Display.PlatformHardwarePointer && Display.PointerBackingValid && Maps == Unmaps);
    Display.Stopped = FALSE;
    HOST_CHECK(Display.PlatformVsync(&Display, SoftGpuVsyncArm));
    DuringUpload = UploadHide;
    HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
    HOST_CHECK(HostRunWorkItems() == 1 && Display.PlatformHardwarePointer && !Display.PointerVisible);
    HOST_CHECK(!(Registers[0x1520 / 4] & 3) && !Display.PointerBackingValid && !Display.ScanoutRundown.Count);
    HOST_CHECK(Requests == 1 && ConfigWrites == 2 && Mapping.Scanout.Acquired);
    HOST_CHECK(Mapping.InterruptBack == LSDC_VRAM_ROUTE + Grant && Mapping.VBlankBit == LSDC_VSYNC0);
    HOST_CHECK(Mapping.Armed && !Mapping.Pairing && Display.PlatformVsync(&Display, SoftGpuVsyncDisarm));
    Display.PlatformVsync = NULL;
    Display.VsyncInterrupt = NULL;
    HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && Acquired == Released && Maps == Unmaps);
    for (ULONG Attempt = 0; Attempt < 2; ++Attempt)
    {
        SetPost(0);
        OpenStatus = STATUS_NO_SUCH_DEVICE;
        HOST_CHECK(SoftGpuPlatformStartScanout(&Display) == STATUS_NOT_SUPPORTED);
        OpenStatus = STATUS_SUCCESS;
        Mapping.HasInterrupt = TRUE;
        StopOnConnect = Attempt != 0;
        HOST_CHECK(SoftGpuDdiSetPointerShape(&Display, &Shape) == STATUS_SUCCESS);
        HOST_CHECK(HostRunWorkItems() == 1 && Connects == Attempt + 1 && !Mapping.Pairing);
        HOST_CHECK(!!Display.VsyncInterrupt == !StopOnConnect && Mapping.Armed == !StopOnConnect);
        HOST_CHECK(!!Display.PlatformVsync == !StopOnConnect && !Display.ScanoutRundown.Count);
        HOST_CHECK(LsdcDisconnectVBlank(&Display) == STATUS_SUCCESS && Disconnects == Connects);
        HOST_CHECK(LsdcStopPlanes(&Display) == STATUS_SUCCESS && Acquired == Released);
        Display.Stopped = FALSE;
        Mapping.HasInterrupt = FALSE;
    }
    Display.VsyncEnabled = FALSE;
    Display.DxgkInterface.DxgkCbNotifyInterrupt = NULL;
    Display.DxgkInterface.DxgkCbQueueDpc = NULL;
    Late = FALSE;
    CheckDesktop(0);
    CheckDesktop(1);
    CheckLease();
    CheckRollback();
    CheckQueuedStop(&Shape);
    HOST_CHECK(!HostObjectReferences && HostPoolAllocations == HostPoolFrees);
    return HOST_CHECK_DONE();
}
