/*
 * PROJECT:     LiberNT Basic Display Driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Optional read-only scan timing for firmware-owned displays
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

PVOID
SoftGpuOpenFirmwareTiming(_In_ PDXGK_INTERFACE Interface);

VOID
SoftGpuCloseFirmwareTiming(_In_ PVOID Mapping);

NTSTATUS
SoftGpuQueryFirmwareTiming(_In_ PSOFTGPU_DEVICE Device,
                           _Inout_ PDXGKARG_GETSCANLINE Query);
