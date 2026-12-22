/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Start the LG100 graphics and copy queues and retire polling fences
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "ring.h"

#define LG110_CP_STATUS      0x04u
#define LG110_CP_DONE        0xd02ed02eu
#define LG110_HARDWARE_INFO  0x8cu
#define LG110_GFX_BASE_LOW   0x18u
#define LG110_GFX_BASE_HIGH  0x1cu
#define LG110_GFX_WPTR       0x24u
#define LG110_GFX_RPTR       0x28u
#define LG110_INDIRECT       (0x82u | (3u << 16))
#define LG110_FENCE          (0x83u | (3u << 16))
#define LG110_VM_BIND        (0x8au | (3u << 16))
#define LG110_VM_BIND_GFX    0u
#define LG110_VM_BIND_XDMA   4u
#define LG110_WREG           (0x81u | (2u << 16) | LG110_WRITE_WAIT)
#define LG110_MMU_PGD_BASE   0x10020u
#define LG110_MMU_FLUSH_CTRL 0x10018u
#define LG110_VM_RESERVED    (1ULL << 20)
#define LG110_VBIOS_TAIL     0x100000u
#define LG110_DC_WINDOW      (1ULL << 48)
#define LG110_IB_WORDS       0x00ffffffu
#define LG110_XDMA_BASE_LOW  0x2cu
#define LG110_XDMA_BASE_HIGH 0x30u
#define LG110_XDMA_WPTR      0x38u
#define LG110_XDMA_RPTR      0x3cu
#define LG110_XDMA_NOP       0x80u
#define LG110_XDMA_WRITE     (0x81u | (3u << 16))
#define LG110_WRITE_MEMORY   (1u << 8)
#define LG110_WRITE_WAIT     (1u << 15)
#define LG110_PROBE_INITIAL  0xcafedeadu
#define LG110_PROBE_RESULT   0xdeadbeefu
#define LG110_FENCE_POLL_US  5u

static NTSTATUS
Lg110RingIoStatus(NTSTATUS Status)
{
    if (Status == STATUS_TIMEOUT)
        return STATUS_IO_TIMEOUT;
    if (Status != STATUS_SUCCESS && NT_SUCCESS(Status))
        return STATUS_IO_DEVICE_ERROR;
    return Status;
}

static NTSTATUS
Lg110RingRead(const LG110_CP_IO *Io, ULONG Offset, PULONG Value)
{
    NTSTATUS Status;

    *Value = MAXULONG;
    Status = Lg110RingIoStatus(Io->Read32(Io->Context, Offset, Value));
    if (Status == STATUS_SUCCESS && *Value == MAXULONG)
        return STATUS_DEVICE_DATA_ERROR;
    return Status;
}

static NTSTATUS
Lg110CheckRingIo(const LG110_CP_IO *Io, const LG110_RANGE *Bar0, PVOID Context)
{
    if (!Io || !Io->Context || !Io->Read32 || !Io->Write32 || !Io->DelayUs)
        return STATUS_INVALID_PARAMETER;
    if (Io->Context != Context || Io->PowerState != PowerDeviceD0 || !Io->ExclusiveColdStart ||
        !Io->FirmwareDisplayReleased)
        return STATUS_INVALID_DEVICE_STATE;
    if (Bar0->Length != 0x100 || Bar0->Base.QuadPart <= 0 || (Bar0->Base.LowPart & 0xff) ||
        Io->Mapping.Base.QuadPart != Bar0->Base.QuadPart || Io->Mapping.Length != Bar0->Length)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

static BOOLEAN
Lg110IntervalsOverlap(ULONG_PTR A, SIZE_T BytesA, ULONG_PTR B, SIZE_T BytesB)
{
    return A < B ? B - A < BytesA : A - B < BytesB;
}

static BOOLEAN
Lg110ValidBuffer(const LG110_XDMA_BUFFER *Buffer, ULONG Required, ULONG GartBytes,
                 const LG110_XDMA_RING *Ring, const LG110_CP_IO *Io)
{
    ULONG_PTR Cpu = (ULONG_PTR)Buffer->Cpu;

    return Cpu && !(Cpu % sizeof(ULONG)) && Buffer->Bytes >= Required &&
           Cpu <= MAXULONG_PTR - (Buffer->Bytes - 1) && Buffer->Bytes <= GartBytes &&
           Buffer->GpuAddress <= GartBytes - Buffer->Bytes &&
           !Lg110IntervalsOverlap(Cpu, Buffer->Bytes, (ULONG_PTR)Ring, sizeof(*Ring)) &&
           !Lg110IntervalsOverlap(Cpu, Buffer->Bytes, (ULONG_PTR)Io, sizeof(*Io));
}

static BOOLEAN
Lg110BuffersOverlap(const LG110_XDMA_BUFFER *Left, const LG110_XDMA_BUFFER *Right)
{
    return Lg110IntervalsOverlap((ULONG_PTR)Left->Cpu, Left->Bytes, (ULONG_PTR)Right->Cpu, Right->Bytes) ||
           Lg110IntervalsOverlap(Left->GpuAddress, Left->Bytes, Right->GpuAddress, Right->Bytes);
}

static ULONG
Lg110RingPageBytes(ULONG GartBytes)
{
    if (GartBytes == (128u << 20))
        return 4096;
    if (GartBytes == (256u << 20))
        return 16384;
    return 0;
}

static BOOLEAN
Lg110CheckRingMemory(const LG110_XDMA_MEMORY *Memory, const LG110_XDMA_RING *Ring,
                     const LG110_RESOURCES *Resources, const LG110_CP_IO *Io, const LG110_CP_INFO *Cp)
{
    const LG110_XDMA_BUFFER *Buffers[] = {&Memory->Ring, &Memory->Ib, &Memory->Fence};
    const ULONG Required[] = {LG110_XDMA_RING_WORDS * sizeof(ULONG), LG110_XDMA_WORDS * sizeof(ULONG),
                              sizeof(ULONG)};
    ULONG PageBytes = Lg110RingPageBytes(Memory->GartBytes);
    ULONG Index, Other;

    if (!PageBytes || Memory->Ring.GpuAddress % PageBytes || Memory->Ib.GpuAddress % LG110_XDMA_IB_ALIGNMENT ||
        Memory->Fence.GpuAddress % sizeof(ULONG))
        return FALSE;
    for (Index = 0; Index < RTL_NUMBER_OF(Buffers); ++Index)
    {
        const LG110_XDMA_BUFFER *Buffer = Buffers[Index];
        ULONG_PTR Cpu = (ULONG_PTR)Buffer->Cpu;

        if (!Lg110ValidBuffer(Buffer, Required[Index], Memory->GartBytes, Ring, Io) ||
            Lg110IntervalsOverlap(Cpu, Buffer->Bytes, (ULONG_PTR)Resources, sizeof(*Resources)) ||
            (Cp && Lg110IntervalsOverlap(Cpu, Buffer->Bytes, (ULONG_PTR)Cp, sizeof(*Cp))) ||
            Lg110IntervalsOverlap(Cpu, Buffer->Bytes, (ULONG_PTR)Memory, sizeof(*Memory)))
            return FALSE;
        for (Other = 0; Other < Index; ++Other)
        {
            if (Lg110BuffersOverlap(Buffer, Buffers[Other]))
                return FALSE;
        }
    }
    return TRUE;
}

static NTSTATUS
Lg110CheckWptr(const LG110_XDMA_RING *Ring, ULONG Expected)
{
    ULONG Value;
    NTSTATUS Status = Lg110RingRead(Ring->Io, Ring->Graphics ? LG110_GFX_WPTR : LG110_XDMA_WPTR, &Value);
    if (Status != STATUS_SUCCESS)
        return Status;
    return Value == Expected ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
Lg110StartRing(BOOLEAN Graphics, LG110_XDMA_RING *Ring, const LG110_RESOURCES *Resources, const LG110_CP_IO *Io,
                   const LG110_CP_INFO *Cp, const LG110_XDMA_MEMORY *Memory)
{
    static const ULONG DmaPorts[] = {LG110_XDMA_WPTR, LG110_XDMA_RPTR, LG110_XDMA_BASE_LOW, LG110_XDMA_BASE_HIGH};
    static const ULONG GfxPorts[] = {LG110_GFX_WPTR, LG110_GFX_RPTR, LG110_GFX_BASE_LOW, LG110_GFX_BASE_HIGH};
    const ULONG *Offsets = Graphics ? GfxPorts : DmaPorts;
    ULONG Index, Value;
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Ring || !Resources || !Io || !Cp || !Memory)
        return STATUS_INVALID_PARAMETER;
    if (Ring->Phase != Lg110RingCold || !Io->BothCrtcsDisabled)
        return STATUS_INVALID_DEVICE_STATE;
    Status = Lg110CheckRingIo(Io, &Resources->Bar0, Io->Context);
    if (Status != STATUS_SUCCESS)
        return Status;
    if (Cp->HardwareId != 0x110)
        return STATUS_NOT_SUPPORTED;
    if (!Memory->GartFlushed || !Memory->BusMasterEnabled || !Memory->DmaCoherent)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Lg110CheckRingMemory(Memory, Ring, Resources, Io, Cp))
        return STATUS_INVALID_PARAMETER;

    Status = Lg110RingRead(Io, LG110_CP_STATUS, &Value);
    if (Status != STATUS_SUCCESS || Value != LG110_CP_DONE)
        return Status != STATUS_SUCCESS ? Status : STATUS_DEVICE_NOT_READY;
    Status = Lg110RingRead(Io, LG110_HARDWARE_INFO, &Value);
    if (Status != STATUS_SUCCESS || (Value & 0xfff) != Cp->HardwareId)
        return Status != STATUS_SUCCESS ? Status : STATUS_NOT_SUPPORTED;
    Status = Lg110RingRead(Io, Offsets[0], &Value);
    if (Status != STATUS_SUCCESS || Value)
        return Status != STATUS_SUCCESS ? Status : STATUS_DEVICE_BUSY;

    Ring->Graphics = Graphics;
    Ring->GfxVerified = FALSE;
    Ring->VmFlushPending = FALSE;
    Ring->Io = Io;
    Ring->Context = Io->Context;
    Ring->Resources = *Resources;
    Ring->Memory = *Memory;
    Ring->WriteIndex = 0;
    Ring->Phase = Lg110RingUncertain;
    for (Index = 0; Index < LG110_XDMA_RING_WORDS; ++Index)
        Memory->Ring.Cpu[Index] = LG110_XDMA_NOP;
    KeMemoryBarrier();
    for (Index = 0; Index < RTL_NUMBER_OF(DmaPorts); ++Index)
    {
        if (Graphics && Index == 2)
        {
            Status = Lg110RingIoStatus(Io->DelayUs(Io->Context, 1000));
            if (Status == STATUS_SUCCESS)
                Status = Lg110CheckRingIo(Io, &Ring->Resources.Bar0, Ring->Context);
            if (Status != STATUS_SUCCESS)
                return Status;
            if (!Io->BothCrtcsDisabled)
                return STATUS_INVALID_DEVICE_STATE;
        }
        Value = Index == 2 ? Memory->Ring.GpuAddress : 0;
        Status = Lg110RingIoStatus(Io->Write32(Io->Context, Offsets[Index], Value));
        if (Status != STATUS_SUCCESS)
            return Status;
    }
    Status = Lg110CheckWptr(Ring, 0);
    if (Status == STATUS_SUCCESS)
        Ring->Phase = Lg110RingReady;
    return Status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110StartXdmaRing(LG110_XDMA_RING *Ring, const LG110_RESOURCES *Resources, const LG110_CP_IO *Io,
                   const LG110_CP_INFO *Cp, const LG110_XDMA_MEMORY *Memory)
{
    return Lg110StartRing(FALSE, Ring, Resources, Io, Cp, Memory);
}

static NTSTATUS
Lg110CheckReadyRing(const LG110_XDMA_RING *Ring)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Ring)
        return STATUS_INVALID_PARAMETER;
    if (Ring->Phase != Lg110RingReady)
        return Ring->Phase == Lg110RingPending ? STATUS_DEVICE_BUSY : STATUS_INVALID_DEVICE_STATE;
    if (Ring->VmFlushPending)
        return STATUS_INVALID_DEVICE_STATE;
    if (Ring->WriteIndex >= LG110_XDMA_RING_WORDS || Ring->WriteIndex % LG110_XDMA_WORDS)
        return STATUS_DEVICE_DATA_ERROR;
    return Lg110CheckRingIo(Ring->Io, &Ring->Resources.Bar0, Ring->Context);
}

static NTSTATUS
Lg110CheckProducer(LG110_XDMA_RING *Ring)
{
    NTSTATUS Status = Lg110CheckWptr(Ring, Ring->WriteIndex);
    if (Status != STATUS_SUCCESS)
        Ring->Phase = Lg110RingUncertain;
    return Status;
}

static NTSTATUS
Lg110PublishBlock(LG110_XDMA_RING *Ring, const ULONG *Words, ULONG Count, ULONG Sequence)
{
    const LG110_CP_IO *Io = Ring->Io;
    const ULONG Mask = LG110_XDMA_RING_WORDS - 1;
    ULONG Index;
    NTSTATUS Status;

    for (Index = 0; Index < Count; ++Index)
        Ring->Memory.Ring.Cpu[(Ring->WriteIndex + Index) & Mask] = Words[Index];
    Ring->Sequence = Sequence;
    Ring->WriteIndex = (Ring->WriteIndex + Count) & Mask;
    Ring->Phase = Lg110RingDraining;
    KeMemoryBarrier();
    Status = Lg110RingIoStatus(Io->Write32(Io->Context, Ring->Graphics ? LG110_GFX_WPTR : LG110_XDMA_WPTR,
                                                Ring->WriteIndex));
    if (Status != STATUS_SUCCESS)
        return Status;
    Status = Lg110CheckWptr(Ring, Ring->WriteIndex);
    if (Status == STATUS_SUCCESS)
        Ring->Phase = Lg110RingPending;
    return Status;
}

static NTSTATUS
Lg110PrepareQueue(const LG110_XDMA_RING *Ring, ULONG Sequence, LG110_XDMA_QUEUE *Queue)
{
    NTSTATUS Status = Lg110CheckReadyRing(Ring);

    if (Status != STATUS_SUCCESS)
        return Status;
    if (Ring->Graphics)
        return STATUS_INVALID_DEVICE_STATE;
    Queue->GartBytes = Ring->Memory.GartBytes;
    Queue->RingAddress = Ring->Memory.Ring.GpuAddress;
    Queue->RingWords = LG110_XDMA_RING_WORDS;
    Queue->WriteIndex = Ring->WriteIndex;
    /* Fence retirement permits reuse except for the last block, whose trailing NOPs may still be fetched. */
    Queue->ReadIndex = (Queue->WriteIndex - LG110_XDMA_WORDS) & (Queue->RingWords - 1);
    Queue->IbAddress = Ring->Memory.Ib.GpuAddress;
    Queue->FenceAddress = Ring->Memory.Fence.GpuAddress;
    Queue->Sequence = Sequence;
    return STATUS_SUCCESS;
}

static NTSTATUS
Lg110SubmitPlan(LG110_XDMA_RING *Ring, const LG110_XDMA_PLAN *Plan, ULONG Sequence)
{
    ULONG Index;
    NTSTATUS Status;

    if (*Ring->Memory.Fence.Cpu == Sequence)
        return STATUS_INVALID_PARAMETER;
    Status = Lg110CheckProducer(Ring);
    if (Status != STATUS_SUCCESS)
        return Status;
    for (Index = 0; Index < LG110_XDMA_WORDS; ++Index)
        Ring->Memory.Ib.Cpu[Index] = Plan->Ib[Index];
    return Lg110PublishBlock(Ring, Plan->Ring, RTL_NUMBER_OF(Plan->Ring), Sequence);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110SubmitXdmaCopy(LG110_XDMA_RING *Ring, const LG110_RANGE *Gop, const LG110_PLACEMENT *Source,
                    const LG110_PLACEMENT *Destination, ULONG Bytes, ULONG Sequence)
{
    LG110_XDMA_PLAN Plan;
    LG110_XDMA_QUEUE Queue;
    NTSTATUS Status = Lg110PrepareQueue(Ring, Sequence, &Queue);

    if (Status != STATUS_SUCCESS)
        return Status;
    Status = Lg110PlanCopy(&Ring->Resources, Gop, Source, Destination, Bytes, &Queue, &Plan);
    if (Status != STATUS_SUCCESS)
        return Status;
    return Lg110SubmitPlan(Ring, &Plan, Sequence);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110SubmitXdmaUpload(LG110_XDMA_RING *Ring, const LG110_RANGE *Gop, const LG110_XDMA_BUFFER *Source,
                      const LG110_PLACEMENT *Destination, ULONG Bytes, ULONG Sequence)
{
    LG110_XDMA_PLAN Plan;
    LG110_XDMA_QUEUE Queue;
    NTSTATUS Status = Lg110PrepareQueue(Ring, Sequence, &Queue);

    if (Status != STATUS_SUCCESS)
        return Status;
    if (!Source || !Bytes || !Lg110ValidBuffer(Source, Bytes, Queue.GartBytes, Ring, Ring->Io) ||
        Lg110BuffersOverlap(Source, &Ring->Memory.Ring) || Lg110BuffersOverlap(Source, &Ring->Memory.Ib) ||
        Lg110BuffersOverlap(Source, &Ring->Memory.Fence))
        return STATUS_INVALID_PARAMETER;
    Status = Lg110PlanUpload(&Ring->Resources, Gop, Source, Destination, Bytes, &Queue, &Plan);
    if (Status != STATUS_SUCCESS)
        return Status;
    return Lg110SubmitPlan(Ring, &Plan, Sequence);
}

static NTSTATUS
Lg110CheckIbMemory(const LG110_XDMA_RING *Ring)
{
    const LG110_XDMA_MEMORY *Memory = &Ring->Memory;
    ULONG_PTR SystemStart = (ULONG_PTR)MM_SYSTEM_RANGE_START;

    if (!Memory->GartFlushed || !Memory->BusMasterEnabled || !Memory->DmaCoherent)
        return STATUS_INVALID_DEVICE_STATE;
    if ((Ring->VmFlushPending && Memory->Fence.Bytes < 3 * sizeof(ULONG)) ||
        !SystemStart || (ULONG_PTR)Memory->Ring.Cpu < SystemStart ||
        (ULONG_PTR)Memory->Ib.Cpu < SystemStart || (ULONG_PTR)Memory->Fence.Cpu < SystemStart ||
        !Lg110CheckRingMemory(Memory, Ring, &Ring->Resources, Ring->Io, NULL))
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

static NTSTATUS
Lg110WaitFence(LG110_XDMA_RING *Ring, ULONG TimeoutUs, ULONG PollUs)
{
    const LG110_CP_IO *Io;
    LG110_RING_PHASE Completed;
    ULONG Delay;
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Ring)
        return STATUS_INVALID_PARAMETER;
    if (Ring->Phase != Lg110RingPending && Ring->Phase != Lg110RingDraining)
        return STATUS_INVALID_DEVICE_STATE;
    Io = Ring->Io;
    Completed = Ring->Phase == Lg110RingPending ? Lg110RingReady : Lg110RingStopped;
    if (Ring->VmFlushPending || (Ring->Graphics && Ring->GfxVerified))
    {
        Status = Lg110CheckIbMemory(Ring);
        if (Status != STATUS_SUCCESS)
        {
            Ring->Phase = Lg110RingDraining;
            return Status;
        }
    }
    for (;;)
    {
        Status = Lg110CheckRingIo(Io, &Ring->Resources.Bar0, Ring->Context);
        if (Status != STATUS_SUCCESS)
        {
            Ring->Phase = Lg110RingDraining;
            return Status;
        }
        if (Ring->Memory.Fence.Cpu[0] == Ring->Sequence &&
            (!Ring->VmFlushPending || Ring->Memory.Fence.Cpu[2] == Ring->Sequence))
            break;
        if (!TimeoutUs)
            return STATUS_IO_TIMEOUT;
        Ring->Phase = Lg110RingDraining;
        Delay = min(TimeoutUs, PollUs);
        Status = Lg110RingIoStatus(Io->DelayUs(Io->Context, Delay));
        if (Status != STATUS_SUCCESS)
            return Status;
        TimeoutUs -= Delay;
    }
    KeMemoryBarrier();
    Ring->VmFlushPending = FALSE;
    Ring->Phase = Completed;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110ProbeXdmaWrite(LG110_XDMA_RING *Ring, ULONG TimeoutUs)
{
    ULONG Words[LG110_XDMA_WORDS], Index;
    NTSTATUS Status = Lg110CheckReadyRing(Ring);

    if (Status != STATUS_SUCCESS)
        return Status;
    Status = Lg110CheckProducer(Ring);
    if (Status != STATUS_SUCCESS)
        return Status;
    Words[0] = LG110_XDMA_WRITE | LG110_WRITE_MEMORY | LG110_WRITE_WAIT;
    Words[1] = Ring->Memory.Fence.GpuAddress;
    Words[2] = 0;
    Words[3] = LG110_PROBE_RESULT;
    for (Index = 4; Index < LG110_XDMA_WORDS; ++Index)
        Words[Index] = LG110_XDMA_NOP;
    *Ring->Memory.Fence.Cpu = LG110_PROBE_INITIAL;
    Status = Lg110PublishBlock(Ring, Words, RTL_NUMBER_OF(Words), LG110_PROBE_RESULT);
    if (Status != STATUS_SUCCESS)
        return Status;
    return Lg110WaitFence(Ring, TimeoutUs, 1);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110PollXdmaFence(LG110_XDMA_RING *Ring, ULONG TimeoutUs)
{
    return Lg110WaitFence(Ring, TimeoutUs, LG110_FENCE_POLL_US);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110StopXdmaRing(LG110_XDMA_RING *Ring, ULONG TimeoutUs)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Ring)
        return STATUS_INVALID_PARAMETER;
    if (Ring->Phase == Lg110RingReady || Ring->Phase == Lg110RingStopped)
    {
        Ring->Phase = Lg110RingStopped;
        return STATUS_SUCCESS;
    }
    if (Ring->Phase != Lg110RingPending && Ring->Phase != Lg110RingDraining)
        return STATUS_INVALID_DEVICE_STATE;
    Ring->Phase = Lg110RingDraining;
    return Lg110PollXdmaFence(Ring, TimeoutUs);
}

static VOID
Lg110EmitFence(ULONG *Words, ULONG Address, ULONG Sequence)
{
    Words[0] = LG110_FENCE;
    Words[1] = Address;
    Words[2] = 0;
    Words[3] = Sequence;
}

static VOID
Lg110BuildIbBlock(const LG110_XDMA_RING *Ring, ULONG *Words, ULONG Count, ULONGLONG IbVa,
                  ULONG Control, ULONG Sequence)
{
    ULONG Index;

    Words[0] = LG110_INDIRECT;
    Words[1] = (ULONG)IbVa;
    Words[2] = (ULONG)(IbVa >> 32);
    Words[3] = Control;
    Lg110EmitFence(Words + 4, Ring->Memory.Fence.GpuAddress, Sequence);
    for (Index = 8; Index < Count; ++Index)
        Words[Index] = LG110_XDMA_NOP;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110ProbeGfxRing(LG110_XDMA_RING *Ring, const LG110_RESOURCES *Resources, const LG110_CP_IO *Io,
                  const LG110_CP_INFO *Cp, const LG110_XDMA_MEMORY *Memory, ULONG TimeoutUs)
{
    LG110_XDMA_PLAN Plan = {0};
    NTSTATUS Status;

    if (!Memory || Memory->Fence.Bytes < 2 * sizeof(ULONG))
        return STATUS_INVALID_PARAMETER;
    Status = Lg110StartRing(TRUE, Ring, Resources, Io, Cp, Memory);
    if (Status == STATUS_SUCCESS)
        Status = Lg110ProbeXdmaWrite(Ring, TimeoutUs);
    if (Status != STATUS_SUCCESS)
        return Status;

    Memory->Fence.Cpu[1] = LG110_PROBE_INITIAL;
    Plan.Ib[0] = LG110_XDMA_WRITE | LG110_WRITE_MEMORY | LG110_WRITE_WAIT;
    Plan.Ib[1] = Memory->Fence.GpuAddress + sizeof(ULONG);
    Plan.Ib[3] = LG110_PROBE_RESULT;
    Lg110BuildIbBlock(Ring, Plan.Ring, RTL_NUMBER_OF(Plan.Ring), Memory->Ib.GpuAddress, 4, 1);
    Status = Lg110SubmitPlan(Ring, &Plan, 1);
    if (Status == STATUS_SUCCESS)
        Status = Lg110WaitFence(Ring, TimeoutUs, LG110_FENCE_POLL_US);
    if (Status == STATUS_SUCCESS && Memory->Fence.Cpu[1] != LG110_PROBE_RESULT)
    {
        Ring->Phase = Lg110RingUncertain;
        return STATUS_DEVICE_DATA_ERROR;
    }
    if (Status == STATUS_SUCCESS)
        Ring->GfxVerified = TRUE;
    return Status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110CheckIbSubmission(LG110_XDMA_RING *Ring, BOOLEAN Graphics, ULONG WordCount, ULONG Sequence)
{
    NTSTATUS Status = Lg110CheckReadyRing(Ring);

    if (Status != STATUS_SUCCESS)
        return Status;
    if (Ring->Graphics != Graphics || (Graphics && !Ring->GfxVerified))
        return STATUS_INVALID_DEVICE_STATE;
    if (WordCount < (Graphics ? 2u : LG110_XDMA_WORDS) || WordCount % (Graphics ? 2u : 8u) ||
        WordCount > LG110_IB_WORDS || Ring->Sequence == Sequence)
        return STATUS_INVALID_PARAMETER;
    Status = Lg110CheckIbMemory(Ring);
    if (Status != STATUS_SUCCESS)
        return Status;
    if (*Ring->Memory.Fence.Cpu != Ring->Sequence)
    {
        Ring->Phase = Lg110RingUncertain;
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110SubmitGfxIb(LG110_XDMA_RING *Ring, const uint32_t *KernelWords, ULONG WordCount, ULONG Sequence)
{
    const LG110_XDMA_MEMORY *Memory;
    ULONG_PTR Source = (ULONG_PTR)KernelWords;
    ULONG Block[LG110_XDMA_WORDS], Bytes, Index;
    NTSTATUS Status = Lg110CheckIbSubmission(Ring, TRUE, WordCount, Sequence);

    if (Status != STATUS_SUCCESS)
        return Status;
    Memory = &Ring->Memory;
    if (WordCount > Memory->Ib.Bytes / sizeof(uint32_t))
        return STATUS_INVALID_PARAMETER;
    Bytes = WordCount * sizeof(uint32_t);
    if (Source < (ULONG_PTR)MM_SYSTEM_RANGE_START || Source % sizeof(uint32_t) ||
        Source > MAXULONG_PTR - (Bytes - 1) ||
        Lg110IntervalsOverlap(Source, Bytes, (ULONG_PTR)Ring, sizeof(*Ring)) ||
        Lg110IntervalsOverlap(Source, Bytes, (ULONG_PTR)Ring->Io, sizeof(*Ring->Io)) ||
        Lg110IntervalsOverlap(Source, Bytes, (ULONG_PTR)Memory->Ring.Cpu, Memory->Ring.Bytes) ||
        Lg110IntervalsOverlap(Source, Bytes, (ULONG_PTR)Memory->Ib.Cpu, Memory->Ib.Bytes) ||
        Lg110IntervalsOverlap(Source, Bytes, (ULONG_PTR)Memory->Fence.Cpu, Memory->Fence.Bytes))
        return STATUS_INVALID_PARAMETER;
    Status = Lg110CheckProducer(Ring);
    if (Status != STATUS_SUCCESS)
        return Status;
    Lg110BuildIbBlock(Ring, Block, RTL_NUMBER_OF(Block), Memory->Ib.GpuAddress, WordCount, Sequence);
    for (Index = 0; Index < WordCount; ++Index)
        Memory->Ib.Cpu[Index] = KernelWords[Index];
    return Lg110PublishBlock(Ring, Block, RTL_NUMBER_OF(Block), Sequence);
}

static VOID
Lg110EmitWreg(ULONG *Words, ULONG Register, ULONG Value)
{
    Words[0] = LG110_WREG;
    Words[1] = Register;
    Words[2] = Value;
}

static NTSTATUS
Lg110SubmitVmIb(LG110_XDMA_RING *Ring, BOOLEAN Graphics, ULONG Vmid, ULONG Pasid, ULONGLONG Root,
                ULONGLONG IbVa, ULONG WordCount, ULONG Sequence)
{
    const LG110_XDMA_BUFFER *Fence;
    ULONGLONG VramBytes;
    ULONG Block[32], Pgd, PageBytes, RootBytes;
    NTSTATUS Status = Lg110CheckIbSubmission(Ring, Graphics, WordCount, Sequence);

    if (Status != STATUS_SUCCESS)
        return Status;
    Fence = &Ring->Memory.Fence;
    VramBytes = Ring->Resources.Vram.Length;
    PageBytes = Lg110RingPageBytes(Ring->Memory.GartBytes);
    RootBytes = PageBytes == 4096 ? 2 * PageBytes : PageBytes;
    if (!Vmid || Vmid > 3 || !Pasid || Pasid > MAXUSHORT ||
        !PageBytes || Fence->Bytes < 3 * sizeof(ULONG) ||
        VramBytes < LG110_VBIOS_TAIL + RootBytes || VramBytes > MAXULONG ||
        Root < LG110_DC_WINDOW || Root % PageBytes ||
        Root - LG110_DC_WINDOW > VramBytes - LG110_VBIOS_TAIL - RootBytes ||
        IbVa % (Graphics ? 32u : LG110_XDMA_IB_ALIGNMENT) || IbVa < LG110_VM_RESERVED ||
        IbVa > (1ULL << 40) - LG110_VM_RESERVED - WordCount * sizeof(uint32_t))
        return STATUS_INVALID_PARAMETER;
    Status = Lg110CheckProducer(Ring);
    if (Status != STATUS_SUCCESS)
        return Status;

    Block[0] = LG110_VM_BIND;
    Block[1] = Graphics ? LG110_VM_BIND_GFX : LG110_VM_BIND_XDMA;
    Block[2] = Vmid;
    Block[3] = Pasid;
    Pgd = LG110_MMU_PGD_BASE + Vmid * 8;
    Lg110EmitWreg(Block + 4, Pgd, (ULONG)Root);
    Lg110EmitWreg(Block + 7, Pgd + 4, (ULONG)(Root >> 32));
    Lg110EmitWreg(Block + 10, LG110_MMU_FLUSH_CTRL, (Vmid << 8) | 1);
    Lg110EmitFence(Block + 13, Fence->GpuAddress + 8, Sequence);
    Lg110BuildIbBlock(Ring, Block + 17, RTL_NUMBER_OF(Block) - 17, IbVa, (Vmid << 24) | WordCount, Sequence);
    Fence->Cpu[2] = ~Sequence;
    Ring->VmFlushPending = TRUE;
    return Lg110PublishBlock(Ring, Block, RTL_NUMBER_OF(Block), Sequence);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110SubmitXdmaVmIb(LG110_XDMA_RING *Ring, ULONG Vmid, ULONG Pasid, ULONGLONG Root,
                    ULONGLONG IbVa, ULONG WordCount, ULONG Sequence)
{
    return Lg110SubmitVmIb(Ring, FALSE, Vmid, Pasid, Root, IbVa, WordCount, Sequence);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110SubmitGfxVmIb(LG110_XDMA_RING *Ring, ULONG Vmid, ULONG Pasid, ULONGLONG Root,
                   ULONGLONG IbVa, ULONG WordCount, ULONG Sequence)
{
    return Lg110SubmitVmIb(Ring, TRUE, Vmid, Pasid, Root, IbVa, WordCount, Sequence);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110WaitGfxFence(LG110_XDMA_RING *Ring, ULONG TimeoutUs)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Ring || TimeoutUs > LG110_GFX_MAX_WAIT_US)
        return STATUS_INVALID_PARAMETER;
    if (!Ring->Graphics || !Ring->GfxVerified)
        return STATUS_INVALID_DEVICE_STATE;
    return Lg110WaitFence(Ring, TimeoutUs, LG110_FENCE_POLL_US);
}
