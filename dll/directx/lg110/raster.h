/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     WDDM 2.0 rasterizer and input topology bindings
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#pragma once

typedef struct _LG110_RASTER_STATE
{
    struct _LG110_DEVICE *Owner;
    D3DWDDM2_0DDI_RASTERIZER_DESC Desc;
} LG110_RASTER_STATE;

typedef struct _LG110_RASTER_BINDINGS
{
    LG110_RASTER_STATE *State;
    D3D10_DDI_PRIMITIVE_TOPOLOGY Topology;
    UINT ViewportCount;
    UINT ScissorCount;
    D3D10_DDI_VIEWPORT Viewports[16];
    D3D10_DDI_RECT Scissors[16];
} LG110_RASTER_BINDINGS;

VOID Lg110InstallRaster(D3DWDDM2_0DDI_DEVICEFUNCS *Functions);
