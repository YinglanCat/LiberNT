/*
 * PROJECT:     LiberNT LG110 VRAM tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise LG110 PnP, power and cursor ownership through the WDM dispatch table
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../owner.h"
#include "../../lsdc/scanout_lease.h"
#include <hostrt.h>

DRIVER_INITIALIZE DriverEntry;

#define BAR2 0x0e4800000000LL
#define APERTURE 0x10000000u
#define GOP_BYTES 0x800000u
#define CURSOR_OFFSET (APERTURE - 0x100000u - LG110_CURSOR_BYTES)

typedef union _RESOURCE_BUFFER
{
    CM_RESOURCE_LIST List;
    UCHAR Bytes[sizeof(CM_RESOURCE_LIST) + 2 * sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR)];
} RESOURCE_BUFFER;

static RESOURCE_BUFFER Raw, Translated;
static PCI_COMMON_HEADER Config;
static DRIVER_OBJECT Driver, Bus;
static DEVICE_OBJECT Pdo, Display;
static ULONG DisplayBus, DisplayAddress = 0x60001;

NTSTATUS NTAPI
IoGetDeviceProperty(PDEVICE_OBJECT Device, DEVICE_REGISTRY_PROPERTY Property, ULONG Bytes, PVOID Data, PULONG Size)
{
    HOST_CHECK(Device == &Pdo || Device == &Display);
    HOST_CHECK(Bytes == sizeof(ULONG) && KeGetCurrentIrql() == PASSIVE_LEVEL);
    *Size = sizeof(ULONG);
    if (Property == DevicePropertyBusNumber)
        *(PULONG)Data = Device == &Pdo ? 0 : DisplayBus;
    else if (Property == DevicePropertyAddress)
        *(PULONG)Data = Device == &Pdo ? 0x60000 : DisplayAddress;
    else
        return STATUS_NOT_SUPPORTED;
    return STATUS_SUCCESS;
}
static FILE_OBJECT Owner, OtherFile;
static BOOLEAN Online, FailEnable, FailMap, ShortRead;
static NTSTATUS LowerStatus;
static DEVICE_POWER_STATE ReportedPower;
static ULONG Mapped, Unmapped, Reads;
static ULONG Memory[2][64 * 64];
static LG110_CURSOR_UPLOAD Upload;
static LG110_CURSOR_LEASE Lease;
static LG110_CURSOR_GATE OwnerGate, OtherGate;
static PLG110_CURSOR_GATE Scanning;
static ULONG Quiesced;

static ULONG Starts, Releases, DmaUploads;
static BOOLEAN EnableEngine, BusStopped, BadUpload, Connected;
static BOOLEAN FailHalt, ClearMaster, Surprised, Removed;
static NTSTATUS ReadStatus, ReadCompletion;
static ULONG BusStarts, HaltAttempts, BarUnmaps, VramUnmaps;
static ULONG Registers[64], Local[LG_LOCAL_BYTES / sizeof(ULONG)];
static UCHAR Common[LG_COMMON_BYTES];
static DMA_ADAPTER Adapter;

static BOOLEAN Registered, RenderEngine;
static ULONG Publications;
static EX_RUNDOWN_REF LeaseRundown;

NTSTATUS
LgMapSegment(LG_SEGMENT *State, HANDLE DeviceHandle, const LG110_RESOURCES *Resources,
             const LG110_RANGE *Gop, const LG110_PLACEMENT *Cursor, const LG_ENGINE *Engine,
             const LG110_PLACEMENT *Scanout)
{
    HOST_CHECK(FALSE);
    return STATUS_INVALID_DEVICE_STATE;
}

VOID
LgUnmapSegment(LG_SEGMENT *State)
{
    HOST_CHECK(FALSE);
}

NTSTATUS
LgBindCopyQueue(LG_ENGINE *Engine, LG110_COPY_QUEUE *Queue, const LG110_COPY_ADAPTER *Adapter,
                PKMUTEX EngineMutex, const LG110_PLACEMENT *Scratch, volatile ULONG *ScratchCpu, ULONG Pasid)
{
    HOST_CHECK(FALSE);
    return STATUS_INVALID_DEVICE_STATE;
}

NTSTATUS
LgUnbindCopyQueue(LG_ENGINE *Engine, LG110_COPY_QUEUE *Queue, BOOLEAN DmaIsolated)
{
    HOST_CHECK(FALSE);
    return STATUS_INVALID_DEVICE_STATE;
}

NTSTATUS
Lg110InitializeRender(LG110_RENDER *Render, LG110_COPY_QUEUE *Queue, const volatile ULONG *Segment,
                      const DXGKRNL_INTERFACE *Dxgk, ULONG MessageNumber)
{
    HOST_CHECK(FALSE);
    return STATUS_INVALID_DEVICE_STATE;
}

NTSTATUS
Lg110StopSubmitStateAfterQuiesce(LG110_SUBMIT_STATE *State)
{
    HOST_CHECK(FALSE);
    return STATUS_INVALID_DEVICE_STATE;
}

NTSTATUS
Lg110PrepareCp(const UCHAR *Image, SIZE_T Bytes, ULONG *Words, ULONG Capacity, ULONG *WordCount)
{
    HOST_CHECK(FALSE);
    return STATUS_INVALID_DEVICE_STATE;
}

NTSTATUS
Lg110StopCp(const LG110_CP_IO *Io)
{
    HOST_CHECK(FALSE);
    return STATUS_INVALID_DEVICE_STATE;
}

NTSTATUS
LgRunEngine(LG_ENGINE *Engine, const LG110_RESOURCES *Resources, const LG110_ENGINE_REQUEST *Request,
            PULONG Firmware, PULONGLONG Staging, ULONG StagingBytes)
{
    HOST_CHECK(FALSE);
    return STATUS_INVALID_DEVICE_STATE;
}

VOID NTAPI
IoInvalidateDeviceRelations(PDEVICE_OBJECT Device, DEVICE_RELATION_TYPE Type)
{
    HOST_CHECK(Device == &Pdo && Type == BusRelations && KeGetCurrentIrql() == PASSIVE_LEVEL);
    ++Publications;
}

static NTSTATUS NTAPI
DisplayCallback(PVOID Context)
{
    HOST_CHECK(FALSE);
    return STATUS_INVALID_DEVICE_STATE;
}

NTSTATUS NTAPI
IoRegisterShutdownNotification(PDEVICE_OBJECT Fdo)
{
    HOST_CHECK(Fdo == Driver.DeviceObject && !Registered);
    Registered = TRUE;
    return STATUS_SUCCESS;
}

VOID NTAPI
IoUnregisterShutdownNotification(PDEVICE_OBJECT Fdo)
{
    HOST_CHECK(Fdo == Driver.DeviceObject && Registered);
    Registered = FALSE;
}

VOID
LgQuiesceEngine(LG_ENGINE *Engine, BOOLEAN Accessible)
{
    if (Engine->Attempted && !Engine->HaltAttempted && Accessible)
    {
        HOST_CHECK(Connected && !BusStopped && !Surprised && KeGetCurrentIrql() == PASSIVE_LEVEL);
        ++HaltAttempts;
        Engine->HaltAttempted = TRUE;
        Engine->Halted = !FailHalt;
    }
    Engine->Online = Connected = FALSE;
    Engine->Interrupt = NULL;
}

NTSTATUS
LgStartEngine(LG_ENGINE *Engine, PDEVICE_OBJECT Physical, const LG110_RESOURCES *Resources,
              const LG110_RANGE *Gop, const LG110_RANGE *Cursor, const LG110_ENGINE_REQUEST *Request)
{
    HOST_CHECK(KeGetCurrentIrql() == PASSIVE_LEVEL && Physical == &Pdo && !Engine->Attempted);
    HOST_CHECK(Resources->Vram.Base.QuadPart == BAR2 && Gop->Base.QuadPart == BAR2 && Gop->Length == GOP_BYTES);
    HOST_CHECK(Cursor->Base.QuadPart == BAR2 + CURSOR_OFFSET && Cursor->Length == sizeof(Memory));
    HOST_CHECK(Request->Context == &Owner);
    ++Starts;
    if (!EnableEngine)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    Engine->Interrupt = (PKINTERRUPT)Engine;
    Engine->Io.Context = Registers;
    Engine->Io.Mapping = Resources->Bar0;
    HOST_CHECK(Lg110FindVram(Resources, Gop, Cursor, 1, LG_LOCAL_BYTES, LG_PAGE, &Engine->Local) == STATUS_SUCCESS);
    Engine->Vram = Local;
    Engine->Common = Common;
    Engine->CommonBytes = sizeof(Common);
    Engine->Adapter = &Adapter;
    Connected = TRUE;
    BusStopped = FALSE;
    Engine->Online = Engine->Attempted = TRUE;
    Engine->Config.Gop = *Gop;
    Engine->Config.GpuPageBytes = RenderEngine ? LG_PAGE_4K : LG_PAGE;
    Engine->Cursor = *Cursor;
    Engine->Io.PowerState = PowerDeviceD0;
    Engine->VmVerified = RenderEngine;
    return STATUS_SUCCESS;
}

NTSTATUS
LgUploadCursor(LG_ENGINE *Engine, const LG110_PLACEMENT *Cursor, ULONG Slot, const ULONG *Pixels)
{
    HOST_CHECK(Engine->Online && !BusStopped && Cursor->Offset == CURSOR_OFFSET && Slot < 2);
    HOST_CHECK(KeGetCurrentIrql() == PASSIVE_LEVEL && Pixels == Upload.Pixels);
    ++DmaUploads;
    memcpy(Memory[Slot], Pixels, LG110_CURSOR_SLOT_BYTES);
    if (BadUpload)
        Memory[Slot][4095] ^= 1;
    return STATUS_SUCCESS;
}

VOID
LgReleaseEngine(LG_ENGINE *Engine)
{
    HOST_CHECK(BusStopped && !Connected && !Engine->Online && Engine->Attempted && !Scanning);
    HOST_CHECK(Engine->Common == Common && Engine->CommonBytes == sizeof(Common) && Engine->Adapter == &Adapter);
    HOST_CHECK(Engine->Halted || (!Surprised && !(Config.Command & PCI_ENABLE_BUS_MASTER)));
    if (Engine->Vram)
        MmUnmapIoSpace((PVOID)Engine->Vram, LG_LOCAL_BYTES);
    if (Engine->Io.Context)
        MmUnmapIoSpace(Engine->Io.Context, (SIZE_T)Engine->Io.Mapping.Length);
    ++Releases;
    RtlZeroMemory(Engine, sizeof(*Engine));
}

static VOID
Quiesce(PVOID Context)
{
    HOST_CHECK(KeGetCurrentIrql() == DISPATCH_LEVEL);
    HOST_CHECK(Scanning && Context == Scanning && Scanning->Lock && !Scanning->Ready);
    HOST_CHECK(Mapped == Unmapped + 1);
    Scanning = NULL;
    ++Quiesced;
}

static VOID
SetScanout(PLG110_CURSOR_GATE Gate, BOOLEAN Enable)
{
    KIRQL Irql;

    KeAcquireSpinLock(&Gate->Lock, &Irql);
    HOST_CHECK(Gate->Ready);
    Scanning = Enable ? Gate : NULL;
    Gate->Context = Scanning;
    Gate->Quiesce = Enable ? Quiesce : NULL;
    KeReleaseSpinLock(&Gate->Lock, Irql);
}

NTSTATUS NTAPI
IoRegisterDeviceInterface(PDEVICE_OBJECT Physical, const GUID *Guid, PUNICODE_STRING Reference,
                          PUNICODE_STRING Name)
{
    HOST_CHECK(Physical == &Pdo && !Reference && !memcmp(Guid, &GUID_DEVINTERFACE_LG110_VRAM, sizeof(*Guid)));
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
IoSetDeviceInterfaceState(PUNICODE_STRING Name, BOOLEAN Enable)
{
    HOST_CHECK(Enable != Online);
    if (Enable && FailEnable)
        return STATUS_UNSUCCESSFUL;
    Online = Enable;
    return STATUS_SUCCESS;
}

POWER_STATE NTAPI
PoSetPowerState(PDEVICE_OBJECT Fdo, POWER_STATE_TYPE Type, POWER_STATE State)
{
    POWER_STATE Previous;

    HOST_CHECK(Fdo == Pdo.AttachedDevice && Type == DevicePowerState);
    Previous.DeviceState = ReportedPower;
    ReportedPower = State.DeviceState;
    return Previous;
}

PVOID NTAPI
MmMapIoSpace(PHYSICAL_ADDRESS Address, SIZE_T Bytes, MEMORY_CACHING_TYPE Cache)
{
    HOST_CHECK(Address.QuadPart == BAR2 + CURSOR_OFFSET && Bytes == sizeof(Memory));
    HOST_CHECK(Mapped == Unmapped && Cache == MmNonCached);
    if (FailMap)
        return NULL;
    ++Mapped;
    return Memory;
}

VOID NTAPI
MmUnmapIoSpace(PVOID Address, SIZE_T Bytes)
{
    HOST_CHECK(!Scanning);
    if (Address == Registers || Address == Local)
    {
        HOST_CHECK(!Connected && Bytes == (Address == Registers ? sizeof(Registers) : sizeof(Local)));
        if (Address == Registers)
            ++BarUnmaps;
        else
            ++VramUnmaps;
        return;
    }
    HOST_CHECK(Mapped == Unmapped + 1 && Address == Memory && Bytes == sizeof(Memory));
    ++Unmapped;
}

static NTSTATUS NTAPI
BusDispatch(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);

    HOST_CHECK(Device == &Pdo);
    Irp->IoStatus.Status = LowerStatus;
    if (Stack->MajorFunction == IRP_MJ_PNP && Stack->MinorFunction == IRP_MN_START_DEVICE)
        ++BusStarts;
    if (Stack->MajorFunction == IRP_MJ_PNP && Stack->MinorFunction == IRP_MN_READ_CONFIG)
    {
        HOST_CHECK(!Surprised && !Removed && KeGetCurrentIrql() == PASSIVE_LEVEL);
        ++Reads;
        HOST_CHECK(!Stack->Parameters.ReadWriteConfig.Offset &&
                   Stack->Parameters.ReadWriteConfig.Length == sizeof(Config) &&
                   Stack->Parameters.ReadWriteConfig.WhichSpace == PCI_WHICHSPACE_CONFIG);
        memcpy(Stack->Parameters.ReadWriteConfig.Buffer, &Config, sizeof(Config));
        Irp->IoStatus.Information = sizeof(Config) - ShortRead;
        Irp->IoStatus.Status = ReadCompletion;
        return ReadStatus;
    }
    if (Stack->MajorFunction == IRP_MJ_POWER || Stack->MinorFunction == IRP_MN_STOP_DEVICE ||
        Stack->MinorFunction == IRP_MN_SURPRISE_REMOVAL || Stack->MinorFunction == IRP_MN_REMOVE_DEVICE)
    {
        HOST_CHECK(!Scanning);
        if (Stack->MajorFunction == IRP_MJ_POWER)
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
        else
        {
            HOST_CHECK(!Connected);
            if (Stack->MinorFunction == IRP_MN_STOP_DEVICE && ClearMaster)
                Config.Command &= ~PCI_ENABLE_BUS_MASTER;
            if (Stack->MinorFunction == IRP_MN_REMOVE_DEVICE)
                Removed = TRUE;
            BusStopped = TRUE;
        }
    }
    return LowerStatus;
}

static VOID
Setup(VOID)
{
    static DRIVER_EXTENSION Extension;
    const ULONGLONG Bases[] = {0x0e481116d000ULL, BAR2, 0x0e4811100000ULL};
    const ULONG Lengths[] = {256, APERTURE, 65536};
    PCM_PARTIAL_RESOURCE_LIST List = &Raw.List.List[0].PartialResourceList;
    ULONG Index;

    Raw.List.Count = 1;
    List->Count = RTL_NUMBER_OF(Bases);
    Config.VendorID = 0x14;
    Config.DeviceID = 0x7a25;
    Config.RevisionID = 1;
    Config.Command = PCI_ENABLE_MEMORY_SPACE;
    for (Index = 0; Index < List->Count; ++Index)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Range = &List->PartialDescriptors[Index];
        Range->Type = CmResourceTypeMemory;
        Range->u.Memory.Length = Lengths[Index];
        Range->u.Memory.Start.QuadPart = Bases[Index] & ((1ULL << 40) - 1);
        Config.u.type0.BaseAddresses[2 * Index] = Range->u.Memory.Start.LowPart | PCI_TYPE_64BIT;
        Config.u.type0.BaseAddresses[2 * Index + 1] = Range->u.Memory.Start.HighPart;
    }
    HOST_CHECK(Config.u.type0.BaseAddresses[3] == 0x48);
    Translated = Raw;
    for (Index = 0; Index < List->Count; ++Index)
        Translated.List.List[0].PartialResourceList.PartialDescriptors[Index].u.Memory.Start.QuadPart = Bases[Index];

    KeInitializeSpinLock(&OwnerGate.Lock);
    KeInitializeSpinLock(&OtherGate.Lock);
    Driver.DriverExtension = &Extension;
    Pdo.DriverObject = &Bus;
    Pdo.StackSize = 1;
    Bus.MajorFunction[IRP_MJ_PNP] = BusDispatch;
    Bus.MajorFunction[IRP_MJ_POWER] = BusDispatch;
    HOST_CHECK(DriverEntry(&Driver, NULL) == STATUS_SUCCESS);
    HOST_CHECK(Extension.AddDevice(&Driver, &Pdo) == STATUS_SUCCESS);
    HOST_CHECK(Driver.DeviceObject == Pdo.AttachedDevice && !Online);
    HOST_CHECK(Driver.MajorFunction[IRP_MJ_DEVICE_CONTROL] == NULL);
}

static NTSTATUS
Submit(UCHAR Major, UCHAR Minor, PFILE_OBJECT File, KPROCESSOR_MODE Mode,
       ULONG Code, PVOID Buffer, ULONG Input, ULONG Output)
{
    PIRP Irp = IoAllocateIrp(Pdo.AttachedDevice->StackSize, FALSE);
    PIO_STACK_LOCATION Stack = IoGetNextIrpStackLocation(Irp);
    NTSTATUS Status;
    ULONG Completed = HostCompletedIrps;

    Stack->MajorFunction = Major;
    Stack->MinorFunction = Minor;
    Stack->FileObject = File;
    Irp->RequestorMode = Mode;
    if (Major == IRP_MJ_PNP && Minor == IRP_MN_START_DEVICE)
    {
        Stack->Parameters.StartDevice.AllocatedResources = &Raw.List;
        Stack->Parameters.StartDevice.AllocatedResourcesTranslated = &Translated.List;
    }
    if (Major == IRP_MJ_POWER)
    {
        Stack->Parameters.Power.Type = Code;
        Stack->Parameters.Power.State.DeviceState = Input;
    }
    if (Major == IRP_MJ_INTERNAL_DEVICE_CONTROL)
    {
        Stack->Parameters.DeviceIoControl.IoControlCode = Code;
        Stack->Parameters.DeviceIoControl.InputBufferLength = Input;
        Stack->Parameters.DeviceIoControl.OutputBufferLength = Output;
        Irp->AssociatedIrp.SystemBuffer = Buffer;
    }
    Status = IoCallDriver(Pdo.AttachedDevice, Irp);
    if (Status == STATUS_PENDING)
    {
        HostIrql = PASSIVE_LEVEL;
        if (HostQueuedWorkItems())
        {
            HOST_CHECK(HostQueuedWorkItems() == 1);
            HOST_CHECK(Submit(IRP_MJ_CREATE, 0, &OtherFile, KernelMode, 0, NULL, 0, 0) == STATUS_DEVICE_NOT_READY);
            ++Completed;
            HOST_CHECK(HostRunWorkItems() >= 1);
        }
        Status = Irp->IoStatus.Status;
    }
    HOST_CHECK(HostCompletedIrps == Completed + 1 && Status == Irp->IoStatus.Status);
    HOST_CHECK(Irp->IoStatus.Information == (NT_SUCCESS(Status) ? Output : 0));
    IoFreeIrp(Irp);
    return Status;
}

#define Pnp(Minor) Submit(IRP_MJ_PNP, Minor, NULL, KernelMode, 0, NULL, 0, 0)
#define Open(File, Mode) Submit(IRP_MJ_CREATE, 0, File, Mode, 0, NULL, 0, 0)
#define Cleanup(File) Submit(IRP_MJ_CLEANUP, 0, File, KernelMode, 0, NULL, 0, 0)
#define Power(Type, State) Submit(IRP_MJ_POWER, IRP_MN_SET_POWER, NULL, KernelMode, Type, NULL, State, 0)
#define Send(File) Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, File, KernelMode, IOCTL_LG110_UPLOAD_CURSOR, &Upload, sizeof(Upload), 0)

static NTSTATUS
Acquire(PFILE_OBJECT File, LONGLONG Base, ULONGLONG Bytes)
{
    union { LG110_CURSOR_REQUEST Request; LG110_CURSOR_LEASE Result; } Buffer;
    NTSTATUS Status;

    Buffer.Request.GopBase.QuadPart = Base;
    Buffer.Request.GopBytes = Bytes;
    Buffer.Request.Gate = File == &Owner ? &OwnerGate : &OtherGate;
    Status = Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, File, KernelMode, IOCTL_LG110_ACQUIRE_CURSOR,
                    &Buffer, sizeof(Buffer.Request), sizeof(Buffer.Result));
    if (NT_SUCCESS(Status))
        Lease = Buffer.Result;
    return Status;
}

static VOID
TestStart(VOID)
{
    LG110_CURSOR_REQUEST Request = {0};

    HOST_CHECK(Open(&Owner, KernelMode) == STATUS_DEVICE_NOT_READY);
    LowerStatus = STATUS_UNSUCCESSFUL;
    HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == LowerStatus && !Reads && !Online);
    LowerStatus = STATUS_SUCCESS;
    ShortRead = TRUE;
    HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == STATUS_DEVICE_CONFIGURATION_ERROR && !Online);
    ShortRead = FALSE;
    Config.DeviceID = 0x7a36;
    HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == STATUS_NOT_SUPPORTED && !Online);
    Config.DeviceID = 0x7a25;
    FailEnable = TRUE;
    HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == STATUS_UNSUCCESSFUL && !Online);
    HOST_CHECK(Open(&Owner, KernelMode) == STATUS_DEVICE_NOT_READY);
    FailEnable = FALSE;
    HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == STATUS_SUCCESS && Online);
    HOST_CHECK(Open(&Owner, UserMode) == STATUS_ACCESS_DENIED);
    HOST_CHECK(Open(&Owner, KernelMode) == STATUS_SUCCESS);
    HOST_CHECK(Open(&OtherFile, KernelMode) == STATUS_SUCCESS);
    Request.GopBase.QuadPart = BAR2;
    Request.GopBytes = GOP_BYTES;
    HOST_CHECK(Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, &Owner, KernelMode, IOCTL_LG110_ACQUIRE_CURSOR,
                      &Request, sizeof(Request), sizeof(Lease) - 1) == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, &Owner, KernelMode, IOCTL_LG110_ACQUIRE_CURSOR,
                      &Request, sizeof(Request) - 1, sizeof(Lease)) == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, &Owner, KernelMode, IOCTL_LG110_ACQUIRE_CURSOR,
                      &Request, sizeof(Request), sizeof(Lease)) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Acquire(NULL, BAR2, GOP_BYTES) == STATUS_INVALID_DEVICE_REQUEST);
    HOST_CHECK(Acquire(&Owner, BAR2 + 1, GOP_BYTES) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Acquire(&Owner, BAR2, 0) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Acquire(&Owner, BAR2, APERTURE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Acquire(&Owner, BAR2, CURSOR_OFFSET + 1) == STATUS_INSUFFICIENT_RESOURCES);
    HOST_CHECK(!Mapped);
    FailMap = TRUE;
    HOST_CHECK(Acquire(&Owner, BAR2, GOP_BYTES) == STATUS_INSUFFICIENT_RESOURCES);
    FailMap = FALSE;
    HOST_CHECK(Pnp(IRP_MN_QUERY_STOP_DEVICE) == STATUS_SUCCESS);
    HOST_CHECK(Acquire(&Owner, BAR2, GOP_BYTES) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(Pnp(IRP_MN_CANCEL_STOP_DEVICE) == STATUS_SUCCESS);
    LowerStatus = STATUS_UNSUCCESSFUL;
    HOST_CHECK(Pnp(IRP_MN_QUERY_REMOVE_DEVICE) == LowerStatus);
    LowerStatus = STATUS_SUCCESS;
    HOST_CHECK(Acquire(&Owner, BAR2, GOP_BYTES) == STATUS_SUCCESS);
    HOST_CHECK(Lease.Offset == CURSOR_OFFSET && Lease.VramBytes == APERTURE);
}

static NTSTATUS
BackBuffer(PFILE_OBJECT File, ULONGLONG Bytes, ULONG Input, ULONG Output)
{
    union { LG110_SCANOUT_REQUEST Request; LG110_SCANOUT_LEASE Lease; } Buffer = {0};
    NTSTATUS Status;
    Buffer.Request.DisplayPdo = &Display;
    Buffer.Request.Bytes = Bytes;
    Status = Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, File, KernelMode, IOCTL_LG110_ACQUIRE_SCANOUT,
                    &Buffer, Input, Output);
    if (Status == STATUS_SUCCESS)
    {
        HOST_CHECK(Buffer.Lease.Bytes == Bytes && !(Buffer.Lease.Offset % LG_PAGE));
        HOST_CHECK(Buffer.Lease.Offset >= GOP_BYTES && Buffer.Lease.Offset + Bytes <= CURSOR_OFFSET - LG_LOCAL_BYTES);
    }
    return Status;
}

static VOID
CheckBackBuffer(BOOLEAN Full)
{
    ULONG Input = sizeof(LG110_SCANOUT_REQUEST), Output = sizeof(LG110_SCANOUT_LEASE);
    if (Full)
    {
        HOST_CHECK(BackBuffer(&OtherFile, GOP_BYTES, Input, Output) == STATUS_ACCESS_DENIED);
        HOST_CHECK(BackBuffer(&Owner, GOP_BYTES, Input - 1, Output) == STATUS_BUFFER_TOO_SMALL);
        HOST_CHECK(BackBuffer(&Owner, GOP_BYTES, Input, Output - 1) == STATUS_BUFFER_TOO_SMALL);
        HOST_CHECK(BackBuffer(&Owner, GOP_BYTES - 1, Input, Output) == STATUS_INVALID_PARAMETER);
        HOST_CHECK(BackBuffer(&Owner, 0x100000000ULL + GOP_BYTES, Input, Output) == STATUS_INVALID_PARAMETER);
        DisplayBus = 1;
        HOST_CHECK(BackBuffer(&Owner, GOP_BYTES, Input, Output) == STATUS_INVALID_PARAMETER);
        DisplayBus = 0;
        DisplayAddress = 0x70001;
        HOST_CHECK(BackBuffer(&Owner, GOP_BYTES, Input, Output) == STATUS_INVALID_PARAMETER);
        DisplayAddress = 0x60001;
    }
    HOST_CHECK(BackBuffer(&Owner, GOP_BYTES, Input, Output) == STATUS_SUCCESS);
    HOST_CHECK(BackBuffer(&Owner, GOP_BYTES, Input, Output) == STATUS_DEVICE_BUSY);
}

static VOID
TestOwner(VOID)
{
    LG110_ENGINE_REQUEST Request = {&Owner, DisplayCallback, DisplayCallback, &Display, NULL};
    ULONG Index;

    HOST_CHECK(Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, &Owner, KernelMode, IOCTL_LG110_START_ENGINE,
                      &Request, sizeof(Request) - 1, 0) == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, &Owner, KernelMode, IOCTL_LG110_START_ENGINE,
                      &Request, sizeof(Request), 0) == STATUS_DEVICE_NOT_READY && !Starts);
    Config.Command |= PCI_ENABLE_BUS_MASTER;
    HOST_CHECK(Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, &Owner, KernelMode, IOCTL_LG110_START_ENGINE,
                      &Request, sizeof(Request), 0) == STATUS_OBJECT_NAME_NOT_FOUND && Starts == 1);
    CheckBackBuffer(TRUE);
    HOST_CHECK(Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, &Owner, KernelMode, IOCTL_LG110_START_ENGINE,
                      &Request, sizeof(Request), 0) == STATUS_INVALID_DEVICE_STATE);
    Config.Command &= ~PCI_ENABLE_BUS_MASTER;

    HOST_CHECK(Acquire(&Owner, BAR2, GOP_BYTES) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Acquire(&OtherFile, BAR2, GOP_BYTES) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Pnp(IRP_MN_QUERY_REMOVE_DEVICE) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Pnp(IRP_MN_QUERY_STOP_DEVICE) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Send(&OtherFile) == STATUS_ACCESS_DENIED);
    HOST_CHECK(Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, &Owner, UserMode, IOCTL_LG110_UPLOAD_CURSOR,
                      &Upload, sizeof(Upload), 0) == STATUS_ACCESS_DENIED);
    HOST_CHECK(Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, &Owner, KernelMode, IOCTL_LG110_UPLOAD_CURSOR,
                      &Upload, sizeof(Upload) - 1, 0) == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(Cleanup(&OtherFile) == STATUS_SUCCESS && !Unmapped);
    Upload.Slot = 2;
    HOST_CHECK(Send(&Owner) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(!OwnerGate.Ready && !OtherGate.Ready);
    for (Index = 0; Index < RTL_NUMBER_OF(Upload.Pixels); ++Index)
        Upload.Pixels[Index] = 0xff000000 | Index;
    Upload.Slot = 1;
    HOST_CHECK(Send(&Owner) == STATUS_SUCCESS);
    HOST_CHECK(OwnerGate.Ready && !OtherGate.Ready);
    HOST_CHECK(!memcmp(Memory[1], Upload.Pixels, sizeof(Upload.Pixels)) && !Memory[0][0]);
    Upload.Slot = 0;
    Upload.Pixels[0] = 42;
    HOST_CHECK(Send(&Owner) == STATUS_SUCCESS);
    HOST_CHECK(!memcmp(Memory[0], Upload.Pixels, sizeof(Upload.Pixels)) && Memory[1][0] == 0xff000000);
}

static VOID
TestReleasedGateReuse(VOID)
{
    KIRQL Irql;

    KeAcquireSpinLock(&OwnerGate.Lock, &Irql);
    OwnerGate.Ready = TRUE;
    KeReleaseSpinLock(&OwnerGate.Lock, Irql);
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD3) == STATUS_SUCCESS);
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD0) == STATUS_SUCCESS);
    KeAcquireSpinLock(&OwnerGate.Lock, &Irql);
    HOST_CHECK(OwnerGate.Ready);
    OwnerGate.Ready = FALSE;
    KeReleaseSpinLock(&OwnerGate.Lock, Irql);
}

static VOID
TestPowerAndRemoval(VOID)
{
    SetScanout(&OwnerGate, TRUE);
    LowerStatus = STATUS_UNSUCCESSFUL;
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD3) == LowerStatus);
    HOST_CHECK(!OwnerGate.Ready && Quiesced == 1);
    HOST_CHECK(ReportedPower == PowerDeviceD0 && Send(&Owner) == STATUS_SUCCESS);
    SetScanout(&OwnerGate, TRUE);
    LowerStatus = STATUS_SUCCESS;
    HostIrql = DISPATCH_LEVEL;
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD3) == STATUS_SUCCESS);
    HOST_CHECK(!OwnerGate.Ready && Quiesced == 2);
    HOST_CHECK(Send(&Owner) == STATUS_DEVICE_NOT_READY);
    LowerStatus = STATUS_UNSUCCESSFUL;
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD0) == LowerStatus);
    HOST_CHECK(ReportedPower == PowerDeviceD3 && Send(&Owner) == STATUS_DEVICE_NOT_READY);
    LowerStatus = STATUS_SUCCESS;
    HOST_CHECK(Power(SystemPowerState, PowerSystemSleeping3) == STATUS_SUCCESS);
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD0) == STATUS_SUCCESS);
    HOST_CHECK(Send(&Owner) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(Power(SystemPowerState, PowerSystemWorking) == STATUS_SUCCESS);
    HOST_CHECK(!OwnerGate.Ready && Quiesced == 2);
    HOST_CHECK(Send(&Owner) == STATUS_SUCCESS && !Unmapped);
    SetScanout(&OwnerGate, TRUE);
    HOST_CHECK(Power(SystemPowerState, PowerSystemSleeping3) == STATUS_SUCCESS);
    HOST_CHECK(!OwnerGate.Ready && Quiesced == 3);
    Config.Command &= ~PCI_ENABLE_MEMORY_SPACE;
    HOST_CHECK(Power(SystemPowerState, PowerSystemWorking) == STATUS_SUCCESS && !OwnerGate.Ready);
    HOST_CHECK(Send(&Owner) == STATUS_DEVICE_NOT_READY);
    Config.Command |= PCI_ENABLE_MEMORY_SPACE;
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD0) == STATUS_SUCCESS);
    HOST_CHECK(Send(&Owner) == STATUS_SUCCESS);
    SetScanout(&OwnerGate, FALSE);
    HOST_CHECK(Cleanup(&Owner) == STATUS_SUCCESS && Unmapped == 1);
    HOST_CHECK(!OwnerGate.Ready && Quiesced == 3);
    TestReleasedGateReuse();
    HOST_CHECK(Acquire(&Owner, BAR2, GOP_BYTES) == STATUS_INVALID_HANDLE);
    HOST_CHECK(Pnp(IRP_MN_QUERY_REMOVE_DEVICE) == STATUS_SUCCESS);
    HOST_CHECK(Open(&OtherFile, KernelMode) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(Pnp(IRP_MN_CANCEL_REMOVE_DEVICE) == STATUS_SUCCESS);
    HOST_CHECK(Pnp(IRP_MN_STOP_DEVICE) == STATUS_SUCCESS && !Online);
    HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == STATUS_SUCCESS && Online);
    HOST_CHECK(Open(&OtherFile, KernelMode) == STATUS_SUCCESS);
    HOST_CHECK(Acquire(&OtherFile, BAR2, GOP_BYTES) == STATUS_SUCCESS);
    HOST_CHECK(Send(&OtherFile) == STATUS_SUCCESS && OtherGate.Ready && !OwnerGate.Ready);
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD3) == STATUS_SUCCESS);
    HOST_CHECK(!OtherGate.Ready && Quiesced == 3);
    HOST_CHECK(Cleanup(&OtherFile) == STATUS_SUCCESS && Unmapped == 2);
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD0) == STATUS_SUCCESS);
    HOST_CHECK(Open(&OtherFile, KernelMode) == STATUS_SUCCESS);
    HOST_CHECK(Acquire(&OtherFile, BAR2, GOP_BYTES) == STATUS_SUCCESS);
    HOST_CHECK(Send(&OtherFile) == STATUS_SUCCESS);
    SetScanout(&OtherGate, TRUE);
    HOST_CHECK(Pnp(IRP_MN_SURPRISE_REMOVAL) == STATUS_SUCCESS && !Online && Unmapped == 3);
    HOST_CHECK(!OtherGate.Ready && Quiesced == 4);
    HOST_CHECK(Send(&OtherFile) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(Cleanup(&OtherFile) == STATUS_SUCCESS && Mapped == Unmapped);
    HOST_CHECK(Submit(IRP_MJ_CLOSE, 0, &OtherFile, KernelMode, 0, NULL, 0, 0) == STATUS_SUCCESS);
    HOST_CHECK(Pnp(IRP_MN_REMOVE_DEVICE) == STATUS_SUCCESS && !Driver.DeviceObject && !Pdo.AttachedDevice);
    HOST_CHECK(Quiesced == 4);
    HOST_CHECK(HostPoolAllocations == HostPoolFrees);
}

static VOID
StartTestEngine(VOID)
{
    LG110_ENGINE_REQUEST Request = {&Owner, DisplayCallback, DisplayCallback, &Display, NULL};

    FailHalt = ClearMaster = Surprised = Removed = BadUpload = ShortRead = FALSE;
    ReadStatus = ReadCompletion = LowerStatus = STATUS_SUCCESS;
    Config.Command = PCI_ENABLE_MEMORY_SPACE | PCI_ENABLE_BUS_MASTER;
    Config.RevisionID = 1;
    Config.DeviceID = 0x7a25;
    RtlZeroMemory(&OwnerGate, sizeof(OwnerGate));
    KeInitializeSpinLock(&OwnerGate.Lock);
    HOST_CHECK(Driver.DriverExtension->AddDevice(&Driver, &Pdo) == STATUS_SUCCESS);
    HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == STATUS_SUCCESS);
    HOST_CHECK(Open(&Owner, KernelMode) == STATUS_SUCCESS);
    HOST_CHECK(Acquire(&Owner, BAR2, GOP_BYTES) == STATUS_SUCCESS && !OwnerGate.Ready);
    EnableEngine = TRUE;
    HOST_CHECK(Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, &Owner, KernelMode, IOCTL_LG110_START_ENGINE,
                      &Request, sizeof(Request), 0) == STATUS_SUCCESS);
    HOST_CHECK(!((LG_OWNER *)Pdo.AttachedDevice->DeviceExtension)->Recovery.Context);
    HOST_CHECK(!Lease.EngineStarted);
    HOST_CHECK(Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, &Owner, KernelMode, IOCTL_LG110_START_ENGINE,
                      &Request, sizeof(Request), 0) == STATUS_INVALID_DEVICE_STATE);
}

static NTSTATUS
Bind(PFILE_OBJECT File, LG110_ENGINE_REQUEST *Request)
{
    return Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, File, KernelMode, IOCTL_LG110_BIND_RECOVERY,
                  Request, sizeof(*Request), 0);
}

static VOID
TestRecoveryLease(VOID)
{
    LG110_ENGINE_REQUEST Request = {&Display, DisplayCallback, DisplayCallback, &Display, &LeaseRundown};
    LG_OWNER *Render;
    ULONGLONG Generation;
    ULONG Cold = Starts, Before;

    RenderEngine = TRUE;
    StartTestEngine();
    Render = Pdo.AttachedDevice->DeviceExtension;
    HOST_CHECK(!Publications && !Render->Available);
    HOST_CHECK(Cleanup(&Owner) == STATUS_SUCCESS && !Render->Recovery.Context);
    HOST_CHECK(Open(&OtherFile, KernelMode) == STATUS_SUCCESS);
    HOST_CHECK(Acquire(&OtherFile, BAR2, GOP_BYTES + LG_PAGE) == STATUS_DEVICE_CONFIGURATION_ERROR);
    HOST_CHECK(Acquire(&OtherFile, BAR2, GOP_BYTES) == STATUS_SUCCESS && Lease.EngineStarted);
    ExInitializeRundownProtection(&LeaseRundown);
    HOST_CHECK(Bind(&Owner, &Request) == STATUS_INVALID_HANDLE);
    HOST_CHECK(Open(&Owner, KernelMode) == STATUS_SUCCESS);
    HOST_CHECK(Bind(&Owner, &Request) == STATUS_ACCESS_DENIED);
    HOST_CHECK(Cleanup(&Owner) == STATUS_SUCCESS);
    Request.Rundown = NULL;
    HOST_CHECK(Bind(&OtherFile, &Request) == STATUS_INVALID_PARAMETER);
    Request.Rundown = &LeaseRundown;
    Request.Restore = NULL;
    HOST_CHECK(Bind(&OtherFile, &Request) == STATUS_INVALID_PARAMETER);
    Request.Restore = DisplayCallback;
    DisplayBus = 1;
    HOST_CHECK(Bind(&OtherFile, &Request) == STATUS_INVALID_PARAMETER);
    DisplayBus = 0;
    Config.Command &= ~PCI_ENABLE_BUS_MASTER;
    HOST_CHECK(Bind(&OtherFile, &Request) == STATUS_DEVICE_NOT_READY);
    Config.Command |= PCI_ENABLE_BUS_MASTER;
    HOST_CHECK(!Render->Recovery.Context && !Publications);
    HOST_CHECK(Bind(&OtherFile, &Request) == STATUS_SUCCESS && Publications == 1 && Render->Available);
    HOST_CHECK(Bind(&OtherFile, &Request) == STATUS_INVALID_DEVICE_STATE);
    Generation = Render->RecoveryGeneration;
    HOST_CHECK(Cleanup(&OtherFile) == STATUS_SUCCESS && !Render->Recovery.Context);
    HOST_CHECK(Open(&Owner, KernelMode) == STATUS_SUCCESS);
    HOST_CHECK(Acquire(&Owner, BAR2, GOP_BYTES) == STATUS_SUCCESS && Lease.EngineStarted);
    HOST_CHECK(Bind(&Owner, &Request) == STATUS_SUCCESS && Render->RecoveryGeneration > Generation);
    HOST_CHECK(Publications == 1 && Starts == Cold + 1);
    Generation = Render->RecoveryGeneration;
    LowerStatus = STATUS_UNSUCCESSFUL;
    HostIrql = DISPATCH_LEVEL;
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD3) == LowerStatus && ReportedPower == PowerDeviceD0);
    HOST_CHECK(Render->Available && Render->Engine.Halted && Render->RecoveryGeneration > Generation);
    HOST_CHECK(Render->Recovery.Context == &Display && Render->Recovery.Rundown == &LeaseRundown);
    LowerStatus = STATUS_SUCCESS;
    HOST_CHECK(Power(SystemPowerState, PowerSystemSleeping3) == STATUS_SUCCESS && !Render->Available);
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD3) == STATUS_SUCCESS && !Render->Available);
    HOST_CHECK(Power(SystemPowerState, PowerSystemWorking) == STATUS_SUCCESS && !Render->Available);
    HostIrql = DISPATCH_LEVEL;
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD0) == STATUS_SUCCESS && Render->Available);
    HOST_CHECK(Cleanup(&Owner) == STATUS_SUCCESS && !Render->Recovery.Context);
    HOST_CHECK(Open(&Owner, KernelMode) == STATUS_SUCCESS);
    HOST_CHECK(Acquire(&Owner, BAR2, GOP_BYTES) == STATUS_SUCCESS && Lease.EngineStarted);
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD3) == STATUS_SUCCESS && !Render->Available);
    Before = Reads;
    DisplayBus = 1;
    HOST_CHECK(Bind(&Owner, &Request) == STATUS_INVALID_PARAMETER && !Render->Recovery.Context);
    DisplayBus = 0;
    HOST_CHECK(Bind(&Owner, &Request) == STATUS_SUCCESS && Render->Recovery.Context == &Display);
    HOST_CHECK(!Render->Available && Reads == Before && Send(&Owner) == STATUS_DEVICE_NOT_READY);
    Config.Command &= ~PCI_ENABLE_BUS_MASTER;
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD0) == STATUS_SUCCESS && !Render->Available);
    HOST_CHECK(Render->Recovery.Context == &Display && Send(&Owner) == STATUS_DEVICE_NOT_READY);
    Config.Command |= PCI_ENABLE_BUS_MASTER;
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD0) == STATUS_SUCCESS && Render->Available);
    HOST_CHECK(Render->Recovery.Context == &Display && Publications == 1 && Starts == Cold + 1);
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD3) == STATUS_SUCCESS && !Render->Available);
    Config.u.type0.BaseAddresses[0] ^= 0x100;
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD0) == STATUS_SUCCESS && !Render->Available);
    HOST_CHECK(Send(&Owner) == STATUS_DEVICE_NOT_READY);
    Config.u.type0.BaseAddresses[0] ^= 0x100;
    DisplayAddress++;
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD0) == STATUS_SUCCESS && !Render->Available);
    DisplayAddress--;
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD0) == STATUS_SUCCESS && Render->Available);
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD3) == STATUS_SUCCESS && !Render->Available);
    HOST_CHECK(Cleanup(&Owner) == STATUS_SUCCESS && !Render->Recovery.Context);
    HOST_CHECK(Power(DevicePowerState, PowerDeviceD0) == STATUS_SUCCESS && !Render->Available);
    HOST_CHECK(Pnp(IRP_MN_REMOVE_DEVICE) == STATUS_SUCCESS && !Driver.DeviceObject);
    HOST_CHECK(!Registered && HostPoolAllocations == HostPoolFrees);
    RenderEngine = FALSE;
}

static VOID
TestForcedTeardown(UCHAR Minor)
{
    ULONG Before = Quiesced, Freed = Releases, Copied = DmaUploads, Halts = HaltAttempts;
    ULONG Bars = BarUnmaps, Vrams = VramUnmaps, ConfigReads;

    StartTestEngine();
    CheckBackBuffer(FALSE);
    LG110_ENGINE_REQUEST Recovery = {&Display, DisplayCallback, DisplayCallback, &Display, &LeaseRundown};
    ExInitializeRundownProtection(&LeaseRundown);
    HOST_CHECK(Submit(IRP_MJ_INTERNAL_DEVICE_CONTROL, 0, &Owner, KernelMode, IOCTL_LG110_BIND_RECOVERY,
                      &Recovery, sizeof(Recovery), 0) == STATUS_SUCCESS);
    HOST_CHECK(((LG_OWNER *)Pdo.AttachedDevice->DeviceExtension)->Recovery.Context == &Display);
    BadUpload = Minor == IRP_MN_STOP_DEVICE;
    if (BadUpload)
    {
        HOST_CHECK(Send(&Owner) == STATUS_DEVICE_DATA_ERROR && !OwnerGate.Ready && DmaUploads == Copied + 1);
        HOST_CHECK(Send(&Owner) == STATUS_SUCCESS && DmaUploads == Copied + 1);
        HOST_CHECK(!memcmp(Memory[Upload.Slot], Upload.Pixels, sizeof(Upload.Pixels)));
    }
    else
        HOST_CHECK(Send(&Owner) == STATUS_SUCCESS && DmaUploads == Copied + 1);
    SetScanout(&OwnerGate, TRUE);
    if (Minor == IRP_MN_REMOVE_DEVICE)
    {
        HOST_CHECK(Submit(IRP_MJ_SHUTDOWN, 0, NULL, KernelMode, 0, NULL, 0, 0) == STATUS_SUCCESS);
        HOST_CHECK(!Connected && !OwnerGate.Ready && Send(&Owner) == STATUS_DEVICE_NOT_READY);
    }
    Surprised = Minor == IRP_MN_SURPRISE_REMOVAL;
    if (Minor == IRP_MN_REMOVE_DEVICE)
        HOST_CHECK(!((LG_OWNER *)Driver.DeviceObject->DeviceExtension)->Recovery.Context);
    ConfigReads = Reads;
    HOST_CHECK(Pnp(Minor) == STATUS_SUCCESS && Releases == Freed + !Surprised);
    HOST_CHECK(BarUnmaps == Bars + 1 && VramUnmaps == Vrams + 1);
    HOST_CHECK(!OwnerGate.Ready && Quiesced == Before + 1 && Mapped == Unmapped);
    if (Minor != IRP_MN_REMOVE_DEVICE)
    {
        HOST_CHECK(Send(&Owner) == STATUS_DEVICE_NOT_READY);
        HOST_CHECK(Cleanup(&Owner) == STATUS_SUCCESS);
        if (!Surprised)
        {
            HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == STATUS_SUCCESS && Online);
            ++ConfigReads;
        }
        Config.Command &= ~PCI_ENABLE_BUS_MASTER;
        HOST_CHECK(Pnp(IRP_MN_REMOVE_DEVICE) == STATUS_SUCCESS);
    }
    HOST_CHECK(Reads == ConfigReads && HaltAttempts == Halts + !Surprised && Releases == Freed + !Surprised);
    HOST_CHECK(BarUnmaps == Bars + 1 && VramUnmaps == Vrams + 1);
    HOST_CHECK(!Driver.DeviceObject && !Registered && HostPoolAllocations == HostPoolFrees);
}

static VOID
TestFailedHaltOnStop(VOID)
{
    enum { MasterOff, MasterOn, Short, ReadError, CompletionError, WrongDevice, WrongRevision, StopError } Fault;

    for (Fault = MasterOff; Fault <= StopError; ++Fault)
    {
        ULONG Freed = Releases, Bars = BarUnmaps, Vrams = VramUnmaps, Halts = HaltAttempts;
        ULONG ConfigReads, Started;

        StartTestEngine();
        FailHalt = TRUE;
        ClearMaster = Fault != MasterOn;
        ShortRead = Fault == Short;
        if (Fault == ReadError)
            ReadStatus = STATUS_IO_DEVICE_ERROR;
        if (Fault == CompletionError)
            ReadCompletion = STATUS_IO_DEVICE_ERROR;
        if (Fault == WrongDevice)
            Config.DeviceID = 0x7a36;
        if (Fault == WrongRevision)
            Config.RevisionID = 2;
        if (Fault == StopError)
            LowerStatus = STATUS_UNSUCCESSFUL;
        ConfigReads = Reads;
        Started = BusStarts;
        HOST_CHECK(Pnp(IRP_MN_STOP_DEVICE) == LowerStatus);
        HOST_CHECK(!Connected && !Online && HaltAttempts == Halts + 1);
        HOST_CHECK(BarUnmaps == Bars + 1 && VramUnmaps == Vrams + 1);
        HOST_CHECK(Reads == ConfigReads + (Fault != StopError));
        HOST_CHECK(Releases == Freed + (Fault == MasterOff));
        HOST_CHECK(Cleanup(&Owner) == STATUS_SUCCESS);
        LowerStatus = ReadStatus = ReadCompletion = STATUS_SUCCESS;
        ShortRead = FALSE;
        Config.DeviceID = 0x7a25;
        Config.RevisionID = 1;
        HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == STATUS_INVALID_DEVICE_STATE && BusStarts == Started);
        HOST_CHECK(!Online && Releases == Freed + (Fault == MasterOff));
        ConfigReads = Reads;
        HOST_CHECK(Pnp(IRP_MN_REMOVE_DEVICE) == STATUS_SUCCESS);
        HOST_CHECK(Reads == ConfigReads + (Fault != MasterOff));
        HOST_CHECK(Releases == Freed + (Fault != MasterOn) && HaltAttempts == Halts + 1);
        HOST_CHECK(BarUnmaps == Bars + 1 && VramUnmaps == Vrams + 1);
        HOST_CHECK(!Driver.DeviceObject && !Registered && HostPoolAllocations == HostPoolFrees);
    }
}

static VOID
TestFailedHaltOnRemove(VOID)
{
    enum { MasterOff, MasterOn, Short, ReadError, RemoveError, Surprise } Fault;

    for (Fault = MasterOff; Fault <= Surprise; ++Fault)
    {
        ULONG Freed = Releases, Bars = BarUnmaps, Vrams = VramUnmaps, Halts = HaltAttempts;
        ULONG ConfigReads;

        StartTestEngine();
        FailHalt = TRUE;
        ConfigReads = Reads;
        if (Fault != MasterOn)
            Config.Command &= ~PCI_ENABLE_BUS_MASTER;
        ShortRead = Fault == Short;
        if (Fault == ReadError)
            ReadStatus = STATUS_IO_DEVICE_ERROR;
        if (Fault == RemoveError)
            LowerStatus = STATUS_UNSUCCESSFUL;
        if (Fault == Surprise)
        {
            Surprised = TRUE;
            HOST_CHECK(Pnp(IRP_MN_SURPRISE_REMOVAL) == STATUS_SUCCESS && !Connected && Releases == Freed);
        }
        HOST_CHECK(Pnp(IRP_MN_REMOVE_DEVICE) == LowerStatus);
        HOST_CHECK(Reads == ConfigReads + !Surprised && HaltAttempts == Halts + !Surprised);
        HOST_CHECK(Releases == Freed + (Fault == MasterOff));
        HOST_CHECK(BarUnmaps == Bars + 1 && VramUnmaps == Vrams + 1);
        HOST_CHECK(!Driver.DeviceObject && !Registered && HostPoolAllocations == HostPoolFrees);
    }
}

int main(void)
{
    Setup();
    TestStart();
    TestOwner();
    TestPowerAndRemoval();
    TestRecoveryLease();
    TestForcedTeardown(IRP_MN_STOP_DEVICE);
    TestForcedTeardown(IRP_MN_SURPRISE_REMOVAL);
    TestForcedTeardown(IRP_MN_REMOVE_DEVICE);
    TestFailedHaltOnStop();
    TestFailedHaltOnRemove();
    return HOST_CHECK_DONE();
}
