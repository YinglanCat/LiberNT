/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Drain coherent LG100 interrupt vectors and acknowledge the consumed prefix
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "ih.h"

#define IH_WPTR           0x4cu
#define IH_RPTR           0x50u
#define IH_HOST_INT       0x88u
#define IH_VECTOR_WORDS   4u
#define IH_INDEX_MASK     (LG110_IH_WORDS - 1u)
#define IH_PAGE_INVALID   0x92u
#define IH_MEM_PROTECTION 0x93u
#define IH_GFX_EOP        0xb5u
#define IH_XDMA_TRAP      0xe0u

static BOOLEAN
IhOverlap(ULONG_PTR A, SIZE_T SizeA, ULONG_PTR B, SIZE_T SizeB)
{
    return A < B ? B - A < SizeA : A - B < SizeB;
}

static NTSTATUS
IhCompletion(NTSTATUS Status)
{
    if (Status == STATUS_TIMEOUT)
        return STATUS_IO_TIMEOUT;
    if (Status != STATUS_SUCCESS && NT_SUCCESS(Status))
        return STATUS_IO_DEVICE_ERROR;
    return Status;
}

static VOID
IhConsume(const volatile ULONG *Words, LG110_IH_STATE *State)
{
    LG110_IH_EVENT Event = {0};
    ULONG Identity;

    Event.SourceId = (UCHAR)Words[0];
    Event.Data0 = Words[1];
    Identity = Words[2];
    Event.Data1 = Words[3];
    Event.RingId = (UCHAR)Identity;
    Event.Vmid = (UCHAR)(Identity >> 8);
    Event.Pasid = (USHORT)(Identity >> 16);
    switch (Event.SourceId)
    {
        case IH_PAGE_INVALID:
        case IH_MEM_PROTECTION:
            Event.FaultStatus = (USHORT)(Event.Data1 >> 16);
            if (!State->FaultCount)
                State->FirstFault = Event;
            if (State->FaultCount != MAXULONG)
                ++State->FaultCount;
            break;
        case IH_GFX_EOP:
            ++State->GfxEopCount;
            break;
        case IH_XDMA_TRAP:
            ++State->XdmaTrapCount;
            break;
        default:
            if (!State->UnhandledCount)
                State->FirstUnhandled = Event;
            if (State->UnhandledCount != MAXULONG)
                ++State->UnhandledCount;
            break;
    }
    State->LastEvent = Event;
}

static NTSTATUS
IhBind(const LG110_CP_IO *Io, const volatile ULONG *Ring, LG110_IH_STATE *State)
{
    if (State->ReadIndex >= LG110_IH_WORDS || State->ReadIndex % IH_VECTOR_WORDS ||
        (State->AckPending && (State->WriteIndex >= LG110_IH_WORDS || State->WriteIndex % IH_VECTOR_WORDS)))
        return STATUS_INVALID_PARAMETER;
    if (!State->Context)
    {
        State->Context = Io->Context;
        State->Bar0 = Io->Mapping.Base;
        State->Ring = Ring;
    }
    else if (State->Context != Io->Context || State->Ring != Ring ||
             State->Bar0.QuadPart != Io->Mapping.Base.QuadPart)
        return STATUS_INVALID_DEVICE_STATE;
    return STATUS_SUCCESS;
}

static VOID
IhLatch(LG110_IH_STATE *State, NTSTATUS Status)
{
    if (State->Failure == STATUS_SUCCESS)
        State->Failure = Status;
}

static BOOLEAN
IhBatch(const LG110_CP_IO *Io, const volatile ULONG *Ring, LG110_IH_STATE *State,
        PULONG Remaining)
{
    ULONG Index, Target, Count, Decoded;
    NTSTATUS Status;

    State->RawWriteIndex = MAXULONG;
    Status = IhCompletion(Io->Read32(Io->Context, IH_WPTR, &State->RawWriteIndex));
    if (Status != STATUS_SUCCESS)
    {
        IhLatch(State, Status);
        return FALSE;
    }
    Target = State->RawWriteIndex & IH_INDEX_MASK;
    Count = (Target - State->ReadIndex) & IH_INDEX_MASK;
    Index = State->AckPending ? State->WriteIndex : State->ReadIndex;
    Decoded = (Index - State->ReadIndex) & IH_INDEX_MASK;
    if (State->RawWriteIndex == MAXULONG || Target % IH_VECTOR_WORDS || Count < Decoded)
    {
        IhLatch(State, STATUS_DEVICE_DATA_ERROR);
        return FALSE;
    }
    State->WriteIndex = Target;
    if (!Count || Count > *Remaining)
        return FALSE;
    *Remaining -= Count;

    KeMemoryBarrier();
    for (Count -= Decoded; Count; Count -= IH_VECTOR_WORDS)
    {
        IhConsume(Ring + Index, State);
        Index = (Index + IH_VECTOR_WORDS) & IH_INDEX_MASK;
    }
    KeMemoryBarrier();
    Status = IhCompletion(Io->Write32(Io->Context, IH_RPTR, Target));
    if (Status != STATUS_SUCCESS)
    {
        State->AckPending = TRUE;
        IhLatch(State, Status);
        return FALSE;
    }
    State->ReadIndex = Target;
    State->AckPending = FALSE;
    if (State->FaultCount || State->UnhandledCount)
        IhLatch(State, State->FaultCount ? STATUS_IO_DEVICE_ERROR : STATUS_DEVICE_DATA_ERROR);
    return TRUE;
}

BOOLEAN
Lg110ServiceIh(const LG110_CP_IO *Io, const volatile ULONG *Ring, LG110_IH_STATE *State)
{
    ULONG Remaining = LG110_IH_WORDS;
    NTSTATUS Status;

    Status = IhBind(Io, Ring, State);
    if (Status == STATUS_SUCCESS)
        Status = IhCompletion(Io->Write32(Io->Context, IH_HOST_INT, 0));
    if (Status != STATUS_SUCCESS)
    {
        IhLatch(State, Status);
        return FALSE;
    }
    return IhBatch(Io, Ring, State, &Remaining);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110DrainIh(const LG110_CP_IO *Io, const volatile ULONG *Ring, ULONG RingBytes,
             LG110_IH_STATE *State)
{
    ULONG Remaining = LG110_IH_WORDS;
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Io || !Io->Context || !Io->Read32 || !Io->Write32 || !State || !Ring ||
        RingBytes < LG110_IH_BYTES || (ULONG_PTR)Ring % sizeof(ULONG) ||
        (ULONG_PTR)Ring > MAXULONG_PTR - (LG110_IH_BYTES - 1) ||
        IhOverlap((ULONG_PTR)Ring, LG110_IH_BYTES, (ULONG_PTR)State, sizeof(*State)) ||
        IhOverlap((ULONG_PTR)Ring, LG110_IH_BYTES, (ULONG_PTR)Io, sizeof(*Io)) ||
        IhOverlap((ULONG_PTR)Io, sizeof(*Io), (ULONG_PTR)State, sizeof(*State)))
        return STATUS_INVALID_PARAMETER;
    if (!Io->ExclusiveColdStart || !Io->FirmwareDisplayReleased || Io->PowerState != PowerDeviceD0)
        return STATUS_INVALID_DEVICE_STATE;
    if (Io->Mapping.Length != 0x100 || Io->Mapping.Base.QuadPart <= 0 || (Io->Mapping.Base.LowPart & 0xff))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    Status = IhBind(Io, Ring, State);
    if (Status != STATUS_SUCCESS)
        return Status;

    while (IhBatch(Io, Ring, State, &Remaining))
        ;
    if (State->Failure != STATUS_SUCCESS)
        return State->Failure;
    return State->ReadIndex == State->WriteIndex ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
}
