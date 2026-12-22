/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     BasicDisplay LS7A2000 shared interrupt and software VSync handoff
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "sdk/lib/drivers/softgpu/softgpu.c"
#include "sdk/lib/drivers/softgpu/dma.c"
#include <hostrt.h>

static SOFTGPU_DEVICE Display;
static ULONG Registers[0x1c00 / 4];
static PULONG const Irq = Registers + 0x1570 / 4;
static PKSERVICE_ROUTINE Handler;
static PVOID Context;
static ULONG Connects, Disconnects, Writes, Notifications, Queues, Dpcs, Reads, Completions;
static BOOLEAN FailConnect, Drop, Unmapped, Flipping, Latch;
static ULONG Gop[1920 * 1080], Back[1920 * 1080];
static ULONG Config[3];
static UCHAR Resources[sizeof(CM_RESOURCE_LIST) + 2 * sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR)];

static BOOLEAN Fire(VOID);

static ULONG
ReadDc(PULONG Address)
{
    HOST_CHECK(!Unmapped);
    Reads++;
    if (Latch && Address == Registers + 0x1240 / 4)
    {
        ULONG Value = *Address;
        Latch = FALSE;
        *Address = (Value ^ 0x800) & ~0x80u;
        return Value;
    }
    return *Address;
}

static VOID
WriteDc(PULONG Address, ULONG Value)
{
    if (Flipping && Address != Irq)
    {
        HOST_CHECK(!Unmapped && HostIrql == PASSIVE_LEVEL);
        *Address = Value;
        if (Address == Registers + 0x1240 / 4)
        {
            HOST_CHECK(Value & 0x80);
            if (*Irq & 0x40000)
            {
                *Irq |= 4;
                Latch = (Value & 0x800) != 0;
                HOST_CHECK(Fire() && *Irq == 0x40000 && !Latch);
            }
            *Address = (Value ^ 0x800) & ~0x80u;
        }
        return;
    }
    HOST_CHECK(!Unmapped && Address == Irq && HostIrql > DISPATCH_LEVEL);
    Writes++;
    if (!Drop)
        *Address = (Value & 0xffff0000) | (*Address & ~Value & 0xffff);
}

#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#define READ_REGISTER_ULONG ReadDc
#define WRITE_REGISTER_ULONG WriteDc
#include "drivers/directx/lsdc/timing.c"
#include "drivers/directx/lsdc/scanout.c"
#include "drivers/directx/softgpu/platform_root.c"

BOOLEAN LsdcCursorsDisabled(PUCHAR Base) { return TRUE; }

NTSTATUS
LsdcRequestScanout(PLSDC_STORAGE Storage, PDEVICE_OBJECT Pdo, SIZE_T Bytes, LG110_SCANOUT_LEASE *Lease)
{
    Lease->Offset = 0x1000000;
    Lease->Bytes = Bytes;
    return STATUS_SUCCESS;
}

NTSTATUS LsdcStartPlanes(PSOFTGPU_DEVICE Device)
{
    static LSDC_STORAGE Storage;

    if (!Flipping)
        return STATUS_NOT_SUPPORTED;
    Storage.Lease.Offset = 0xfe00000;
    Storage.Lease.VramBytes = 0x10000000;
    Device->PlatformHardwarePointer = TRUE;
    LsdcStartDesktop(Device, &Storage, 0, LSDC_VRAM_ROUTE);
    return STATUS_SUCCESS;
}
NTSTATUS LsdcStopPlanes(PSOFTGPU_DEVICE Device) { return STATUS_SUCCESS; }
NTSTATUS SoftGpuScanoutSetBlank(PSOFTGPU_DEVICE Device, BOOLEAN Blank) { return STATUS_SUCCESS; }

BOOLEAN NTAPI
ExSetTimer(PEX_TIMER Timer, LONGLONG Due, LONGLONG Period, PEXT_SET_PARAMETERS Params)
{
    HOST_CHECK(Timer == Display.VsyncTimer && Due < 0 && Period == 166667);
    return FALSE;
}

BOOLEAN NTAPI
ExCancelTimer(PEX_TIMER Timer, PEXT_CANCEL_PARAMETERS Params)
{
    HOST_CHECK(Timer == Display.VsyncTimer);
    return TRUE;
}

BOOLEAN NTAPI
ExDeleteTimer(PEX_TIMER Timer, BOOLEAN Cancel, BOOLEAN Wait, PEXT_DELETE_PARAMETERS Params)
{
    HOST_CHECK(Display.Stopped && Timer == Display.VsyncTimer && Cancel && Wait);
    HOST_CHECK(!Fire() && !*Irq);
    return TRUE;
}

NTSTATUS
SoftGpuScanoutStop(PSOFTGPU_DEVICE Device)
{
    HOST_CHECK(!Device->VsyncTimer && !*Irq && !Unmapped);
    if (Device->PlatformRestoreFrame)
    {
        NTSTATUS Status = Device->PlatformRestoreFrame(Device, TRUE);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    Device->Scanout = NULL;
    Device->ScanoutPhys.QuadPart = 0;
    return STATUS_SUCCESS;
}

VOID NTAPI
MmFreeContiguousMemorySpecifyCache(PVOID Base, SIZE_T Size, MEMORY_CACHING_TYPE Cache)
{
    __builtin_trap();
}

static NTSTATUS APIENTRY
ReadConfig(HANDLE Handle, ULONG Space, PVOID Buffer, ULONG Offset, ULONG Length, PULONG Read)
{
    HOST_CHECK(Offset == 0 && Length == sizeof(Config));
    RtlCopyMemory(Buffer, Config, Length);
    *Read = Length;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
GetInfo(HANDLE Handle, PDXGK_DEVICE_INFO Info)
{
    Info->TranslatedResourceList = (PCM_RESOURCE_LIST)Resources;
    return STATUS_SUCCESS;
}

PVOID NTAPI
MmMapIoSpace(PHYSICAL_ADDRESS Address, SIZE_T Length, MEMORY_CACHING_TYPE Cache)
{
    if (Flipping && Length == sizeof(Back))
        return Back;
    Unmapped = FALSE;
    return Registers;
}

VOID NTAPI
MmUnmapIoSpace(PVOID Address, SIZE_T Length)
{
    if (Address == Back)
    {
        HOST_CHECK(Handler && !*Irq && !Display.PlatformRestoreFrame);
        return;
    }
    HOST_CHECK(!Handler && Address == Registers);
    Unmapped = TRUE;
}

static BOOLEAN
Fire(VOID)
{
    BOOLEAN Result;
    KIRQL Old = KeAcquireInterruptSpinLock((PKINTERRUPT)&Display);
    Result = Handler((PKINTERRUPT)&Display, Context);
    KeReleaseInterruptSpinLock((PKINTERRUPT)&Display, Old);
    return Result;
}

NTSTATUS NTAPI
IoConnectInterrupt(PKINTERRUPT *Object, PKSERVICE_ROUTINE Routine, PVOID Argument, PKSPIN_LOCK Lock,
                   ULONG Vector, KIRQL Level, KIRQL Sync, KINTERRUPT_MODE Mode, BOOLEAN Shared,
                   KAFFINITY Affinity, BOOLEAN Float)
{
    HOST_CHECK(HostIrql == PASSIVE_LEVEL && !Handler && Vector == 81 && Level == 5 && Sync == Level);
    HOST_CHECK(Mode == LevelSensitive && Shared && Affinity == 3 && !Float);
    Connects++;
    if (FailConnect)
        return STATUS_CONFLICTING_ADDRESSES;
    Handler = Routine;
    Context = Argument;
    *Object = (PKINTERRUPT)&Display;
    HOST_CHECK(!Fire());
    return STATUS_SUCCESS;
}

VOID NTAPI
IoDisconnectInterrupt(PKINTERRUPT Object)
{
    HOST_CHECK(Object == (PKINTERRUPT)&Display && HostIrql == PASSIVE_LEVEL);
    HOST_CHECK(!Fire());
    Handler = NULL;
    Disconnects++;
}

static VOID APIENTRY
Notify(HANDLE Handle, IN_CONST_PDXGKARGCB_NOTIFY_INTERRUPT_DATA Data)
{
    HOST_CHECK(!Handler || HostIrql > DISPATCH_LEVEL);
    if (Data->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED)
    {
        HOST_CHECK(Data->DmaCompleted.SubmissionFenceId == 17);
        Completions++;
        return;
    }
    HOST_CHECK(Handle == &Display && Data->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC);
    HOST_CHECK(!Data->CrtcVsync.VidPnTargetId && Data->CrtcVsync.PhysicalAddress.QuadPart == 0x12345000);
    HOST_CHECK(HostIrql >= DISPATCH_LEVEL);
    Notifications++;
}

static BOOLEAN APIENTRY
Queue(HANDLE Handle)
{
    Queues++;
    HOST_CHECK(Handle == &Display && Notifications == Queues);
    return TRUE;
}

static VOID APIENTRY
Dpc(HANDLE Handle)
{
    HOST_CHECK(Handle == &Display && HostIrql == DISPATCH_LEVEL);
    Dpcs++;
}

static VOID
Tick(ULONGLONG Delta)
{
    HostSetInterruptTime(HostGetInterruptTime() + Delta);
    HostIrql = DISPATCH_LEVEL;
    SoftGpuVsyncTimerCallback(Display.VsyncTimer, &Display);
    HostIrql = PASSIVE_LEVEL;
}

static NTSTATUS
Control(DXGK_CRTC_VSYNC_STATE State)
{
    DXGKARG_CONTROLINTERRUPT3 Args = {0};
    Args.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
    Args.VidPnSourceId = D3DDDI_ID_ALL;
    Args.CrtcVsyncState = State;
    return SoftGpuDdiControlInterrupt3(&Display, &Args);
}

static PCM_PARTIAL_RESOURCE_DESCRIPTOR
Setup(ULONG Pipe)
{
    PCM_RESOURCE_LIST List = (PCM_RESOURCE_LIST)Resources;
    PCM_PARTIAL_RESOURCE_LIST Partial = &List->List[0].PartialResourceList;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Memory = Partial->PartialDescriptors;
    PULONG Base = Registers + Pipe * 4;

    HOST_CHECK(!Handler);
    RtlZeroMemory(Registers, sizeof(Registers));
    RtlZeroMemory(Resources, sizeof(Resources));
    RtlZeroMemory(&Display, sizeof(Display));
    Writes = Connects = Disconnects = Notifications = Queues = Dpcs = 0;
    Drop = FailConnect = FALSE;
    Config[0] = 0x7a360014;
    Config[1] = 2;
    Config[2] = 0x03000002;
    List->Count = 1;
    Partial->Count = 2;
    Memory->Type = CmResourceTypeMemory;
    Memory->u.Memory.Start.QuadPart = 0xe4811110000ull;
    Memory->u.Memory.Length = 0x10000;
    Memory[1].Type = CmResourceTypeInterrupt;
    Memory[1].ShareDisposition = CmResourceShareShared;
    Memory[1].u.Interrupt.Vector = 81;
    Memory[1].u.Interrupt.Level = 5;
    Memory[1].u.Interrupt.Affinity = 3;
    Display.Magic = SOFTGPU_DEVICE_MAGIC;
    Display.PhysicalDeviceObject = (PDEVICE_OBJECT)&Display;
    Display.Width = 1920;
    Display.Height = 1080;
    Display.Format = D3DDDIFMT_X8R8G8B8;
    Display.ScanoutPitch = 7680;
    Display.ScanoutSize = 8294400;
    Display.Scanout = Registers;
    Display.ScanoutPhys.QuadPart = 0xe4800000000ull;
    Display.FrameBufferPhys.QuadPart = 0x12345000;
    Display.VsyncTimerInitialized = TRUE;
    Display.VsyncTimer = (PEX_TIMER)&Display;
    KeInitializeSpinLock(&Display.FenceLock);
    KeInitializeSpinLock(&Display.ApertureLock);
    InitializeListHead(&Display.ApertureRanges);
    KeInitializeSpinLock(&Display.ShadowPresentInterfaceLock);
    Display.DxgkInterface.DeviceHandle = &Display;
    Display.DxgkInterface.DxgkCbReadDeviceSpace = ReadConfig;
    Display.DxgkInterface.DxgkCbGetDeviceInformation = GetInfo;
    Display.DxgkInterface.DxgkCbNotifyInterrupt = Notify;
    Display.DxgkInterface.DxgkCbQueueDpc = Queue;
    Display.DxgkInterface.DxgkCbNotifyDpc = Dpc;
    Base[0x1240 / 4] = 0x100104;
    Base[0x1280 / 4] = 7680;
    Base[0x15a0 / 4] = Pipe ? 0x48 : 0x10000;
    Base[0x1300 / 4] = 0xe;
    Base[0x1b80 / 4] = 0x80000000;
    Base[0x1400 / 4] = 0x08980780;
    Base[0x1480 / 4] = 0x04650438;
    Base[0x14a0 / 4] = 0x4441043c;
    return Memory + 1;
}

static VOID
Start(VOID)
{
    NTSTATUS Status;
    Display.PlatformServicesContext = SoftGpuOpenFirmwareTiming(&Display.DxgkInterface);
    HOST_CHECK(Display.PlatformServicesContext != NULL);
    Status = SoftGpuPlatformStartScanout(&Display);
    HOST_CHECK(Status == STATUS_SUCCESS || Status == STATUS_NOT_SUPPORTED);
    HOST_CHECK(!Writes);
    HOST_CHECK(Control(DXGK_VSYNC_ENABLE) == STATUS_SUCCESS && Display.VsyncTimerRunning);
}

static VOID
CheckLine(ULONG Pipe)
{
    ULONG Bit = Pipe ? 1 : 4, Mask = Bit << 16;
    ULONG Other = 0x60456045 & ~(Mask | Bit);
    Setup(Pipe);
    *Irq = Other | Bit;
    Start();
    HOST_CHECK(Handler && Connects == 1 && Writes == 1 && *Irq == (Other | Mask));
    if (!Handler)
    {
        SoftGpuPlatformStopScanout(&Display);
        return;
    }
    HOST_CHECK(!Fire() && Writes == 1 && !Notifications);
    *Irq |= Bit;
    HOST_CHECK(Fire() && *Irq == (Other | Mask) && Notifications == 1 && Queues == 1);
    HostIrql = DISPATCH_LEVEL;
    SoftGpuDdiDpcRoutine(&Display);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Dpcs == 1);
    Tick(166667);
    HOST_CHECK(Notifications == 1);
    HOST_CHECK(Control(DXGK_VSYNC_DISABLE_KEEP_PHASE) == STATUS_SUCCESS);
    HOST_CHECK(*Irq == Other && Display.VsyncPhaseEnabled && !Display.VsyncTimerRunning);
    *Irq |= Bit;
    HOST_CHECK(!Fire() && *Irq == (Other | Bit));
    HOST_CHECK(SoftGpuDdiControlInterrupt(&Display, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(*Irq == (Other | Mask));
    Tick(1000000);
    HOST_CHECK(Notifications == 2 && *Irq == Other);
    *Irq |= Bit;
    HOST_CHECK(!Fire());
    Tick(166667);
    HOST_CHECK(Notifications == 3);
    HOST_CHECK(Control(DXGK_VSYNC_DISABLE_NO_PHASE) == STATUS_SUCCESS);
    HOST_CHECK(SoftGpuPlatformStopScanout(&Display) == STATUS_SUCCESS && Disconnects == 1 && Unmapped);
}

static VOID
CheckFallback(VOID)
{
    ULONG Index;
    for (Index = 0; Index < 16; Index++)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Line = Setup(0);
        PCM_RESOURCE_LIST List = (PCM_RESOURCE_LIST)Resources;
        switch (Index)
        {
            case 0: List->List[0].PartialResourceList.Count = 1; break;
            case 1: Line->Flags = CM_RESOURCE_INTERRUPT_MESSAGE; break;
            case 2: Line->Flags = CM_RESOURCE_INTERRUPT_LATCHED; break;
            case 3: Line->u.Interrupt.Vector = 0; break;
            case 4: Line->u.Interrupt.Level = DISPATCH_LEVEL; break;
            case 5: Line->u.Interrupt.Affinity = 0; break;
            case 6: Config[1] |= 0x400; break;
            case 7: Registers[0x1250 / 4] = 0x100104; break;
            case 8: Registers[0x1260 / 4] = 0x800000; break;
            case 9: Registers[0x1240 / 4] |= 0x80; break;
            case 10: Registers[0x14a0 / 4] = 0; break;
            case 11: Display.ScanoutShadowed = TRUE; break;
            case 12: *Irq = 0x40004; break;
            case 13: FailConnect = TRUE; break;
            case 14: Line->u.Interrupt.Level = PROFILE_LEVEL; break;
            case 15:
                List->List[0].PartialResourceList.Count = 3;
                Line[1] = Line[0];
                break;
        }
        Start();
        HOST_CHECK(!Handler && Connects == (ULONG)FailConnect && !Writes);
        Tick(166667);
        HOST_CHECK(Notifications == 1 && Queues == 1);
        HOST_CHECK(Control(DXGK_VSYNC_DISABLE_NO_PHASE) == STATUS_SUCCESS);
        HOST_CHECK(SoftGpuPlatformStopScanout(&Display) == STATUS_SUCCESS && !Disconnects && Unmapped);
    }
}

static VOID
CheckPower(VOID)
{
    ULONG Before;
    DXGKARG_CONTROLINTERRUPT2 Args = {0};
    PSOFTGPU_ENGINE Engine = &Display.Engines[0];
    Setup(0);
    Start();
    Engine->Device = &Display;
    Engine->CompletedFence = 17;
    HostIrql = DISPATCH_LEVEL;
    SoftGpuDpcRoutine(NULL, Engine, NULL, NULL);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Completions == 1 && Dpcs == 1);
    Engine->SubmitRingTail = 1;
    Tick(166667);
    HOST_CHECK(!Notifications && KeRemoveQueueDpc(&Engine->DpcObject));
    Engine->SubmitRingHead = 1;
    HOST_CHECK(SoftGpuDdiSetPowerState(&Display, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, PowerActionNone) == STATUS_SUCCESS);
    HOST_CHECK(!*Irq && Display.VsyncEnabled);
    Before = Reads;
    *Irq = 4;
    HOST_CHECK(!Fire());
    Tick(1000000);
    HOST_CHECK(!Notifications && Reads == Before);
    HOST_CHECK(SoftGpuDdiSetPowerState(&Display, DISPLAY_ADAPTER_HW_ID, PowerDeviceD0, PowerActionNone) == STATUS_SUCCESS);
    HOST_CHECK(*Irq == 0x40000);
    *Irq |= 4;
    HOST_CHECK(Fire() && Notifications == 1);
    Args.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
    Args.CrtcVsyncState = DXGK_VSYNC_DISABLE_NO_PHASE;
    HOST_CHECK(SoftGpuDdiControlInterrupt2(&Display, Args) == STATUS_SUCCESS && !*Irq);
    Tick(1000000);
    HOST_CHECK(Notifications == 1);
    HOST_CHECK(SoftGpuPlatformStopScanout(&Display) == STATUS_SUCCESS && Unmapped);
}

static VOID
CheckFaults(VOID)
{
    ULONG Before;
    Setup(0);
    Drop = TRUE;
    Start();
    HOST_CHECK(Handler && !*Irq && Writes == 1);
    Tick(166667);
    HOST_CHECK(Notifications == 1);
    Drop = FALSE;
    *Irq = 0x40004;
    HOST_CHECK(Control(DXGK_VSYNC_ENABLE) == STATUS_SUCCESS && !Fire() && Writes == 1);
    HOST_CHECK(Control(DXGK_VSYNC_DISABLE_NO_PHASE) == STATUS_SUCCESS && *Irq == 0x40004);
    *Irq = 0;
    HOST_CHECK(Control(DXGK_VSYNC_ENABLE) == STATUS_SUCCESS);
    *Irq = MAXULONG;
    Before = Writes;
    HOST_CHECK(!Fire() && Writes == Before && Notifications == 1);
    *Irq = 0x40004;
    Drop = TRUE;
    HOST_CHECK(!Fire() && Notifications == 1);
    HOST_CHECK(Control(DXGK_VSYNC_DISABLE_NO_PHASE) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(SoftGpuPlatformStopScanout(&Display) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(!Unmapped && Handler && !Disconnects);
    Drop = FALSE;
    HOST_CHECK(SoftGpuPlatformStopScanout(&Display) == STATUS_SUCCESS && !*Irq && Unmapped);
    HOST_CHECK(!Handler && Disconnects == 1);

    Setup(1);
    Start();
    Registers[0x1270 / 4] = 256;
    *Irq |= 1;
    HOST_CHECK(Fire() && !Notifications && !*Irq);
    Tick(166667);
    HOST_CHECK(Notifications == 1);
    HOST_CHECK(Control(DXGK_VSYNC_ENABLE) == STATUS_SUCCESS && !*Irq);
    HOST_CHECK(SoftGpuPlatformStopScanout(&Display) == STATUS_SUCCESS && Unmapped);

    Setup(0);
    Start();
    *Irq = Registers[0x1240 / 4] = Registers[0x1250 / 4] = MAXULONG;
    HOST_CHECK(!Fire() && Writes == 1 && !Notifications);
    HOST_CHECK(SoftGpuPlatformStopScanout(&Display) == STATUS_SUCCESS && Unmapped && Writes == 1);
}

static VOID
CheckStop(VOID)
{
    Setup(0);
    Start();
    *Irq |= 4;
    Drop = TRUE;
    HOST_CHECK(SoftGpuDdiStopDevice(&Display) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(Handler && !Disconnects && !Unmapped && Display.Scanout);
    HOST_CHECK(Control(DXGK_VSYNC_ENABLE) == STATUS_INVALID_DEVICE_STATE);
    Tick(1000000);
    HOST_CHECK(!Notifications);
    Drop = FALSE;
    HOST_CHECK(SoftGpuDdiStopDevice(&Display) == STATUS_SUCCESS);
    HOST_CHECK(!Handler && Unmapped && Disconnects == 1 && !Display.PlatformVsync && !Display.VsyncInterrupt);
    HostIrql = DISPATCH_LEVEL;
    SoftGpuDdiDpcRoutine(&Display);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(!Dpcs && !Notifications);
}

static VOID
CheckFlipPower(VOID)
{
    PVOID Target = NULL;
    RECT Damage = {0, 0, 1, 1};
    PLSDC_MAPPING Dc;

    Setup(0);
    Flipping = TRUE;
    Registers[0x1300 / 4] = Registers[0x1b80 / 4] = 0;
    Display.Scanout = Gop;
    KeInitializeMutex(&Display.ScanoutMutex, 0);
    ExInitializeRundownProtection(&Display.ScanoutRundown);
    Start();
    Dc = Display.PlatformServicesContext;
    HOST_CHECK(Handler && Dc->Armed && Dc->Scanout.Acquired && Display.PlatformBeginFrame);
    HOST_CHECK(LsdcSetVBlankInterrupt(&Display, FALSE) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Display.PlatformBeginFrame(&Display, TRUE, &Target) == STATUS_SUCCESS && Target == Back);
    Back[0] = 0x778899;
    HOST_CHECK(Display.PlatformFlipFrame(&Display, &Damage) == STATUS_SUCCESS && Notifications == 1);
    *Irq |= 4;
    HOST_CHECK(!LsdcAcknowledgeVBlank(&Display) && Fire() && Notifications == 2 && Dc->Armed);
    Registers[0x1300 / 4] = 0xe;
    HOST_CHECK(!NT_SUCCESS(SoftGpuDdiSetPowerState(&Display, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, PowerActionNone)));
    HOST_CHECK(!Display.FrameSuspended && Dc->Armed && Dc->Scanout.FrontIndex == 1);
    Registers[0x1300 / 4] = 0;
    HOST_CHECK(SoftGpuDdiSetPowerState(&Display, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, PowerActionNone) == STATUS_SUCCESS);
    HOST_CHECK(!*Irq && Display.FrameSuspended && !Dc->Armed && Gop[0] == 0x778899 && Notifications == 3);
    HOST_CHECK(!Dc->Scanout.FrontIndex && !Registers[0x1580 / 4] && !Registers[0x15c0 / 4]);
    HOST_CHECK(Display.PlatformBeginFrame(&Display, TRUE, &Target) == STATUS_DEVICE_NOT_READY && !Target);
    HOST_CHECK(SoftGpuDdiSetPowerState(&Display, DISPLAY_ADAPTER_HW_ID, PowerDeviceD0, PowerActionNone) == STATUS_SUCCESS);
    HOST_CHECK(!Display.FrameSuspended && Dc->Armed && *Irq == 0x40000);
    HOST_CHECK(Display.PlatformBeginFrame(&Display, TRUE, &Target) == STATUS_SUCCESS && Target == Back);
    HOST_CHECK(Display.PlatformFlipFrame(&Display, &Damage) == STATUS_SUCCESS && Notifications == 4);
    Registers[0x1580 / 4] ^= 0x100;
    *Irq |= 4;
    HOST_CHECK(Fire() && !Dc->Armed && !*Irq && Notifications == 4);
    HOST_CHECK(SoftGpuDdiStopDevice(&Display) == STATUS_DEVICE_NOT_READY && !Unmapped && Handler);
    Registers[0x1580 / 4] ^= 0x100;
    HOST_CHECK(SoftGpuDdiStopDevice(&Display) == STATUS_SUCCESS && Unmapped && !Handler);
    Flipping = FALSE;
}

int main(void)
{
    CheckLine(0);
    CheckLine(1);
    CheckFallback();
    CheckPower();
    CheckFaults();
    CheckStop();
    CheckFlipPower();
    return HOST_CHECK_DONE();
}
