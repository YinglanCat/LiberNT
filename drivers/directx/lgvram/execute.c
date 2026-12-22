/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Publish LG110 queue storage and verify DMA and isolated graphics writeback
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "engine.h"
#include "../lg110/copy.h"
#include "../lg110/vm.h"

#define LG_DRAW_STORAGE_VA 0x100100000ULL
#define LG_DRAW_TARGET_VA 0x100200000ULL
#define LG_DRAW_STORAGE_OFFSET (7u * LG_PAGE)
#define LG_DRAW_TARGET_OFFSET (LG_DRAW_STORAGE_OFFSET + LG110_DRAW_STORAGE + LG_PAGE)

C_ASSERT(LG_PAGE == LG110_CODE_PAGE && LG_PAGE == LG110_VM_PAGE_BYTES);
C_ASSERT(LG_PAGE == LG110_CURSOR_SLOT_BYTES && LG110_IH_BYTES <= LG_PAGE);
C_ASSERT(LG_VM_OFFSET + LG_VM_BYTES <= LG_LOCAL_BYTES);
C_ASSERT(LG_VM_BYTES_4K <= LG110_MMU_VRAM_BYTES_4K);
C_ASSERT(LG110_MMU_VRAM_BYTES_4K == LG_GART_BYTES_4K / LG_PAGE_4K * sizeof(ULONGLONG) + 65536);
C_ASSERT(LG110_MMU_VRAM_BYTES_16K == LG_GART_BYTES / LG_PAGE * sizeof(ULONGLONG) + 65536);
C_ASSERT(LG_VM_BYTES <= LG110_MMU_VRAM_BYTES_16K);
C_ASSERT(LG110_DRAW_STORAGE <= LG110_MMU_VRAM_BYTES_16K);
C_ASSERT(LG_DRAW_TARGET_OFFSET + LG110_DRAW_TARGET + 2 * LG_PAGE == LG_DRAW_BYTES);

static LG110_PLACEMENT
LgSlice(const LG110_PLACEMENT *Allocation, ULONG Offset, ULONG Bytes)
{
    LG110_PLACEMENT Slice = *Allocation;
    Slice.Cpu.Base.QuadPart += Offset;
    Slice.Cpu.Length = Bytes;
    Slice.Offset += Offset;
    Slice.DcAddress += Offset;
    return Slice;
}

static NTSTATUS
LgStageBuffer(const LG110_GART_STAGING *Table, ULONG Va, ULONGLONG Dma, ULONG Bytes, BOOLEAN Writable)
{
    ULONGLONG Pages[LG_PAGE / LG_PAGE_4K];
    ULONG Count = (Bytes + Table->GpuPageBytes - 1) / Table->GpuPageBytes;
    ULONG Index;

    if (!Count || Count > RTL_NUMBER_OF(Pages))
        return STATUS_INVALID_PARAMETER;
    for (Index = 0; Index < Count; ++Index)
        Pages[Index] = Dma + Index * Table->GpuPageBytes;
    return Lg110StageGartPtes(Table, Va, Pages, Count, Writable);
}

static NTSTATUS
LgPrepareQueue(LG_ENGINE *Engine, PULONGLONG Staging, LG110_XDMA_MEMORY *Memory,
               LG110_XDMA_MEMORY *Graphics)
{
    LG110_MMU_CONFIG *Config = &Engine->Config;
    ULONG PageBytes = Config->GpuPageBytes;
    ULONG GartBytes = PageBytes == LG_PAGE_4K ? LG_GART_BYTES_4K : LG_GART_BYTES;
    LG110_GART_STAGING Table = {Staging, GartBytes / PageBytes, PageBytes, 32};
    LG110_XDMA_BUFFER *Buffers[] = {&Memory->Ring, &Memory->Ib, &Memory->Fence};
    LG110_XDMA_BUFFER *GfxBuffers[] = {&Graphics->Ring, &Graphics->Ib, &Graphics->Fence};
    ULONGLONG Bus = Engine->Logical.QuadPart;
    ULONG Padding = (ULONG)(0ULL - Bus) & (LG_PAGE - 1);
    ULONG Index;
    NTSTATUS Status;

    if ((Engine->CommonBytes != LG_COMMON_BYTES && Engine->CommonBytes != LG_DRAW_BYTES) ||
        ((Engine->VerifyGraphics || PageBytes == LG_PAGE_4K) && Engine->CommonBytes != LG_DRAW_BYTES) ||
        !Engine->Common || ((ULONG_PTR)Engine->Common & 3) || !Bus ||
        Bus > (1ULL << 32) - Engine->CommonBytes || (Bus & 3))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Config->SafePageDma = Bus + Padding;
    Config->SafePagePinned = TRUE;
    Config->DmaBits = Table.DmaBits;
    RtlZeroMemory(Engine->Common, Engine->CommonBytes);
    RtlFillMemory(Engine->Common + Padding, LG_PAGE, 0xdd);
    RtlZeroMemory(Staging, (SIZE_T)Config->Table.Cpu.Length);
    for (Index = 0; Index < RTL_NUMBER_OF(Buffers); ++Index)
    {
        ULONG Offset = (Index + 1) * LG_PAGE;
        Status = LgStageBuffer(&Table, Offset, Config->SafePageDma + Offset, PageBytes, TRUE);
        if (Status != STATUS_SUCCESS)
            return Status;
        Buffers[Index]->Cpu = (PULONG)(Engine->Common + Padding + Offset);
        Buffers[Index]->GpuAddress = Offset;
        Buffers[Index]->Bytes = PageBytes;
    }
    Engine->Upload.Cpu = (PULONG)(Engine->Common + Padding + 5 * LG_PAGE);
    Engine->Upload.GpuAddress = 4 * LG_PAGE;
    Engine->Upload.Bytes = LG_PAGE;
    Status = LgStageBuffer(&Table, Engine->Upload.GpuAddress, Config->SafePageDma + 5 * LG_PAGE,
                           Engine->Upload.Bytes, FALSE);
    if (Status != STATUS_SUCCESS)
        return Status;
    Status = LgStageBuffer(&Table, 5 * LG_PAGE, Config->SafePageDma + 6 * LG_PAGE,
                           RTL_NUMBER_OF(GfxBuffers) * LG_PAGE_4K, TRUE);
    if (Status != STATUS_SUCCESS)
        return Status;
    for (Index = 0; Index < RTL_NUMBER_OF(GfxBuffers); ++Index)
    {
        ULONG Offset = Index * LG_PAGE_4K;
        GfxBuffers[Index]->Cpu = (PULONG)(Engine->Common + Padding + 6 * LG_PAGE + Offset);
        GfxBuffers[Index]->GpuAddress = 5 * LG_PAGE + Offset;
        GfxBuffers[Index]->Bytes = LG_PAGE_4K;
    }
    Graphics->GartBytes = GartBytes;
    Graphics->BusMasterEnabled = TRUE;
    Graphics->DmaCoherent = TRUE;
    Memory->GartBytes = GartBytes;
    Memory->BusMasterEnabled = TRUE;
    Memory->DmaCoherent = TRUE;
    return STATUS_SUCCESS;
}

static BOOLEAN NTAPI
LgInterrupt(PKINTERRUPT Interrupt, PVOID Context)
{
    LG_ENGINE *Engine = Context;
    UNREFERENCED_PARAMETER(Interrupt);
    return Lg110ServiceIh(&Engine->Io, Engine->Vectors, &Engine->Ih);
}

static BOOLEAN NTAPI
LgSampleInterrupts(PVOID Context)
{
    LG_ENGINE *Engine = Context;
    LgInterrupt(NULL, Engine);
    Engine->InterruptWriteIndex = Engine->Ih.RawWriteIndex;
    Engine->InterruptStatus = Engine->Ih.Failure;
    return TRUE;
}

static NTSTATUS
LgInitializeInterruptBuffer(LG_ENGINE *Engine, const LG110_RESOURCES *Resources)
{
    const ULONG Registers[] = {0x48, 0x40, 0x44, 0x4c, 0x50};
    ULONG Address = (ULONG)Engine->Config.SafePageDma + 4 * LG_PAGE;
    const ULONG Values[] = {LG110_IH_WORDS, Address, 0, 0, 0};
    ULONG Index;
    NTSTATUS Status;

    KeMemoryBarrier();
    for (Index = 0; Index < RTL_NUMBER_OF(Registers); ++Index)
    {
        Status = Engine->Io.Write32(Engine->Io.Context, Registers[Index], Values[Index]);
        if (Status != STATUS_SUCCESS)
            return Status;
    }
    Engine->Vectors = (PULONG)(Engine->Common + (Address - Engine->Logical.LowPart));
    if (!Resources->Vector)
        return STATUS_SUCCESS;
    return IoConnectInterrupt(&Engine->Interrupt, LgInterrupt, Engine, NULL, Resources->Vector,
                              Resources->Irql, Resources->Irql, LevelSensitive, Resources->Shared,
                              Resources->Affinity, FALSE);
}

static NTSTATUS
LgCheckInterruptBuffer(LG_ENGINE *Engine)
{
    if (Engine->Interrupt)
    {
        if (!KeSynchronizeExecution(Engine->Interrupt, LgSampleInterrupts, Engine))
            return STATUS_IO_DEVICE_ERROR;
        return Engine->InterruptStatus;
    }
    Engine->InterruptStatus = Lg110DrainIh(&Engine->Io, Engine->Vectors, LG110_IH_BYTES, &Engine->Ih);
    Engine->InterruptWriteIndex = Engine->Ih.RawWriteIndex;
    return Engine->InterruptStatus;
}

static NTSTATUS
LgRetireQueue(LG110_XDMA_RING *Ring)
{
    if (Ring->Phase == Lg110RingCold)
        return STATUS_SUCCESS;
    return Lg110StopXdmaRing(Ring, 10000);
}

VOID
LgQuiesceEngine(LG_ENGINE *Engine, BOOLEAN Accessible)
{
    NTSTATUS Xdma, Graphics;

    Engine->Online = FALSE;
    Engine->InverseBlendVerified = FALSE;
    if (Engine->Attempted && !Engine->HaltAttempted && Accessible && Engine->Io.Context &&
        Engine->Io.PowerState == PowerDeviceD0 && KeGetCurrentIrql() == PASSIVE_LEVEL)
    {
        Engine->HaltAttempted = TRUE;
        Xdma = LgRetireQueue(&Engine->Ring);
        Graphics = LgRetireQueue(&Engine->Graphics);
        if (Engine->Vectors)
            (VOID)LgCheckInterruptBuffer(Engine);
        if (Lg110StopCp(&Engine->Io) == STATUS_SUCCESS)
        {
            /* A fence can reach coherent memory during the CP stop delay. */
            if (Xdma == STATUS_IO_TIMEOUT)
                Xdma = Lg110StopXdmaRing(&Engine->Ring, 0);
            if (Graphics == STATUS_IO_TIMEOUT)
                Graphics = Lg110StopXdmaRing(&Engine->Graphics, 0);
            Engine->Halted = Xdma == STATUS_SUCCESS && Graphics == STATUS_SUCCESS;
        }
    }
    if (Engine->Interrupt)
    {
        IoDisconnectInterrupt(Engine->Interrupt);
        Engine->Interrupt = NULL;
    }
}

static BOOLEAN
LgSameRange(const LG110_RANGE *A, const LG110_RANGE *B)
{
    return A->Base.QuadPart == B->Base.QuadPart && A->Length == B->Length;
}

static BOOLEAN
LgOverlaps(ULONGLONG A, ULONGLONG BytesA, ULONGLONG B, ULONGLONG BytesB)
{
    return A < B ? B - A < BytesA : A - B < BytesB;
}

static BOOLEAN
LgCopyPlacement(const LG_ENGINE *Engine, const LG110_PLACEMENT *Placement, ULONG Alignment)
{
    const LG110_RANGE *Range = &Placement->Cpu;
    return Lg110ValidPlacement(&Engine->Ring.Resources, &Engine->Config.Gop, Placement) &&
           !((Placement->Offset | Range->Length) & (Alignment - 1)) &&
           !LgOverlaps(Placement->Offset, Range->Length, Engine->Local.Offset, Engine->Local.Cpu.Length) &&
           !LgOverlaps(Range->Base.QuadPart, Range->Length, Engine->Cursor.Base.QuadPart, Engine->Cursor.Length);
}

static BOOLEAN
LgCopyReady(const LG_ENGINE *Engine)
{
    const LG110_XDMA_RING *Ring = &Engine->Ring;
    return Engine->Attempted && Engine->Online && !Engine->HaltAttempted && !Engine->Halted &&
           Engine->Io.Context && Engine->Io.PowerState == PowerDeviceD0 && !Engine->Io.BothCrtcsDisabled &&
           Engine->Config.GpuPageBytes == LG_PAGE_4K && Engine->Mmu.Phase == Lg110MmuEnabled &&
           Engine->Vram && Engine->Common && Engine->Config.TablePublished && Engine->Config.SafePagePinned &&
           Engine->WriteVerified && Engine->VmVerified && Engine->Graphics.GfxVerified &&
           Engine->Graphics.Phase == Lg110RingReady && !Engine->Graphics.VmFlushPending &&
           (!Engine->VerifyGraphics || Engine->DrawVerified) && Engine->Vectors &&
           (!Ring->Resources.Vector || Engine->Interrupt) && Ring->Io == &Engine->Io &&
           Ring->Context == Engine->Io.Context && Ring->Memory.GartBytes == LG_GART_BYTES_4K &&
           Ring->Memory.GartFlushed && Ring->Memory.DmaCoherent && Ring->Memory.BusMasterEnabled &&
           Ring->Phase == Lg110RingReady && !Ring->Graphics && !Ring->VmFlushPending;
}

static BOOLEAN
LgCopyLocked(const LG_ENGINE *Engine)
{
    return Engine && Engine->Copy.Queue && KeGetCurrentIrql() == PASSIVE_LEVEL &&
           KeReadStateMutex(Engine->Copy.Mutex) <= 0;
}

static NTSTATUS
LgCopyInterrupts(PVOID Owner)
{
    LG_ENGINE *Engine = Owner;
    const LG110_COPY_QUEUE *Queue;
    const LG_COPY_BINDING *Binding;

    if (!LgCopyLocked(Engine))
        return STATUS_INVALID_DEVICE_STATE;
    Binding = &Engine->Copy;
    Queue = Binding->Queue;
    if (Queue->Owner != Owner || Queue->Ring != &Engine->Ring ||
        Queue->Graphics != &Engine->Graphics || Queue->EngineMutex != Binding->Mutex ||
        Queue->Adapter != Binding->Adapter || Queue->Vmid != 2 || Queue->Pasid != Binding->Pasid ||
        Queue->Cpu != Binding->Cpu || !RtlEqualMemory(&Queue->Scratch, &Binding->Scratch, sizeof(Queue->Scratch)) ||
        !RtlEqualMemory(&Queue->Adapter->Segment, &Binding->Segment, sizeof(Binding->Segment)))
        return STATUS_INVALID_DEVICE_STATE;
    if (!LgCopyReady(Engine))
        return STATUS_DEVICE_NOT_READY;
    return LgCheckInterruptBuffer(Engine);
}

static VOID
LgCopyQuiesce(PVOID Owner)
{
    LG_ENGINE *Engine = Owner;
    if (LgCopyLocked(Engine) && Engine->Online)
        LgQuiesceEngine(Engine, TRUE);
}

NTSTATUS
LgBindCopyQueue(LG_ENGINE *Engine, LG110_COPY_QUEUE *Queue, const LG110_COPY_ADAPTER *Adapter,
                PKMUTEX EngineMutex, const LG110_PLACEMENT *Scratch, volatile ULONG *ScratchCpu, ULONG Pasid)
{
    const LG110_RESOURCES *Resources;
    ULONG_PTR Cpu = (ULONG_PTR)ScratchCpu;
    ULONGLONG Bytes, Pages;
    NTSTATUS Status;

    if (!Engine || !Queue || !Adapter || !EngineMutex || !Scratch || !ScratchCpu ||
        !Pasid || Pasid == 1 || Pasid == 3 || Pasid > MAXUSHORT)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || KeReadStateMutex(EngineMutex) > 0)
        return STATUS_INVALID_DEVICE_STATE;
    if (Engine->Copy.Queue || Queue->Owner || Queue->Ring || Queue->EngineMutex || Queue->Adapter)
        return STATUS_DEVICE_BUSY;
    if (!LgCopyReady(Engine))
        return STATUS_DEVICE_NOT_READY;
    Resources = &Engine->Ring.Resources;
    Bytes = Scratch->Cpu.Length;
    if (!Adapter->DeviceHandle || Adapter->GpuPageBytes != LG_PAGE_4K || Adapter->DmaBits != Engine->Config.DmaBits ||
        !Adapter->PagingBufferBytes || Adapter->PagingBufferBytes > Adapter->Segment.Cpu.Length ||
        !LgSameRange(&Adapter->Gop, &Engine->Config.Gop) ||
        !LgSameRange(&Adapter->Resources.Bar0, &Resources->Bar0) ||
        !LgSameRange(&Adapter->Resources.Bar4, &Resources->Bar4) ||
        !LgSameRange(&Adapter->Resources.Vram, &Resources->Vram) ||
        !LgCopyPlacement(Engine, &Adapter->Segment, LG110_LAYOUT_PAGE) ||
        !LgCopyPlacement(Engine, Scratch, LG_PAGE_4K) ||
        LgOverlaps(Scratch->Offset, Bytes, Adapter->Segment.Offset, Adapter->Segment.Cpu.Length) ||
        !MM_SYSTEM_RANGE_START || Cpu < (ULONG_PTR)MM_SYSTEM_RANGE_START || (Cpu & 3) || Cpu > MAXULONG_PTR - Bytes ||
        LgOverlaps(Cpu, Bytes, (ULONG_PTR)Engine->Vram, LG_LOCAL_BYTES) ||
        LgOverlaps(Cpu, Bytes, (ULONG_PTR)Engine->Common, Engine->CommonBytes) ||
        LgOverlaps(Cpu, Bytes, (ULONG_PTR)Engine->Io.Context, Engine->Io.Mapping.Length) ||
        LgOverlaps(Cpu, Bytes, (ULONG_PTR)Engine, sizeof(*Engine)) ||
        LgOverlaps(Cpu, Bytes, (ULONG_PTR)Queue, sizeof(*Queue)) ||
        LgOverlaps(Cpu, Bytes, (ULONG_PTR)Adapter, sizeof(*Adapter)) ||
        LgOverlaps(Cpu, Bytes, (ULONG_PTR)EngineMutex, sizeof(*EngineMutex)))
        return STATUS_INVALID_PARAMETER;
    /* Two root pages, IB directory/leaf, two data directories and separately rounded 2 MiB spans. */
    Pages = 6 + min(1024ULL, 1 + ((Adapter->Segment.Cpu.Length + (1u << 21) - 1) >> 21));
    if (Bytes < Pages * LG_PAGE_4K + LG110_COPY_IB_BYTES)
        return STATUS_BUFFER_TOO_SMALL;
    Status = LgCheckInterruptBuffer(Engine);
    if (Status != STATUS_SUCCESS)
    {
        LgQuiesceEngine(Engine, TRUE);
        return Status;
    }
    Engine->Copy = (LG_COPY_BINDING){Queue, Adapter, EngineMutex, Adapter->Segment, *Scratch, ScratchCpu, Pasid};
    *Queue = (LG110_COPY_QUEUE){Adapter, &Engine->Ring, EngineMutex, *Scratch, ScratchCpu,
                               2, Pasid, Engine, LgCopyInterrupts, LgCopyQuiesce, &Engine->Graphics};
    return STATUS_SUCCESS;
}

NTSTATUS
LgUnbindCopyQueue(LG_ENGINE *Engine, LG110_COPY_QUEUE *Queue, BOOLEAN DmaIsolated)
{
    if (!Engine || !Queue || Engine->Copy.Queue != Queue || Queue->Owner != Engine || DmaIsolated > TRUE)
        return STATUS_INVALID_PARAMETER;
    if (!LgCopyLocked(Engine))
        return STATUS_INVALID_DEVICE_STATE;
    if (Engine->Online)
    {
        if (DmaIsolated || !LgCopyReady(Engine))
            return STATUS_DEVICE_BUSY;
        if (LgCopyInterrupts(Engine) != STATUS_SUCCESS)
            LgCopyQuiesce(Engine);
    }
    if (!Engine->Online && !Engine->Halted && !DmaIsolated)
        return STATUS_DEVICE_BUSY;
    RtlZeroMemory(&Engine->Copy, sizeof(Engine->Copy));
    RtlZeroMemory(Queue, sizeof(*Queue));
    return STATUS_SUCCESS;
}

static NTSTATUS
LgVerifyCopy(LG_ENGINE *Engine)
{
    ULONG Offset = (ULONG)Engine->Config.Table.Cpu.Length;
    LG110_PLACEMENT Source = LgSlice(&Engine->Local, Offset, LG_PAGE);
    LG110_PLACEMENT Destination = LgSlice(&Engine->Local, Offset + LG_PAGE, LG_PAGE);
    volatile ULONG *From = Engine->Vram + Offset / sizeof(ULONG);
    volatile ULONG *To = From + LG_PAGE / sizeof(ULONG);
    NTSTATUS Status;
    ULONG Index;

    for (Index = 0; Index < LG_PAGE / sizeof(ULONG); ++Index)
    {
        From[Index] = 0x53c70000u ^ Index;
        To[Index] = ~(0x53c70000u ^ Index);
    }
    KeMemoryBarrier();
    if (To[LG_PAGE / sizeof(ULONG) - 1] != ~(0x53c70000u ^ (Index - 1u)))
        return STATUS_DEVICE_DATA_ERROR;
    Status = Lg110SubmitXdmaCopy(&Engine->Ring, &Engine->Config.Gop, &Source, &Destination, LG_PAGE, 1);
    if (Status == STATUS_SUCCESS)
        Status = Lg110PollXdmaFence(&Engine->Ring, 100000);
    if (Status == STATUS_SUCCESS)
        Status = LgCheckInterruptBuffer(Engine);
    if (Status != STATUS_SUCCESS)
        return Status;
    KeMemoryBarrier();
    for (Index = 0; Index < LG_PAGE / sizeof(ULONG); ++Index)
    {
        if (From[Index] != (0x53c70000u ^ Index) || To[Index] != (0x53c70000u ^ Index))
            return STATUS_DEVICE_DATA_ERROR;
    }
    for (Index = 0; Index < LG_PAGE / sizeof(ULONG); ++Index)
        Engine->Upload.Cpu[Index] = 0xc0794100u + Index;
    Status = Lg110SubmitXdmaUpload(&Engine->Ring, &Engine->Config.Gop, &Engine->Upload,
                                   &Destination, LG_PAGE, 2);
    if (Status == STATUS_SUCCESS)
        Status = Lg110PollXdmaFence(&Engine->Ring, 100000);
    if (Status != STATUS_SUCCESS)
        return Status;
    KeMemoryBarrier();
    for (Index = 0; Index < LG_PAGE / sizeof(ULONG); ++Index)
    {
        if (To[Index] != 0xc0794100u + Index || From[Index] != (0x53c70000u ^ Index))
            return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
LgPublishTables(volatile ULONGLONG *Vram, const ULONGLONG *Staging, ULONG Bytes)
{
    ULONG Index;
    for (Index = 0; Index < Bytes / sizeof(*Staging); ++Index)
        Vram[Index] = Staging[Index];
    KeMemoryBarrier();
    for (Index = 0; Index < Bytes / sizeof(*Staging); ++Index)
        if (Vram[Index] != Staging[Index])
            return STATUS_DEVICE_DATA_ERROR;
    return STATUS_SUCCESS;
}

static ULONG
LgVmOffset(const LG_ENGINE *Engine)
{
    return Engine->Config.GpuPageBytes == LG_PAGE_4K ? LG_VM_OFFSET_4K : LG_VM_OFFSET;
}

static NTSTATUS
LgPublishDrawVm(LG_ENGINE *Engine, PULONGLONG Staging)
{
    const ULONGLONG Base = Engine->Config.SafePageDma;
    const LG110_VM_RUN Runs[] = {
        {LG_DRAW_STORAGE_VA, Base + LG_DRAW_STORAGE_OFFSET, LG110_DRAW_STORAGE, FALSE},
        {LG_DRAW_TARGET_VA, Base + LG_DRAW_TARGET_OFFSET, LG110_DRAW_TARGET, TRUE}
    };
    ULONG PageBytes = Engine->Config.GpuPageBytes;
    ULONG Bytes = PageBytes == LG_PAGE_4K ? LG_VM_BYTES_4K : LG_VM_BYTES;
    ULONG Offset = LgVmOffset(Engine);
    NTSTATUS Status = Lg110StageProcessVmEx(PageBytes, Staging, Bytes, Engine->Local.DcAddress + Offset,
                                            Runs, RTL_NUMBER_OF(Runs));
    if (Status != STATUS_SUCCESS)
        return Status;
    return LgPublishTables((volatile ULONGLONG *)Engine->Vram + Offset / sizeof(ULONGLONG), Staging, Bytes);
}

static NTSTATUS
LgVerifyVmTransfer(LG_ENGINE *Engine)
{
    const LG110_XDMA_MAPPING Maps[] = {
        {Engine, Engine->Common, LG_DRAW_STORAGE_OFFSET, LG_DRAW_STORAGE_VA, LG_PAGE, TRUE, TRUE, FALSE},
        {Engine, Engine->Common, LG_DRAW_STORAGE_OFFSET + LG_PAGE, LG_DRAW_STORAGE_VA + LG_PAGE,
         LG_PAGE, TRUE, TRUE, FALSE},
        {Engine, Engine->Common, LG_DRAW_TARGET_OFFSET, LG_DRAW_TARGET_VA, LG110_DRAW_TARGET, TRUE, TRUE, TRUE}
    };
    const LG110_GPU_SPAN Source = {Maps[1].GpuVa, Maps[1].SizeBytes};
    const LG110_GPU_SPAN Target = {Maps[2].GpuVa, Maps[2].SizeBytes};
    const LG110_GPU_SPAN Region = {Target.GpuVa + 128, Target.SizeBytes - 128};
    PUCHAR Base = Engine->Common + (Engine->Config.SafePageDma - Engine->Logical.QuadPart);
    uint32_t *Ib = (uint32_t *)(Base + LG_DRAW_STORAGE_OFFSET);
    PULONG Input = (PULONG)(Base + LG_DRAW_STORAGE_OFFSET + LG_PAGE);
    const volatile ULONG *Pixels = (PULONG)(Base + LG_DRAW_TARGET_OFFSET);
    const ULONG Pattern = 0xff2751ad;
    ULONG Index, Pass;

    RtlFillMemory(Base + LG_DRAW_TARGET_OFFSET - LG_PAGE, LG110_DRAW_TARGET + 2 * LG_PAGE, 0x5a);
    for (Index = 0; Index < LG_PAGE / sizeof(ULONG); ++Index)
        Input[Index] = 0xa5790000u + Index;
    for (Pass = 0; Pass < 2; ++Pass)
    {
        LG110_XDMA_REQUEST Request;
        ULONG Count;
        NTSTATUS Status;

        if (!Pass)
            Count = (ULONG)Lg110BuildXdmaFill(Ib, LG_PAGE / sizeof(*Ib), Target, Pattern, LG110_DRAW_TARGET);
        else
            Count = (ULONG)Lg110BuildXdmaCopyRect(Ib, LG_PAGE / sizeof(*Ib), Region, 1024, Source, 512, 256, 16);
        Status = Lg110DecodeXdmaIb(Engine, Maps, RTL_NUMBER_OF(Maps), Maps[0].GpuVa, Ib, Count, &Request);
        if (Status != STATUS_SUCCESS)
            return Status;
        Status = LgCheckInterruptBuffer(Engine);
        if (Status == STATUS_SUCCESS)
            Status = Lg110SubmitXdmaVmIb(&Engine->Ring, 1, 1, Engine->Local.DcAddress + LgVmOffset(Engine),
                                          Maps[0].GpuVa, Count, Engine->Ring.Sequence + 1);
        if (Status == STATUS_SUCCESS)
            Status = Lg110PollXdmaFence(&Engine->Ring, 100000);
        if (Status == STATUS_SUCCESS)
            Status = LgCheckInterruptBuffer(Engine);
        if (Status != STATUS_SUCCESS)
            return Status;
        KeMemoryBarrier();
        for (Index = 0; Index < LG_PAGE / sizeof(ULONG); ++Index)
        {
            if (Input[Index] != 0xa5790000u + Index || (Pixels - LG_PAGE / sizeof(ULONG))[Index] != 0x5a5a5a5a ||
                Pixels[LG110_DRAW_TARGET / sizeof(ULONG) + Index] != 0x5a5a5a5a)
                return STATUS_DEVICE_DATA_ERROR;
        }
        for (Index = 0; Index < LG110_DRAW_TARGET / sizeof(ULONG); ++Index)
        {
            ULONG X = Index % 256, Y = Index / 256;
            ULONG Expected = Pass && Y < 16 && X >= 32 && X < 96 ? Input[Y * 128 + X - 32] : Pattern;
            if (Pixels[Index] != Expected)
                return STATUS_DEVICE_DATA_ERROR;
        }
    }
    Engine->VmVerified = TRUE;
    DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "lgvram: LG110 XDMA VMID 1 fences 3/4 verified fill, pitched copy and guards (%u-byte pages)\n",
             (unsigned)Engine->Config.GpuPageBytes);
    return STATUS_SUCCESS;
}

static BOOLEAN
LgCheckPixels(const volatile ULONG *Pixels, ULONG Pass, ULONG Background, ULONG Foreground, BOOLEAN Inverse)
{
    ULONG X, Y;
    for (Y = 0; Y < 256; ++Y)
    {
        for (X = 0; X < 256; ++X)
        {
            ULONG Tile = (Y / 4 * 64 + X / 4) * 16;
            ULONG Sample = (Y & 2) * 4 + (X & 2) * 2 + (Y & 1) * 2 + (X & 1);
            BOOLEAN Inside = Pass && X >= 17 && X < 198 && Y >= 29 && Y < 116;
            ULONG Expected = Inside ? Foreground : Background;
            ULONG Actual = Pixels[Tile + Sample];
            if (Actual != Expected)
            {
                if (Inverse)
                    DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "lgvram: LG110 inverse blend disabled: pass %u pixel (%u,%u) %08x expected %08x\n",
                             (unsigned)Pass, (unsigned)X, (unsigned)Y, (unsigned)Actual, (unsigned)Expected);
                return FALSE;
            }
        }
    }
    return TRUE;
}

static LG110_XDMA_MAPPING
LgDrawCode(LG_ENGINE *Engine)
{
    return (LG110_XDMA_MAPPING){Engine, Engine->Common, LG_DRAW_STORAGE_OFFSET,
                                LG_DRAW_STORAGE_VA, LG110_DRAW_STORAGE, TRUE, TRUE, FALSE};
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
LgExecuteRect(LG_ENGINE *Engine, const LG110_RECT_REQUEST *Request,
              const uint32_t *Snapshot, SIZE_T SnapshotBytes, ULONG WordCount)
{
    const LG110_XDMA_MAPPING *Target;
    LG110_XDMA_MAPPING Code;
    LG110_XDMA_BINDING Private;
    PUCHAR Base;
    NTSTATUS Status;

    if (!Engine || !Request || !Request->Target.Mapping || !Request->Storage.Mapping ||
        (ULONG_PTR)Snapshot < (ULONG_PTR)MM_SYSTEM_RANGE_START)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !Engine->Attempted || Engine->HaltAttempted ||
        Engine->Io.PowerState != PowerDeviceD0 || !Engine->Io.Context ||
        (Engine->Copy.Queue && (!LgCopyLocked(Engine) || !Engine->Online)) ||
        !Engine->VerifyGraphics || !Engine->VmVerified || !Engine->Common || Engine->CommonBytes != LG_DRAW_BYTES ||
        Engine->Graphics.Phase != Lg110RingReady ||
        !Engine->Graphics.GfxVerified || Engine->Graphics.VmFlushPending || Engine->Io.BothCrtcsDisabled)
        return STATUS_INVALID_DEVICE_STATE;
    if (Request->Blend.Control == LG110_BLEND_INVERT &&
        (!Engine->VerifyInverseBlend || !Engine->DrawVerified || (Engine->Online && !Engine->InverseBlendVerified)))
        return STATUS_NOT_SUPPORTED;
    Target = Request->Target.Mapping;
    if (Target->AddressSpace != Engine || Target->Backing != Engine->Common ||
        Target->BackingOffset != LG_DRAW_TARGET_OFFSET || Target->GpuVa != LG_DRAW_TARGET_VA ||
        Target->SizeBytes != LG110_DRAW_TARGET || Request->Target.Offset ||
        Request->Storage.Mapping->Backing == Engine->Common)
        return STATUS_INVALID_PARAMETER;
    Base = Engine->Common + (Engine->Config.SafePageDma - Engine->Logical.QuadPart);
    Code = LgDrawCode(Engine);
    Private = (LG110_XDMA_BINDING){&Code, 0};
    Status = Lg110RebuildRectIb(Request, Snapshot, SnapshotBytes, WordCount, &Private,
                                (uint32_t *)(Base + LG_DRAW_STORAGE_OFFSET), LG110_DRAW_STORAGE);
    if (Status != STATUS_SUCCESS)
        return Status;
    Status = LgCheckInterruptBuffer(Engine);
    if (Status == STATUS_SUCCESS)
        Status = Lg110SubmitGfxVmIb(&Engine->Graphics, 1, 1, Engine->Local.DcAddress + LgVmOffset(Engine),
                                     Code.GpuVa, WordCount, Engine->Graphics.Sequence + 1);
    if (Status == STATUS_SUCCESS)
        Status = Lg110WaitGfxFence(&Engine->Graphics, LG110_GFX_MAX_WAIT_US);
    if (Status == STATUS_SUCCESS)
        Status = LgCheckInterruptBuffer(Engine);
    if (Status != STATUS_SUCCESS)
        LgQuiesceEngine(Engine, TRUE);
    return Status;
}

static NTSTATUS
LgVerifyGraphics(LG_ENGINE *Engine, PUCHAR Snapshot, BOOLEAN Inverse)
{
    const ULONG Background = Inverse ? 0x5d645a23u : 0xff336699u;
    const ULONG Source = Inverse ? 0xac3355ccu : 0xffd47126u;
    const ULONG Foreground = Inverse ? 0x5d6f73b7u : Source;
    const LG110_XDMA_MAPPING Code = LgDrawCode(Engine);
    const LG110_XDMA_MAPPING Image = {Engine, Snapshot, 0, 0x100300000ULL, LG110_DRAW_STORAGE, TRUE, TRUE, FALSE};
    const LG110_XDMA_MAPPING Surface = {Engine, Engine->Common, LG_DRAW_TARGET_OFFSET, LG_DRAW_TARGET_VA,
                                         LG110_DRAW_TARGET, TRUE, TRUE, TRUE};
    LG110_GPU_SPAN Storage = {Image.GpuVa, Image.SizeBytes};
    LG110_GPU_SPAN Target = {Surface.GpuVa, Surface.SizeBytes};
    PUCHAR Base = Engine->Common + (Engine->Config.SafePageDma - Engine->Logical.QuadPart);
    volatile ULONG *Before = (PULONG)(Base + LG_DRAW_TARGET_OFFSET - LG_PAGE);
    volatile ULONG *Pixels = Before + LG_PAGE / sizeof(ULONG);
    volatile ULONG *After = Pixels + LG110_DRAW_TARGET / sizeof(ULONG);
    LG110_DRAW Draw;
    NTSTATUS Status;
    ULONG Index, Pass, Retry;

    if (!Inverse)
        RtlFillMemory((PVOID)Before, 2 * LG_PAGE + LG110_DRAW_TARGET, 0x5a);
    for (Pass = 0; Pass < 2; ++Pass)
    {
        LG110_RECT_REQUEST Request = {{&Image, 0}, {&Surface, 0}, Pass ? 17 : 0, Pass ? 29 : 0,
                                      Pass ? 198 : 256, Pass ? 116 : 256, Pass ? Source : Background, {0}};
        if (!Lg110BuildRect(&Draw, Storage, Target, Request.Left, Request.Top, Request.Right,
                            Request.Bottom, Request.Bgra))
            return STATUS_INVALID_PARAMETER;
        if (Inverse && Pass)
        {
            Request.Blend.Control = LG110_BLEND_INVERT;
            RtlCopyMemory(Request.Blend.Rgba, Draw.Ib + 87, sizeof(Request.Blend.Rgba));
            if (!Lg110ApplySolidBlend(&Draw, &Request.Blend))
                return STATUS_INVALID_PARAMETER;
        }
        RtlZeroMemory(Snapshot, LG110_DRAW_STORAGE);
        RtlCopyMemory(Snapshot, Draw.Ib, sizeof(Draw.Ib));
        RtlCopyMemory(Snapshot + LG_PAGE, Draw.Vertex, sizeof(Draw.Vertex));
        RtlCopyMemory(Snapshot + 2 * LG_PAGE, Draw.Pixel, sizeof(Draw.Pixel));
        Status = LgExecuteRect(Engine, &Request, (const uint32_t *)Snapshot, LG110_DRAW_STORAGE, LG110_DRAW_WORDS);
        if (Status != STATUS_SUCCESS)
            return Status;
        for (Retry = 0; ; ++Retry)
        {
            Status = LgCheckInterruptBuffer(Engine);
            if (Status != STATUS_SUCCESS)
                return Status;
            KeMemoryBarrier();
            for (Index = 0; Index < LG_PAGE / sizeof(ULONG); ++Index)
            {
                if (Before[Index] != 0x5a5a5a5a || After[Index] != 0x5a5a5a5a)
                    return STATUS_DEVICE_DATA_ERROR;
            }
            if (Inverse)
            {
                Request.Storage.Mapping = &Code;
                if (Lg110ValidateRectIb(&Request, (const uint32_t *)(Base + LG_DRAW_STORAGE_OFFSET),
                                        LG110_DRAW_STORAGE, LG110_DRAW_WORDS) != STATUS_SUCCESS)
                    return STATUS_DEVICE_DATA_ERROR;
            }
            if (LgCheckPixels(Pixels, Pass, Background, Foreground, Inverse))
                break;
            if (Inverse)
                return LgCheckInterruptBuffer(Engine);
            if (Retry == 100)
                return STATUS_DEVICE_DATA_ERROR;
            Status = Engine->Io.DelayUs(Engine->Io.Context, 1000);
            if (Status != STATUS_SUCCESS)
                return Status;
        }
    }
    Status = LgCheckInterruptBuffer(Engine);
    if (Status == STATUS_SUCCESS && Inverse)
    {
        Engine->InverseBlendVerified = TRUE;
        DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "lgvram: LG110 GFX VMID 1 fences 4/5 verified inverse blend and destination alpha, 65536 pixels each\n");
    }
    else if (Status == STATUS_SUCCESS)
    {
        Engine->DrawVerified = TRUE;
        DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "lgvram: LG110 GFX VMID 1 fences 2/3 verified clear and rectangle, 65536 pixels each\n");
    }
    return Status;
}

NTSTATUS
LgRunEngine(LG_ENGINE *Engine, const LG110_RESOURCES *Resources, const LG110_ENGINE_REQUEST *Request,
            PULONG Firmware, PULONGLONG Staging, ULONG StagingBytes)
{
    LG110_CP_IO *Io = &Engine->Io;
    LG110_MMU_CONFIG *Config = &Engine->Config;
    static const ULONG QueuePointers[] = {0x24, 0x28, 0x38, 0x3c, 0x4c, 0x50};
    LG110_XDMA_MEMORY Memory = {0}, Graphics = {0};
    NTSTATUS Status, Restored;
    ULONG Index, TableBytes;

    if (Engine->Attempted)
        return STATUS_INVALID_DEVICE_STATE;
    Engine->InverseBlendVerified = FALSE;
    if (!Lg110ValidPlacement(Resources, &Config->Gop, &Engine->Local) ||
        Engine->Local.Cpu.Length != LG_LOCAL_BYTES || (Engine->Local.Offset & (LG_PAGE - 1)))
        return STATUS_INVALID_DEVICE_STATE;
    if (Resources->UnsupportedInterrupt)
        return STATUS_NOT_SUPPORTED;
    if (!Config->GpuPageBytes)
        Config->GpuPageBytes = LG_PAGE;
    if ((Config->GpuPageBytes != LG_PAGE && Config->GpuPageBytes != LG_PAGE_4K) ||
        !Staging || ((ULONG_PTR)Staging & 7) || !Engine->Vram || ((ULONG_PTR)Engine->Vram & 7))
        return STATUS_INVALID_PARAMETER;
    TableBytes = Config->GpuPageBytes == LG_PAGE_4K ? LG110_MMU_VRAM_BYTES_4K : LG110_MMU_VRAM_BYTES_16K;
    if (StagingBytes < TableBytes)
        return STATUS_BUFFER_TOO_SMALL;
    Config->Table = LgSlice(&Engine->Local, 0, TableBytes);
    for (Index = 0; Index < RTL_NUMBER_OF(QueuePointers); ++Index)
    {
        ULONG Pointer;
        Status = Io->Read32(Io->Context, QueuePointers[Index], &Pointer);
        if (Status != STATUS_SUCCESS)
            return Status;
        if (Pointer)
            return STATUS_DEVICE_BUSY;
    }
    Status = LgPrepareQueue(Engine, Staging, &Memory, &Graphics);
    if (Status != STATUS_SUCCESS)
        return Status;
    Status = Request->Blank(Request->Context);
    if (Status != STATUS_SUCCESS)
        return Status;
    Engine->Attempted = TRUE;
    Io->FirmwareDisplayReleased = TRUE;
    Io->BothCrtcsDisabled = TRUE;
    Status = Lg110BootCp(Resources, Io, (PUCHAR)Firmware, LG110_CP_BYTES, Firmware,
                         LG110_CP_WORDS, &Config->Cp);
    if (Status == STATUS_SUCCESS && Config->Cp.Features)
        Status = STATUS_NOT_SUPPORTED;
    if (Status == STATUS_SUCCESS)
        Status = LgPublishTables((volatile ULONGLONG *)Engine->Vram, Staging, TableBytes);
    if (Status == STATUS_SUCCESS && Engine->CommonBytes == LG_DRAW_BYTES)
        Status = LgPublishDrawVm(Engine, Staging);
    if (Status == STATUS_SUCCESS)
    {
        Config->TablePublished = TRUE;
        Status = Lg110EnableMmu(Resources, Io, Config, &Engine->Mmu);
    }
    if (Status == STATUS_SUCCESS)
        Status = Lg110DisableZip(Io, &Engine->Mmu);
    if (Status == STATUS_SUCCESS)
        Status = LgInitializeInterruptBuffer(Engine, Resources);
    if (Status == STATUS_SUCCESS)
    {
        Status = Lg110FlushGraphicsPipe(Io, &Engine->Mmu);
        if (Status == STATUS_SUCCESS)
        {
            Graphics.GartFlushed = TRUE;
            Status = Lg110ProbeGfxRing(&Engine->Graphics, Resources, Io, &Config->Cp, &Graphics, 100000);
        }
    }
    if (Status == STATUS_SUCCESS)
        Status = LgCheckInterruptBuffer(Engine);
    if (Status == STATUS_SUCCESS)
    {
        Memory.GartFlushed = TRUE;
        Status = Lg110StartXdmaRing(&Engine->Ring, Resources, Io, &Config->Cp, &Memory);
    }
    if (Status == STATUS_SUCCESS)
        Status = Lg110ProbeXdmaWrite(&Engine->Ring, 100000);
    if (Status == STATUS_SUCCESS)
        Status = LgCheckInterruptBuffer(Engine);
    if (Status == STATUS_SUCCESS)
    {
        Engine->WriteVerified = TRUE;
        Status = LgVerifyCopy(Engine);
    }
    if (Status == STATUS_SUCCESS)
        Status = LgCheckInterruptBuffer(Engine);
    Restored = Request->Restore(Request->Context);
    Io->BothCrtcsDisabled = FALSE;
    if (Restored != STATUS_SUCCESS)
        Status = Restored;
    if (Status == STATUS_SUCCESS && Engine->CommonBytes == LG_DRAW_BYTES)
    {
        Status = LgVerifyVmTransfer(Engine);
        if (Status == STATUS_SUCCESS && Engine->VerifyGraphics)
        {
            Status = LgVerifyGraphics(Engine, (PUCHAR)Staging, FALSE);
            if (Status == STATUS_SUCCESS && Engine->VerifyInverseBlend)
                Status = LgVerifyGraphics(Engine, (PUCHAR)Staging, TRUE);
        }
    }
    if (Status != STATUS_SUCCESS)
    {
        LgQuiesceEngine(Engine, TRUE);
        if (Engine->Ih.FaultCount)
        {
            const LG110_IH_EVENT *Fault = &Engine->Ih.FirstFault;
            DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "lgvram: IH source %02x VMID %u PASID %u status %04x data %08x:%08x GFX fence %u XDMA fence %u\n",
                     (unsigned)Fault->SourceId, (unsigned)Fault->Vmid, (unsigned)Fault->Pasid,
                     (unsigned)Fault->FaultStatus, (unsigned)Fault->Data1, (unsigned)Fault->Data0,
                     (unsigned)Engine->Graphics.Sequence, (unsigned)Engine->Ring.Sequence);
        }
    }
    else
        Engine->Online = TRUE;
    return Status;
}

NTSTATUS
LgUploadCursor(LG_ENGINE *Engine, const LG110_PLACEMENT *Cursor, ULONG Slot, const ULONG *Pixels)
{
    LG110_PLACEMENT Target;
    NTSTATUS Status;
    ULONG Sequence;

    if (!Engine->Online || Engine->UploadBlocked || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        Engine->Io.PowerState != PowerDeviceD0 || !Engine->Io.Context ||
        (Engine->Copy.Queue && !LgCopyLocked(Engine)))
        return STATUS_DEVICE_NOT_READY;
    if (!Pixels || Slot > 1 || !Lg110ValidPlacement(&Engine->Ring.Resources, &Engine->Config.Gop, Cursor) ||
        Cursor->Cpu.Length != LG110_CURSOR_BYTES || Cursor->Offset < Engine->Local.Offset + LG_LOCAL_BYTES ||
        !LgSameRange(&Cursor->Cpu, &Engine->Cursor))
        return STATUS_INVALID_PARAMETER;
    Status = LgCheckInterruptBuffer(Engine);
    if (Status != STATUS_SUCCESS)
    {
        LgQuiesceEngine(Engine, TRUE);
        return Status;
    }
    Target = LgSlice(Cursor, Slot * LG_PAGE, LG_PAGE);
    Sequence = Engine->Ring.Sequence + 1;
    RtlCopyMemory((PVOID)Engine->Upload.Cpu, Pixels, LG_PAGE);
    Status = Lg110SubmitXdmaUpload(&Engine->Ring, &Engine->Config.Gop, &Engine->Upload,
                                   &Target, LG_PAGE, Sequence);
    if (Status == STATUS_SUCCESS)
        Status = Lg110PollXdmaFence(&Engine->Ring, 10000);
    if (Status == STATUS_SUCCESS)
        Status = LgCheckInterruptBuffer(Engine);
    if (Status != STATUS_SUCCESS)
    {
        Engine->UploadBlocked = Engine->Ring.Phase == Lg110RingDraining || Engine->Ring.Phase == Lg110RingPending;
        LgQuiesceEngine(Engine, TRUE);
    }
    return Status;
}
