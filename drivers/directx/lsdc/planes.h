/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Connect an LS7A2000 cursor to the firmware display miniport
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "softgpu.h"

VOID LsdcConnectVBlank(_Inout_ PSOFTGPU_DEVICE Device);
NTSTATUS LsdcDisconnectVBlank(_Inout_ PSOFTGPU_DEVICE Device);
NTSTATUS LsdcStartPlanes(_Inout_ PSOFTGPU_DEVICE Device);
NTSTATUS LsdcStopPlanes(_Inout_ PSOFTGPU_DEVICE Device);
NTSTATUS LsdcMovePointer(_Inout_ PSOFTGPU_DEVICE Device);
VOID LsdcRefreshVisibility(_Inout_ PSOFTGPU_DEVICE Device);
