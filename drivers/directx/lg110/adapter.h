/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     WDDM 2.0 render-only COPY adapter query snapshot
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include "lg110.h"
#include <windef.h>
#include <d3dkmddi.h>
#include "../../../dll/directx/lg110/layout.h"

#define LG110_COPY_SEGMENT_ID 1u
#define LG110_PAGING_IB_BYTES (1u << 20)

typedef struct _LG110_PAGING_IB
{
    HANDLE Context;
    PVOID Cpu;
    ULONGLONG Va;
    ULONGLONG Physical;
    ULONG Bytes;
} LG110_PAGING_IB;

/* The miniport pins this snapshot and its exclusive VidMm placement for the entire query. */
typedef struct _LG110_COPY_ADAPTER
{
    HANDLE DeviceHandle;
    LG110_RESOURCES Resources;
    LG110_RANGE Gop;
    LG110_PLACEMENT Segment;
    ULONG DmaBits;
    ULONG PagingBufferBytes;
    ULONG GpuPageBytes;
    BOOLEAN ProcessVmReady;
    BOOLEAN PhysicalPagingReady;
    BOOLEAN VirtualSubmitReady;
    BOOLEAN FenceReady;
    BOOLEAN GraphicsReady;
    BOOLEAN InverseBlendReady;
} LG110_COPY_ADAPTER;

DXGKDDI_QUERYADAPTERINFO Lg110QueryAdapterInfo;
DXGKDDI_GETNODEMETADATA Lg110GetNodeMetadata;
