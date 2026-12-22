/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Load validated LG100 microcode and check the LG110 startup handshake
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "boot.h"

#define CP_STATUS          0x04u
#define CP_FW_VERSION      0x78u
#define CP_FEATURES        0x7cu
#define CP_EC_CONTROL      0x80u
#define CP_HARDWARE_INFO   0x8cu
#define CP_FW_PORT         0xf0u
#define CP_FW_POINTER      0xf4u
#define CP_EC_RUN          1u
#define CP_DONE            0xd02ed02eu
#define CP_SETTLE_US       100000u
#define CP_POLL_US         100u
#define CP_POLL_LIMIT      100000u

static NTSTATUS
Lg110CpCompletion(NTSTATUS Status)
{
    if (Status == STATUS_TIMEOUT)
        return STATUS_IO_TIMEOUT;
    if (Status != STATUS_SUCCESS && NT_SUCCESS(Status))
        return STATUS_IO_DEVICE_ERROR;
    return Status;
}

static NTSTATUS
Lg110CpRead(const LG110_CP_IO *Io, ULONG Offset, PULONG Value)
{
    NTSTATUS Status;

    *Value = MAXULONG;
    Status = Lg110CpCompletion(Io->Read32(Io->Context, Offset, Value));
    if (Status == STATUS_SUCCESS && *Value == MAXULONG)
        return STATUS_DEVICE_DATA_ERROR;
    return Status;
}

static NTSTATUS
Lg110CheckCpIo(const LG110_CP_IO *Io)
{
    if (!Io || !Io->Context || !Io->Read32 || !Io->Write32 || !Io->DelayUs)
        return STATUS_INVALID_PARAMETER;
    if (Io->PowerState != PowerDeviceD0 || !Io->ExclusiveColdStart)
        return STATUS_INVALID_DEVICE_STATE;
    if (Io->Mapping.Length != 0x100 || Io->Mapping.Base.QuadPart <= 0 || (Io->Mapping.Base.LowPart & 0xff))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS
Lg110CpSetRun(const LG110_CP_IO *Io, BOOLEAN Run)
{
    NTSTATUS Status;
    ULONG Control;

    Status = Lg110CpRead(Io, CP_EC_CONTROL, &Control);
    if (Status != STATUS_SUCCESS)
        return Status;
    Control = Run ? Control | CP_EC_RUN : Control & ~CP_EC_RUN;
    Status = Lg110CpCompletion(Io->Write32(Io->Context, CP_EC_CONTROL, Control));
    if (Status != STATUS_SUCCESS)
        return Status;
    Status = Lg110CpCompletion(Io->DelayUs(Io->Context, CP_SETTLE_US));
    if (Status != STATUS_SUCCESS || Run)
        return Status;
    Status = Lg110CpRead(Io, CP_EC_CONTROL, &Control);
    if (Status != STATUS_SUCCESS)
        return Status;
    return (Control & CP_EC_RUN) ? STATUS_DEVICE_DATA_ERROR : STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110StopCp(const LG110_CP_IO *Io)
{
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    Status = Lg110CheckCpIo(Io);
    if (Status != STATUS_SUCCESS)
        return Status;
    return Lg110CpSetRun(Io, FALSE);
}

static NTSTATUS
Lg110CpWait(const LG110_CP_IO *Io)
{
    ULONG Attempt, Value;
    NTSTATUS Status;

    for (Attempt = 0; Attempt < CP_POLL_LIMIT; ++Attempt)
    {
        Status = Lg110CpRead(Io, CP_STATUS, &Value);
        if (Status != STATUS_SUCCESS || Value == CP_DONE)
            return Status;
        Status = Lg110CpCompletion(Io->DelayUs(Io->Context, CP_POLL_US));
        if (Status != STATUS_SUCCESS)
            return Status;
    }
    return STATUS_IO_TIMEOUT;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110BootCp(const LG110_RESOURCES *Resources,
            const LG110_CP_IO *Io,
            const UCHAR *Image,
            SIZE_T Bytes,
            ULONG *Staging,
            ULONG Capacity,
            LG110_CP_INFO *Info)
{
    static const ULONG QueuePointers[] = {0x24, 0x28, 0x38, 0x3c, 0x4c, 0x50};
    LG110_CP_INFO Result;
    ULONG Count, Index, Written;
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Info)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Info, sizeof(*Info));
    if (!Resources)
        return STATUS_INVALID_PARAMETER;
    Status = Lg110CheckCpIo(Io);
    if (Status != STATUS_SUCCESS)
        return Status;
    if (!Io->FirmwareDisplayReleased || !Io->BothCrtcsDisabled)
        return STATUS_INVALID_DEVICE_STATE;
    if (Io->Mapping.Length != Resources->Bar0.Length ||
        Io->Mapping.Base.QuadPart != Resources->Bar0.Base.QuadPart)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Status = Lg110PrepareCp(Image, Bytes, Staging, Capacity, &Count);
    if (Status != STATUS_SUCCESS)
        return Status;
    Status = Lg110CpSetRun(Io, FALSE);
    if (Status != STATUS_SUCCESS)
        return Status;
    for (Index = 0; Index < RTL_NUMBER_OF(QueuePointers); ++Index)
    {
        ULONG Pointer;

        Status = Lg110CpRead(Io, QueuePointers[Index], &Pointer);
        if (Status != STATUS_SUCCESS)
            return Status;
        if (Pointer)
            return STATUS_DEVICE_BUSY;
    }
    for (Index = 0; Index < Count; ++Index)
    {
        Status = Lg110CpCompletion(Io->Write32(Io->Context, CP_FW_PORT, Staging[Index]));
        if (Status != STATUS_SUCCESS)
            return Status;
    }
    Status = Lg110CpRead(Io, CP_FW_POINTER, &Written);
    if (Status != STATUS_SUCCESS)
        return Status;
    if (Written != Bytes)
        return STATUS_DEVICE_DATA_ERROR;

    Status = Lg110CpSetRun(Io, TRUE);
    if (Status != STATUS_SUCCESS)
        return Status;
    Status = Lg110CpWait(Io);
    if (Status != STATUS_SUCCESS)
        return Status;
    Status = Lg110CpRead(Io, CP_FW_VERSION, &Result.FirmwareVersion);
    if (Status != STATUS_SUCCESS)
        return Status;
    Status = Lg110CpRead(Io, CP_FEATURES, &Result.Features);
    if (Status != STATUS_SUCCESS)
        return Status;
    Status = Lg110CpRead(Io, CP_HARDWARE_INFO, &Result.HardwareId);
    if (Status != STATUS_SUCCESS)
        return Status;
    Result.HardwareId &= 0xfffu;
    if (Result.HardwareId != 0x110)
        return STATUS_NOT_SUPPORTED;
    *Info = Result;
    return STATUS_SUCCESS;
}
