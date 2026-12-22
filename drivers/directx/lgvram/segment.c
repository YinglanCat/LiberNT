/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Partition the display aperture for VidMm and private COPY execution
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "segment.h"

C_ASSERT(LG_PAGE == LG110_LAYOUT_PAGE);

static BOOLEAN
LgEqualRange(const LG110_RANGE *A, const LG110_RANGE *B)
{
    return A->Base.QuadPart == B->Base.QuadPart && A->Length == B->Length;
}

static BOOLEAN
LgEqualPlacement(const LG110_PLACEMENT *A, const LG110_PLACEMENT *B)
{
    return LgEqualRange(&A->Cpu, &B->Cpu) && A->Offset == B->Offset && A->DcAddress == B->DcAddress;
}

static NTSTATUS
LgPlanSegment(LG_SEGMENT *Plan, const LG110_RESOURCES *Resources, const LG110_RANGE *Gop,
              const LG110_PLACEMENT *Cursor, const LG_ENGINE *Engine, const LG110_PLACEMENT *Scanout)
{
    const LG110_RESOURCES *Active = &Engine->Ring.Resources;
    const LG110_PLACEMENT Empty = {0};
    LG110_PLACEMENT Expected;
    LG110_RANGE Reserved[4];
    ULONGLONG Start, Available;
    ULONG Pages, ScratchBytes;
    NTSTATUS Status;

    if (!LgEqualRange(&Active->Vram, &Resources->Vram) || !LgEqualRange(&Active->Bar0, &Resources->Bar0) ||
        !LgEqualRange(&Active->Bar4, &Resources->Bar4) || !LgEqualRange(&Engine->Config.Gop, Gop) ||
        Gop->Base.QuadPart != Resources->Vram.Base.QuadPart || !LgEqualRange(&Engine->Cursor, &Cursor->Cpu))
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Status = Lg110FindVram(Resources, Gop, NULL, 0, LG110_CURSOR_BYTES, LG110_CURSOR_SLOT_BYTES, &Expected);
    if (Status != STATUS_SUCCESS)
        return Status;
    if (!LgEqualPlacement(&Expected, Cursor))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Reserved[0] = Cursor->Cpu;
    Status = Lg110FindVram(Resources, Gop, Reserved, 1, LG_LOCAL_BYTES, LG_PAGE, &Expected);
    if (Status != STATUS_SUCCESS)
        return Status;
    if (!LgEqualPlacement(&Expected, &Engine->Local))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Reserved[1] = Engine->Local.Cpu;
    Status = Lg110FindVram(Resources, Gop, Reserved, 2, (ULONG)Gop->Length, LG_PAGE, &Plan->Scanout);
    if (Status != STATUS_SUCCESS)
        return Status;
    if (Scanout && !LgEqualPlacement(Scanout, &Empty) && !LgEqualPlacement(Scanout, &Plan->Scanout))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Reserved[2] = Plan->Scanout.Cpu;

    Start = ALIGN_UP_BY(Gop->Length, LG_PAGE);
    if (Plan->Scanout.Offset <= Start)
        return STATUS_INSUFFICIENT_RESOURCES;
    Available = Plan->Scanout.Offset - Start;
    /* LgBindCopyQueue: six fixed pages plus two independently rounded, disjoint runs of up to 1 GiB. */
    Pages = 6 + (ULONG)min(1024ULL, 1 + ((Available + (1u << 21) - 1) >> 21));
    ScratchBytes = ALIGN_UP_BY(Pages * LG_PAGE_4K + LG110_COPY_IB_BYTES, LG_PAGE);
    if (Available < ScratchBytes + LG110_PAGING_IB_BYTES)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = Lg110FindVram(Resources, Gop, Reserved, 3, ScratchBytes, LG_PAGE, &Plan->Scratch);
    if (Status != STATUS_SUCCESS)
        return Status;
    Reserved[3] = Plan->Scratch.Cpu;
    return Lg110FindVram(Resources, Gop, Reserved, RTL_NUMBER_OF(Reserved), (ULONG)Available - ScratchBytes,
                         LG_PAGE, &Plan->Adapter.Segment);
}

NTSTATUS
LgMapSegment(LG_SEGMENT *State, HANDLE DeviceHandle, const LG110_RESOURCES *Resources,
             const LG110_RANGE *Gop, const LG110_PLACEMENT *Cursor, const LG_ENGINE *Engine,
             const LG110_PLACEMENT *Scanout)
{
    LG_SEGMENT Plan = {0};
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!State || !DeviceHandle || !Resources || !Gop || !Cursor || !Engine)
        return STATUS_INVALID_PARAMETER;
    if (State->Engine || Engine->Copy.Queue)
        return STATUS_DEVICE_BUSY;
    if (!Engine->Attempted || !Engine->Online || Engine->HaltAttempted || Engine->Halted ||
        Engine->Io.PowerState != PowerDeviceD0 || !Engine->WriteVerified || !Engine->VmVerified ||
        Engine->Mmu.Phase != Lg110MmuEnabled || Engine->Config.GpuPageBytes != LG_PAGE_4K ||
        Engine->Ring.Memory.GartBytes != LG_GART_BYTES_4K || Engine->Ring.Phase != Lg110RingReady ||
        Engine->Ring.Graphics || Engine->Ring.VmFlushPending)
        return STATUS_DEVICE_NOT_READY;
    if (Engine->Config.DmaBits != 32 && Engine->Config.DmaBits != 40)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Status = LgPlanSegment(&Plan, Resources, Gop, Cursor, Engine, Scanout);
    if (Status != STATUS_SUCCESS)
        return Status;
    Plan.Engine = Engine;
    Plan.Adapter.DeviceHandle = DeviceHandle;
    Plan.Adapter.Resources = *Resources;
    Plan.Adapter.Gop = *Gop;
    Plan.Adapter.DmaBits = Engine->Config.DmaBits;
    Plan.Adapter.GpuPageBytes = Engine->Config.GpuPageBytes;
    Plan.Adapter.PagingBufferBytes = LG110_PAGING_IB_BYTES;
    Plan.ScratchCpu = MmMapIoSpace(Plan.Scratch.Cpu.Base, (SIZE_T)Plan.Scratch.Cpu.Length, MmWriteCombined);
    if (!Plan.ScratchCpu)
        return STATUS_INSUFFICIENT_RESOURCES;
    Plan.SegmentCpu = MmMapIoSpace(Plan.Adapter.Segment.Cpu.Base, (SIZE_T)Plan.Adapter.Segment.Cpu.Length,
                                  MmWriteCombined);
    if (!Plan.SegmentCpu)
    {
        MmUnmapIoSpace((PVOID)Plan.ScratchCpu, (SIZE_T)Plan.Scratch.Cpu.Length);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    *State = Plan;
    return STATUS_SUCCESS;
}

VOID
LgUnmapSegment(LG_SEGMENT *State)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !State || !State->Engine || State->Engine->Copy.Queue)
        return;
    MmUnmapIoSpace((PVOID)State->SegmentCpu, (SIZE_T)State->Adapter.Segment.Cpu.Length);
    MmUnmapIoSpace((PVOID)State->ScratchCpu, (SIZE_T)State->Scratch.Cpu.Length);
    RtlZeroMemory(State, sizeof(*State));
}
