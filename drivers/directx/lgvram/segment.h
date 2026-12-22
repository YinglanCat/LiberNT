/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Device-owned VidMm and private COPY mappings
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include "engine.h"
#include "../lg110/adapter.h"

typedef struct _LG_SEGMENT
{
    LG110_COPY_ADAPTER Adapter;
    volatile ULONG *SegmentCpu;
    LG110_PLACEMENT Scratch;
    volatile ULONG *ScratchCpu;
    LG110_PLACEMENT Scanout;
    const LG_ENGINE *Engine;
} LG_SEGMENT;

/* One zeroed state per device, serialized by its engine mutex through queue unbind and unmap. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
LgMapSegment(LG_SEGMENT *State, HANDLE DeviceHandle, const LG110_RESOURCES *Resources,
             const LG110_RANGE *Gop, const LG110_PLACEMENT *Cursor, const LG_ENGINE *Engine,
             const LG110_PLACEMENT *Scanout);

_IRQL_requires_(PASSIVE_LEVEL)
VOID
LgUnmapSegment(LG_SEGMENT *State);
