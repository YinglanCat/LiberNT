/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     WDDM resource storage, shared texture entry points and resolve
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#pragma once

#include "umd.h"

struct _LG110_RESOURCE
{
    LG110_DEVICE *Owner;
    HANDLE Runtime;
    LG110_TEXTURE Texture;
    UINT CpuAccess;
    HRESULT ReadbackError;
    BYTE *ReadPixels;
    UINT References;
    UINT BindFlags;
    UINT BufferBytes;
    BOOL Immutable;
    BOOL Bgrx8;
    BOOL Tiled;
    BOOL Shared;
    BOOL ReadOnly;
    LG110_RESOURCE *Render;
    enum { LinearNewer, TiledNewer, InSync } Content;
    BOOL Locked;
    LG110_RESOURCE *NextUnlock;
    BOOL Resident;
    BOOL ReleaseVaWithAllocation;
    LG110_RESOURCE *Next;
};

HRESULT Lg110ResolveSurface(LG110_RESOURCE *Resource, BOOL ToRender);
SIZE_T APIENTRY Lg110CalcPrivateOpenedResourceSize(D3D10DDI_HDEVICE Device, const D3D10DDIARG_OPENRESOURCE *Args);
VOID APIENTRY Lg110OpenResource(D3D10DDI_HDEVICE Device, const D3D10DDIARG_OPENRESOURCE *Args,
                               D3D10DDI_HRESOURCE Resource, D3D10DDI_HRTRESOURCE Runtime);
