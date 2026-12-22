/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     WDDM 2.0 texture views, pixel shader bindings and output merger state
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "view.h"
#include "resource.h"
#include "draw.h"

static VOID
ViewError(LG110_DEVICE *Device, HRESULT Status)
{
    if (!Device || !Device->SetError)
        return;
    if (Status == DXGI_ERROR_DEVICE_REMOVED)
        Status = D3DDDIERR_DEVICEREMOVED;
    else if (Status == DXGI_ERROR_WAS_STILL_DRAWING)
        Status = DXGI_DDI_ERR_WASSTILLDRAWING;
    else if (Status == DXGI_ERROR_UNSUPPORTED)
        Status = DXGI_DDI_ERR_UNSUPPORTED;
    Device->SetError(Device->Core, FAILED(Status) ? Status : E_FAIL);
}

static SIZE_T APIENTRY
ViewSize(D3D10DDI_HDEVICE Handle, const D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW *Desc)
{
    return Handle.pDrvPrivate && Desc ? sizeof(LG110_RTV) : 0;
}

static VOID APIENTRY
CreateView(D3D10DDI_HDEVICE Handle, const D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW *Desc,
           D3D10DDI_HRENDERTARGETVIEW View, D3D10DDI_HRTRENDERTARGETVIEW Runtime)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RTV *Object = View.pDrvPrivate;
    LG110_RESOURCE *Target = NULL;
    HRESULT Status;

    if (!Device || !Device->SetError)
        return;
    if (Object)
    {
        Object->Owner = NULL;
        Object->Target = NULL;
    }
    if (!Object || !Runtime.handle || !Desc || !Desc->hDrvResource.pDrvPrivate ||
        (Desc->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D && !Desc->Tex2D.ArraySize))
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    if (Desc->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D || Desc->Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
        Desc->Tex2D.MipSlice || Desc->Tex2D.FirstArraySlice || Desc->Tex2D.ArraySize != 1 || Desc->Tex2D.PlaneSlice)
    {
        ViewError(Device, DXGI_DDI_ERR_UNSUPPORTED);
        return;
    }
    Status = Lg110ReferenceView(Device, Desc->hDrvResource, D3D10_DDI_BIND_RENDER_TARGET, &Target, NULL);
    if (Status != S_OK || !Target)
    {
        ViewError(Device, Status);
        return;
    }
    Object->Owner = Device;
    Object->Target = Target;
}

static VOID APIENTRY
DestroyView(D3D10DDI_HDEVICE Handle, D3D10DDI_HRENDERTARGETVIEW View)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RTV *Object = View.pDrvPrivate;
    LG110_RESOURCE *Target;

    if (!Device || !Object || Object->Owner != Device || !Object->Target)
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    if (Device->Bindings.Output == Object)
        Device->Bindings.Output = NULL;
    Target = Object->Target;
    Object->Target = NULL;
    Object->Owner = NULL;
    Lg110ReleaseTarget(Target);
}

static UINT
Unorm8(FLOAT Value)
{
    FLOAT Scaled, Fraction;
    UINT Whole;

    if (!(Value > 0.0f))
        return 0;
    if (Value >= 1.0f)
        return 255;
    Scaled = Value * 255.0f;
    Whole = (UINT)Scaled;
    Fraction = Scaled - (FLOAT)Whole;
    return Whole + (Fraction > 0.5f || (Fraction == 0.5f && (Whole & 1)));
}

static VOID APIENTRY
ClearView(D3D10DDI_HDEVICE Handle, D3D10DDI_HRENDERTARGETVIEW View, FLOAT Color[4])
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RTV *Object = View.pDrvPrivate;
    UINT Pattern;
    HRESULT Status;

    if (!Device || !Device->SetError || !Object || Object->Owner != Device || !Object->Target || !Color)
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    Pattern = (Unorm8(Color[3]) << 24) | (Unorm8(Color[0]) << 16) |
              (Unorm8(Color[1]) << 8) | Unorm8(Color[2]);
    Status = Lg110ClearTarget(Device, Object->Target, Pattern);
    if (Status != S_OK)
        ViewError(Device, Status);
}

static SIZE_T APIENTRY
ShaderViewSize(D3D10DDI_HDEVICE Handle, const D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW *Desc)
{
    return Handle.pDrvPrivate && Desc ? sizeof(LG110_SRV) : 0;
}

static VOID APIENTRY
CreateShaderView(D3D10DDI_HDEVICE Handle, const D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW *Desc,
                 D3D10DDI_HSHADERRESOURCEVIEW View, D3D10DDI_HRTSHADERRESOURCEVIEW Runtime)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_SRV *Object = View.pDrvPrivate;
    LG110_RESOURCE *Source;
    const LG110_TEXTURE *Texture;
    BOOL Rg32Float, Bgrx8;
    UINT Bytes;
    UINT64 Va;
    HRESULT Status;

    if (Object)
        ZeroMemory(Object, sizeof(*Object));
    if (!Device || !Object || !Runtime.handle || !Desc || !Desc->hDrvResource.pDrvPrivate ||
        (Desc->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D && (!Desc->Tex2D.ArraySize || !Desc->Tex2D.MipLevels)))
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    Rg32Float = Desc->Format == DXGI_FORMAT_R32G32_FLOAT;
    Bgrx8 = Desc->Format == DXGI_FORMAT_B8G8R8X8_UNORM;
    if (Desc->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D ||
        (!Rg32Float && !Bgrx8 && Desc->Format != DXGI_FORMAT_B8G8R8A8_UNORM) ||
        Desc->Tex2D.MostDetailedMip || Desc->Tex2D.MipLevels != 1 || Desc->Tex2D.FirstArraySlice ||
        Desc->Tex2D.ArraySize != 1 || Desc->Tex2D.PlaneSlice)
    {
        ViewError(Device, DXGI_DDI_ERR_UNSUPPORTED);
        return;
    }
    Status = Lg110ReferenceView(Device, Desc->hDrvResource, D3D10_DDI_BIND_SHADER_RESOURCE, &Source, &Texture);
    if (Status != S_OK)
    {
        ViewError(Device, Status);
        return;
    }
    Va = Texture->Buffer.Span.GpuVa;
    Bytes = Lg110TexelBytes(Rg32Float);
    if (Rg32Float != Texture->Rg32Float || Bgrx8 != Source->Bgrx8 || Va >> 40 ||
        Texture->Width > 0x3fff || Texture->Height > 0x3fff ||
        Texture->Pitch % Bytes || Texture->Pitch / Bytes < Texture->Width || Texture->Pitch / Bytes > 0x3fff)
    {
        Lg110ReleaseTarget(Source);
        ViewError(Device, DXGI_DDI_ERR_UNSUPPORTED);
        return;
    }
    Object->Owner = Device;
    Object->Source = Source;
    Object->Image[0] = (UINT)Va;
    Object->Image[1] = (UINT)(Va >> 32) | (Rg32Float ? 0x1cb00000u : (10u << 20));
    Object->Image[2] = 0x40000000u | (Texture->Height << 14) | Texture->Width;
    Object->Image[3] = Rg32Float ? 0x9000022cu : (9u << 28) | ((Bgrx8 ? 1u : 7u) << 9) | (4u << 6) | (5u << 3) | 6u;
    Object->Image[4] = ((Texture->Pitch / Bytes) << 13) | 1u;
}

static VOID APIENTRY
DestroyShaderView(D3D10DDI_HDEVICE Handle, D3D10DDI_HSHADERRESOURCEVIEW View)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_SRV *Object = View.pDrvPrivate;
    LG110_RESOURCE *Source;
    UINT Index;

    if (!Device || !Object || Object->Owner != Device || !Object->Source)
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    for (Index = 0; Index < ARRAYSIZE(Device->Bindings.Resources); ++Index)
        if (Device->Bindings.Resources[Index] == Object)
            Device->Bindings.Resources[Index] = NULL;
    Source = Object->Source;
    ZeroMemory(Object, sizeof(*Object));
    Lg110ReleaseTarget(Source);
}

static VOID APIENTRY
SetResources(D3D10DDI_HDEVICE Handle, UINT Start, UINT Count, const D3D10DDI_HSHADERRESOURCEVIEW *Views)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    UINT Index;
    if (!Device || Device->Closing || Start >= ARRAYSIZE(Device->Bindings.Resources) ||
        Count > ARRAYSIZE(Device->Bindings.Resources) - Start || (Count && !Views))
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    for (Index = 0; Index < Count; ++Index)
    {
        LG110_SRV *View = Views[Index].pDrvPrivate;
        if (View && (View->Owner != Device || !View->Source))
        {
            ViewError(Device, E_INVALIDARG);
            return;
        }
    }
    for (Index = 0; Index < Count; ++Index)
    {
        LG110_SRV *View = Views[Index].pDrvPrivate;
        if (View && Device->Bindings.Output && Device->Bindings.Output->Target == View->Source)
            View = NULL;
        Device->Bindings.Resources[Start + Index] = View;
    }
}

static VOID APIENTRY
SetTargets(D3D10DDI_HDEVICE Handle, const D3D10DDI_HRENDERTARGETVIEW *Views, UINT Count, UINT ClearSlots,
           D3D10DDI_HDEPTHSTENCILVIEW Depth, const D3D11DDI_HUNORDEREDACCESSVIEW *Uavs, const UINT *Initial,
           UINT UavStart, UINT UavCount, UINT RangeStart, UINT RangeSize)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RTV *Output;
    UINT Index;
    UNREFERENCED_PARAMETER(Uavs);
    UNREFERENCED_PARAMETER(Initial);
    UNREFERENCED_PARAMETER(UavStart);
    UNREFERENCED_PARAMETER(RangeStart);
    UNREFERENCED_PARAMETER(RangeSize);

    if (!Device || Device->Closing || Count > D3D10_DDI_SIMULTANEOUS_RENDER_TARGET_COUNT ||
        ClearSlots > D3D10_DDI_SIMULTANEOUS_RENDER_TARGET_COUNT - Count || (Count && !Views))
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    if (Count > 1 || Depth.pDrvPrivate || UavCount)
    {
        ViewError(Device, DXGI_DDI_ERR_UNSUPPORTED);
        return;
    }
    if (!Count && !ClearSlots)
        return;
    Output = Count ? Views[0].pDrvPrivate : NULL;
    if (Output && (Output->Owner != Device || !Output->Target))
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    Device->Bindings.Output = Output;
    if (Output)
    {
        for (Index = 0; Index < ARRAYSIZE(Device->Bindings.Resources); ++Index)
        {
            LG110_SRV *View = Device->Bindings.Resources[Index];
            if (View && View->Source == Output->Target)
                Device->Bindings.Resources[Index] = NULL;
        }
    }
}

static SIZE_T APIENTRY
SamplerSize(D3D10DDI_HDEVICE Handle, const D3D10_DDI_SAMPLER_DESC *Desc)
{
    return Handle.pDrvPrivate && Desc ? sizeof(LG110_SAMPLER) : 0;
}

static VOID APIENTRY
CreateSampler(D3D10DDI_HDEVICE Handle, const D3D10_DDI_SAMPLER_DESC *Desc,
              D3D10DDI_HSAMPLER State, D3D10DDI_HRTSAMPLER Runtime)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_SAMPLER *Object = State.pDrvPrivate;
    if (Object)
        ZeroMemory(Object, sizeof(*Object));
    if (!Device || Device->Closing || !Object || !Runtime.handle || !Desc)
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    if ((Desc->Filter != D3D10_DDI_FILTER_MIN_MAG_MIP_LINEAR && Desc->Filter != D3D10_DDI_FILTER_MIN_MAG_MIP_POINT) ||
        Desc->AddressU != D3D10_DDI_TEXTURE_ADDRESS_CLAMP || Desc->AddressV != D3D10_DDI_TEXTURE_ADDRESS_CLAMP ||
        Desc->AddressW != D3D10_DDI_TEXTURE_ADDRESS_CLAMP || Desc->MipLODBias != 0.0f ||
        !(Desc->MinLOD <= 0.0f && Desc->MaxLOD >= 0.0f))
    {
        ViewError(Device, DXGI_DDI_ERR_UNSUPPORTED);
        return;
    }
    Object->Owner = Device;
    /* The only accessible mip is level zero; select XY min/mag in sampler word 2. */
    Object->Descriptor[0] = 2u | (2u << 3) | (2u << 6);
    Object->Descriptor[1] = 0x00f00000u;
    Object->Descriptor[2] = Desc->Filter == D3D10_DDI_FILTER_MIN_MAG_MIP_LINEAR ? 0x20500000u : 0x20000000u;
}

static VOID APIENTRY
DestroySampler(D3D10DDI_HDEVICE Handle, D3D10DDI_HSAMPLER State)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_SAMPLER *Object = State.pDrvPrivate;
    UINT Index;
    if (!Device || !Object || Object->Owner != Device)
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    for (Index = 0; Index < ARRAYSIZE(Device->Bindings.Samplers); ++Index)
        if (Device->Bindings.Samplers[Index] == Object)
            Device->Bindings.Samplers[Index] = NULL;
    ZeroMemory(Object, sizeof(*Object));
}

static VOID APIENTRY
SetSamplers(D3D10DDI_HDEVICE Handle, UINT Start, UINT Count, const D3D10DDI_HSAMPLER *States)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    UINT Index;
    if (!Device || Device->Closing || Start >= ARRAYSIZE(Device->Bindings.Samplers) ||
        Count > ARRAYSIZE(Device->Bindings.Samplers) - Start || (Count && !States))
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    for (Index = 0; Index < Count; ++Index)
    {
        LG110_SAMPLER *Object = States[Index].pDrvPrivate;
        if (Object && Object->Owner != Device)
        {
            ViewError(Device, E_INVALIDARG);
            return;
        }
    }
    for (Index = 0; Index < Count; ++Index)
        Device->Bindings.Samplers[Start + Index] = States[Index].pDrvPrivate;
}

static SIZE_T APIENTRY
BlendSize(D3D10DDI_HDEVICE Handle, const D3D11_1_DDI_BLEND_DESC *Desc)
{
    return Handle.pDrvPrivate && Desc ? sizeof(LG110_BLEND) : 0;
}

static BOOL
CanInvert(const LG110_DEVICE *Device)
{
    return Device->GraphicsReady == TRUE && Device->InverseBlendReady == TRUE;
}

static VOID APIENTRY
CreateBlend(D3D10DDI_HDEVICE Handle, const D3D11_1_DDI_BLEND_DESC *Desc,
            D3D10DDI_HBLENDSTATE State, D3D10DDI_HRTBLENDSTATE Runtime)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_BLEND *Object = State.pDrvPrivate;
    const D3D11_1_DDI_RENDER_TARGET_BLEND_DESC *Target;
    UINT Control = 0x78000000u;
    if (Object)
        ZeroMemory(Object, sizeof(*Object));
    if (!Device || Device->Closing || !Object || !Runtime.handle || !Desc)
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    Target = &Desc->RenderTarget[0];
    if (Desc->AlphaToCoverageEnable || Desc->IndependentBlendEnable || Target->LogicOpEnable ||
        Target->RenderTargetWriteMask != 0xf ||
        (Target->BlendEnable && (Target->BlendOp != D3D10_DDI_BLEND_OP_ADD ||
                                 Target->BlendOpAlpha != D3D10_DDI_BLEND_OP_ADD)))
    {
        ViewError(Device, DXGI_DDI_ERR_UNSUPPORTED);
        return;
    }
    if (Target->BlendEnable)
    {
        if (Target->SrcBlend == D3D10_DDI_BLEND_INV_DEST_COLOR && Target->DestBlend == D3D10_DDI_BLEND_INV_SRC_COLOR &&
            Target->SrcBlendAlpha == D3D10_DDI_BLEND_ZERO && Target->DestBlendAlpha == D3D10_DDI_BLEND_ONE &&
            CanInvert(Device))
            Control = LG110_BLEND_INVERT;
        else if ((Target->SrcBlend == D3D10_DDI_BLEND_SRC_ALPHA || Target->SrcBlend == D3D10_DDI_BLEND_ONE) &&
                 Target->DestBlend == D3D10_DDI_BLEND_INV_SRC_ALPHA && Target->SrcBlendAlpha == D3D10_DDI_BLEND_ONE &&
                 Target->DestBlendAlpha == D3D10_DDI_BLEND_INV_SRC_ALPHA)
        {
            /* LG110 slot 40 uses hardware factors ONE=1, SRC_ALPHA=3 and INV_SRC_ALPHA=19. */
            Control = Target->SrcBlend == D3D10_DDI_BLEND_ONE ? LG110_BLEND_PREMULTIPLIED : LG110_BLEND_STRAIGHT;
        }
        else
        {
            ViewError(Device, DXGI_DDI_ERR_UNSUPPORTED);
            return;
        }
    }
    Object->Owner = Device;
    Object->Control = Control;
}

static VOID APIENTRY
DestroyBlend(D3D10DDI_HDEVICE Handle, D3D10DDI_HBLENDSTATE State)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_BLEND *Object = State.pDrvPrivate;
    if (!Device || !Object || Object->Owner != Device)
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    if (Device->Bindings.Blend == Object)
        Device->Bindings.Blend = NULL;
    ZeroMemory(Object, sizeof(*Object));
}

static VOID APIENTRY
SetBlend(D3D10DDI_HDEVICE Handle, D3D10DDI_HBLENDSTATE State, const FLOAT Factor[4], UINT Mask)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_BLEND *Object = State.pDrvPrivate;
    UNREFERENCED_PARAMETER(Factor);
    if (!Device || Device->Closing || (Object && Object->Owner != Device))
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    if (Object && Object->Control == LG110_BLEND_INVERT && !CanInvert(Device))
    {
        ViewError(Device, DXGI_DDI_ERR_UNSUPPORTED);
        return;
    }
    Device->Bindings.Blend = Object;
    Device->Bindings.SampleMask = Mask;
}

typedef struct _LG110_DEPTH
{
    LG110_DEVICE *Owner;
    D3D10_DDI_DEPTH_STENCIL_DESC Desc;
} LG110_DEPTH;

static SIZE_T APIENTRY
DepthSize(D3D10DDI_HDEVICE Handle, const D3D10_DDI_DEPTH_STENCIL_DESC *Desc)
{
    return Handle.pDrvPrivate && Desc ? sizeof(LG110_DEPTH) : 0;
}

static BOOL
ValidFace(const D3D10_DDI_DEPTH_STENCILOP_DESC *Face)
{
    return Face->StencilFailOp >= D3D10_DDI_STENCIL_OP_KEEP && Face->StencilFailOp <= D3D10_DDI_STENCIL_OP_DECR &&
           Face->StencilDepthFailOp >= D3D10_DDI_STENCIL_OP_KEEP && Face->StencilDepthFailOp <= D3D10_DDI_STENCIL_OP_DECR &&
           Face->StencilPassOp >= D3D10_DDI_STENCIL_OP_KEEP && Face->StencilPassOp <= D3D10_DDI_STENCIL_OP_DECR &&
           Face->StencilFunc >= D3D10_DDI_COMPARISON_NEVER && Face->StencilFunc <= D3D10_DDI_COMPARISON_ALWAYS;
}

static VOID APIENTRY
CreateDepth(D3D10DDI_HDEVICE Handle, const D3D10_DDI_DEPTH_STENCIL_DESC *Desc,
            D3D10DDI_HDEPTHSTENCILSTATE State, D3D10DDI_HRTDEPTHSTENCILSTATE Runtime)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_DEPTH *Object = State.pDrvPrivate;
    if (Object)
        ZeroMemory(Object, sizeof(*Object));
    if (!Device || Device->Closing || !Object || !Runtime.handle || !Desc ||
        (Desc->DepthEnable && ((UINT)Desc->DepthWriteMask > D3D10_DDI_DEPTH_WRITE_MASK_ALL ||
                               Desc->DepthFunc < D3D10_DDI_COMPARISON_NEVER || Desc->DepthFunc > D3D10_DDI_COMPARISON_ALWAYS)) ||
        (Desc->StencilEnable && ((Desc->FrontEnable && !ValidFace(&Desc->FrontFace)) ||
                                 (Desc->BackEnable && !ValidFace(&Desc->BackFace)))))
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    Object->Desc = *Desc;
    Object->Owner = Device;
}

static VOID APIENTRY
SetDepth(D3D10DDI_HDEVICE Handle, D3D10DDI_HDEPTHSTENCILSTATE State, UINT Reference)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_DEPTH *Object = State.pDrvPrivate;
    if (!Device || Device->Closing || (Object && Object->Owner != Device))
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    Device->Bindings.Depth = Object;
    Device->Bindings.StencilRef = Reference;
}

static VOID APIENTRY
DestroyDepth(D3D10DDI_HDEVICE Handle, D3D10DDI_HDEPTHSTENCILSTATE State)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_DEPTH *Object = State.pDrvPrivate;
    if (!Device || !Object || Object->Owner != Device)
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    if (Device->Bindings.Depth == Object)
        Device->Bindings.Depth = NULL;
    ZeroMemory(Object, sizeof(*Object));
}

static VOID APIENTRY
CheckFormat(D3D10DDI_HDEVICE Handle, DXGI_FORMAT Format, UINT *Support)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    if (!Support || !Device || Device->Closing)
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    *Support = D3D10_DDI_FORMAT_SUPPORT_NOT_SUPPORTED;
    if (Format == DXGI_FORMAT_B8G8R8A8_UNORM)
    {
        *Support = D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET;
        if (Device->GraphicsReady)
            *Support |= D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D10_DDI_FORMAT_SUPPORT_BLENDABLE;
    }
    else if (Device->GraphicsReady && (Format == DXGI_FORMAT_R32G32_FLOAT || Format == DXGI_FORMAT_B8G8R8X8_UNORM))
        *Support = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
}

static VOID APIENTRY
CheckSamples(D3D10DDI_HDEVICE Handle, DXGI_FORMAT Format, UINT Samples, UINT Flags, UINT *Levels)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    if (!Levels || !Device || Device->Closing)
    {
        ViewError(Device, E_INVALIDARG);
        return;
    }
    *Levels = Samples == 1 && !Flags && (Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
              (Device->GraphicsReady && (Format == DXGI_FORMAT_R32G32_FLOAT || Format == DXGI_FORMAT_B8G8R8X8_UNORM)));
}

VOID
Lg110InstallViews(D3DWDDM2_0DDI_DEVICEFUNCS *Functions)
{
    Functions->pfnCalcPrivateRenderTargetViewSize = ViewSize;
    Functions->pfnCreateRenderTargetView = CreateView;
    Functions->pfnDestroyRenderTargetView = DestroyView;
    Functions->pfnClearRenderTargetView = ClearView;
    Functions->pfnSetRenderTargets = SetTargets;
    Functions->pfnCalcPrivateShaderResourceViewSize = ShaderViewSize;
    Functions->pfnCreateShaderResourceView = CreateShaderView;
    Functions->pfnDestroyShaderResourceView = DestroyShaderView;
    Functions->pfnPsSetShaderResources = SetResources;
    Functions->pfnCalcPrivateSamplerSize = SamplerSize;
    Functions->pfnCreateSampler = CreateSampler;
    Functions->pfnDestroySampler = DestroySampler;
    Functions->pfnPsSetSamplers = SetSamplers;
    Functions->pfnCalcPrivateBlendStateSize = BlendSize;
    Functions->pfnCreateBlendState = CreateBlend;
    Functions->pfnDestroyBlendState = DestroyBlend;
    Functions->pfnSetBlendState = SetBlend;
    Functions->pfnCalcPrivateDepthStencilStateSize = DepthSize;
    Functions->pfnCreateDepthStencilState = CreateDepth;
    Functions->pfnSetDepthStencilState = SetDepth;
    Functions->pfnDestroyDepthStencilState = DestroyDepth;
    Functions->pfnCheckFormatSupport = CheckFormat;
    Functions->pfnCheckMultisampleQualityLevels = CheckSamples;
}
