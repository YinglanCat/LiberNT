/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     LS7A2000 GPU resource and VRAM placement contracts
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include <ntddk.h>

typedef struct _LG110_RANGE
{
    PHYSICAL_ADDRESS Base;
    ULONGLONG Length;
} LG110_RANGE;

typedef struct _LG110_RESOURCES
{
    LG110_RANGE Bar0;
    LG110_RANGE Vram;
    LG110_RANGE Bar4;
    ULONG Vector;
    KAFFINITY Affinity;
    KIRQL Irql;
    BOOLEAN Shared;
    BOOLEAN UnsupportedInterrupt;
} LG110_RESOURCES;

typedef struct _LG110_PLACEMENT
{
    LG110_RANGE Cpu;
    ULONGLONG Offset;
    ULONGLONG DcAddress;
} LG110_PLACEMENT;

NTSTATUS
Lg110ParseResources(
    _In_ const PCI_COMMON_HEADER *Config,
    _In_ const CM_RESOURCE_LIST *Raw,
    _In_ const CM_RESOURCE_LIST *Translated,
    _Out_ LG110_RESOURCES *Resources);

NTSTATUS
Lg110FindVram(
    _In_ const LG110_RESOURCES *Resources,
    _In_ const LG110_RANGE *Gop,
    _In_reads_opt_(Count) const LG110_RANGE *Reserved,
    _In_ ULONG Count,
    _In_ ULONG Bytes,
    _In_ ULONG Alignment,
    _Out_ LG110_PLACEMENT *Placement);

#define LG110_CP_BYTES 41600u
#define LG110_CP_WORDS (LG110_CP_BYTES / sizeof(ULONG))

NTSTATUS
Lg110PrepareCp(
    _In_reads_bytes_(Bytes) const UCHAR *Image,
    _In_ SIZE_T Bytes,
    _Out_writes_to_(Capacity, *WordCount) ULONG *Words,
    _In_ ULONG Capacity,
    _Out_ ULONG *WordCount);

BOOLEAN
Lg110ValidPlacement(
    _In_ const LG110_RESOURCES *Resources,
    _In_ const LG110_RANGE *Gop,
    _In_ const LG110_PLACEMENT *Placement);

#define LG110_XDMA_IB_ALIGNMENT 256u
#define LG110_XDMA_WORDS 16u

typedef struct _LG110_XDMA_BUFFER
{
    volatile ULONG *Cpu;
    ULONG GpuAddress;
    ULONG Bytes;
} LG110_XDMA_BUFFER;

typedef struct _LG110_XDMA_QUEUE
{
    ULONG GartBytes;
    ULONG RingAddress;
    ULONG RingWords;
    ULONG ReadIndex;
    ULONG WriteIndex;
    ULONG IbAddress;
    ULONG FenceAddress;
    ULONG Sequence;
} LG110_XDMA_QUEUE;

typedef struct _LG110_XDMA_PLAN
{
    ULONG Ib[LG110_XDMA_WORDS];
    ULONG Ring[LG110_XDMA_WORDS];
    ULONG NextWriteIndex;
} LG110_XDMA_PLAN;

NTSTATUS
Lg110PlanCopy(
    _In_ const LG110_RESOURCES *Resources,
    _In_ const LG110_RANGE *Gop,
    _In_ const LG110_PLACEMENT *Source,
    _In_ const LG110_PLACEMENT *Destination,
    _In_ ULONG Bytes,
    _In_ const LG110_XDMA_QUEUE *Queue,
    _Out_ LG110_XDMA_PLAN *Plan);

NTSTATUS
Lg110PlanUpload(
    _In_ const LG110_RESOURCES *Resources,
    _In_ const LG110_RANGE *Gop,
    _In_ const LG110_XDMA_BUFFER *Source,
    _In_ const LG110_PLACEMENT *Destination,
    _In_ ULONG Bytes,
    _In_ const LG110_XDMA_QUEUE *Queue,
    _Out_ LG110_XDMA_PLAN *Plan);
