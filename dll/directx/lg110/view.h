/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     WDDM 2.0 render target view and COPY resource interface
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#pragma once

#include "umd.h"

typedef struct _LG110_RTV
{
    LG110_DEVICE *Owner;
    LG110_RESOURCE *Target;
} LG110_RTV;

typedef struct _LG110_SRV
{
    LG110_DEVICE *Owner;
    LG110_RESOURCE *Source;
    UINT Image[8];
} LG110_SRV;

typedef struct _LG110_SAMPLER
{
    LG110_DEVICE *Owner;
    UINT Descriptor[4];
} LG110_SAMPLER;

typedef struct _LG110_BLEND
{
    LG110_DEVICE *Owner;
    UINT Control;
} LG110_BLEND;

VOID Lg110InstallViews(D3DWDDM2_0DDI_DEVICEFUNCS *Functions);
HRESULT Lg110ReferenceView(LG110_DEVICE *Device, D3D10DDI_HRESOURCE Handle, UINT Bind,
                           LG110_RESOURCE **Target, const LG110_TEXTURE **Texture);
VOID Lg110ReleaseTarget(LG110_RESOURCE *Target);
HRESULT Lg110ClearTarget(LG110_DEVICE *Device, LG110_RESOURCE *Target, UINT Pattern);
