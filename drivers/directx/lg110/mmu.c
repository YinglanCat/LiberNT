/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Program the LG100 MMU through the synchronous BAR0 CP mailbox
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "mmu.h"

#define CP_COMMAND    0x00u
#define CP_STATUS     0x04u
#define CP_ARGUMENT0  0x08u
#define CP_ARGUMENT1  0x0cu
#define CP_RETURN0    0x10u
#define CP_RETURN1    0x14u
#define CP_EC_INT     0x84u
#define CP_DONE       0xd02ed02eu
#define CP_POLL_LIMIT 100000u
#define CP_POLL_US    100u

#define MMU_ENABLE    0x108u
#define MMU_PGD       0x208u
#define MMU_SAFE      0x308u
#define MMU_DIR(Id)   (0x408u | ((Id) << 16))
#define MMU_EXCEPTION 0x508u
#define MMU_FLUSH     0x608u
#define MMU_FLUSH_VMID0 1u
#define MMU_FLUSH_ALL 3u
#define PIPE_FLUSH    0x10au
#define ZIP_DISABLE   0x20bu

static NTSTATUS
Completion(NTSTATUS Status)
{
    if (Status == STATUS_TIMEOUT)
        return STATUS_IO_TIMEOUT;
    if (Status != STATUS_SUCCESS && NT_SUCCESS(Status))
        return STATUS_IO_DEVICE_ERROR;
    return Status;
}

static NTSTATUS
ReadCp(const LG110_CP_IO *Io, ULONG Offset, PULONG Value)
{
    NTSTATUS Status;

    *Value = MAXULONG;
    Status = Completion(Io->Read32(Io->Context, Offset, Value));
    if (Status == STATUS_SUCCESS && *Value == MAXULONG)
        return STATUS_DEVICE_DATA_ERROR;
    return Status;
}

static NTSTATUS
WaitDone(const LG110_CP_IO *Io)
{
    ULONG Index, Value;
    NTSTATUS Status;

    for (Index = 0; Index < CP_POLL_LIMIT; ++Index)
    {
        Status = ReadCp(Io, CP_STATUS, &Value);
        if (Status != STATUS_SUCCESS || Value == CP_DONE)
            return Status;
        Status = Completion(Io->DelayUs(Io->Context, CP_POLL_US));
        if (Status != STATUS_SUCCESS)
            return Status;
    }
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS
CpCommand(const LG110_CP_IO *Io, ULONG Code, ULONG Low, ULONG High)
{
    static const ULONG Ports[] = {CP_STATUS, CP_COMMAND, CP_ARGUMENT0, CP_ARGUMENT1, CP_EC_INT};
    const ULONG Words[] = {0, Code, Low, High, 1};
    NTSTATUS Status;
    ULONG Index, Value;

    Status = WaitDone(Io);
    if (Status != STATUS_SUCCESS)
        return Status;
    for (Index = 0; Index < RTL_NUMBER_OF(Ports); ++Index)
    {
        Status = Completion(Io->Write32(Io->Context, Ports[Index], Words[Index]));
        if (Status != STATUS_SUCCESS)
            return Status;
    }
    Status = WaitDone(Io);
    if (Status == STATUS_SUCCESS)
        Status = ReadCp(Io, CP_RETURN0, &Value);
    if (Status == STATUS_SUCCESS)
        Status = ReadCp(Io, CP_RETURN1, &Value);
    return Status;
}

static NTSTATUS
CheckMailbox(const LG110_CP_IO *Io, const LG110_MMU_STATE *State, LG110_MMU_PHASE Required)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Io || !State || !Io->Context || !Io->Read32 || !Io->Write32 || !Io->DelayUs)
        return STATUS_INVALID_PARAMETER;
    if (State->Phase != Required || Io->PowerState != PowerDeviceD0 || !Io->ExclusiveColdStart ||
        !Io->FirmwareDisplayReleased || !Io->BothCrtcsDisabled)
        return STATUS_INVALID_DEVICE_STATE;
    if (Io->Mapping.Length != 0x100)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (Required == Lg110MmuEnabled &&
        (Io->Context != State->Context || Io->Mapping.Base.QuadPart != State->Bar0.QuadPart))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110EnableMmu(const LG110_RESOURCES *Resources, const LG110_CP_IO *Io,
               const LG110_MMU_CONFIG *Config, LG110_MMU_STATE *State)
{
    ULONG SystemDir, OtherDir, Id, RequiredBytes;
    ULONGLONG Table, Safe;
    NTSTATUS Status;

    Status = CheckMailbox(Io, State, Lg110MmuCold);
    if (Status != STATUS_SUCCESS)
        return Status;
    if (!Resources || !Config)
        return STATUS_INVALID_PARAMETER;
    if (Io->Mapping.Base.QuadPart != Resources->Bar0.Base.QuadPart)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (Config->Cp.HardwareId != 0x110)
        return STATUS_NOT_SUPPORTED;
    if (!Config->TablePublished || !Config->SafePagePinned)
        return STATUS_INVALID_DEVICE_STATE;

    /* AOSC loonggpu_mmu.h: LG100 pairs the single-level VMID 0 layout with three-level VMIDs 1-3. */
    if (Config->GpuPageBytes == 4096)
    {
        RequiredBytes = LG110_MMU_VRAM_BYTES_4K;
        SystemDir = 0x380e03cc;
        OtherDir = 0x29e9564c;
    }
    else if (Config->GpuPageBytes == 16384)
    {
        RequiredBytes = LG110_MMU_VRAM_BYTES_16K;
        SystemDir = 0x380e038e;
        OtherDir = 0x124b66ce;
    }
    else
        return STATUS_INVALID_PARAMETER;

    Table = Config->Table.DcAddress;
    Safe = Config->SafePageDma;
    if (!Lg110ValidPlacement(Resources, &Config->Gop, &Config->Table) ||
        (Config->DmaBits != 32 && Config->DmaBits != 40) || !Safe || (Safe >> Config->DmaBits) ||
        ((Table | Safe) & (Config->GpuPageBytes - 1)))
        return STATUS_INVALID_PARAMETER;
    if (Config->Table.Cpu.Length < RequiredBytes)
        return STATUS_BUFFER_TOO_SMALL;

    State->Context = Io->Context;
    State->Bar0 = Resources->Bar0.Base;
    State->Phase = Lg110MmuUncertain;
    KeMemoryBarrier();
    Status = CpCommand(Io, MMU_EXCEPTION, 3, 0);
    if (Status == STATUS_SUCCESS)
        Status = CpCommand(Io, MMU_PGD, (ULONG)Table, (ULONG)(Table >> 32));
    if (Status == STATUS_SUCCESS)
        Status = CpCommand(Io, MMU_SAFE, (ULONG)Safe, (ULONG)(Safe >> 32));
    for (Id = 0; Id < 4 && Status == STATUS_SUCCESS; ++Id)
        Status = CpCommand(Io, MMU_DIR(Id), Id ? OtherDir : SystemDir, 0);
    if (Status == STATUS_SUCCESS)
        Status = CpCommand(Io, MMU_ENABLE, 1, ~1u);
    if (Status == STATUS_SUCCESS)
        Status = CpCommand(Io, MMU_FLUSH, MMU_FLUSH_ALL, 0);
    if (Status == STATUS_SUCCESS)
        State->Phase = Lg110MmuEnabled;
    return Status;
}

static NTSTATUS
RunStartupCommand(const LG110_CP_IO *Io, LG110_MMU_STATE *State, ULONG Code, ULONG Low, ULONG High)
{
    NTSTATUS Status = CheckMailbox(Io, State, Lg110MmuEnabled);

    if (Status != STATUS_SUCCESS)
        return Status;
    State->Phase = Lg110MmuUncertain;
    Status = CpCommand(Io, Code, Low, High);
    if (Status == STATUS_SUCCESS)
        State->Phase = Lg110MmuEnabled;
    return Status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110DisableZip(const LG110_CP_IO *Io, LG110_MMU_STATE *State)
{
    return RunStartupCommand(Io, State, ZIP_DISABLE, 0, 0);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110FlushGraphicsPipe(const LG110_CP_IO *Io, LG110_MMU_STATE *State)
{
    return RunStartupCommand(Io, State, PIPE_FLUSH, 1, ~1u);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110FlushMmu(const LG110_CP_IO *Io, LG110_MMU_STATE *State)
{
    NTSTATUS Status = CheckMailbox(Io, State, Lg110MmuEnabled);

    if (Status != STATUS_SUCCESS)
        return Status;
    State->Phase = Lg110MmuUncertain;
    KeMemoryBarrier();
    Status = CpCommand(Io, MMU_FLUSH, MMU_FLUSH_VMID0, 0);
    if (Status == STATUS_SUCCESS)
        State->Phase = Lg110MmuEnabled;
    return Status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110DisableMmu(const LG110_CP_IO *Io, LG110_MMU_STATE *State)
{
    NTSTATUS Status = CheckMailbox(Io, State, Lg110MmuEnabled);

    if (Status != STATUS_SUCCESS)
        return Status;
    State->Phase = Lg110MmuUncertain;
    Status = CpCommand(Io, MMU_EXCEPTION, 0, ~1u);
    if (Status != STATUS_SUCCESS)
        return Status;
    State->Phase = Lg110MmuFaultsMasked;
    return STATUS_NOT_SUPPORTED;
}
