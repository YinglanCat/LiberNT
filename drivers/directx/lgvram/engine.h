/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Lifetime of the PCI function's private VMID 0 copy queue
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "firmware.h"
#include "../lg110/mmu.h"
#include "../lg110/validate.h"
#include "../lg110/ih.h"
#include "../lg110/ring.h"
#include "../lsdc/lease.h"
#include "../../../dll/directx/lg110/draw.h"

#define LG_PAGE 16384u
#define LG_PAGE_4K 4096u
#define LG_GART_BYTES (256u << 20)
#define LG_GART_BYTES_4K (128u << 20)
#define LG_VM_OFFSET (LG110_MMU_VRAM_BYTES_16K + 2 * LG_PAGE)
#define LG_VM_BYTES (3 * LG_PAGE)
#define LG_VM_OFFSET_4K (LG110_MMU_VRAM_BYTES_4K + 2 * LG_PAGE)
#define LG_VM_BYTES_4K (5 * LG_PAGE_4K)
#define LG_LOCAL_BYTES (LG_VM_OFFSET_4K + LG_VM_BYTES_4K)
#define LG_COMMON_BYTES (8 * LG_PAGE)
#define LG_DRAW_BYTES (LG_COMMON_BYTES + LG110_DRAW_STORAGE + 2 * LG_PAGE + LG110_DRAW_TARGET)

typedef struct _LG110_COPY_QUEUE LG110_COPY_QUEUE;
typedef struct _LG110_COPY_ADAPTER LG110_COPY_ADAPTER;

typedef struct _LG_COPY_BINDING
{
    LG110_COPY_QUEUE *Queue;
    const LG110_COPY_ADAPTER *Adapter;
    PKMUTEX Mutex;
    LG110_PLACEMENT Segment;
    LG110_PLACEMENT Scratch;
    volatile ULONG *Cpu;
    ULONG Pasid;
} LG_COPY_BINDING;

typedef struct _LG_ENGINE
{
    LG110_CP_IO Io;
    LG110_MMU_CONFIG Config;
    LG110_MMU_STATE Mmu;
    LG110_XDMA_RING Graphics;
    LG110_XDMA_RING Ring;
    LG110_PLACEMENT Local;
    LG110_RANGE Cursor;
    volatile ULONG *Vram;
    PDMA_ADAPTER Adapter;
    PHYSICAL_ADDRESS Logical;
    PUCHAR Common;
    ULONG CommonBytes;
    BOOLEAN VerifyGraphics;
    BOOLEAN VerifyInverseBlend;
    BOOLEAN VmVerified;
    BOOLEAN DrawVerified;
    BOOLEAN InverseBlendVerified;
    BOOLEAN Attempted;
    BOOLEAN Online;
    LG110_XDMA_BUFFER Upload;
    BOOLEAN UploadBlocked;
    BOOLEAN WriteVerified;
    PKINTERRUPT Interrupt;
    const volatile ULONG *Vectors;
    LG110_IH_STATE Ih;
    ULONG InterruptWriteIndex;
    NTSTATUS InterruptStatus;
    BOOLEAN UploadVerified;
    BOOLEAN HaltAttempted;
    BOOLEAN Halted;
    LG_COPY_BINDING Copy;
    LGVRAM_CP_FIRMWARE Firmware;
} LG_ENGINE;

_IRQL_requires_(PASSIVE_LEVEL)
_Requires_lock_held_(EngineMutex)
NTSTATUS
LgBindCopyQueue(LG_ENGINE *Engine, LG110_COPY_QUEUE *Queue, const LG110_COPY_ADAPTER *Adapter,
                PKMUTEX EngineMutex, const LG110_PLACEMENT *Scratch, volatile ULONG *ScratchCpu, ULONG Pasid);

/* Drain WDDM users before taking the engine mutex; keep both leases pinned until success. */
_IRQL_requires_(PASSIVE_LEVEL)
_Requires_lock_held_(Engine->Copy.Mutex)
NTSTATUS
LgUnbindCopyQueue(LG_ENGINE *Engine, LG110_COPY_QUEUE *Queue, BOOLEAN DmaIsolated);

BOOLEAN
LgPaired(PDEVICE_OBJECT Pdo, PDEVICE_OBJECT Display);

NTSTATUS
LgStartEngine(LG_ENGINE *Engine, PDEVICE_OBJECT Pdo, const LG110_RESOURCES *Resources,
              const LG110_RANGE *Gop, const LG110_RANGE *Cursor, const LG110_ENGINE_REQUEST *Request);

VOID
LgQuiesceEngine(LG_ENGINE *Engine, BOOLEAN Accessible);

VOID
LgReleaseEngine(LG_ENGINE *Engine);

NTSTATUS
LgRunEngine(LG_ENGINE *Engine, const LG110_RESOURCES *Resources, const LG110_ENGINE_REQUEST *Request,
            PULONG Firmware, PULONGLONG Staging, ULONG StagingBytes);

NTSTATUS
LgUploadCursor(LG_ENGINE *Engine, const LG110_PLACEMENT *Cursor, ULONG Slot, const ULONG *Pixels);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
LgExecuteRect(LG_ENGINE *Engine, const LG110_RECT_REQUEST *Request,
              const uint32_t *Snapshot, SIZE_T SnapshotBytes, ULONG WordCount);
