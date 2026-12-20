/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     KMD-owned resident mappings and authorization for one XDMA IB
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#pragma once

#include <ntddk.h>
#include <stdint.h>

typedef struct _LG110_XDMA_MAPPING
{
    const void *AddressSpace;
    const void *Backing;
    ULONGLONG BackingOffset;
    ULONGLONG GpuVa;
    ULONGLONG SizeBytes;
    BOOLEAN Resident;
    BOOLEAN Readable;
    BOOLEAN Writable;
} LG110_XDMA_MAPPING;

typedef struct _LG110_XDMA_BINDING
{
    const LG110_XDMA_MAPPING *Mapping;
    ULONGLONG Offset;
} LG110_XDMA_BINDING;

typedef enum _LG110_XDMA_OPERATION
{
    Lg110XdmaCopy,
    Lg110XdmaFill,
    Lg110XdmaCopyRect
} LG110_XDMA_OPERATION;

typedef struct _LG110_XDMA_REQUEST
{
    LG110_XDMA_OPERATION Operation;
    LG110_XDMA_BINDING Ib;
    LG110_XDMA_BINDING Destination;
    LG110_XDMA_BINDING Source;
    ULONG Bytes;
    ULONG Pattern;
    ULONG Rows;
    ULONG SourcePitch;
    ULONG DestinationPitch;
} LG110_XDMA_REQUEST;

/* Keep the KMD's immutable IB snapshot and its resolved mappings pinned through completion. */
NTSTATUS
Lg110ValidateXdmaIb(
    _In_ const LG110_XDMA_REQUEST *Request,
    _In_reads_(WordCount) const uint32_t *Words,
    _In_ SIZE_T WordCount);
