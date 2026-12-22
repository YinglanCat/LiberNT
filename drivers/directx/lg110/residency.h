/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Bind VidMm placements and process mappings to synchronous COPY retirement
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "allocation.h"
#include "submit.h"
#include "validate.h"
#include "../../../dll/directx/lg110/texture.h"

typedef struct _LG110_RESIDENT_DRAW
{
    LG110_RECT_REQUEST Rect;
    LG110_XDMA_BINDING Source;
    LG110_TEXTURE_RECT Texture;
    const uint32_t *Snapshot;
} LG110_RESIDENT_DRAW;

typedef NTSTATUS (*LG110_EXECUTE_COPY)(PVOID Context, const LG110_XDMA_REQUEST *Request, LG110_COPY_RESULT *Result);

typedef struct _LG110_RESIDENCY
{
    KMUTEX Mutex;
    LIST_ENTRY Residents;
    LIST_ENTRY Processes;
    const LG110_COPY_ADAPTER *Adapter;
    const volatile ULONG *Segment;
    LG110_EXECUTE_COPY Execute;
    NTSTATUS (*ExecuteRect)(PVOID Context, const LG110_RESIDENT_DRAW *Draw, LG110_COPY_RESULT *Result);
    NTSTATUS (*Read)(struct _LG110_RESIDENCY *State, ULONG Offset, ULONG Bytes, PVOID Output);
    PVOID Context;
} LG110_RESIDENCY;

NTSTATUS
Lg110ReadResident(LG110_RESIDENCY *State, HANDLE Process, const LG110_READBACK *Request, PVOID Output);

NTSTATUS
Lg110InitializeResidency(LG110_RESIDENCY *State, const LG110_COPY_ADAPTER *Adapter,
                         const volatile ULONG *Segment, LG110_EXECUTE_COPY Execute, PVOID Context);

DXGKDDI_BUILDPAGINGBUFFER Lg110BuildResidentPagingBuffer;

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110DestroyResidentAllocation(LG110_RESIDENCY *State, const DXGKARG_DESTROYALLOCATION *Args);

NTSTATUS
Lg110ForgetProcess(LG110_RESIDENCY *State, HANDLE Process);

NTSTATUS
Lg110ExecuteResidentCopy(PVOID Context, const LG110_COPY_SUBMISSION *Submission, LG110_COPY_RESULT *Result);

BOOLEAN
Lg110CheckPagingPages(LG110_RESIDENCY *State, const LG110_COPY_SUBMISSION *Submission);
