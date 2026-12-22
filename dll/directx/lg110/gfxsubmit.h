/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Submit a private tiled BGRA8 target on a resident GFX context
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#pragma once

#include "umd.h"
#include "texture.h"

HRESULT Lg110SubmitRect(LG110_TRANSFER *Graphics, const LG110_RESIDENT_BUFFER *Target,
                        const RECT *Bounds, UINT Bgra);
HRESULT Lg110SubmitSolid(LG110_TRANSFER *Graphics, const LG110_RESIDENT_BUFFER *Target,
                         LG110_TILED_LAYOUT Layout, const RECT *Bounds, UINT Bgra, const LG110_SOLID_BLEND *Blend);
HRESULT Lg110SubmitTriangle(LG110_TRANSFER *Graphics, const LG110_RESIDENT_BUFFER *Target,
                            LG110_TILED_LAYOUT Layout, const RECT *Bounds, UINT Bgra,
                            const LG110_SOLID_BLEND *Blend, const uint32_t Positions[3]);
HRESULT Lg110SubmitTiledRect(LG110_TRANSFER *Graphics, const LG110_RESIDENT_BUFFER *Target,
                             LG110_TILED_LAYOUT Layout, const RECT *Bounds, UINT Bgra);
HRESULT Lg110SubmitTextureRect(LG110_TRANSFER *Graphics, const LG110_RESIDENT_BUFFER *Target,
                               const LG110_TEXTURE *Source, const LG110_TEXTURE_RECT *Rect);

typedef struct _LG110_DRAW_REGION
{
    RECT Bounds;
    BOOL ReadDestination;
} LG110_DRAW_REGION;

HRESULT Lg110PrepareDraw(LG110_DEVICE *Device, LG110_RESOURCE *Target, LG110_RESOURCE *Source,
                         const LG110_DRAW_REGION *Region, const LG110_TEXTURE **Output, const LG110_TEXTURE **Input);
HRESULT Lg110FinishDraw(LG110_RESOURCE *Target, const LG110_DRAW_REGION *Region, HRESULT Status);
