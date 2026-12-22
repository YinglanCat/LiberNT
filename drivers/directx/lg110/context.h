/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     WDDM process, device and virtual COPY context contracts
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "paging.h"

typedef struct _LG110_CONTEXT_STATE
{
    HANDLE Adapter;
    ULONGLONG SegmentBase;
    ULONGLONG SegmentBytes;
    BOOLEAN CopyReady;
    BOOLEAN Retired;
    FAST_MUTEX Lock;
    LIST_ENTRY Objects;
    volatile LONG ObjectCount;
} LG110_CONTEXT_STATE;

typedef struct _LG110_COPY_SUBMISSION
{
    HANDLE hKmdProcess;
    HANDLE hKmdDevice;
    HANDLE hKmdContext;
    HANDLE hDxgkProcess;
    HANDLE hDxgkDevice;
    HANDLE hDxgkContext;
    D3DGPU_PHYSICAL_ADDRESS RootAddress;
    UINT RootEntries;
    ULONGLONG RootGpuAddress;
    D3DGPU_VIRTUAL_ADDRESS IbVa;
    UINT WordCount;
    UINT SubmissionFenceId;
    UINT NodeOrdinal;
    UINT EngineOrdinal;
    BOOLEAN Resubmission;
    BOOLEAN Paging;
    ULONGLONG PagingPhysical;
    const LG110_PAGING_PRIVATE *PagingData;
} LG110_COPY_SUBMISSION;

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110InitializeContextState(
    _Out_ LG110_CONTEXT_STATE *State,
    _In_ HANDLE Adapter,
    _In_ const LG110_COPY_ADAPTER *Copy);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110RetireContextState(_Inout_ LG110_CONTEXT_STATE *State);

/* Adapter DDIs take &Adapter->ContextState in place of the outer miniport handle. */
DXGKDDI_CREATEPROCESS Lg110CreateProcess;
DXGKDDI_DESTROYPROCESS Lg110DestroyProcess;
DXGKDDI_CREATEDEVICE Lg110CreateDevice;
DXGKDDI_DESTROYDEVICE Lg110DestroyDevice;
DXGKDDI_CREATECONTEXT Lg110CreateContext;
DXGKDDI_DESTROYCONTEXT Lg110DestroyContext;
DXGKDDI_SETROOTPAGETABLE Lg110SetRootPageTable;

_IRQL_requires_(PASSIVE_LEVEL)
HANDLE
Lg110GetDeviceAdapter(_In_ HANDLE Device);

HANDLE
Lg110GetDeviceProcess(LG110_CONTEXT_STATE *State, HANDLE Handle);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110ReferenceCopySubmission(
    _Inout_ LG110_CONTEXT_STATE *State,
    _In_ const DXGKARG_SUBMITCOMMANDVIRTUAL *Args,
    _Out_ LG110_COPY_SUBMISSION *Submission);

_IRQL_requires_max_(DISPATCH_LEVEL)
VOID
Lg110ReleaseCopySubmission(_Inout_ LG110_COPY_SUBMISSION *Submission);
