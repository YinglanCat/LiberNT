/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise the render miniport through its registered DDIs and the parent PDO interface
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "../owner.h"
#define IoConnectInterrupt ColdConnect
#define IoDisconnectInterrupt ColdDisconnect
#define main LgEngineTestMain
#include "engine.c"
#undef main
#undef IoConnectInterrupt
#undef IoDisconnectInterrupt
#include "../../dxgkrnl/init_data_core.h"

DRIVER_INITIALIZE DriverEntry;

static DRIVER_OBJECT Driver, BusDriver;
static UNICODE_STRING Registry = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\lg110kmd");
static DRIVER_INITIALIZATION_DATA Ddi;
static DXGKRNL_INTERFACE Dxgk;
static DEVICE_OBJECT Parent, Pdo;
static LG_OWNER Owner;
static LG_RENDER_INTERFACE Provider;
static EX_RUNDOWN_REF Lease;
static KMUTEX PointerMutex;
static enum { Normal, MouseUpload, Rebind, Revoke, Replace, PowerDown, Suspend, Remap, Unmap, Retire } Interleave;
static DMA_ADAPTER Adapter;
static DMA_OPERATIONS Operations;
static PVOID Context, PagingCpu;
static DXGK_ALLOCATIONINFO Allocations[3];
static ULONGLONG PagingBus = 0x80000000;
static ULONG Queries, Dpcs, Releases, LiveMaps, FailMap, Notifications, Published, Drains;
static BOOLEAN DropFence, StuckCp, RejectPointer, SkipSync;
static BOOLEAN BadVersion, BadProvider, FailDma;
static DECLSPEC_ALIGN(4096) ULONG Words[16];
static LG110_PAGING_PRIVATE Private;
static struct
{
    PVOID Cpu;
    PHYSICAL_ADDRESS Base;
    SIZE_T Bytes;
} Maps[2];

NTSTATUS NTAPI
KeWaitForSingleObject(PVOID Object, KWAIT_REASON Reason, KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
{
    PKMUTEX Lock = Object;
    HOST_CHECK(Lock->Header.Type == 2 && !Timeout && !Alertable && KeGetCurrentIrql() == PASSIVE_LEVEL);
    HOST_CHECK(Lock->Header.SignalState == 1 || (Lock == &Owner.Mutex && !Lock->Header.SignalState));
    --Lock->Header.SignalState;
    return STATUS_SUCCESS;
}

BOOLEAN NTAPI
KeSynchronizeExecution(PKINTERRUPT Interrupt, PKSYNCHRONIZE_ROUTINE Routine, PVOID Data)
{
    BOOLEAN Result;
    HOST_CHECK(Service && Interrupt == (Owner.Engine.Interrupt ? Owner.Engine.Interrupt : Engine.Interrupt) && HostIrql == PASSIVE_LEVEL);
    if (SkipSync && Owner.Client && Data == &Owner.Client->Submit)
        return FALSE;
    HostIrql = Resources.Irql;
    Result = Routine(Data);
    HostIrql = PASSIVE_LEVEL;
    return Result;
}

VOID NTAPI
IoDisconnectInterrupt(PKINTERRUPT Object)
{
    if (Object == (PKINTERRUPT)&Engine && Engine.HaltAttempted)
        ColdDisconnect(Object);
    else
    {
        HOST_CHECK(Object == Owner.Engine.Interrupt && Service && !Owner.Engine.Online);
        Service = NULL;
    }
}

NTSTATUS NTAPI
IoConnectInterrupt(PKINTERRUPT *Object, PKSERVICE_ROUTINE Routine, PVOID Data, PKSPIN_LOCK Lock,
                   ULONG Vector, KIRQL Irql, KIRQL Sync, KINTERRUPT_MODE Mode, BOOLEAN Shared,
                   KAFFINITY Affinity, BOOLEAN Save)
{
    if (Data == &Engine)
        return ColdConnect(Object, Routine, Data, Lock, Vector, Irql, Sync, Mode, Shared, Affinity, Save);
    HOST_CHECK(Data == &Owner.Engine && !Service && Owner.Engine.Vectors && Vector == 51 && Irql == Sync);
    if (FailConnect)
        return STATUS_INSUFFICIENT_RESOURCES;
    *Object = (PKINTERRUPT)Data;
    Service = Routine;
    HOST_CHECK(!Service(*Object, Data));
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
Reblank(PVOID Data)
{
    HOST_CHECK(Data == &Owner && KeReadStateMutex(&Owner.Mutex) == 1 && !Service && !Owner.Engine.Online);
    HOST_CHECK(Owner.Recovering && Lease.Count && !Owner.Engine.Io.BothCrtcsDisabled);
    Writes = Blanks = Restores = VmCopies = DrawCount = Directories = 0;
    GfxDelay = FALSE;
    if (Interleave == MouseUpload)
    {
        HOST_CHECK(!KeReadStateMutex(&PointerMutex));
        KeWaitForSingleObject(&Owner.Mutex, Executive, KernelMode, FALSE, NULL);
        HOST_CHECK(!KeReadStateMutex(&Owner.Mutex) && Owner.Engine.Halted);
        KeReleaseMutex(&Owner.Mutex, FALSE);
        KeReleaseMutex(&PointerMutex, FALSE);
        HOST_CHECK(Provider.Enter(&Parent, Owner.Client) == STATUS_DEVICE_NOT_READY);
        HOST_CHECK(Provider.Restart(&Parent, Owner.Client) == STATUS_DEVICE_NOT_READY);
        HOST_CHECK(Provider.Reset(&Parent, Owner.Client) == STATUS_DEVICE_NOT_READY);
        HOST_CHECK(Provider.Close(&Parent, Owner.Client, FALSE) == STATUS_DEVICE_BUSY);
    }
    if (FailBlank)
        return Blank(&Engine);
    KeWaitForSingleObject(&PointerMutex, Executive, KernelMode, FALSE, NULL);
    KeWaitForSingleObject(&Owner.Mutex, Executive, KernelMode, FALSE, NULL);
    switch (Interleave)
    {
        case Rebind:
            ++Owner.RecoveryGeneration;
            break;
        case Revoke:
            RtlZeroMemory(&Owner.Recovery, sizeof(Owner.Recovery));
            break;
        case Replace:
            Owner.Recovery.Context = &Pdo;
            break;
        case PowerDown:
            Owner.Available = FALSE;
            break;
        case Suspend:
            Owner.Engine.Io.PowerState = PowerDeviceD3;
            break;
        case Remap:
            Owner.Engine.Io.Context = &Pdo;
            break;
        case Unmap:
            Owner.Engine.Io.Context = NULL;
            Owner.Engine.Vram = NULL;
            break;
        case Retire:
            LgRetireOwner(&Owner);
            HOST_CHECK(Owner.ReleasePending && Owner.Isolated && Owner.Engine.Adapter == &Adapter);
            break;
        default:
            break;
    }
    KeReleaseMutex(&Owner.Mutex, FALSE);
    return Blank(&Engine);
}

static NTSTATUS NTAPI
Reopen(PVOID Data)
{
    HOST_CHECK(Data == &Owner && Owner.Recovering && Lease.Count && !KeReadStateMutex(&PointerMutex));
    HOST_CHECK(Owner.Engine.Io.BothCrtcsDisabled == (Interleave == Normal || Interleave == MouseUpload));
    KeReleaseMutex(&PointerMutex, FALSE);
    return Restore(&Engine);
}

static NTSTATUS NTAPI
EngineRead(PVOID Data, ULONG Offset, PULONG Value)
{
    if (Interleave != Normal && Interleave != MouseUpload)
        HostFail("GPU read from stale recovery");
    return Read(Data, Offset, Value);
}

static NTSTATUS NTAPI
EngineWrite(PVOID Data, ULONG Offset, ULONG Value)
{
    LG110_XDMA_RING *Ring = &Owner.Engine.Ring;
    if (Interleave != Normal && Interleave != MouseUpload)
        HostFail("GPU write from stale recovery");
    HOST_CHECK(Data == &Engine && Owner.Available && KeReadStateMutex(&Owner.Mutex) <= 0);
    if (Offset == 0x80 && !(Value & 1))
    {
        ++Drains;
        if (StuckCp)
            return STATUS_SUCCESS;
        Registers[0xf4 / 4] = 0;
    }
    if (Offset >= 0x24 && Offset <= 0x50 && !Service && !(Registers[0x80 / 4] & 1))
    {
        HOST_CHECK(!Value && !Owner.Engine.Online);
        if (!RejectPointer)
            Registers[Offset / 4] = 0;
        return STATUS_SUCCESS;
    }
    if (Offset == 0x38 && Value && Owner.Engine.Online)
    {
        const volatile ULONG *Block = Ring->Memory.Ring.Cpu + Value - 32;
        HOST_CHECK(KeReadStateMutex(&Owner.Mutex) == -1 && Ring->VmFlushPending);
        HOST_CHECK(Block[2] == 3 && Block[3] == 3 && Block[6] == (ULONG)Owner.Queue.Scratch.DcAddress);
        HOST_CHECK(Block[18] == 0x100000 && !Block[19] && Block[16] == Block[24] && Block[24] == Ring->Sequence);
        HOST_CHECK(!memcmp(PagingCpu, Words, sizeof(Words)));
        ++Published;
        Registers[Offset / 4] = Value;
        Ring->Memory.Fence.Cpu[0] = Block[24];
        if (!DropFence)
            Ring->Memory.Fence.Cpu[2] = Block[16];
        return STATUS_SUCCESS;
    }
    Engine = Owner.Engine;
    return Write(Data, Offset, Value);
}

NTSTATUS APIENTRY
DxgkInitialize(PDRIVER_OBJECT Object, PUNICODE_STRING Path, PDRIVER_INITIALIZATION_DATA Init)
{
    ULONG Size = RTL_SIZEOF_THROUGH_FIELD(DRIVER_INITIALIZATION_DATA, DxgkDdiSetVideoProtectedRegion);
    HOST_CHECK(Object == &Driver && Path == &Registry && Init->Version == DXGKDDI_INTERFACE_VERSION_WDDM2_0);
    if (!DxgkInitDataCoreHasRequiredMembers(Init, Size))
        return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(&Ddi, Init, Size);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
QueryInterface(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    LG_RENDER_INTERFACE *Bus = (LG_RENDER_INTERFACE *)Stack->Parameters.QueryInterface.Interface;
    LONG References = HostObjectReferences;
    NTSTATUS Status;

    ++Queries;
    HOST_CHECK(Device == &Pdo && Stack->DeviceObject == Device && Stack->MajorFunction == IRP_MJ_PNP);
    HOST_CHECK(Stack->MinorFunction == IRP_MN_QUERY_INTERFACE && Irp->IoStatus.Status == STATUS_NOT_SUPPORTED);
    HOST_CHECK(Stack->Parameters.QueryInterface.Size == sizeof(*Bus) && Stack->Parameters.QueryInterface.Version == 1);
    HOST_CHECK(!Stack->Parameters.QueryInterface.InterfaceSpecificData && Bus);
    if (BadVersion)
        Stack->Parameters.QueryInterface.Version++;
    Status = LgQueryRenderInterface(&Parent, Stack);
    HOST_CHECK(HostObjectReferences == References + (Status == STATUS_SUCCESS));
    if (Status == STATUS_SUCCESS)
    {
        HOST_CHECK(Bus->Header.Context == &Parent && Bus->Header.InterfaceReference && Bus->Header.InterfaceDereference);
        HOST_CHECK(Bus->Open && Bus->Close && Bus->Enter && Bus->Leave && Bus->Reset && Bus->Restart);
        Provider = *Bus;
        Bus->Header.InterfaceReference(Bus->Header.Context);
        HOST_CHECK(HostObjectReferences == References + 2);
        Bus->Header.InterfaceDereference(Bus->Header.Context);
        if (BadProvider)
            Bus->Close = NULL;
    }
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

PVOID NTAPI
MmMapIoSpace(PHYSICAL_ADDRESS Base, SIZE_T Bytes, MEMORY_CACHING_TYPE Cache)
{
    PVOID Cpu;
    HOST_CHECK(!KeReadStateMutex(&Owner.Mutex) && LiveMaps < RTL_NUMBER_OF(Maps));
    HOST_CHECK(Cache == (LiveMaps ? MmWriteCombined : MmNonCached));
    HOST_CHECK(Base.QuadPart >= Resources.Vram.Base.QuadPart && Bytes &&
               Base.QuadPart + Bytes <= Owner.Engine.Local.Cpu.Base.QuadPart);
    if (FailMap == LiveMaps + 1 || LiveMaps >= RTL_NUMBER_OF(Maps))
        return NULL;
    Cpu = calloc(1, Bytes);
    if (Cpu)
    {
        Maps[LiveMaps].Cpu = Cpu;
        Maps[LiveMaps].Base = Base;
        Maps[LiveMaps++].Bytes = Bytes;
    }
    return Cpu;
}

VOID NTAPI
MmUnmapIoSpace(PVOID Cpu, SIZE_T Bytes)
{
    HOST_CHECK(LiveMaps && !Owner.Engine.Copy.Queue && !PagingCpu && !KeReadStateMutex(&Owner.Mutex));
    if (LiveMaps)
    {
        --LiveMaps;
        HOST_CHECK(Maps[LiveMaps].Cpu == Cpu && Maps[LiveMaps].Bytes == Bytes);
        free(Cpu);
    }
}

PHYSICAL_ADDRESS NTAPI
MmGetPhysicalAddress(PVOID Cpu)
{
    PHYSICAL_ADDRESS Address;
    HOST_CHECK(Cpu == Words);
    Address.QuadPart = 0x40000000;
    return Address;
}

static PVOID NTAPI
AllocateDma(PDMA_ADAPTER Dma, ULONG Bytes, PPHYSICAL_ADDRESS Logical, BOOLEAN Cached)
{
    HOST_CHECK(Dma == &Adapter && Bytes == LG110_PAGING_DMA_BYTES && !Cached && !PagingCpu);
    HOST_CHECK(LiveMaps == 2 && Owner.Paging.Tables && !KeReadStateMutex(&Owner.Mutex));
    if (FailDma)
        return NULL;
    Logical->QuadPart = PagingBus;
    PagingCpu = calloc(1, Bytes);
    return PagingCpu;
}

static VOID NTAPI
FreeDma(PDMA_ADAPTER Dma, ULONG Bytes, PHYSICAL_ADDRESS Logical, PVOID Cpu, BOOLEAN Cached)
{
    HOST_CHECK(Dma == &Adapter && Bytes == LG110_PAGING_DMA_BYTES && !Cached);
    HOST_CHECK(Cpu && Cpu == PagingCpu && (ULONGLONG)Logical.QuadPart == PagingBus);
    HOST_CHECK(!Owner.Engine.Copy.Queue && LiveMaps == 2 && !KeReadStateMutex(&Owner.Mutex));
    free(Cpu);
    PagingCpu = NULL;
}

VOID
LgReleaseEngine(LG_ENGINE *Released)
{
    HOST_CHECK(Released == &Owner.Engine && Owner.Isolated && Owner.ReleasePending && !Owner.Client);
    HOST_CHECK(!Released->Online && !Released->Copy.Queue && !LiveMaps && !PagingCpu && !Owner.Paging.Tables);
    HOST_CHECK(!KeReadStateMutex(&Owner.Mutex) && HostObjectReferences == (Interleave == Retire));
    HOST_CHECK(!Owner.Recovering && !Lease.Count);
    ++Releases;
    RtlZeroMemory(Released, sizeof(*Released));
}

static NTSTATUS APIENTRY
Synchronize(HANDLE Handle, PKSYNCHRONIZE_ROUTINE Routine, PVOID Data, ULONG Message, PBOOLEAN Delivered)
{
    HostFail("Unexpected child interrupt synchronization");
}

static VOID APIENTRY
NotifyInterrupt(HANDLE Handle, IN_CONST_PDXGKARGCB_NOTIFY_INTERRUPT_DATA Event)
{
    HOST_CHECK(Handle == Dxgk.DeviceHandle && HostIrql == Resources.Irql);
    HOST_CHECK(Event->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED && Event->DmaCompleted.SubmissionFenceId);
    ++Notifications;
}

static BOOLEAN APIENTRY
QueueDpc(HANDLE Handle)
{
    HOST_CHECK(Handle == Dxgk.DeviceHandle && Notifications && HostIrql == Resources.Irql);
    return FALSE;
}

static VOID APIENTRY
NotifyDpc(HANDLE Handle)
{
    HOST_CHECK(Handle == Dxgk.DeviceHandle && KeGetCurrentIrql() == DISPATCH_LEVEL);
    ++Dpcs;
}

static PVOID APIENTRY
HandleData(const DXGKARGCB_GETHANDLEDATA *Request)
{
    HOST_CHECK(Request->Type == DXGK_HANDLE_ALLOCATION && !Request->Flags.Value);
    if (Request->hObject >= 71 && Request->hObject < 71 + RTL_NUMBER_OF(Allocations))
        return Allocations[Request->hObject - 71].hAllocation;
    return NULL;
}

static VOID
Setup(VOID)
{
    MmSystemRangeStart = (PVOID)(ULONG_PTR)0x10000;
    DrawRequested = TRUE;
    PageBytes = LG_PAGE_4K;
    StagingBytes = LG110_MMU_VRAM_BYTES_4K;
    Resources.Vector = 51;
    Resources.Affinity = 1;
    Resources.Irql = DISPATCH_LEVEL + 1;
    Resources.Shared = TRUE;
    HOST_CHECK(Run() == STATUS_SUCCESS && Engine.Online && Engine.Interrupt && Engine.VmVerified);
    KeInitializeMutex(&Owner.Mutex, 0);
    KeInitializeMutex(&PointerMutex, 0);
    ExInitializeRundownProtection(&Lease);
    /* The hardware mock keeps its original IRQ and MMIO context; ring IO points into the owner's copy. */
    Owner.Engine = Engine;
    Owner.Engine.Ring.Io = Owner.Engine.Graphics.Io = &Owner.Engine.Io;
    Owner.Engine.Adapter = &Adapter;
    Owner.Engine.Io.Read32 = EngineRead;
    Owner.Engine.Io.Write32 = EngineWrite;
    Owner.Engine.Firmware = (LGVRAM_CP_FIRMWARE){Firmware, LG110_CP_WORDS};
    Owner.Recovery = (LG110_ENGINE_REQUEST){&Owner, Reblank, Reopen, &Pdo, &Lease};
    Adapter.DmaOperations = &Operations;
    Operations.AllocateCommonBuffer = AllocateDma;
    Operations.FreeCommonBuffer = FreeDma;
    HOST_CHECK(Lg110FindVram(&Resources, &Engine.Config.Gop, NULL, 0, LG110_CURSOR_BYTES,
                            LG110_CURSOR_SLOT_BYTES, &Owner.Cursor) == STATUS_SUCCESS);
    Owner.Available = TRUE;
    Parent.DeviceExtension = &Owner;
    Pdo.DriverObject = &BusDriver;
    Pdo.StackSize = 1;
    BusDriver.MajorFunction[IRP_MJ_PNP] = QueryInterface;
    Dxgk.DeviceHandle = &Dxgk;
    Dxgk.Version = DXGKDDI_INTERFACE_VERSION_WDDM2_0;
    Dxgk.Size = sizeof(Dxgk);
    Dxgk.DxgkCbSynchronizeExecution = Synchronize;
    Dxgk.DxgkCbNotifyInterrupt = NotifyInterrupt;
    Dxgk.DxgkCbQueueDpc = QueueDpc;
    Dxgk.DxgkCbNotifyDpc = NotifyDpc;
    Dxgk.DxgkCbGetHandleData = HandleData;
}

static NTSTATUS
Start(PVOID Miniport)
{
    DXGK_START_INFO Info = {0};
    ULONG Sources = MAXULONG, Children = MAXULONG;
    NTSTATUS Status = Ddi.DxgkDdiStartDevice(Miniport, &Info, &Dxgk, &Sources, &Children);
    HOST_CHECK(!Sources && !Children && KeReadStateMutex(&Owner.Mutex) == 1);
    HOST_CHECK(HostCompletedIrps == Queries);
    return Status;
}

static VOID
CheckClosed(VOID)
{
    HOST_CHECK(!Owner.Client && !Owner.Engine.Copy.Queue && !Owner.Queue.Owner && !Owner.Segment.Engine);
    HOST_CHECK(!Owner.Paging.Cpu && !Owner.Paging.Tables && !PagingCpu && !LiveMaps);
    HOST_CHECK(!HostObjectReferences && HostPoolAllocations == HostPoolFrees + 1);
}

static VOID
CheckFailures(VOID)
{
    HostPoolFailAfter = 0;
    HOST_CHECK(Ddi.DxgkDdiAddDevice(&Pdo, &Context) == STATUS_INSUFFICIENT_RESOURCES && !Context);
    HOST_CHECK(Ddi.DxgkDdiAddDevice(&Pdo, &Context) == STATUS_SUCCESS && Context);
    HostPoolFailAfter = 0;
    HOST_CHECK(Start(Context) == STATUS_INSUFFICIENT_RESOURCES && !Queries);
    CheckClosed();
    BadVersion = TRUE;
    HOST_CHECK(Start(Context) == STATUS_INVALID_PARAMETER);
    BadVersion = FALSE;
    CheckClosed();
    BadProvider = TRUE;
    HOST_CHECK(Start(Context) == STATUS_DEVICE_CONFIGURATION_ERROR);
    BadProvider = FALSE;
    CheckClosed();
    Owner.Available = FALSE;
    HOST_CHECK(Start(Context) == STATUS_DEVICE_NOT_READY);
    Owner.Available = TRUE;
    CheckClosed();
    Owner.Recovery.Rundown = NULL;
    HOST_CHECK(Start(Context) == STATUS_DEVICE_NOT_READY);
    Owner.Recovery.Rundown = &Lease;
    CheckClosed();
    FailMap = 2;
    HOST_CHECK(Start(Context) == STATUS_INSUFFICIENT_RESOURCES);
    FailMap = 0;
    CheckClosed();
    HostPoolFailAfter = 1;
    HOST_CHECK(Start(Context) == STATUS_INSUFFICIENT_RESOURCES);
    CheckClosed();
    FailDma = TRUE;
    HOST_CHECK(Start(Context) == STATUS_INSUFFICIENT_RESOURCES);
    FailDma = FALSE;
    CheckClosed();
    PagingBus = 1ULL << 32;
    HOST_CHECK(Start(Context) == STATUS_INSUFFICIENT_RESOURCES);
    PagingBus = 0x80000000;
    CheckClosed();
    Owner.Engine.Config.SafePagePinned = FALSE;
    HOST_CHECK(Start(Context) == STATUS_DEVICE_NOT_READY);
    Owner.Engine.Config.SafePagePinned = TRUE;
    CheckClosed();
    Dxgk.DxgkCbNotifyDpc = NULL;
    HOST_CHECK(Start(Context) == STATUS_INVALID_PARAMETER);
    Dxgk.DxgkCbNotifyDpc = NotifyDpc;
    CheckClosed();
    HOST_CHECK(Ddi.DxgkDdiStopDevice(Context) == STATUS_SUCCESS);
    CheckClosed();
}

static VOID
CheckSegment(VOID)
{
    DXGKARG_QUERYADAPTERINFO Args = {0};
    DXGK_QUERYSEGMENTIN4 Input = {0};
    DXGK_QUERYSEGMENTOUT4 Output = {0};
    DXGK_SEGMENTDESCRIPTOR4 Desc = {0};

    Args.Type = DXGKQAITYPE_QUERYSEGMENT4;
    Args.pInputData = &Input;
    Args.InputDataSize = sizeof(Input);
    Args.pOutputData = &Output;
    Args.OutputDataSize = sizeof(Output);
    HOST_CHECK(Ddi.DxgkDdiQueryAdapterInfo(Context, &Args) == STATUS_SUCCESS && Output.NbSegment == 1);
    Output.pSegmentDescriptor = (BYTE *)&Desc;
    Output.SegmentDescriptorStride = sizeof(Desc);
    HOST_CHECK(Ddi.DxgkDdiQueryAdapterInfo(Context, &Args) == STATUS_SUCCESS);
    HOST_CHECK(Desc.Flags.CpuVisible && Desc.Flags.LocalBudgetGroup && !Desc.Flags.CacheCoherent);
    HOST_CHECK(Desc.CpuTranslatedAddress.QuadPart == Maps[1].Base.QuadPart && Desc.Size == Maps[1].Bytes);
    HOST_CHECK(Desc.CpuTranslatedAddress.QuadPart + Desc.Size == Maps[0].Base.QuadPart);
    HOST_CHECK(Desc.BaseAddress.QuadPart == (1LL << 48) + (Maps[1].Base.QuadPart - Resources.Vram.Base.QuadPart));
    HOST_CHECK(Output.PagingBufferSegmentId == LG110_COPY_SEGMENT_ID &&
               Output.PagingBufferSize == LG110_PAGING_IB_BYTES && Output.PagingBufferPrivateDataSize == sizeof(Private));
}

static VOID
CheckStarted(VOID)
{
    PVOID Other = NULL;
    ULONG Before = Queries;
    DXGKARG_GETNODEMETADATA Node;
    DXGKARG_BUILDPAGINGBUFFER Build = {0};
    DXGKARG_SUBMITCOMMANDVIRTUAL Submit = {0};

    Owner.Engine.InverseBlendVerified = TRUE;
    HOST_CHECK(Start(Context) == STATUS_SUCCESS && Queries == Before + 1);
    HOST_CHECK(Owner.Segment.Adapter.InverseBlendReady);
    HOST_CHECK(Owner.Client == Context && Owner.Engine.Copy.Queue == &Owner.Queue && HostObjectReferences == 1);
    if (!Owner.Client)
        return;
    HOST_CHECK(Owner.Segment.Adapter.GraphicsReady && Owner.Queue.Graphics == &Owner.Engine.Graphics);
    HOST_CHECK(Owner.Client->Submit.ParentInterrupt == Engine.Interrupt && Owner.Client->Objects.CopyReady);
    HOST_CHECK(Owner.Client->PagingDma.Cpu == PagingCpu && Owner.Client->PagingDma.Tables == Owner.Paging.Tables);
    HOST_CHECK(Owner.Client->Residency.Segment == Maps[1].Cpu && Owner.Queue.Cpu == Maps[0].Cpu);
    Owner.Recovery.Context = NULL;
    HOST_CHECK(Provider.Enter(&Parent, Owner.Client) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(Provider.Restart(&Parent, Owner.Client) == STATUS_DEVICE_NOT_READY);
    Owner.Recovery.Context = &Owner;
    HOST_CHECK(Start(Context) == STATUS_DEVICE_BUSY && Queries == Before + 1);
    HOST_CHECK(Ddi.DxgkDdiAddDevice(&Pdo, &Other) == STATUS_SUCCESS);
    HOST_CHECK(Start(Other) == STATUS_DEVICE_NOT_READY && Queries == Before + 2);
    HOST_CHECK(Ddi.DxgkDdiRemoveDevice(Other) == STATUS_SUCCESS && HostObjectReferences == 1);
    HOST_CHECK(Ddi.DxgkDdiGetNodeMetadata(Context, 0, &Node) == STATUS_SUCCESS && Node.GpuMmuSupported &&
               Node.EngineType == DXGK_ENGINE_TYPE_COPY);
    CheckSegment();
    Build.Operation = DXGK_OPERATION_FILL;
    Build.Fill.Destination.SegmentId = LG110_COPY_SEGMENT_ID;
    Build.Fill.FillSize = 4096;
    Build.Fill.FillPattern = 0x87654321;
    Build.pDmaBuffer = Words;
    Build.DmaSize = sizeof(Words);
    Build.hSystemContext = &Build;
    Build.DmaBufferGpuVirtualAddress = 0x100000;
    Build.pDmaBufferPrivateData = &Private;
    Build.DmaBufferPrivateDataSize = sizeof(Private);
    HOST_CHECK(Ddi.DxgkDdiBuildPagingBuffer(Context, &Build) == STATUS_SUCCESS && Build.pDmaBuffer == Words + 16);
    HOST_CHECK(Private.Ib.Cpu == Words && Private.Ib.Physical == 0x40000000 && Private.Ib.Bytes == sizeof(Words));
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Ddi.DxgkDdiSetPowerState(Context, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, PowerActionNone) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiBuildPagingBuffer(Context, &Build) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_INVALID_PARAMETER);
    Owner.Available = FALSE;
    HOST_CHECK(Ddi.DxgkDdiSetPowerState(Context, DISPLAY_ADAPTER_HW_ID, PowerDeviceD0, PowerActionNone) == STATUS_DEVICE_NOT_READY);
    Owner.Available = TRUE;
    HOST_CHECK(Ddi.DxgkDdiSetPowerState(Context, DISPLAY_ADAPTER_HW_ID, PowerDeviceD0, PowerActionNone) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_INVALID_PARAMETER);
    HostIrql = DISPATCH_LEVEL;
    HOST_CHECK(!Ddi.DxgkDdiInterruptRoutine(Context, 0));
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_INVALID_PARAMETER);
    Ddi.DxgkDdiResetDevice(Context);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_INVALID_PARAMETER);
}

static VOID
CheckRejectedFences(VOID)
{
    const ULONG Ids[] = {MAXULONG - 1, MAXULONG, 1, MAXULONG, 1, 0, 7, 5};
    const ULONG Expected[] = {MAXULONG - 1, MAXULONG, 1, 1, 1, 1, 7, 7};
    DXGKARG_SUBMITCOMMANDVIRTUAL Submit = {0};
    DXGKARG_QUERYCURRENTFENCE Fence = {0};
    ULONG Index;

    HOST_CHECK(Ddi.DxgkDdiSetPowerState(Context, DISPLAY_ADAPTER_HW_ID, PowerDeviceD0, PowerActionNone) == STATUS_SUCCESS);
    for (Index = 0; Index < RTL_NUMBER_OF(Ids); ++Index)
    {
        Submit.SubmissionFenceId = Ids[Index];
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_INVALID_PARAMETER);
        HOST_CHECK(Ddi.DxgkDdiQueryCurrentFence(Context, &Fence) == STATUS_SUCCESS && Fence.CurrentFence == Expected[Index]);
    }
    HOST_CHECK(!Notifications && !Dpcs && !Published);
}

static VOID
CheckRecoveryWindow(VOID)
{
    LG110_ENGINE_REQUEST Request = Owner.Recovery;
    volatile ULONG *Vram = Owner.Engine.Vram;
    ULONG Before = Drains;

    ExWaitForRundownProtectionRelease(&Lease);
    ExRundownCompleted(&Lease);
    HOST_CHECK(Ddi.DxgkDdiRestartFromTimeout(Context) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(!Owner.Recovering && Drains == Before);
    ExReInitializeRundownProtection(&Lease);
    for (Interleave = Rebind; Interleave <= Unmap; ++Interleave)
    {
        HOST_CHECK(Ddi.DxgkDdiRestartFromTimeout(Context) == STATUS_DEVICE_NOT_READY);
        HOST_CHECK(Blanks == 1 && Restores == 1 && !Writes && Drains == Before);
        HOST_CHECK(!Owner.Recovering && !Lease.Count && !Service && Owner.Engine.Halted);
        HOST_CHECK(KeReadStateMutex(&PointerMutex) == 1 && KeReadStateMutex(&Owner.Mutex) == 1);
        HOST_CHECK(Owner.Client->Submit.Phase == Lg110SubmitStopped && Owner.Engine.Copy.Queue == &Owner.Queue);
        Owner.Recovery = Request;
        Owner.Available = TRUE;
        Owner.Engine.Io.PowerState = PowerDeviceD0;
        Owner.Engine.Io.Context = &Engine;
        Owner.Engine.Vram = Vram;
    }
    Interleave = Normal;
}

static VOID
CheckRecovery(VOID)
{
    DXGKARG_CREATEPROCESS Process = {0};
    DXGKARG_CREATEDEVICE Device = {0};
    DXGKARG_CREATECONTEXT System = {0};
    DXGKARG_SETROOTPAGETABLE Root = {0};
    DXGKARG_SUBMITCOMMANDVIRTUAL Submit = {0};
    DXGKARG_BUILDPAGINGBUFFER Evict = {0};
    LG110_ALLOCATION LocalAllocation = {0};
    LG110_SUBMIT_STATE *State = &Owner.Client->Submit;
    LG_ENGINE *Gpu = &Owner.Engine;
    PULONGLONG Entries = Maps[1].Cpu;
    ULONGLONG Base = Owner.Segment.Adapter.Segment.DcAddress;
    PVOID Dma = PagingCpu;
    ULONG Before, FirstSequence;

    HOST_CHECK(Ddi.DxgkDdiRestartFromTimeout(Context) == STATUS_INVALID_DEVICE_STATE);
    Process.hDxgkProcess = &Process;
    Process.Flags.SystemProcess = 1;
    HOST_CHECK(Ddi.DxgkDdiCreateProcess(Context, &Process) == STATUS_SUCCESS);
    Device.hKmdProcess = Process.hKmdProcess;
    Device.Flags.SystemDevice = 1;
    HOST_CHECK(Ddi.DxgkDdiCreateDevice(Context, &Device) == STATUS_SUCCESS);
    System.Flags.SystemContext = System.Flags.VirtualAddressing = TRUE;
    System.EngineAffinity = 1;
    HOST_CHECK(Ddi.DxgkDdiCreateContext(Device.hDevice, &System) == STATUS_SUCCESS);
    Root.hContext = System.hContext;
    Root.Address.SegmentId = 1;
    Root.NumEntries = 1024;
    Ddi.DxgkDdiSetRootPageTable(Context, &Root);
    Entries[0] = Base + 8192 + 1;
    Entries[1024] = Base + 12288 + 1;
    Entries[1536 + 256] = Private.Ib.Physical + 9;
    Private.Ib.Context = System.hContext;
    Submit.hContext = System.hContext;
    Submit.Flags.Paging = TRUE;
    Submit.DmaBufferVirtualAddress = Private.Ib.Va;
    Submit.DmaBufferSize = Private.Ib.Bytes;
    Submit.pDmaBufferPrivateData = &Private;
    Submit.DmaBufferPrivateDataSize = sizeof(Private);
    Submit.SubmissionFenceId = 8;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_SUCCESS);
    HOST_CHECK(State->CompletedFence == 8 && Notifications == 1 && Published == 1 && State->DpcPending);
    HostIrql = DISPATCH_LEVEL;
    Ddi.DxgkDdiDpcRoutine(Context);
    HOST_CHECK(Dpcs == 1 && !State->DpcActive && !State->DpcPending);
    HOST_CHECK(Ddi.DxgkDdiResetFromTimeout(Context) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    LocalAllocation.Magic = LG110_ALLOCATION_TAG;
    LocalAllocation.SegmentId = 1;
    LocalAllocation.Layout.Bytes = LG_PAGE;
    Evict.Operation = DXGK_OPERATION_NOTIFY_RESIDENCY;
    Evict.NotifyResidency.hAllocation = &LocalAllocation;
    Evict.NotifyResidency.Resident = TRUE;
    Evict.NotifyResidency.PhysicalAddress.SegmentId = 1;
    Evict.NotifyResidency.PhysicalAddress.SegmentOffset = LG_PAGE;
    HOST_CHECK(Ddi.DxgkDdiBuildPagingBuffer(Context, &Evict) == STATUS_SUCCESS && LocalAllocation.ResidentLink.Flink);
    Submit.SubmissionFenceId = 9;
    Owner.Available = FALSE;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_SUCCESS);
    HOST_CHECK(State->Phase == Lg110SubmitNeedsReset && State->CompletedFence == 8 && Published == 1);
    HOST_CHECK(!State->Submission.PagingData && State->Submission.hKmdContext == System.hContext);
    Owner.Available = TRUE;
    Submit.SubmissionFenceId = 10;
    Submit.DmaBufferSize = 1;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(State->CompletedFence == 8 && State->Submission.SubmissionFenceId == 9);
    Submit.DmaBufferSize = Private.Ib.Bytes;
    StuckCp = TRUE;
    HOST_CHECK(Ddi.DxgkDdiResetFromTimeout(Context) == STATUS_IO_DEVICE_ERROR);
    HOST_CHECK(!Owner.Segment.Adapter.InverseBlendReady);
    HOST_CHECK(!Service && !Gpu->Online && !Gpu->Halted && Gpu->Copy.Queue && PagingCpu == Dma);
    HOST_CHECK(State->Submission.hKmdContext == System.hContext && State->Phase == Lg110SubmitNeedsReset);
    StuckCp = FALSE;
    HOST_CHECK(Ddi.DxgkDdiResetFromTimeout(Context) == STATUS_SUCCESS);
    HOST_CHECK(Gpu->Halted && !Service && !State->ParentInterrupt && State->Phase == Lg110SubmitStopped);
    HOST_CHECK(!State->Submission.hKmdContext && !Registers[0x80 / 4] && !Gpu->Online && Drains >= 2);
    Before = Writes;
    HOST_CHECK(Ddi.DxgkDdiBuildPagingBuffer(Context, &Evict) == STATUS_DEVICE_NOT_READY);
    Evict.NotifyResidency.Resident = FALSE;
    HOST_CHECK(Ddi.DxgkDdiBuildPagingBuffer(Context, &Evict) == STATUS_SUCCESS && !LocalAllocation.ResidentLink.Flink);
    Evict = (DXGKARG_BUILDPAGINGBUFFER){0};
    Evict.Operation = DXGK_OPERATION_TRANSFER;
    Evict.Transfer.hAllocation = &LocalAllocation;
    HOST_CHECK(Ddi.DxgkDdiBuildPagingBuffer(Context, &Evict) == STATUS_SUCCESS && Writes == Before);
    Owner.Recovery.Context = NULL;
    HOST_CHECK(Ddi.DxgkDdiRestartFromTimeout(Context) == STATUS_DEVICE_NOT_READY && Writes == Before);
    Owner.Recovery.Context = &Owner;
    Firmware[4] ^= 1;
    HOST_CHECK(Ddi.DxgkDdiRestartFromTimeout(Context) == STATUS_INVALID_IMAGE_HASH && Writes == Before);
    Firmware[4] ^= 1;
    FailBlank = TRUE;
    HOST_CHECK(Ddi.DxgkDdiRestartFromTimeout(Context) == STATUS_DEVICE_BUSY && !Restores);
    HOST_CHECK(!Lease.Count && !Owner.Recovering);
    FailBlank = FALSE;
    CheckRecoveryWindow();
    RejectPointer = TRUE;
    Registers[0x38 / 4] = 32;
    HOST_CHECK(Ddi.DxgkDdiRestartFromTimeout(Context) == STATUS_DEVICE_BUSY && Restores == 1);
    RejectPointer = FALSE;
    FailConnect = TRUE;
    HOST_CHECK(Ddi.DxgkDdiRestartFromTimeout(Context) == STATUS_INSUFFICIENT_RESOURCES && Restores == 1);
    HOST_CHECK(!Gpu->Online && !Service && Gpu->Halted && State->Phase == Lg110SubmitStopped);
    FailConnect = FALSE;
    FailRestore = TRUE;
    HOST_CHECK(Ddi.DxgkDdiRestartFromTimeout(Context) == STATUS_IO_DEVICE_ERROR && Restores == 1);
    HOST_CHECK(!Gpu->Online && !Service && Gpu->Halted && State->Phase == Lg110SubmitStopped);
    FailRestore = FALSE;
    Interleave = MouseUpload;
    KeWaitForSingleObject(&PointerMutex, Executive, KernelMode, FALSE, NULL);
    HOST_CHECK(Ddi.DxgkDdiRestartFromTimeout(Context) == STATUS_SUCCESS);
    Interleave = Normal;
    HOST_CHECK(!Owner.Recovering && !Lease.Count && KeReadStateMutex(&PointerMutex) == 1);
    HOST_CHECK(Gpu->Online && Gpu->VmVerified && Gpu->DrawVerified && Service && State->ParentInterrupt == Gpu->Interrupt);
    HOST_CHECK(Gpu->Graphics.GfxVerified && Owner.Segment.Adapter.GraphicsReady && Directories == 4 && VmCopies == 2);
    HOST_CHECK(!Gpu->InverseBlendVerified && !Owner.Segment.Adapter.InverseBlendReady);
    HOST_CHECK(DrawCount == 2 && State->CompletedFence == 8 && State->Phase == Lg110SubmitReady && !State->LastSequence);
    HOST_CHECK(Gpu->Copy.Queue == &Owner.Queue && LiveMaps == 2 && PagingCpu == Dma && Maps[1].Cpu == Entries);
    HOST_CHECK(Owner.Client->Objects.ObjectCount == 3 && Owner.Client->Queue == &Owner.Queue && HostObjectReferences == 1);
    if (!Gpu->Online)
        return;
    Submit.SubmissionFenceId = 10;
    DropFence = TRUE;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_SUCCESS && Published == 2);
    HOST_CHECK(State->Phase == Lg110SubmitNeedsReset && !Gpu->Online && !Gpu->Halted && Gpu->Ring.VmFlushPending);
    HOST_CHECK(Ddi.DxgkDdiResetFromTimeout(Context) == STATUS_IO_DEVICE_ERROR && PagingCpu == Dma && !Service);
    HOST_CHECK(State->CompletedFence == 8 && Notifications == 1 && LiveMaps == 2 && Gpu->Copy.Queue);
    DropFence = FALSE;
    Gpu->Ring.Memory.Fence.Cpu[2] = Gpu->Ring.Sequence;
    HOST_CHECK(Ddi.DxgkDdiResetFromTimeout(Context) == STATUS_SUCCESS && Gpu->Halted);
    HOST_CHECK(Ddi.DxgkDdiRestartFromTimeout(Context) == STATUS_SUCCESS && Gpu->Online);
    Submit.SubmissionFenceId = 11;
    SkipSync = TRUE;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_SUCCESS && Published == 3);
    HOST_CHECK(State->Phase == Lg110SubmitNotifyPending && State->CompletedFence == 8);
    FirstSequence = State->LastSequence;
    HOST_CHECK(FirstSequence != 0);
    SkipSync = FALSE;
    Submit.SubmissionFenceId = 10;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(State->CompletedFence == 11 && Published == 3);
    Submit.SubmissionFenceId = 12;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_SUCCESS && Published == 4);
    HOST_CHECK(State->CompletedFence == 12 && Notifications == 3 && State->DpcPending);
    HOST_CHECK(Ddi.DxgkDdiResetFromTimeout(Context) == STATUS_SUCCESS && !State->DpcPending);
    HostIrql = DISPATCH_LEVEL;
    Ddi.DxgkDdiDpcRoutine(Context);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Dpcs == 1 && !State->DpcActive);
    HOST_CHECK(Ddi.DxgkDdiRestartFromTimeout(Context) == STATUS_SUCCESS && Gpu->Online);
    HOST_CHECK(Ddi.DxgkDdiSetPowerState(Context, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, PowerActionNone) == STATUS_SUCCESS);
    KeWaitForSingleObject(&Owner.Mutex, Executive, KernelMode, FALSE, NULL);
    LgQuiesceEngine(Gpu, TRUE);
    KeReleaseMutex(&Owner.Mutex, FALSE);
    HOST_CHECK(!Service && Gpu->Halted);
    HOST_CHECK(Ddi.DxgkDdiSetPowerState(Context, DISPLAY_ADAPTER_HW_ID, PowerDeviceD0, PowerActionNone) == STATUS_SUCCESS);
    HOST_CHECK(Gpu->Online && Service && State->ParentInterrupt == Gpu->Interrupt && State->CompletedFence == 12);
    KeWaitForSingleObject(&Owner.Mutex, Executive, KernelMode, FALSE, NULL);
    LgQuiesceEngine(Gpu, TRUE);
    KeReleaseMutex(&Owner.Mutex, FALSE);
    State->LastGraphicsSequence = State->LastSequence = FirstSequence;
    State->ParentInterrupt = NULL;
    Interleave = MouseUpload;
    KeWaitForSingleObject(&PointerMutex, Executive, KernelMode, FALSE, NULL);
    Submit.SubmissionFenceId = 13;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_SUCCESS);
    Interleave = Normal;
    HOST_CHECK(Service && Gpu->Online && State->ParentInterrupt == Gpu->Interrupt && State->CompletedFence == 13);
    HOST_CHECK(State->LastSequence == FirstSequence && !State->LastGraphicsSequence && !Owner.Recovering && !Lease.Count);
    HOST_CHECK(Published == 5 && Notifications == 4 && State->DpcPending && State->Phase == Lg110SubmitReady);
    HOST_CHECK(Ddi.DxgkDdiDestroyContext(System.hContext) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiDestroyDevice(Device.hDevice) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiDestroyProcess(Context, Process.hKmdProcess) == STATUS_SUCCESS);
}

static VOID
CheckStop(VOID)
{
    LG110_RENDER *Render = Owner.Client;
    DXGKARG_CREATEPROCESS Process = {0};
    ULONG Index;

    Render->Submit.DpcPending = 1;
    HOST_CHECK(Ddi.DxgkDdiStopDevice(Context) == STATUS_SUCCESS);
    HOST_CHECK(!Owner.Client && !LiveMaps && !PagingCpu && !HostObjectReferences);
    HostIrql = DISPATCH_LEVEL;
    Ddi.DxgkDdiDpcRoutine(Context);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Dpcs == 1 && !Render->Submit.DpcPending && !Render->Submit.DpcActive);
    HOST_CHECK(Ddi.DxgkDdiStopDevice(Context) == STATUS_SUCCESS && !Render->Submit.ParentInterrupt);
    HOST_CHECK(!Render->PagingDma.Cpu && !Render->PagingDma.Tables);
    HOST_CHECK(Ddi.DxgkDdiStopDevice(Context) == STATUS_SUCCESS);
    CheckClosed();
    HOST_CHECK(Start(Context) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiResetFromTimeout(Context) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiStopDevice(Context) == STATUS_SUCCESS && Owner.Engine.Halted);
    CheckClosed();
    Interleave = Rebind;
    HOST_CHECK(Start(Context) == STATUS_DEVICE_NOT_READY && Restores == 1 && !Writes);
    CheckClosed();
    Interleave = Normal;
    HOST_CHECK(Start(Context) == STATUS_SUCCESS && Service && Owner.Engine.Online);
    if (!Owner.Client)
        return;
    Process.hDxgkProcess = &Process;
    HOST_CHECK(Ddi.DxgkDdiCreateProcess(Context, &Process) == STATUS_SUCCESS && Process.hKmdProcess);
    for (Index = 0; Index < 32; ++Index)
    {
        DXGKARG_CREATEDEVICE Device = {0};
        DXGKARG_CREATECONTEXT User = {0};
        Device.hDevice = &Device;
        Device.hKmdProcess = Process.hKmdProcess;
        HOST_CHECK(Ddi.DxgkDdiCreateDevice(Context, &Device) == STATUS_SUCCESS);
        User.hContext = &User;
        User.EngineAffinity = 1;
        User.Flags.VirtualAddressing = TRUE;
        HOST_CHECK(Ddi.DxgkDdiCreateContext(Device.hDevice, &User) == STATUS_SUCCESS);
        if (Index & 1)
            HOST_CHECK(Ddi.DxgkDdiDestroyDevice(Device.hDevice) == STATUS_SUCCESS);
    }
    HOST_CHECK(Render->Objects.ObjectCount == 65);
    HOST_CHECK(Ddi.DxgkDdiStopDevice(Context) == STATUS_SUCCESS && !HostObjectReferences);
    HOST_CHECK(Render->Objects.ObjectCount == 65);
    HOST_CHECK(Start(Context) == STATUS_DEVICE_BUSY);
    HostPoolFailAfter = 0;
    HOST_CHECK(Ddi.DxgkDdiRemoveDevice(Context) == STATUS_SUCCESS);
    HOST_CHECK(!HostPoolFailAfter && HostPoolAllocations == HostPoolFrees && !HostObjectReferences);
    HostPoolFailAfter = -1;
    Context = NULL;
    HOST_CHECK(Ddi.DxgkDdiAddDevice(&Pdo, &Context) == STATUS_SUCCESS);
}

static VOID
LeaveLiveObjects(BOOLEAN Detach)
{
    DXGKARG_CREATEPROCESS Process = {0};
    DXGKARG_CREATEDEVICE Device = {0};
    DXGKARG_CREATECONTEXT User = {0};
    DXGKARG_CREATEALLOCATION Create = {0};
    DXGKARG_OPENALLOCATION Open = {0};
    DXGK_OPENALLOCATIONINFO Bindings[RTL_NUMBER_OF(Allocations)] = {0};
    DXGKARG_CLOSEALLOCATION Close = {0};
    DXGKARG_DESTROYALLOCATION Destroy = {0};
    DXGKARG_BUILDPAGINGBUFFER Paging = {0};
    DXGKARG_SETROOTPAGETABLE Root = {0};
    DXGKARG_SUBMITCOMMANDVIRTUAL Submit = {0};
    DXGK_PTE Pte = {0};
    ULONG Packet[16];
    LG110_LAYOUT Layout = {LG110_LAYOUT_BGRA8, 64, 64, 256, LG110_LAYOUT_PAGE};
    ULONG Index, Outstanding;

    Process.hDxgkProcess = &Process;
    HOST_CHECK(Ddi.DxgkDdiCreateProcess(Context, &Process) == STATUS_SUCCESS);
    Device.hKmdProcess = Process.hKmdProcess;
    Device.hDevice = &Device;
    HOST_CHECK(Ddi.DxgkDdiCreateDevice(Context, &Device) == STATUS_SUCCESS);
    User.hContext = &User;
    User.Flags.VirtualAddressing = TRUE;
    User.EngineAffinity = 1;
    HOST_CHECK(Ddi.DxgkDdiCreateContext(Device.hDevice, &User) == STATUS_SUCCESS);
    RtlZeroMemory(Allocations, sizeof(Allocations));
    Create.NumAllocations = Open.NumAllocations = RTL_NUMBER_OF(Allocations);
    Create.pAllocationInfo = Allocations;
    Open.pOpenAllocation = Bindings;
    for (Index = 0; Index < Create.NumAllocations; ++Index)
    {
        Allocations[Index].pPrivateDriverData = Bindings[Index].pPrivateDriverData = &Layout;
        Allocations[Index].PrivateDriverDataSize = Bindings[Index].PrivateDriverDataSize = sizeof(Layout);
        Bindings[Index].hAllocation = 71 + Index;
    }
    Outstanding = HostPoolAllocations - HostPoolFrees;
    for (Index = 0; Index <= Create.NumAllocations; ++Index)
    {
        Allocations[0].hAllocation = &Create;
        HostPoolFailAfter = Index;
        HOST_CHECK(Ddi.DxgkDdiCreateAllocation(Context, &Create) == STATUS_NO_MEMORY);
        HOST_CHECK(!Allocations[0].hAllocation);
        HOST_CHECK(HostPoolAllocations - HostPoolFrees == Outstanding);
    }
    Destroy.NumAllocations = Close.NumAllocations = 1;
    Destroy.pAllocationList = &Allocations[0].hAllocation;
    Close.pOpenHandleList = &Bindings[0].hDeviceSpecificAllocation;
    Create.NumAllocations = Open.NumAllocations = 1;
    for (Index = 0; Index < 32; ++Index)
    {
        Allocations[0].FlagsWddm2.Value = 0;
        HOST_CHECK(Ddi.DxgkDdiCreateAllocation(Context, &Create) == STATUS_SUCCESS);
        HOST_CHECK(Ddi.DxgkDdiOpenAllocation(Device.hDevice, &Open) == STATUS_SUCCESS);
        HOST_CHECK(Ddi.DxgkDdiCloseAllocation(Device.hDevice, &Close) == STATUS_SUCCESS);
        HOST_CHECK(Ddi.DxgkDdiDestroyAllocation(Context, &Destroy) == STATUS_SUCCESS);
        HOST_CHECK(HostPoolAllocations - HostPoolFrees == Outstanding);
    }
    Allocations[0].FlagsWddm2.Value = 0;
    Create.NumAllocations = Open.NumAllocations = RTL_NUMBER_OF(Allocations);
    HOST_CHECK(Ddi.DxgkDdiCreateAllocation(Context, &Create) == STATUS_SUCCESS);
    Outstanding = HostPoolAllocations - HostPoolFrees;
    for (Index = 0; Index <= Open.NumAllocations; ++Index)
    {
        Bindings[0].hDeviceSpecificAllocation = &Open;
        HostPoolFailAfter = Index;
        HOST_CHECK(Ddi.DxgkDdiOpenAllocation(Device.hDevice, &Open) == STATUS_NO_MEMORY);
        HOST_CHECK(!Bindings[0].hDeviceSpecificAllocation);
        HOST_CHECK(HostPoolAllocations - HostPoolFrees == Outstanding);
        HOST_CHECK(!((LG110_ALLOCATION *)Allocations[0].hAllocation)->OpenCount);
    }
    HOST_CHECK(Ddi.DxgkDdiOpenAllocation(Device.hDevice, &Open) == STATUS_SUCCESS);
    Destroy.pAllocationList = &Allocations[1].hAllocation;
    Close.pOpenHandleList = &Bindings[1].hDeviceSpecificAllocation;
    HOST_CHECK(Ddi.DxgkDdiDestroyAllocation(Context, &Destroy) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Ddi.DxgkDdiCloseAllocation(Device.hDevice, &Close) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiDestroyAllocation(Context, &Destroy) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiCloseAllocation(Device.hDevice, &Close) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Ddi.DxgkDdiDestroyAllocation(Context, &Destroy) == STATUS_INVALID_PARAMETER);
    Paging.Operation = DXGK_OPERATION_NOTIFY_RESIDENCY;
    Paging.NotifyResidency.hAllocation = Allocations[0].hAllocation;
    Paging.NotifyResidency.Resident = TRUE;
    Paging.NotifyResidency.PhysicalAddress.SegmentId = 1;
    Paging.NotifyResidency.PhysicalAddress.SegmentOffset = 0x4000;
    HOST_CHECK(Ddi.DxgkDdiBuildPagingBuffer(Context, &Paging) == STATUS_SUCCESS);
    RtlZeroMemory(&Paging, sizeof(Paging));
    Paging.Operation = DXGK_OPERATION_UPDATE_PAGE_TABLE;
    Paging.pDmaBuffer = Packet;
    Paging.DmaSize = sizeof(Packet);
    Paging.UpdatePageTable.UpdateMode = DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;
    Paging.UpdatePageTable.PageTableAddress.GpuPhysical.SegmentId = 1;
    Paging.UpdatePageTable.PageTableAddress.GpuPhysical.SegmentOffset = 0x3000;
    Paging.UpdatePageTable.hProcess = Process.hKmdProcess;
    Paging.UpdatePageTable.hAllocation = Allocations[0].hAllocation;
    Paging.UpdatePageTable.FirstPteVirtualAddress = 1ULL << 32;
    Paging.UpdatePageTable.NumPageTableEntries = 1;
    Paging.UpdatePageTable.pPageTableEntries = &Pte;
    Pte.Valid = Pte.Segment = 1;
    Pte.PageAddress = 4;
    HOST_CHECK(Ddi.DxgkDdiBuildPagingBuffer(Context, &Paging) == STATUS_SUCCESS);
    HOST_CHECK(!IsListEmpty(&Owner.Client->Residency.Processes));
    if (Detach)
    {
        HOST_CHECK(Ddi.DxgkDdiDestroyDevice(Device.hDevice) == STATUS_SUCCESS);
        HOST_CHECK(Ddi.DxgkDdiDestroyProcess(Context, Process.hKmdProcess) == STATUS_SUCCESS);
    }
    else
    {
        Root.hContext = User.hContext;
        Root.Address.SegmentId = 1;
        Root.NumEntries = 1024;
        Ddi.DxgkDdiSetRootPageTable(Context, &Root);
        Submit.hContext = User.hContext;
        Submit.DmaBufferVirtualAddress = Paging.UpdatePageTable.FirstPteVirtualAddress;
        Submit.DmaBufferSize = sizeof(Packet);
        Submit.SubmissionFenceId = 1;
        Owner.Available = FALSE;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(Context, &Submit) == STATUS_SUCCESS);
        HOST_CHECK(Owner.Client->Submit.Phase == Lg110SubmitNeedsReset);
        HOST_CHECK(Ddi.DxgkDdiDestroyContext(User.hContext) == STATUS_SUCCESS);
    }
    HOST_CHECK(Owner.Client->Objects.ObjectCount == 3);
    RtlZeroMemory(&Process, sizeof(Process));
    RtlZeroMemory(&Device, sizeof(Device));
    RtlZeroMemory(&User, sizeof(User));
    Process.hDxgkProcess = &Process;
    Process.Flags.SystemProcess = TRUE;
    HOST_CHECK(Ddi.DxgkDdiCreateProcess(Context, &Process) == STATUS_SUCCESS);
    Device.hKmdProcess = Process.hKmdProcess;
    Device.Flags.SystemDevice = TRUE;
    HOST_CHECK(Ddi.DxgkDdiCreateDevice(Context, &Device) == STATUS_SUCCESS);
    User.Flags.SystemContext = User.Flags.VirtualAddressing = TRUE;
    User.EngineAffinity = 1;
    HOST_CHECK(Ddi.DxgkDdiCreateContext(Device.hDevice, &User) == STATUS_SUCCESS);
    HOST_CHECK(Owner.Client->Objects.ObjectCount == 6);
}

static VOID
CheckParentRemoval(VOID)
{
    HOST_CHECK(Start(Context) == STATUS_SUCCESS);
    LeaveLiveObjects(TRUE);
    HostPoolFailAfter = 0;
    HOST_CHECK(Ddi.DxgkDdiRemoveDevice(Context) == STATUS_SUCCESS);
    HOST_CHECK(!HostObjectReferences && HostPoolAllocations == HostPoolFrees && !HostPoolFailAfter);
    HostPoolFailAfter = -1;
    Context = NULL;
    HOST_CHECK(Ddi.DxgkDdiAddDevice(&Pdo, &Context) == STATUS_SUCCESS);
    HOST_CHECK(Start(Context) == STATUS_SUCCESS);
    LeaveLiveObjects(FALSE);
    KeWaitForSingleObject(&Owner.Mutex, Executive, KernelMode, FALSE, NULL);
    LgQuiesceEngine(&Owner.Engine, FALSE);
    KeReleaseMutex(&Owner.Mutex, FALSE);
    HOST_CHECK(!Owner.Engine.Halted && !Service);
    HOST_CHECK(Ddi.DxgkDdiStopDevice(Context) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LiveMaps == 2 && PagingCpu && HostObjectReferences == 1 && Owner.Client == Context);
    HOST_CHECK(Ddi.DxgkDdiRemoveDevice(Context) == STATUS_SUCCESS);
    HOST_CHECK(Owner.ReleasePending && !Owner.Isolated && !Releases && Owner.Engine.Copy.Queue == &Owner.Queue);
    HOST_CHECK(!Owner.Client && !HostObjectReferences && LiveMaps == 2 && PagingCpu);
    KeWaitForSingleObject(&Owner.Mutex, Executive, KernelMode, FALSE, NULL);
    LgRetireOwner(&Owner);
    KeReleaseMutex(&Owner.Mutex, FALSE);
    HOST_CHECK(Releases == 1 && !Owner.Client && !Owner.ReleasePending && !Owner.Isolated);
    HOST_CHECK(!LiveMaps && !PagingCpu && !HostObjectReferences && HostPoolAllocations == HostPoolFrees);

    Setup();
    HOST_CHECK(Ddi.DxgkDdiAddDevice(&Pdo, &Context) == STATUS_SUCCESS);
    KeWaitForSingleObject(&Owner.Mutex, Executive, KernelMode, FALSE, NULL);
    LgQuiesceEngine(&Owner.Engine, TRUE);
    KeReleaseMutex(&Owner.Mutex, FALSE);
    Interleave = Retire;
    HOST_CHECK(Start(Context) == STATUS_DEVICE_NOT_READY && !Writes && Restores == 1);
    HOST_CHECK(Releases == 2 && !Owner.ReleasePending && !Owner.Recovering && !Lease.Count);
    HOST_CHECK(Ddi.DxgkDdiRemoveDevice(Context) == STATUS_SUCCESS);
    HOST_CHECK(!HostObjectReferences && HostPoolAllocations == HostPoolFrees);
}

int main(void)
{
    const char *Path = getenv("LG110_CP_IMAGE");
    FILE *File;
    size_t Bytes;
    if (!Path)
        return 77;
    File = fopen(Path, "rb");
    if (!File)
        return 1;
    Bytes = fread(Firmware, 1, sizeof(Firmware), File);
    if (fclose(File) || Bytes != sizeof(Firmware))
        return 1;
    Setup();
    HOST_CHECK(DriverEntry(&Driver, &Registry) == STATUS_SUCCESS);
    HOST_CHECK(DxgkInitDataCoreHasRequiredMembers(&Ddi, sizeof(Ddi)));
    HOST_CHECK(Ddi.DxgkDdiBuildPagingBuffer && Ddi.DxgkDdiSubmitCommandVirtual && Ddi.DxgkDdiGetNodeMetadata &&
               Ddi.DxgkDdiQueryAdapterInfo && Ddi.DxgkDdiCreateProcess && Ddi.DxgkDdiDestroyProcess);
    if (HostCheckFailures)
        return HOST_CHECK_DONE();
    CheckFailures();
    CheckStarted();
    HOST_CHECK(Ddi.DxgkDdiResetFromTimeout && Ddi.DxgkDdiRestartFromTimeout);
    if (HostCheckFailures)
        return HOST_CHECK_DONE();
    CheckRejectedFences();
    CheckRecovery();
    if (HostCheckFailures)
        return HOST_CHECK_DONE();
    CheckStop();
    if (HostCheckFailures)
        return HOST_CHECK_DONE();
    CheckParentRemoval();
    Ddi.DxgkDdiUnload();
    return HOST_CHECK_DONE();
}
