/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     DXGI presentation entry points for the LG110 device
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#pragma once

#include "resource.h"
#include "view.h"

static inline VOID
Lg110RefreshShaderView(LG110_SRV *View)
{
    UINT64 Va = View->Source->Texture.Buffer.Span.GpuVa;
    View->Image[0] = (UINT)Va;
    View->Image[1] = (View->Image[1] & ~0xffu) | (UINT)(Va >> 32);
}

VOID Lg110InstallPresent(const D3D10DDIARG_CREATEDEVICE *Args);
