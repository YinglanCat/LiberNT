/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Private LG110 adapter allocations and per-device VidMm bindings
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include <ntddk.h>
#include <windef.h>
#include <d3dkmddi.h>
#include "../../../dll/directx/lg110/layout.h"

#define LG110_ALLOCATION_TAG 'a01L'

typedef struct _LG110_ALLOCATION
{
    LIST_ENTRY ResidentLink;
    ULONG Magic;
    LG110_LAYOUT Layout;
    ULONG SegmentId;
    volatile LONG OpenCount;
    ULONGLONG SegmentOffset;
} LG110_ALLOCATION;

typedef struct _LG110_OPEN_ALLOCATION
{
    ULONG Magic;
    LG110_ALLOCATION *Allocation;
    D3DKMT_HANDLE VidMmHandle;
    BOOLEAN ReadOnly;
} LG110_OPEN_ALLOCATION;

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110CreateAllocation(
    _In_ ULONG SegmentId,
    _In_ ULONGLONG SegmentBytes,
    _Inout_ DXGKARG_CREATEALLOCATION *Args);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110ValidateDestroyAllocation(_In_ const DXGKARG_DESTROYALLOCATION *Args);

_IRQL_requires_(PASSIVE_LEVEL)
VOID
Lg110FreeAllocation(_In_ LG110_ALLOCATION *Allocation);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110DestroyAllocation(_In_ const DXGKARG_DESTROYALLOCATION *Args);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110OpenAllocation(
    _In_ DXGKCB_GETHANDLEDATA GetHandleData,
    _In_ const DXGKARG_OPENALLOCATION *Args);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110CloseAllocation(_In_ const DXGKARG_CLOSEALLOCATION *Args);
