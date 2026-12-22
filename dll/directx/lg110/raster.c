/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     WDDM 2.0 rasterizer state, viewport, scissor and IA topology DDIs
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "umd.h"
#include <d3d11.h>
#include <float.h>
#include <math.h>

static VOID
RasterError(LG110_DEVICE *Device, HRESULT Status)
{
    if (Device && Device->SetError)
        Device->SetError(Device->Core, Status);
}

static SIZE_T APIENTRY
RasterSize(D3D10DDI_HDEVICE Handle, const D3DWDDM2_0DDI_RASTERIZER_DESC *Desc)
{
    return Handle.pDrvPrivate && Desc ? sizeof(LG110_RASTER_STATE) : 0;
}

static VOID APIENTRY
CreateRaster(D3D10DDI_HDEVICE Handle, const D3DWDDM2_0DDI_RASTERIZER_DESC *Desc,
             D3D10DDI_HRASTERIZERSTATE State, D3D10DDI_HRTRASTERIZERSTATE Runtime)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RASTER_STATE *Object = State.pDrvPrivate;

    if (Object)
        ZeroMemory(Object, sizeof(*Object));
    if (!Device || Device->Closing || !Object || !Runtime.handle || !Desc)
    {
        RasterError(Device, E_INVALIDARG);
        return;
    }
    if (Desc->FillMode != D3D10_DDI_FILL_SOLID ||
        (Desc->CullMode != D3D10_DDI_CULL_NONE && Desc->CullMode != D3D10_DDI_CULL_BACK &&
         Desc->CullMode != D3D10_DDI_CULL_FRONT) ||
        Desc->DepthBias || Desc->DepthBiasClamp != 0.0f || Desc->SlopeScaledDepthBias != 0.0f ||
        !Desc->DepthClipEnable || Desc->MultisampleEnable || Desc->AntialiasedLineEnable ||
        Desc->ForcedSampleCount || Desc->ConservativeRasterizationMode != D3DWDDM2_0DDI_CONSERVATIVE_RASTERIZATION_OFF)
    {
        RasterError(Device, DXGI_DDI_ERR_UNSUPPORTED);
        return;
    }
    Object->Desc = *Desc;
    Object->Owner = Device;
}

static VOID APIENTRY
SetRaster(D3D10DDI_HDEVICE Handle, D3D10DDI_HRASTERIZERSTATE State)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RASTER_STATE *Object = State.pDrvPrivate;

    if (!Device || Device->Closing || (Object && Object->Owner != Device))
    {
        RasterError(Device, E_INVALIDARG);
        return;
    }
    Device->Bindings.Raster.State = Object;
}

static VOID APIENTRY
DestroyRaster(D3D10DDI_HDEVICE Handle, D3D10DDI_HRASTERIZERSTATE State)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RASTER_STATE *Object = State.pDrvPrivate;

    if (!Device || !Object || Object->Owner != Device)
    {
        RasterError(Device, E_INVALIDARG);
        return;
    }
    if (Device->Bindings.Raster.State == Object)
        Device->Bindings.Raster.State = NULL;
    ZeroMemory(Object, sizeof(*Object));
}

static FLOAT
ViewportFloat(FLOAT Value)
{
    return Value > -FLT_MIN && Value < FLT_MIN ? 0.0f : Value;
}

static BOOL
PrepareViewport(D3D10_DDI_VIEWPORT *Out, const D3D10_DDI_VIEWPORT *In)
{
    /* Preserve a six-NaN NULL slot as zero area for the strip evaluator. */
    if (isnan(In->TopLeftX) && isnan(In->TopLeftY) && isnan(In->Width) && isnan(In->Height) &&
        isnan(In->MinDepth) && isnan(In->MaxDepth))
    {
        ZeroMemory(Out, sizeof(*Out));
        return TRUE;
    }

    Out->TopLeftX = ViewportFloat(In->TopLeftX);
    Out->TopLeftY = ViewportFloat(In->TopLeftY);
    Out->Width = ViewportFloat(In->Width);
    Out->Height = ViewportFloat(In->Height);
    Out->MinDepth = ViewportFloat(In->MinDepth);
    Out->MaxDepth = ViewportFloat(In->MaxDepth);
    return Out->TopLeftX >= D3D11_VIEWPORT_BOUNDS_MIN && Out->TopLeftY >= D3D11_VIEWPORT_BOUNDS_MIN &&
           Out->Width >= 0.0f && Out->Height >= 0.0f &&
           (double)Out->TopLeftX + Out->Width <= D3D11_VIEWPORT_BOUNDS_MAX &&
           (double)Out->TopLeftY + Out->Height <= D3D11_VIEWPORT_BOUNDS_MAX &&
           Out->MinDepth >= D3D11_MIN_DEPTH && Out->MinDepth <= Out->MaxDepth && Out->MaxDepth <= D3D11_MAX_DEPTH;
}

static VOID APIENTRY
SetViewports(D3D10DDI_HDEVICE Handle, UINT Count, UINT Clear, const D3D10_DDI_VIEWPORT *Views)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    D3D10_DDI_VIEWPORT Next[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    C_ASSERT(sizeof(Next) == sizeof(Device->Bindings.Raster.Viewports));

    if (!Device || Device->Closing || Count > ARRAYSIZE(Next) || Clear > ARRAYSIZE(Next) - Count ||
        (Count && !Views))
    {
        RasterError(Device, E_INVALIDARG);
        return;
    }
    FillMemory(Next, sizeof(Next), 0xff);
    for (UINT i = 0; i < Count; ++i)
    {
        if (!PrepareViewport(&Next[i], &Views[i]))
        {
            RasterError(Device, E_INVALIDARG);
            return;
        }
    }
    CopyMemory(Device->Bindings.Raster.Viewports, Next, sizeof(Next));
    Device->Bindings.Raster.ViewportCount = Count;
}

static VOID APIENTRY
SetScissors(D3D10DDI_HDEVICE Handle, UINT Count, UINT Clear, const D3D10_DDI_RECT *Rects)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RASTER_BINDINGS *Raster;
    C_ASSERT(ARRAYSIZE(Raster->Scissors) == D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE);

    if (!Device || Device->Closing || Count > ARRAYSIZE(Raster->Scissors) ||
        Clear > ARRAYSIZE(Raster->Scissors) - Count || (Count && !Rects))
    {
        RasterError(Device, E_INVALIDARG);
        return;
    }
    Raster = &Device->Bindings.Raster;
    if (Count)
        MoveMemory(Raster->Scissors, Rects, Count * sizeof(*Rects));
    ZeroMemory(Raster->Scissors + Count, (ARRAYSIZE(Raster->Scissors) - Count) * sizeof(*Rects));
    Raster->ScissorCount = Count;
}

static BOOL
ValidTopology(D3D10_DDI_PRIMITIVE_TOPOLOGY Topology)
{
    return (UINT)Topology <= D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP ||
           (Topology >= D3D10_DDI_PRIMITIVE_TOPOLOGY_LINELIST_ADJ &&
            Topology <= D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ) ||
           (Topology >= D3D11_DDI_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST &&
            Topology <= D3D11_DDI_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST);
}

static VOID APIENTRY
SetTopology(D3D10DDI_HDEVICE Handle, D3D10_DDI_PRIMITIVE_TOPOLOGY Topology)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;

    if (!Device || Device->Closing || !ValidTopology(Topology))
    {
        RasterError(Device, E_INVALIDARG);
        return;
    }
    Device->Bindings.Raster.Topology = Topology;
}

VOID
Lg110InstallRaster(D3DWDDM2_0DDI_DEVICEFUNCS *Functions)
{
    Functions->pfnCalcPrivateRasterizerStateSize = RasterSize;
    Functions->pfnCreateRasterizerState = CreateRaster;
    Functions->pfnSetRasterizerState = SetRaster;
    Functions->pfnDestroyRasterizerState = DestroyRaster;
    Functions->pfnSetViewports = SetViewports;
    Functions->pfnSetScissorRects = SetScissors;
    Functions->pfnIaSetTopology = SetTopology;
}
