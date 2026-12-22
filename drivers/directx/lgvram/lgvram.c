/*
 * PROJECT:     LiberNT LG110 VRAM
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Own the LG110 aperture and lease a double-buffered cursor to the display controller
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "owner.h"
#include "child.h"
#include "../lsdc/scanout_lease.h"

C_ASSERT(LG110_CURSOR_SLOT_BYTES == 16384);
C_ASSERT(LG110_CURSOR_BYTES == 32768);

typedef struct _LG_POWER_GATE
{
    PIO_WORKITEM WorkItem;
    volatile LONG Suspended;
    LONG Previous;
    POWER_STATE PreviousPower;
} LG_POWER_GATE;

typedef struct _LG_DEVICE
{
    LG_OWNER Render;
    PLG_CHILD_BUS Child;
    PDEVICE_OBJECT Fdo;
    PDEVICE_OBJECT Lower;
    UNICODE_STRING Interface;
    IO_REMOVE_LOCK RemoveLock;
    PDEVICE_OBJECT Pdo;
    LG110_RANGE Gop;
    LG_POWER_GATE SystemPower;
    LG_POWER_GATE DevicePower;
    ULONG Bars[PCI_TYPE0_ADDRESSES];
    BOOLEAN RenderCapable;
    BOOLEAN PciUnavailable;
    PDEVICE_OBJECT ColdDisplay;
    BOOLEAN InterfaceEnabled;
    BOOLEAN ShutdownRegistered;
    BOOLEAN Started;
    BOOLEAN SurpriseRemoved;
    BOOLEAN RestartBlocked;
    BOOLEAN QueryStop;
    BOOLEAN QueryRemove;
    LG110_RESOURCES Resources;
    PFILE_OBJECT Owner;
    PLG110_CURSOR_GATE CursorGate;
    PULONG Cursor;
} LG_DEVICE;

C_ASSERT(FIELD_OFFSET(LG_DEVICE, Render) == 0);

DRIVER_INITIALIZE DriverEntry;
static DRIVER_ADD_DEVICE LgAddDevice;
static DRIVER_UNLOAD LgUnload;
static DRIVER_DISPATCH LgDispatch;
static IO_WORKITEM_ROUTINE LgPowerWorker;

static NTSTATUS
LgReadConfig(LG_DEVICE *Device, PCI_COMMON_HEADER *Config)
{
    PIO_STACK_LOCATION Stack;
    NTSTATUS Status;
    PIRP Irp = IoAllocateIrp(Device->Lower->StackSize, FALSE);

    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlFillMemory(Config, sizeof(*Config), 0xff);
    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    Stack = IoGetNextIrpStackLocation(Irp);
    Stack->MajorFunction = IRP_MJ_PNP;
    Stack->MinorFunction = IRP_MN_READ_CONFIG;
    Stack->Parameters.ReadWriteConfig.WhichSpace = PCI_WHICHSPACE_CONFIG;
    Stack->Parameters.ReadWriteConfig.Buffer = Config;
    Stack->Parameters.ReadWriteConfig.Offset = 0;
    Stack->Parameters.ReadWriteConfig.Length = sizeof(*Config);
    Status = IoSynchronousCallDriver(Device->Lower, Irp);
    if (Status == STATUS_SUCCESS)
        Status = Irp->IoStatus.Status;
    if (NT_SUCCESS(Status) && (Status != STATUS_SUCCESS || Irp->IoStatus.Information != sizeof(*Config)))
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
    IoFreeIrp(Irp);
    return Status;
}

static BOOLEAN
LgBusMasterDisabled(LG_DEVICE *Device)
{
    PCI_COMMON_HEADER Config;

    return !Device->SurpriseRemoved && LgReadConfig(Device, &Config) == STATUS_SUCCESS &&
           Config.VendorID == 0x14 && Config.DeviceID == 0x7a25 && Config.RevisionID == 1 &&
           PCI_CONFIGURATION_TYPE(&Config) == PCI_DEVICE_TYPE && !(Config.Command & PCI_ENABLE_BUS_MASTER);
}

static NTSTATUS
LgStart(PDEVICE_OBJECT Fdo, PIO_STACK_LOCATION Stack)
{
    LG_DEVICE *Device = Fdo->DeviceExtension;
    LG110_RESOURCES Resources;
    PCI_COMMON_HEADER Config;
    POWER_STATE Power;
    NTSTATUS Status;

    Status = LgReadConfig(Device, &Config);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = Lg110ParseResources(&Config,
                                 Stack->Parameters.StartDevice.AllocatedResources,
                                 Stack->Parameters.StartDevice.AllocatedResourcesTranslated,
                                 &Resources);
    if (!NT_SUCCESS(Status))
        return Status;

    Power.DeviceState = PowerDeviceD0;
    PoSetPowerState(Fdo, DevicePowerState, Power);
    KeWaitForSingleObject(&Device->Render.Mutex, Executive, KernelMode, FALSE, NULL);
    Device->Resources = Resources;
    Device->PciUnavailable = FALSE;
    RtlCopyMemory(Device->Bars, Config.u.type0.BaseAddresses, sizeof(Device->Bars));
    Device->QueryStop = Device->QueryRemove = FALSE;
    InterlockedExchange(&Device->DevicePower.Suspended, FALSE);
    Device->Started = TRUE;
    KeReleaseMutex(&Device->Render.Mutex, FALSE);
    Status = IoSetDeviceInterfaceState(&Device->Interface, TRUE);
    if (NT_SUCCESS(Status))
        Device->InterfaceEnabled = TRUE;
    return Status;
}

static VOID
LgRevokeCursor(LG_DEVICE *Device)
{
    PLG110_CURSOR_GATE Gate = Device->CursorGate;
    KIRQL Irql;

    if (!Gate)
        return;

    KeAcquireSpinLock(&Gate->Lock, &Irql);
    if (Gate->Ready)
    {
        Gate->Ready = FALSE;
        if (Gate->Quiesce)
            Gate->Quiesce(Gate->Context);
    }
    KeReleaseSpinLock(&Gate->Lock, Irql);
}

static VOID
LgClearRecovery(LG_DEVICE *Device)
{
    ++Device->Render.RecoveryGeneration;
    RtlZeroMemory(&Device->Render.Recovery, sizeof(Device->Render.Recovery));
    Device->ColdDisplay = NULL;
}

static VOID
LgReleaseCursor(LG_DEVICE *Device)
{
    if (Device->Owner)
    {
        LgClearRecovery(Device);
        LgRevokeCursor(Device);
        Device->CursorGate = NULL;
        Device->Owner = NULL;
        RtlZeroMemory(&Device->Render.Scanout, sizeof(Device->Render.Scanout));
        MmUnmapIoSpace(Device->Cursor, LG110_CURSOR_BYTES);
        Device->Cursor = NULL;
    }
}

static VOID
LgStop(LG_DEVICE *Device, BOOLEAN Accessible, BOOLEAN Permanent)
{
    LG_ENGINE *Engine = &Device->Render.Engine;

    KeWaitForSingleObject(&Device->Render.Mutex, Executive, KernelMode, FALSE, NULL);
    Device->Render.Available = FALSE;
    Device->RenderCapable = FALSE;
    ++Device->Render.RecoveryGeneration;
    LgWithdrawChild(&Device->Child, Permanent);
    LgQuiesceEngine(Engine, Accessible && Device->Started && !Device->PciUnavailable && !Device->DevicePower.Suspended);
    Device->Started = FALSE;
    LgReleaseCursor(Device);
    if (Engine->Vram)
    {
        MmUnmapIoSpace((PVOID)Engine->Vram, LG_LOCAL_BYTES);
        Engine->Vram = NULL;
    }
    if (Engine->Io.Context)
    {
        MmUnmapIoSpace(Engine->Io.Context, (SIZE_T)Engine->Io.Mapping.Length);
        Engine->Io.Context = NULL;
    }
    RtlZeroMemory(&Device->Resources, sizeof(Device->Resources));
    KeReleaseMutex(&Device->Render.Mutex, FALSE);
    if (Device->InterfaceEnabled && NT_SUCCESS(IoSetDeviceInterfaceState(&Device->Interface, FALSE)))
        Device->InterfaceEnabled = FALSE;
}

static NTSTATUS
LgAcquire(LG_DEVICE *Device, PFILE_OBJECT File, PVOID Buffer)
{
    LG110_CURSOR_REQUEST *Request = Buffer;
    LG110_CURSOR_LEASE *Lease = Buffer;
    LG110_PLACEMENT Placement;
    LG110_RANGE Gop;
    NTSTATUS Status;

    if (Device->Owner)
        return STATUS_DEVICE_BUSY;
    if (Device->Render.Engine.Attempted && Request->GopBytes != Device->Render.Engine.Config.Gop.Length)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (!Request->Gate || Request->GopBase.QuadPart != Device->Resources.Vram.Base.QuadPart ||
        !Request->GopBytes || Request->GopBytes >= Device->Resources.Vram.Length)
        return STATUS_INVALID_PARAMETER;

    Gop.Base = Request->GopBase;
    Gop.Length = Request->GopBytes;
    Status = Lg110FindVram(&Device->Resources, &Gop, NULL, 0,
                           LG110_CURSOR_BYTES, LG110_CURSOR_SLOT_BYTES, &Placement);
    if (!NT_SUCCESS(Status))
        return Status;

    Device->Cursor = MmMapIoSpace(Placement.Cpu.Base, LG110_CURSOR_BYTES, MmNonCached);
    if (!Device->Cursor)
        return STATUS_INSUFFICIENT_RESOURCES;
    Device->Render.Cursor = Placement;
    Device->Gop = Gop;
    Device->CursorGate = Request->Gate;
    Device->Owner = File;
    RtlZeroMemory(Lease, sizeof(*Lease));
    Lease->EngineStarted = Device->RenderCapable || Device->Render.Engine.Online;
    Lease->Offset = Placement.Offset;
    Lease->VramBytes = Device->Resources.Vram.Length;
    return STATUS_SUCCESS;
}

BOOLEAN
LgPaired(PDEVICE_OBJECT Pdo, PDEVICE_OBJECT Display)
{
    ULONG Bus, DcBus, Address, DcAddress;
    return Display && LgPciLocation(Pdo, &Bus, &Address) && !(Address & 0xffff) &&
           LgPciLocation(Display, &DcBus, &DcAddress) && Bus == DcBus && DcAddress == Address + 1;
}

static NTSTATUS
LgReserveScanout(LG_DEVICE *Device, PVOID Buffer)
{
    const LG110_SCANOUT_REQUEST *Request = Buffer;
    LG110_SCANOUT_LEASE *Lease = Buffer;
    LG110_RANGE Reserved[2];
    LG110_PLACEMENT Local;
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (Device->Render.Scanout.Cpu.Length)
        return STATUS_DEVICE_BUSY;
    if (!Request->Bytes || Request->Bytes != Device->Gop.Length || Request->Bytes > MAXULONG ||
        !LgPaired(Device->Pdo, Request->DisplayPdo))
        return STATUS_INVALID_PARAMETER;
    Reserved[0] = Device->Render.Cursor.Cpu;
    if (Device->Render.Engine.Attempted)
        Reserved[1] = Device->Render.Engine.Local.Cpu;
    else
    {
        Status = Lg110FindVram(&Device->Resources, &Device->Gop, Reserved, 1, LG_LOCAL_BYTES, LG_PAGE, &Local);
        if (Status != STATUS_SUCCESS)
            return Status;
        Reserved[1] = Local.Cpu;
    }
    Status = Lg110FindVram(&Device->Resources, &Device->Gop, Reserved, RTL_NUMBER_OF(Reserved),
                           (ULONG)Request->Bytes, LG_PAGE, &Device->Render.Scanout);
    if (Status != STATUS_SUCCESS)
        return Status;
    Lease->Offset = Device->Render.Scanout.Offset;
    Lease->Bytes = Device->Render.Scanout.Cpu.Length;
    return STATUS_SUCCESS;
}

static BOOLEAN
LgSuspended(LG_DEVICE *Device)
{
    return InterlockedCompareExchange(&Device->DevicePower.Suspended, 0, 0) ||
           InterlockedCompareExchange(&Device->SystemPower.Suspended, 0, 0);
}

static NTSTATUS
LgCheckPci(LG_DEVICE *Device, BOOLEAN Dma)
{
    PCI_COMMON_HEADER Config;
    const USHORT Required = PCI_ENABLE_MEMORY_SPACE | (Dma ? PCI_ENABLE_BUS_MASTER : 0);
    NTSTATUS Status = LgReadConfig(Device, &Config);
    if (Status != STATUS_SUCCESS)
        return Status;
    if ((Config.Command & Required) != Required || Config.VendorID != 0x14 || Config.DeviceID != 0x7a25 ||
        Config.RevisionID != 1 || PCI_CONFIGURATION_TYPE(&Config) != PCI_DEVICE_TYPE ||
        !RtlEqualMemory(Device->Bars, Config.u.type0.BaseAddresses, sizeof(Device->Bars)))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL,
                   "lgvram: PCI %04x:%04x rev %02x command %04x, expected original BARs and command mask %04x\n",
                   Config.VendorID, Config.DeviceID, Config.RevisionID, Config.Command, Required);
        return STATUS_DEVICE_NOT_READY;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
LgPublishRender(LG_DEVICE *Device)
{
    LG_OWNER *Owner = &Device->Render;
    LG_ENGINE *Engine = &Owner->Engine;
    NTSTATUS Status;

    if (!Device->RenderCapable)
        return STATUS_SUCCESS;
    if (!Device->Owner || !Owner->Recovery.Context || Owner->Isolated || Owner->ReleasePending ||
        !Engine->Attempted || Engine->Config.GpuPageBytes != LG_PAGE_4K ||
        !(Engine->Online ? Engine->Interrupt && Engine->VmVerified : Engine->Halted) ||
        !RtlEqualMemory(&Engine->Config.Gop, &Device->Gop, sizeof(Device->Gop)) ||
        !RtlEqualMemory(&Engine->Cursor, &Owner->Cursor.Cpu, sizeof(Engine->Cursor)))
        return STATUS_DEVICE_NOT_READY;
    Status = LgPublishChild(&Device->Child, Device->Fdo, Device->Pdo, LgQueryRenderInterface);
    Owner->Available = Status == STATUS_SUCCESS;
    return Status;
}

static NTSTATUS
LgControl(LG_DEVICE *Device, PIRP Irp, PIO_STACK_LOCATION Stack)
{
    PVOID Buffer = Irp->AssociatedIrp.SystemBuffer;
    ULONG Input = Stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG Output = Stack->Parameters.DeviceIoControl.OutputBufferLength;
    LG110_CURSOR_UPLOAD *Upload = Buffer;
    volatile ULONG *Destination;
    KIRQL Irql;
    NTSTATUS Status;
    ULONG Index;

    if (!Buffer)
        return STATUS_INVALID_PARAMETER;
    switch (Stack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_LG110_ACQUIRE_CURSOR:
            if (Input < sizeof(LG110_CURSOR_REQUEST) || Output < sizeof(LG110_CURSOR_LEASE))
                return STATUS_BUFFER_TOO_SMALL;
            Status = LgAcquire(Device, Stack->FileObject, Buffer);
            if (NT_SUCCESS(Status))
                Irp->IoStatus.Information = sizeof(LG110_CURSOR_LEASE);
            return Status;

        case IOCTL_LG110_ACQUIRE_SCANOUT:
            if (Stack->FileObject != Device->Owner)
                return STATUS_ACCESS_DENIED;
            if (Input < sizeof(LG110_SCANOUT_REQUEST) || Output < sizeof(LG110_SCANOUT_LEASE))
                return STATUS_BUFFER_TOO_SMALL;
            if (Input != sizeof(LG110_SCANOUT_REQUEST) || Output != sizeof(LG110_SCANOUT_LEASE))
                return STATUS_INVALID_PARAMETER;
            Status = LgReserveScanout(Device, Buffer);
            if (Status == STATUS_SUCCESS)
                Irp->IoStatus.Information = sizeof(LG110_SCANOUT_LEASE);
            return Status;

        case IOCTL_LG110_BIND_RECOVERY:
        case IOCTL_LG110_START_ENGINE:
        {
            const LG110_ENGINE_REQUEST *Request = Buffer;
            LG_OWNER *Owner = &Device->Render;
            BOOLEAN Bind = Stack->Parameters.DeviceIoControl.IoControlCode == IOCTL_LG110_BIND_RECOVERY;

            if (Stack->FileObject != Device->Owner)
                return STATUS_ACCESS_DENIED;
            if (Input < sizeof(*Request))
                return STATUS_BUFFER_TOO_SMALL;
            if (Output || Input != sizeof(*Request) || !Request->Context || !Request->Blank || !Request->Restore ||
                !Request->DisplayPdo || !!Request->Rundown != Bind)
                return STATUS_INVALID_PARAMETER;
            if (KeGetCurrentIrql() != PASSIVE_LEVEL || Owner->ReleasePending || Owner->Isolated)
                return STATUS_INVALID_DEVICE_STATE;
            if (Bind)
            {
                BOOLEAN Deferred = LgSuspended(Device);

                if (Owner->Recovery.Context || !Owner->Engine.Attempted ||
                    (!Device->RenderCapable && !Owner->Engine.Online))
                    return STATUS_INVALID_DEVICE_STATE;
                if ((Device->ColdDisplay && Request->DisplayPdo != Device->ColdDisplay) ||
                    !LgPaired(Device->Pdo, Request->DisplayPdo))
                    return STATUS_INVALID_PARAMETER;
                if (!Deferred)
                {
                    Status = LgCheckPci(Device, TRUE);
                    if (Status != STATUS_SUCCESS)
                        return Status;
                }
                ++Owner->RecoveryGeneration;
                Owner->Recovery = *Request;
                if (Deferred)
                {
                    Owner->Available = FALSE;
                    return STATUS_SUCCESS;
                }
                Status = LgPublishRender(Device);
                if (Status != STATUS_SUCCESS)
                    LgClearRecovery(Device);
                return Status;
            }
            if (Owner->Recovering || Owner->Engine.Attempted || Owner->Scanout.Cpu.Length || Device->CursorGate->Ready)
                return STATUS_INVALID_DEVICE_STATE;
            Status = LgCheckPci(Device, TRUE);
            if (Status != STATUS_SUCCESS)
                return Status;
            Status = LgStartEngine(&Owner->Engine, Device->Pdo, &Device->Resources,
                                   &Device->Gop, &Owner->Cursor.Cpu, Request);
            if (Status == STATUS_SUCCESS)
            {
                Device->ColdDisplay = Request->DisplayPdo;
                Device->RenderCapable = Owner->Engine.Interrupt && Owner->Engine.VmVerified &&
                                        Owner->Engine.Config.GpuPageBytes == LG_PAGE_4K;
            }
            DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "lgvram: engine %08x CP %03x FW %08x MMU %u GFX %u XDMA %u WRITE %u IH %u IRQ %u fence %u render %u\n",
                     (unsigned)Status, (unsigned)Owner->Engine.Config.Cp.HardwareId,
                     (unsigned)Owner->Engine.Config.Cp.FirmwareVersion, Owner->Engine.Mmu.Phase,
                     Owner->Engine.Graphics.Phase, Owner->Engine.Ring.Phase, Owner->Engine.WriteVerified,
                     (unsigned)Owner->Engine.InterruptWriteIndex, Owner->Engine.Interrupt != NULL,
                     (unsigned)Owner->Engine.Ring.Sequence, Device->RenderCapable);
            return Status;
        }

        case IOCTL_LG110_UPLOAD_CURSOR:
            if (Stack->FileObject != Device->Owner)
                return STATUS_ACCESS_DENIED;
            if (Input < sizeof(*Upload))
                return STATUS_BUFFER_TOO_SMALL;
            if (Output || Upload->Slot > 1)
                return STATUS_INVALID_PARAMETER;
            if (Device->Render.Engine.UploadBlocked)
                return STATUS_DEVICE_NOT_READY;
            Destination = Device->Cursor + Upload->Slot * RTL_NUMBER_OF(Upload->Pixels);
            if (Device->Render.Engine.Online)
            {
                Status = LgUploadCursor(&Device->Render.Engine, &Device->Render.Cursor, Upload->Slot, Upload->Pixels);
                if (Status != STATUS_SUCCESS)
                    return Status;
                if (!Device->Render.Engine.UploadVerified)
                {
                    KeMemoryBarrier();
                    for (Index = 0; Index < RTL_NUMBER_OF(Upload->Pixels); ++Index)
                    {
                        if (Destination[Index] != Upload->Pixels[Index])
                        {
                            LgQuiesceEngine(&Device->Render.Engine, TRUE);
                            return STATUS_DEVICE_DATA_ERROR;
                        }
                    }
                    Device->Render.Engine.UploadVerified = TRUE;
                    DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_INFO_LEVEL,
                               "lgvram: cursor XDMA slot %u fence %u verified 16384 bytes\n",
                               (unsigned)Upload->Slot, (unsigned)Device->Render.Engine.Ring.Sequence);
                }
            }
            else
            {
                for (Index = 0; Index < RTL_NUMBER_OF(Upload->Pixels); ++Index)
                    Destination[Index] = Upload->Pixels[Index];
            }
            KeMemoryBarrier();
            KeAcquireSpinLock(&Device->CursorGate->Lock, &Irql);
            Device->CursorGate->Ready = TRUE;
            KeReleaseSpinLock(&Device->CursorGate->Lock, Irql);
            return STATUS_SUCCESS;

        default:
            return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static NTSTATUS
LgClient(LG_DEVICE *Device, PIRP Irp, PIO_STACK_LOCATION Stack)
{
    PFILE_OBJECT File = Stack->FileObject;
    NTSTATUS Status = STATUS_SUCCESS;

    if (Stack->MajorFunction == IRP_MJ_CLOSE)
        return STATUS_SUCCESS;
    if (!File || KeGetCurrentIrql() > APC_LEVEL)
        return STATUS_INVALID_DEVICE_REQUEST;

    KeWaitForSingleObject(&Device->Render.Mutex, Executive, KernelMode, FALSE, NULL);
    if (Stack->MajorFunction == IRP_MJ_CLEANUP)
    {
        File->FsContext = NULL;
        if (File == Device->Owner)
            LgReleaseCursor(Device);
    }
    else if (Irp->RequestorMode != KernelMode)
        Status = STATUS_ACCESS_DENIED;
    else if (!Device->Started || Device->PciUnavailable || Device->QueryStop || Device->QueryRemove ||
             Device->SurpriseRemoved || (LgSuspended(Device) &&
             (Stack->MajorFunction != IRP_MJ_INTERNAL_DEVICE_CONTROL ||
              Stack->Parameters.DeviceIoControl.IoControlCode != IOCTL_LG110_BIND_RECOVERY)))
        Status = STATUS_DEVICE_NOT_READY;
    else if (Stack->MajorFunction == IRP_MJ_CREATE)
        File->FsContext = Device;
    else if (File->FsContext != Device)
        Status = STATUS_INVALID_HANDLE;
    else
        Status = LgControl(Device, Irp, Stack);
    KeReleaseMutex(&Device->Render.Mutex, FALSE);
    return Status;
}

static NTSTATUS
LgComplete(LG_DEVICE *Device, PIRP Irp, NTSTATUS Status)
{
    Irp->IoStatus.Status = Status;
    if (Device)
        IoReleaseRemoveLock(&Device->RemoveLock, Irp);
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static NTSTATUS
LgForward(LG_DEVICE *Device, PIRP Irp)
{
    NTSTATUS Status;

    IoSkipCurrentIrpStackLocation(Irp);
    Status = IoCallDriver(Device->Lower, Irp);
    IoReleaseRemoveLock(&Device->RemoveLock, Irp);
    return Status;
}

static BOOLEAN
LgPowerDown(PIO_STACK_LOCATION Stack)
{
    if (Stack->Parameters.Power.Type == DevicePowerState)
        return Stack->Parameters.Power.State.DeviceState != PowerDeviceD0;
    return Stack->Parameters.Power.State.SystemState != PowerSystemWorking;
}

static VOID NTAPI
LgResumeWorker(PDEVICE_OBJECT Fdo, PVOID Context)
{
    LG_DEVICE *Device = Fdo->DeviceExtension;
    LG_OWNER *Owner = &Device->Render;
    PIRP Irp = Context;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    BOOLEAN IsDevice = Stack->Parameters.Power.Type == DevicePowerState;
    LG_POWER_GATE *Gate = IsDevice ? &Device->DevicePower : &Device->SystemPower;
    NTSTATUS Status = Irp->IoStatus.Status;

    if (IsDevice && (NT_SUCCESS(Status) || LgPowerDown(Stack)))
        PoSetPowerState(Fdo, DevicePowerState, NT_SUCCESS(Status) ? Stack->Parameters.Power.State : Gate->PreviousPower);
    KeWaitForSingleObject(&Owner->Mutex, Executive, KernelMode, FALSE, NULL);
    ++Owner->RecoveryGeneration;
    InterlockedExchange(&Gate->Suspended, FALSE);
    if (Device->Started && !Device->SurpriseRemoved && !LgSuspended(Device) &&
        !Owner->Available && !Owner->ReleasePending && !Owner->Isolated)
    {
        Device->PciUnavailable = LgCheckPci(Device, Owner->Engine.Attempted) != STATUS_SUCCESS;
        if (!Device->PciUnavailable && Device->RenderCapable && Device->Owner && Owner->Recovery.Context &&
            LgPaired(Device->Pdo, Owner->Recovery.DisplayPdo))
            (VOID)LgPublishRender(Device);
    }
    KeReleaseMutex(&Owner->Mutex, FALSE);
    LgComplete(Device, Irp, Status);
}

static NTSTATUS NTAPI
LgPowerComplete(PDEVICE_OBJECT Fdo, PIRP Irp, PVOID Context)
{
    LG_DEVICE *Device = Fdo->DeviceExtension;
    LG_POWER_GATE *Gate = Context;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    BOOLEAN Down = LgPowerDown(Stack);

    if (NT_SUCCESS(Irp->IoStatus.Status) ? !Down : !Gate->Previous)
    {
        IoQueueWorkItem(Gate->WorkItem, LgResumeWorker, DelayedWorkQueue, Irp);
        return STATUS_MORE_PROCESSING_REQUIRED;
    }
    if (!NT_SUCCESS(Irp->IoStatus.Status) && Down && Gate == &Device->DevicePower)
        PoSetPowerState(Fdo, DevicePowerState, Gate->PreviousPower);
    IoReleaseRemoveLock(&Device->RemoveLock, Irp);
    return STATUS_CONTINUE_COMPLETION;
}

static VOID NTAPI
LgPowerWorker(PDEVICE_OBJECT Fdo, PVOID Context)
{
    LG_DEVICE *Device = Fdo->DeviceExtension;
    LG_OWNER *Owner = &Device->Render;
    PIRP Irp = Context;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    BOOLEAN IsDevice = Stack->Parameters.Power.Type == DevicePowerState;
    LG_POWER_GATE *Gate = IsDevice ? &Device->DevicePower : &Device->SystemPower;

    if (LgPowerDown(Stack))
    {
        KeWaitForSingleObject(&Owner->Mutex, Executive, KernelMode, FALSE, NULL);
        ++Owner->RecoveryGeneration;
        Owner->Available = FALSE;
        LgQuiesceEngine(&Owner->Engine, Device->Started && !Device->SurpriseRemoved && !Device->PciUnavailable &&
                        (IsDevice ? !Gate->Previous : !Device->DevicePower.Suspended));
        LgRevokeCursor(Device);
        KeReleaseMutex(&Owner->Mutex, FALSE);
        if (IsDevice)
            Gate->PreviousPower = PoSetPowerState(Fdo, DevicePowerState, Stack->Parameters.Power.State);
    }
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, LgPowerComplete, Gate, TRUE, TRUE, TRUE);
    IoCallDriver(Device->Lower, Irp);
}

static NTSTATUS
LgPower(PDEVICE_OBJECT Fdo, PIRP Irp, PIO_STACK_LOCATION Stack)
{
    LG_DEVICE *Device = Fdo->DeviceExtension;
    LG_POWER_GATE *Gate;

    if (Stack->MinorFunction != IRP_MN_SET_POWER)
        return LgForward(Device, Irp);

    Gate = Stack->Parameters.Power.Type == DevicePowerState ? &Device->DevicePower : &Device->SystemPower;
    Gate->Previous = InterlockedExchange(&Gate->Suspended, TRUE);
    IoMarkIrpPending(Irp);
    if (LgPowerDown(Stack) && KeGetCurrentIrql() != PASSIVE_LEVEL)
        IoQueueWorkItem(Gate->WorkItem, LgPowerWorker, DelayedWorkQueue, Irp);
    else
        LgPowerWorker(Fdo, Irp);
    return STATUS_PENDING;
}

static VOID
LgDelete(PDEVICE_OBJECT Fdo)
{
    LG_DEVICE *Device = Fdo->DeviceExtension;

    if (Device->ShutdownRegistered)
        IoUnregisterShutdownNotification(Fdo);
    if (Device->Lower)
        IoDetachDevice(Device->Lower);
    if (Device->SystemPower.WorkItem)
        IoFreeWorkItem(Device->SystemPower.WorkItem);
    if (Device->DevicePower.WorkItem)
        IoFreeWorkItem(Device->DevicePower.WorkItem);
    RtlFreeUnicodeString(&Device->Interface);
    IoDeleteDevice(Fdo);
}

static NTSTATUS
LgPnp(PDEVICE_OBJECT Fdo, PIRP Irp, PIO_STACK_LOCATION Stack)
{
    LG_DEVICE *Device = Fdo->DeviceExtension;
    UCHAR Minor = Stack->MinorFunction;
    BOOLEAN *Query = NULL;
    NTSTATUS Status;

    switch (Minor)
    {
        case IRP_MN_START_DEVICE:
            if (Device->SurpriseRemoved || Device->RestartBlocked || Device->Render.Engine.Attempted)
                return LgComplete(Device, Irp, STATUS_INVALID_DEVICE_STATE);
            Status = IoForwardIrpSynchronously(Device->Lower, Irp)
                     ? Irp->IoStatus.Status : STATUS_INSUFFICIENT_RESOURCES;
            if (NT_SUCCESS(Status))
                Status = LgStart(Fdo, Stack);
            if (NT_SUCCESS(Status))
            {
                DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "lgvram: START BAR2 aperture 0x%I64x+0x%I64x, IRQ %lu unsupported %u\n",
                         (ULONGLONG)Device->Resources.Vram.Base.QuadPart, Device->Resources.Vram.Length,
                         Device->Resources.Vector, Device->Resources.UnsupportedInterrupt);
            }
            else
            {
                LgStop(Device, FALSE, FALSE);
                DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL,
                           "lgvram: START failed 0x%08x\n", (unsigned int)Status);
            }
            return LgComplete(Device, Irp, Status);

        case IRP_MN_QUERY_DEVICE_RELATIONS:
            if (Stack->Parameters.QueryDeviceRelations.Type != BusRelations)
                return LgForward(Device, Irp);
            if (!IoForwardIrpSynchronously(Device->Lower, Irp))
                return LgComplete(Device, Irp, STATUS_INSUFFICIENT_RESOURCES);
            Status = Irp->IoStatus.Status;
            if (NT_SUCCESS(Status) || Status == STATUS_NOT_SUPPORTED)
            {
                KeWaitForSingleObject(&Device->Render.Mutex, Executive, KernelMode, FALSE, NULL);
                if (Device->Child)
                    Status = LgChildBusRelations(Device->Child, Irp);
                KeReleaseMutex(&Device->Render.Mutex, FALSE);
            }
            return LgComplete(Device, Irp, Status);

        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
            Query = (Minor == IRP_MN_QUERY_STOP_DEVICE || Minor == IRP_MN_CANCEL_STOP_DEVICE)
                    ? &Device->QueryStop : &Device->QueryRemove;
            if (Minor == IRP_MN_QUERY_STOP_DEVICE || Minor == IRP_MN_QUERY_REMOVE_DEVICE)
            {
                KeWaitForSingleObject(&Device->Render.Mutex, Executive, KernelMode, FALSE, NULL);
                if (Device->Owner)
                {
                    KeReleaseMutex(&Device->Render.Mutex, FALSE);
                    return LgComplete(Device, Irp, STATUS_DEVICE_BUSY);
                }
                *Query = TRUE;
                KeReleaseMutex(&Device->Render.Mutex, FALSE);
            }
            Irp->IoStatus.Status = STATUS_SUCCESS;
            Status = IoForwardIrpSynchronously(Device->Lower, Irp)
                     ? Irp->IoStatus.Status : STATUS_INSUFFICIENT_RESOURCES;
            if (!NT_SUCCESS(Status) || Minor == IRP_MN_CANCEL_STOP_DEVICE ||
                Minor == IRP_MN_CANCEL_REMOVE_DEVICE)
            {
                KeWaitForSingleObject(&Device->Render.Mutex, Executive, KernelMode, FALSE, NULL);
                *Query = FALSE;
                KeReleaseMutex(&Device->Render.Mutex, FALSE);
            }
            return LgComplete(Device, Irp, Status);

        case IRP_MN_STOP_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
        case IRP_MN_REMOVE_DEVICE:
        {
            BOOLEAN Isolated;

            if (Minor == IRP_MN_SURPRISE_REMOVAL)
                Device->SurpriseRemoved = TRUE;
            LgStop(Device, !Device->SurpriseRemoved, Minor != IRP_MN_STOP_DEVICE);
            Isolated = Device->Render.Engine.Halted;
            /* PCI START could restore bus mastering while the old CP still holds DMA addresses. */
            if (Minor == IRP_MN_STOP_DEVICE && Device->Render.Engine.Attempted && !Isolated)
                Device->RestartBlocked = TRUE;
            /* REMOVE can delete the PDO; only STOP permits checking its resulting PCI command. */
            if (Minor == IRP_MN_REMOVE_DEVICE && Device->Render.Engine.Attempted && !Isolated)
                Isolated = LgBusMasterDisabled(Device);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            Status = IoForwardIrpSynchronously(Device->Lower, Irp)
                     ? Irp->IoStatus.Status : STATUS_INSUFFICIENT_RESOURCES;
            if (Minor == IRP_MN_REMOVE_DEVICE)
                IoReleaseRemoveLockAndWait(&Device->RemoveLock, Irp);
            KeWaitForSingleObject(&Device->Render.Mutex, Executive, KernelMode, FALSE, NULL);
            if (Device->Render.Engine.Attempted)
            {
                if (Status == STATUS_SUCCESS && !Isolated && Minor == IRP_MN_STOP_DEVICE)
                    Isolated = LgBusMasterDisabled(Device);
                if (Status == STATUS_SUCCESS && Isolated)
                    LgRetireOwner(&Device->Render);
                else
                    DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL,
                               "lgvram: DMA isolation uncertain, retaining engine allocation\n");
            }
            KeReleaseMutex(&Device->Render.Mutex, FALSE);
            if (Minor != IRP_MN_REMOVE_DEVICE)
                return LgComplete(Device, Irp, Status);
            LgComplete(NULL, Irp, Status);
            LgDelete(Fdo);
            return Status;
        }

        default:
            return LgForward(Device, Irp);
    }
}

static NTSTATUS NTAPI
LgDispatch(PDEVICE_OBJECT Fdo, PIRP Irp)
{
    LG_DEVICE *Device = Fdo->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;
    if (LgIsChild(Fdo))
        return LgChildDispatch(Fdo, Irp);
    Status = IoAcquireRemoveLock(&Device->RemoveLock, Irp);

    if (!NT_SUCCESS(Status))
    {
        Irp->IoStatus.Information = 0;
        return LgComplete(NULL, Irp, Status);
    }
    switch (Stack->MajorFunction)
    {
        case IRP_MJ_PNP:
            return LgPnp(Fdo, Irp, Stack);
        case IRP_MJ_POWER:
            return LgPower(Fdo, Irp, Stack);
        case IRP_MJ_SHUTDOWN:
            Irp->IoStatus.Information = 0;
            KeWaitForSingleObject(&Device->Render.Mutex, Executive, KernelMode, FALSE, NULL);
            Device->Render.Available = FALSE;
            LgQuiesceEngine(&Device->Render.Engine, Device->Started && !Device->SurpriseRemoved &&
                            !Device->PciUnavailable && !Device->DevicePower.Suspended);
            Device->Started = FALSE;
            LgClearRecovery(Device);
            LgRevokeCursor(Device);
            KeReleaseMutex(&Device->Render.Mutex, FALSE);
            return LgComplete(Device, Irp, STATUS_SUCCESS);
        case IRP_MJ_SYSTEM_CONTROL:
            return LgForward(Device, Irp);
        default:
            Irp->IoStatus.Information = 0;
            Status = LgClient(Device, Irp, Stack);
            return LgComplete(Device, Irp, Status);
    }
}

static NTSTATUS NTAPI
LgAddDevice(PDRIVER_OBJECT Driver, PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT Fdo;
    LG_DEVICE *Device;
    NTSTATUS Status;

    Status = IoCreateDevice(Driver, sizeof(LG_DEVICE), NULL, FILE_DEVICE_VIDEO,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &Fdo);
    if (!NT_SUCCESS(Status))
        return Status;
    Device = Fdo->DeviceExtension;
    IoInitializeRemoveLock(&Device->RemoveLock, 'rVgL', 0, 0);
    KeInitializeMutex(&Device->Render.Mutex, 0);
    Device->Pdo = Pdo;
    Device->Fdo = Fdo;
    Device->SystemPower.WorkItem = IoAllocateWorkItem(Fdo);
    Device->DevicePower.WorkItem = IoAllocateWorkItem(Fdo);
    if (!Device->SystemPower.WorkItem || !Device->DevicePower.WorkItem)
    {
        LgDelete(Fdo);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Status = IoRegisterDeviceInterface(Pdo, &GUID_DEVINTERFACE_LG110_VRAM, NULL, &Device->Interface);
    if (NT_SUCCESS(Status))
        Status = IoAttachDeviceToDeviceStackSafe(Fdo, Pdo, &Device->Lower);
    if (!NT_SUCCESS(Status))
    {
        LgDelete(Fdo);
        return Status;
    }
    Status = IoRegisterShutdownNotification(Fdo);
    if (!NT_SUCCESS(Status))
    {
        LgDelete(Fdo);
        return Status;
    }
    Device->ShutdownRegistered = TRUE;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID NTAPI
LgUnload(PDRIVER_OBJECT Driver)
{
    UNREFERENCED_PARAMETER(Driver);
}

NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);
    Driver->DriverExtension->AddDevice = LgAddDevice;
    Driver->DriverUnload = LgUnload;
    Driver->MajorFunction[IRP_MJ_CREATE] = LgDispatch;
    Driver->MajorFunction[IRP_MJ_CLEANUP] = LgDispatch;
    Driver->MajorFunction[IRP_MJ_CLOSE] = LgDispatch;
    Driver->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = LgDispatch;
    Driver->MajorFunction[IRP_MJ_PNP] = LgDispatch;
    Driver->MajorFunction[IRP_MJ_POWER] = LgDispatch;
    Driver->MajorFunction[IRP_MJ_SHUTDOWN] = LgDispatch;
    Driver->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = LgDispatch;
    return STATUS_SUCCESS;
}
