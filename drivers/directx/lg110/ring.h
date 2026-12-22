/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exclusive LG110 XDMA queue and polling fence lifetime
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "boot.h"
#include <stdint.h>

#define LG110_XDMA_RING_WORDS 512u
#define LG110_GFX_MAX_WAIT_US 100000u

/* Exclusive coherent VMID 0 mappings: page-aligned ring, 256-aligned IB, writable DWORD fence. */
typedef struct _LG110_XDMA_MEMORY
{
    LG110_XDMA_BUFFER Ring;
    LG110_XDMA_BUFFER Ib;
    LG110_XDMA_BUFFER Fence;
    ULONG GartBytes;
    BOOLEAN GartFlushed;
    BOOLEAN BusMasterEnabled;
    BOOLEAN DmaCoherent;
} LG110_XDMA_MEMORY;

typedef enum _LG110_RING_PHASE
{
    Lg110RingCold,
    Lg110RingUncertain,
    Lg110RingReady,
    Lg110RingPending,
    Lg110RingDraining,
    Lg110RingStopped
} LG110_RING_PHASE;

/* Zero once per cold start; serialize the CP and ring, keep Io and GTT pinned until hardware quiescence. */
typedef struct _LG110_XDMA_RING
{
    LG110_RING_PHASE Phase;
    const LG110_CP_IO *Io;
    PVOID Context;
    LG110_RESOURCES Resources;
    LG110_XDMA_MEMORY Memory;
    ULONG WriteIndex;
    ULONG Sequence;
    BOOLEAN Graphics;
    BOOLEAN GfxVerified;
    BOOLEAN VmFlushPending;
} LG110_XDMA_RING;

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110CheckIbSubmission(LG110_XDMA_RING *Ring, BOOLEAN Graphics, ULONG WordCount, ULONG Sequence);

/* Both CRTCs must be off for startup; the owner may restore display before submitting copies. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110StartXdmaRing(
    _Inout_ LG110_XDMA_RING *Ring,
    _In_ const LG110_RESOURCES *Resources,
    _In_ const LG110_CP_IO *Io,
    _In_ const LG110_CP_INFO *Cp,
    _In_ const LG110_XDMA_MEMORY *Memory);

/* Consumes one ring block and the exclusive fence slot; a zero budget polls once after publication. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110ProbeXdmaWrite(
    _Inout_ LG110_XDMA_RING *Ring,
    _In_ ULONG TimeoutUs);

/* Retain both exclusive VRAM leases through fence completion, including ambiguous WPTR failures. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110SubmitXdmaCopy(
    _Inout_ LG110_XDMA_RING *Ring,
    _In_ const LG110_RANGE *Gop,
    _In_ const LG110_PLACEMENT *Source,
    _In_ const LG110_PLACEMENT *Destination,
    _In_ ULONG Bytes,
    _In_ ULONG Sequence);

/* Pin the distinct coherent VMID 0 source and VRAM destination through fence completion. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110SubmitXdmaUpload(
    _Inout_ LG110_XDMA_RING *Ring,
    _In_ const LG110_RANGE *Gop,
    _In_ const LG110_XDMA_BUFFER *Source,
    _In_ const LG110_PLACEMENT *Destination,
    _In_ ULONG Bytes,
    _In_ ULONG Sequence);

/* Pin the VMID, page tables, validated read-only private IB and resources until Fence[2] and Fence[0] retire. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110SubmitXdmaVmIb(
    _Inout_ LG110_XDMA_RING *Ring,
    _In_ ULONG Vmid,
    _In_ ULONG Pasid,
    _In_ ULONGLONG Root,
    _In_ ULONGLONG IbVa,
    _In_ ULONG WordCount,
    _In_ ULONG Sequence);

/* Zero probes once; an expired positive delay budget closes submission until reset. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110PollXdmaFence(
    _Inout_ LG110_XDMA_RING *Ring,
    _In_ ULONG TimeoutUs);

/* Stop closes submission and drains the fence; only the device owner can quiesce DMA before unmapping. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110StopXdmaRing(
    _Inout_ LG110_XDMA_RING *Ring,
    _In_ ULONG TimeoutUs);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110ProbeGfxRing(
    _Inout_ LG110_XDMA_RING *Ring,
    _In_ const LG110_RESOURCES *Resources,
    _In_ const LG110_CP_IO *Io,
    _In_ const LG110_CP_INFO *Cp,
    _In_ const LG110_XDMA_MEMORY *Memory,
    _In_ ULONG TimeoutUs);

/* Private KMD-generated words only, never captured user packets; retain referenced mappings through retirement. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110SubmitGfxIb(
    _Inout_ LG110_XDMA_RING *Ring,
    _In_reads_(WordCount) const uint32_t *KernelWords,
    _In_ ULONG WordCount,
    _In_ ULONG Sequence);

/* Owner pins private page tables, KMD-generated read-only IB and its resources through both writebacks. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110SubmitGfxVmIb(
    _Inout_ LG110_XDMA_RING *Ring,
    _In_ ULONG Vmid,
    _In_ ULONG Pasid,
    _In_ ULONGLONG Root,
    _In_ ULONGLONG IbVa,
    _In_ ULONG WordCount,
    _In_ ULONG Sequence);

/* Zero polls once; expiry of a positive budget leaves the queue drain-only, even after late completion. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110WaitGfxFence(
    _Inout_ LG110_XDMA_RING *Ring,
    _In_ ULONG TimeoutUs);
