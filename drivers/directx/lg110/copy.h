/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exclusive VRAM workspace for authorized WDDM COPY execution
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "residency.h"
#include "ring.h"

#define LG110_PAGING_DMA_BYTES (LG110_PAGING_IB_BYTES + LG110_PAGING_WINDOW_BYTES)
#define LG110_PAGING_TABLE_BYTES (7u * 4096u)

typedef struct _LG110_PAGING_DMA
{
    PUCHAR Cpu;
    ULONGLONG Bus;
    PULONGLONG Tables;
    ULONG TableCapacity;
} LG110_PAGING_DMA;

typedef struct _LG110_COPY_QUEUE
{
    const LG110_COPY_ADAPTER *Adapter;
    LG110_XDMA_RING *Ring;
    PKMUTEX EngineMutex;
    LG110_PLACEMENT Scratch;
    volatile ULONG *Cpu;
    ULONG Vmid;
    ULONG Pasid;
    PVOID Owner;
    NTSTATUS (*CheckInterrupts)(PVOID Owner);
    VOID (*Quiesce)(PVOID Owner);
    LG110_XDMA_RING *Graphics;
} LG110_COPY_QUEUE;

NTSTATUS
Lg110ExecutePrivateCopy(PVOID Context, const LG110_XDMA_REQUEST *Request, LG110_COPY_RESULT *Result);

NTSTATUS
Lg110ExecutePrivateRect(PVOID Context, const LG110_RESIDENT_DRAW *Draw, LG110_COPY_RESULT *Result);

NTSTATUS
Lg110ReadVram(LG110_COPY_QUEUE *Queue, LG110_PAGING_DMA *Dma, ULONG Offset, ULONG Bytes, PVOID Output);

NTSTATUS
Lg110ExecutePaging(LG110_COPY_QUEUE *Queue, LG110_RESIDENCY *State,
                   const LG110_COPY_SUBMISSION *Submission,
                   LG110_PAGING_DMA *Dma, LG110_COPY_RESULT *Result);
