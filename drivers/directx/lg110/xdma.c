/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Prepare a VRAM copy IB and a polling fence for an LG100 XDMA queue
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "lg110.h"

#define LG110_XDMA_MAX_BYTES 0x3fffc0u
#define LG110_XDMA_UMAP 0x20000u
#define LG110_XDMA_NOP 0x80u
#define LG110_XDMA_INDIRECT 0x82u
#define LG110_XDMA_FENCE 0x83u
#define LG110_XDMA_COPY 0xc0u
#define LG110_XDMA_LINEAR (1u << 24)
#define LG110_XDMA_RGBA16 (1u << 8)
#define LG110_XDMA_BLOCK (LG110_XDMA_WORDS * sizeof(ULONG))

static BOOLEAN
Lg110ValidateQueue(const LG110_XDMA_QUEUE *Queue)
{
    ULONG RingEnd, IbEnd, FenceEnd;

    if (Queue->GartBytes < LG110_XDMA_BLOCK || Queue->GartBytes > (256u << 20) ||
        Queue->RingWords <= LG110_XDMA_WORDS || Queue->RingWords > Queue->GartBytes / sizeof(ULONG) ||
        (Queue->RingWords & (Queue->RingWords - 1)) ||
        Queue->WriteIndex >= Queue->RingWords || Queue->ReadIndex >= Queue->RingWords ||
        Queue->WriteIndex % LG110_XDMA_WORDS || Queue->RingAddress % LG110_XDMA_BLOCK ||
        Queue->IbAddress % LG110_XDMA_IB_ALIGNMENT || Queue->FenceAddress % sizeof(ULONG) ||
        Queue->RingAddress > Queue->GartBytes - Queue->RingWords * sizeof(ULONG) ||
        Queue->IbAddress > Queue->GartBytes - LG110_XDMA_BLOCK ||
        Queue->FenceAddress > Queue->GartBytes - sizeof(ULONG))
        return FALSE;

    RingEnd = Queue->RingAddress + Queue->RingWords * sizeof(ULONG);
    IbEnd = Queue->IbAddress + LG110_XDMA_BLOCK;
    FenceEnd = Queue->FenceAddress + sizeof(ULONG);
    return (RingEnd <= Queue->IbAddress || IbEnd <= Queue->RingAddress) &&
           (RingEnd <= Queue->FenceAddress || FenceEnd <= Queue->RingAddress) &&
           (IbEnd <= Queue->FenceAddress || FenceEnd <= Queue->IbAddress);
}

NTSTATUS
Lg110PlanCopy(const LG110_RESOURCES *Resources,
              const LG110_RANGE *Gop,
              const LG110_PLACEMENT *Source,
              const LG110_PLACEMENT *Destination,
              ULONG Bytes,
              const LG110_XDMA_QUEUE *Queue,
              LG110_XDMA_PLAN *Plan)
{
    ULONG Mask, Width, Height, Index;

    if (!Plan)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Plan, sizeof(*Plan));
    if (!Queue || !Lg110ValidateQueue(Queue) || !Bytes || Bytes > LG110_XDMA_MAX_BYTES ||
        !Lg110ValidPlacement(Resources, Gop, Source) ||
        !Lg110ValidPlacement(Resources, Gop, Destination) ||
        ((Bytes | Source->Offset | Destination->Offset) & 63) ||
        Bytes > Source->Cpu.Length || Bytes > Destination->Cpu.Length ||
        (Source->Offset < Destination->Offset + Destination->Cpu.Length &&
         Destination->Offset < Source->Offset + Source->Cpu.Length))
        return STATUS_INVALID_PARAMETER;

    Mask = Queue->RingWords - 1;
    if (((Queue->ReadIndex - Queue->WriteIndex - 1) & Mask) < LG110_XDMA_WORDS)
        return STATUS_DEVICE_BUSY;

    Height = 1;
    while (Bytes / (8 * Height) > MAXUSHORT)
        Height *= 2;
    Width = Bytes / (8 * Height);
    Plan->Ib[0] = LG110_XDMA_COPY | (8u << 16) | LG110_XDMA_LINEAR | LG110_XDMA_RGBA16;
    Plan->Ib[1] = (Height << 16) | Width;
    Plan->Ib[2] = (ULONG)Source->DcAddress;
    Plan->Ib[3] = (ULONG)(Source->DcAddress >> 32) | LG110_XDMA_UMAP;
    Plan->Ib[4] = (ULONG)Destination->DcAddress;
    Plan->Ib[5] = (ULONG)(Destination->DcAddress >> 32) | LG110_XDMA_UMAP;
    Plan->Ib[6] = Plan->Ib[7] = Width * 8;
    for (Index = 9; Index < LG110_XDMA_WORDS; ++Index)
        Plan->Ib[Index] = LG110_XDMA_NOP;

    Plan->Ring[0] = LG110_XDMA_INDIRECT | (3u << 16);
    Plan->Ring[1] = Queue->IbAddress;
    Plan->Ring[3] = LG110_XDMA_WORDS;
    Plan->Ring[4] = LG110_XDMA_FENCE | (3u << 16);
    Plan->Ring[5] = Queue->FenceAddress;
    Plan->Ring[7] = Queue->Sequence;
    for (Index = 8; Index < LG110_XDMA_WORDS; ++Index)
        Plan->Ring[Index] = LG110_XDMA_NOP;
    Plan->NextWriteIndex = (Queue->WriteIndex + LG110_XDMA_WORDS) & Mask;
    return STATUS_SUCCESS;
}
