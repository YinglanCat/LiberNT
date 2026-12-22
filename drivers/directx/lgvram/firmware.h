/*
 * PROJECT:     LiberNT LG110 VRAM
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Ownership of a verified LG100 command processor image
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include "../lg110/lg110.h"

typedef struct _LGVRAM_CP_FIRMWARE
{
    PULONG Words;
    ULONG WordCount;
} LGVRAM_CP_FIRMWARE, *PLGVRAM_CP_FIRMWARE;

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
LgLoadCpFirmware(_Inout_ PLGVRAM_CP_FIRMWARE Firmware);

_IRQL_requires_max_(DISPATCH_LEVEL)
VOID
LgReleaseCpFirmware(_Inout_ PLGVRAM_CP_FIRMWARE Firmware);
