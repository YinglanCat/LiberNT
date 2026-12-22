/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Synchronous BAR0 access contract for LG110 cold CP startup
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "lg110.h"

typedef struct _LG110_CP_IO
{
    PVOID Context;
    NTSTATUS (NTAPI *Read32)(PVOID Context, ULONG ByteOffset, PULONG Value);
    NTSTATUS (NTAPI *Write32)(PVOID Context, ULONG ByteOffset, ULONG Value);
    NTSTATUS (NTAPI *DelayUs)(PVOID Context, ULONG Microseconds);
    LG110_RANGE Mapping;
    DEVICE_POWER_STATE PowerState;
    BOOLEAN ExclusiveColdStart;
    BOOLEAN FirmwareDisplayReleased;
    BOOLEAN BothCrtcsDisabled;
} LG110_CP_IO;

typedef struct _LG110_CP_INFO
{
    ULONG FirmwareVersion;
    ULONG Features;
    ULONG HardwareId;
} LG110_CP_INFO;

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110StopCp(_In_ const LG110_CP_IO *Io);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110BootCp(
    _In_ const LG110_RESOURCES *Resources,
    _In_ const LG110_CP_IO *Io,
    _In_reads_bytes_(Bytes) const UCHAR *Image,
    _In_ SIZE_T Bytes,
    _Out_writes_(LG110_CP_WORDS) ULONG *Staging,
    _In_ ULONG Capacity,
    _Out_ LG110_CP_INFO *Info);
