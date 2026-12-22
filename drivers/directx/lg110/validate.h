/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     KMD-owned resident mappings and authorization for XDMA and RECTLIST IBs
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#pragma once

#include <ntddk.h>
#include <stdint.h>
#include "../../../dll/directx/lg110/draw.h"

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

typedef struct _LG110_RECT_REQUEST
{
    LG110_XDMA_BINDING Storage;
    LG110_XDMA_BINDING Target;
    ULONG Left;
    ULONG Top;
    ULONG Right;
    ULONG Bottom;
    ULONG Bgra;
    LG110_SOLID_BLEND Blend;
    BOOLEAN Triangle;
    uint32_t Positions[3];
} LG110_RECT_REQUEST;

BOOLEAN
Lg110BuildSolidDraw(
    _In_ const LG110_RECT_REQUEST *Request,
    _In_ LG110_TILED_LAYOUT Layout,
    _In_ LG110_GPU_SPAN Storage,
    _In_ LG110_GPU_SPAN Target,
    _Out_ LG110_DRAW *Draw);

/* Keep the KMD's immutable IB snapshot and its resolved mappings pinned through completion. */
NTSTATUS
Lg110ValidateXdmaIb(
    _In_ const LG110_XDMA_REQUEST *Request,
    _In_reads_(WordCount) const uint32_t *Words,
    _In_ SIZE_T WordCount);

/* Capture all LG110_DRAW_STORAGE bytes immutably; WordCount describes only the submitted IB. */
NTSTATUS
Lg110ValidateTiledRectIb(
    _In_ const LG110_RECT_REQUEST *Request,
    _In_ LG110_TILED_LAYOUT TrustedLayout,
    _In_reads_bytes_(SnapshotBytes) const uint32_t *Snapshot,
    _In_ SIZE_T SnapshotBytes,
    _In_ SIZE_T WordCount);

NTSTATUS
Lg110ValidateRectIb(
    _In_ const LG110_RECT_REQUEST *Request,
    _In_reads_bytes_(SnapshotBytes) const uint32_t *Snapshot,
    _In_ SIZE_T SnapshotBytes,
    _In_ SIZE_T WordCount);

/* Submit only the rebuilt private image; pin it and the target under KMD ownership through completion. */
NTSTATUS
Lg110RebuildTiledRectIb(
    _In_ const LG110_RECT_REQUEST *Request,
    _In_ LG110_TILED_LAYOUT TrustedLayout,
    _In_reads_bytes_(SnapshotBytes) const uint32_t *Snapshot,
    _In_ SIZE_T SnapshotBytes,
    _In_ SIZE_T WordCount,
    _In_ const LG110_XDMA_BINDING *PrivateStorage,
    _Out_writes_bytes_to_(PrivateBytes, LG110_DRAW_STORAGE) uint32_t *PrivateWords,
    _In_ SIZE_T PrivateBytes);

NTSTATUS
Lg110RebuildRectIb(
    _In_ const LG110_RECT_REQUEST *Request,
    _In_reads_bytes_(SnapshotBytes) const uint32_t *Snapshot,
    _In_ SIZE_T SnapshotBytes,
    _In_ SIZE_T WordCount,
    _In_ const LG110_XDMA_BINDING *PrivateStorage,
    _Out_writes_bytes_to_(PrivateBytes, LG110_DRAW_STORAGE) uint32_t *PrivateWords,
    _In_ SIZE_T PrivateBytes);

NTSTATUS
Lg110DecodeXdmaIb(
    _In_ const void *AddressSpace,
    _In_reads_(MappingCount) const LG110_XDMA_MAPPING *Mappings,
    _In_ ULONG MappingCount,
    _In_ ULONGLONG IbVa,
    _In_reads_(WordCount) const uint32_t *Snapshot,
    _In_ SIZE_T WordCount,
    _Out_ LG110_XDMA_REQUEST *Request);
