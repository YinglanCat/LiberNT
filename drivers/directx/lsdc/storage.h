/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Store cursor images through the adapter owning the PCI VRAM aperture
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "softgpu.h"
#include "lease.h"
#include "scanout_lease.h"

typedef struct _LSDC_STORAGE
{
    LG110_CURSOR_GATE Gate;
    HANDLE Handle;
    PFILE_OBJECT File;
    LG110_CURSOR_LEASE Lease;
    LG110_CURSOR_UPLOAD Upload;
} LSDC_STORAGE, *PLSDC_STORAGE;

NTSTATUS
LsdcOpenStorage(_Inout_ PLSDC_STORAGE Storage, _In_ PHYSICAL_ADDRESS Base, _In_ SIZE_T Bytes);

NTSTATUS
LsdcRequestEngine(_In_ PLSDC_STORAGE Storage, _In_ LG110_ENGINE_REQUEST *Request);

NTSTATUS
LsdcBindRecovery(_In_ PLSDC_STORAGE Storage, _In_ LG110_ENGINE_REQUEST *Request);

NTSTATUS
LsdcRequestScanout(_In_ PLSDC_STORAGE Storage, _In_ PDEVICE_OBJECT DisplayPdo,
                   _In_ SIZE_T Bytes, _Out_ LG110_SCANOUT_LEASE *Lease);

VOID
LsdcCloseStorage(_Inout_ PLSDC_STORAGE Storage);

NTSTATUS
LsdcUploadSlot(_In_ PVOID Context, _In_ ULONG Slot, _In_ const ULONG *Pixels);

VOID
LsdcStartDesktop(_Inout_ PSOFTGPU_DEVICE Device, _In_ PLSDC_STORAGE Storage,
                 _In_ ULONG Pipe, _In_ ULONGLONG Front);

VOID
LsdcPublishDesktop(_Inout_ PSOFTGPU_DEVICE Device);

NTSTATUS
LsdcStopDesktop(_Inout_ PSOFTGPU_DEVICE Device);
