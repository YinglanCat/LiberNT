/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     LG110 VMID 0 cold GART configuration and CP mailbox ownership
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "boot.h"

#define LG110_MMU_VRAM_BYTES_4K  (320u * 1024)
#define LG110_MMU_VRAM_BYTES_16K (192u * 1024)

typedef struct _LG110_MMU_CONFIG
{
    LG110_CP_INFO Cp;
    LG110_RANGE Gop;
    LG110_PLACEMENT Table;
    ULONGLONG SafePageDma;
    ULONG GpuPageBytes;
    ULONG DmaBits;
    BOOLEAN TablePublished;
    BOOLEAN SafePagePinned;
} LG110_MMU_CONFIG;

typedef enum _LG110_MMU_PHASE
{
    Lg110MmuCold,
    Lg110MmuUncertain,
    Lg110MmuEnabled,
    Lg110MmuFaultsMasked
} LG110_MMU_PHASE;

/* Serialize all CP users; retain the published table and bidirectional SAFE mapping until hardware reset. */
typedef struct _LG110_MMU_STATE
{
    PVOID Context;
    PHYSICAL_ADDRESS Bar0;
    LG110_MMU_PHASE Phase;
} LG110_MMU_STATE;

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110EnableMmu(
    _In_ const LG110_RESOURCES *Resources,
    _In_ const LG110_CP_IO *Io,
    _In_ const LG110_MMU_CONFIG *Config,
    _Inout_ LG110_MMU_STATE *State);

/* Device-wide: issue before starting private linear XDMA, with all compressed users quiesced. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110DisableZip(
    _In_ const LG110_CP_IO *Io,
    _Inout_ LG110_MMU_STATE *State);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110FlushGraphicsPipe(
    _In_ const LG110_CP_IO *Io,
    _Inout_ LG110_MMU_STATE *State);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110FlushMmu(
    _In_ const LG110_CP_IO *Io,
    _Inout_ LG110_MMU_STATE *State);

/* AOSC masks VM faults only; STATUS_NOT_SUPPORTED leaves translation potentially active. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110DisableMmu(
    _In_ const LG110_CP_IO *Io,
    _Inout_ LG110_MMU_STATE *State);
