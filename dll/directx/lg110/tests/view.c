/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Exercise the WDDM 2.0 RTV DDIs against a reference-counted COPY target
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "../view.h"
#include "../resource.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(Test) do { if (!(Test)) { fprintf(stderr, "view.c:%d: %s\n", __LINE__, #Test); exit(1); } } while (0)

static LG110_DEVICE Device, Other;
static LG110_RESOURCE Resource = {.Owner = &Device};
static LG110_RESOURCE *Slot = &Resource;
static D3DWDDM2_0DDI_DEVICEFUNCS Functions;
static D3D10DDI_HDEVICE Handle = {&Device}, Foreign = {&Other};
static D3D10DDI_HRTRENDERTARGETVIEW Runtime = {&Functions};
static D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW Desc;
static UINT References, Releases, Clears, Pattern, Errors;
static HRESULT ReferenceResult, ClearResult, LastError;
static void *ErrorLayer;

static VOID APIENTRY
DestroyDevice(D3D10DDI_HDEVICE Unused)
{
    UNREFERENCED_PARAMETER(Unused);
}

static VOID APIENTRY
SetError(D3D10DDI_HRTCORELAYER Core, HRESULT Error)
{
    CHECK(FAILED(Error));
    ++Errors;
    ErrorLayer = Core.handle;
    LastError = Error;
}

static VOID
ExpectError(LG110_DEVICE *Owner, HRESULT Error)
{
    CHECK(Errors == 1 && ErrorLayer == Owner && LastError == Error);
    Errors = 0;
}

HRESULT
Lg110ReferenceView(LG110_DEVICE *Owner, D3D10DDI_HRESOURCE HandleResource, UINT Bind,
                   LG110_RESOURCE **Target, const LG110_TEXTURE **Texture)
{
    CHECK(Bind == D3D10_DDI_BIND_RENDER_TARGET && !Texture);
    ++References;
    CHECK(HandleResource.pDrvPrivate == (void *)&Slot && Target);
    if (!Slot || Slot->Owner != Owner)
        return E_INVALIDARG;
    if (ReferenceResult == S_OK)
    {
        *Target = Slot;
        ++Slot->References;
    }
    return ReferenceResult;
}

VOID
Lg110ReleaseTarget(LG110_RESOURCE *Target)
{
    CHECK(Target == &Resource && Target->References);
    --Target->References;
    ++Releases;
}

HRESULT
Lg110ClearTarget(LG110_DEVICE *Owner, LG110_RESOURCE *Target, UINT Value)
{
    CHECK(Target == &Resource && Target->Owner == Owner && Target->References);
    ++Clears;
    Pattern = Value;
    return ClearResult;
}

static VOID
CheckColor(D3D10DDI_HRENDERTARGETVIEW View, FLOAT Color[4], UINT Expected)
{
    UINT Before = Clears;
    UCHAR Original[4 * sizeof(FLOAT)];

    memcpy(Original, Color, sizeof(Original));
    Functions.pfnClearRenderTargetView(Handle, View, Color);
    CHECK(!Errors && Clears == Before + 1 && Pattern == Expected);
    CHECK(!memcmp((const UCHAR *)Color, Original, sizeof(Original)));
}

static VOID
TestColors(D3D10DDI_HRENDERTARGETVIEW View)
{
    FLOAT Color[4] = {0.2f, 0.4f, 0.6f, 1.0f};
    FLOAT Range[4] = {-1.0f, 0.5f, 2.0f, -0.0f};
    const UINT Special[] = {0x7fc01234, 0x7f800000, 0xff800000, 0xffc00000};
    UINT Index, Component;

    CheckColor(View, Color, 0xff336699);
    CheckColor(View, Range, 0x000080ff);
    memcpy(Color, Special, sizeof(Color));
    CheckColor(View, Color, 0x0000ff00);
    for (Index = 0; Index < 256; ++Index)
    {
        for (Component = 0; Component < 4; ++Component)
            Color[Component] = (FLOAT)Index / 255.0f;
        CheckColor(View, Color, Index * 0x01010101u);
    }
    for (Index = 0; Index < 255; ++Index)
    {
        for (Component = 0; Component < 4; ++Component)
            Color[Component] = ((FLOAT)Index + 0.5f) / 255.0f;
        CheckColor(View, Color, (Index + (Index & 1)) * 0x01010101u);
    }
}

static VOID
TestRejectedViews(D3D10DDI_HRENDERTARGETVIEW View)
{
    D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW D;
    D3D10DDI_HRTRENDERTARGETVIEW NoRuntime = {0};
    FLOAT Color[4] = {0};
    UINT Index;

    for (Index = 0; Index < 8; ++Index)
    {
        D = Desc;
        switch (Index)
        {
            case 0: D.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; break;
            case 1: D.Format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
            case 2: D.ResourceDimension = D3D10DDIRESOURCE_TEXTURE3D; break;
            case 3: D.Tex2D.MipSlice = 1; break;
            case 4: D.Tex2D.FirstArraySlice = 1; break;
            case 5: D.Tex2D.ArraySize = 2; break;
            case 6: D.Format = DXGI_FORMAT_R32G32_FLOAT; break;
            default: D.Tex2D.PlaneSlice = 1; break;
        }
        Functions.pfnCreateRenderTargetView(Handle, &D, View, Runtime);
        ExpectError(&Device, DXGI_DDI_ERR_UNSUPPORTED);
    }
    D = Desc;
    D.Tex2D.ArraySize = 0;
    Functions.pfnCreateRenderTargetView(Handle, &D, View, Runtime);
    ExpectError(&Device, E_INVALIDARG);
    D = Desc;
    D.hDrvResource.pDrvPrivate = NULL;
    Functions.pfnCreateRenderTargetView(Handle, &D, View, Runtime);
    ExpectError(&Device, E_INVALIDARG);
    Functions.pfnCreateRenderTargetView(Handle, NULL, View, Runtime);
    ExpectError(&Device, E_INVALIDARG);
    Functions.pfnCreateRenderTargetView(Handle, &Desc, View, NoRuntime);
    ExpectError(&Device, E_INVALIDARG);
    CHECK(!References && !Releases);
    Functions.pfnCreateRenderTargetView(Foreign, &Desc, View, Runtime);
    ExpectError(&Other, E_INVALIDARG);
    ReferenceResult = E_OUTOFMEMORY;
    Functions.pfnCreateRenderTargetView(Handle, &Desc, View, Runtime);
    ExpectError(&Device, E_OUTOFMEMORY);
    ReferenceResult = DXGI_ERROR_UNSUPPORTED;
    Functions.pfnCreateRenderTargetView(Handle, &Desc, View, Runtime);
    ExpectError(&Device, DXGI_DDI_ERR_UNSUPPORTED);
    ReferenceResult = S_FALSE;
    Functions.pfnCreateRenderTargetView(Handle, &Desc, View, Runtime);
    ExpectError(&Device, E_FAIL);
    ReferenceResult = S_OK;
    Functions.pfnClearRenderTargetView(Handle, View, Color);
    ExpectError(&Device, E_INVALIDARG);
    CHECK(References == 4 && !Releases && !Resource.References && !Clears);
}

static VOID
TestDeviceDefaults(void)
{
    D3D10_DDI_DEPTH_STENCIL_DESC Depth = {0};
    D3D10DDI_HDEPTHSTENCILSTATE State;
    D3D10DDI_HRTDEPTHSTENCILSTATE Rt = {&Depth};
    UINT Value;
    SIZE_T Size;
    CHECK(Functions.pfnCalcPrivateDepthStencilStateSize && Functions.pfnCreateDepthStencilState &&
          Functions.pfnDestroyDepthStencilState && Functions.pfnSetDepthStencilState);
    Depth.DepthEnable = TRUE;
    Depth.DepthWriteMask = D3D10_DDI_DEPTH_WRITE_MASK_ALL;
    Depth.DepthFunc = D3D10_DDI_COMPARISON_LESS;
    Depth.StencilReadMask = Depth.StencilWriteMask = 255;
    Depth.FrontFace.StencilFailOp = Depth.FrontFace.StencilDepthFailOp =
        Depth.FrontFace.StencilPassOp = D3D10_DDI_STENCIL_OP_KEEP;
    Depth.FrontFace.StencilFunc = D3D10_DDI_COMPARISON_ALWAYS;
    Depth.BackFace = Depth.FrontFace;
    Size = Functions.pfnCalcPrivateDepthStencilStateSize(Handle, &Depth);
    CHECK(Size && (State.pDrvPrivate = malloc(Size)));
    Functions.pfnCreateDepthStencilState(Handle, &Depth, State, Rt);
    Functions.pfnSetDepthStencilState(Handle, State, 0);
    CHECK(!Errors);
    Functions.pfnSetDepthStencilState(Foreign, State, 1);
    ExpectError(&Other, E_INVALIDARG);
    Functions.pfnDestroyDepthStencilState(Foreign, State);
    ExpectError(&Other, E_INVALIDARG);
    Functions.pfnDestroyDepthStencilState(Handle, State);
    CHECK(!Errors);
    Functions.pfnSetDepthStencilState(Handle, State, 0);
    ExpectError(&Device, E_INVALIDARG);
    Depth.DepthFunc = 0;
    Functions.pfnCreateDepthStencilState(Handle, &Depth, State, Rt);
    ExpectError(&Device, E_INVALIDARG);
    free(State.pDrvPrivate);
    CHECK(Functions.pfnCheckFormatSupport && Functions.pfnCheckMultisampleQualityLevels);
    Functions.pfnCheckFormatSupport(Handle, DXGI_FORMAT_B8G8R8A8_UNORM, &Value);
    CHECK(Value == D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET);
    Functions.pfnCheckFormatSupport(Handle, DXGI_FORMAT_R32G32_FLOAT, &Value);
    CHECK(Value == D3D10_DDI_FORMAT_SUPPORT_NOT_SUPPORTED);
    Functions.pfnCheckFormatSupport(Handle, DXGI_FORMAT_B8G8R8X8_UNORM, &Value);
    CHECK(Value == D3D10_DDI_FORMAT_SUPPORT_NOT_SUPPORTED);
    Functions.pfnCheckMultisampleQualityLevels(Handle, DXGI_FORMAT_B8G8R8X8_UNORM, 1, 0, &Value);
    CHECK(!Value);
    Device.GraphicsReady = TRUE;
    Functions.pfnCheckFormatSupport(Handle, DXGI_FORMAT_B8G8R8X8_UNORM, &Value);
    CHECK(Value == D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE);
    Functions.pfnCheckMultisampleQualityLevels(Handle, DXGI_FORMAT_B8G8R8X8_UNORM, 1, 0, &Value);
    CHECK(Value == 1);
    Functions.pfnCheckMultisampleQualityLevels(Handle, DXGI_FORMAT_B8G8R8X8_UNORM, 2, 0, &Value);
    CHECK(!Value);
    Functions.pfnCheckFormatSupport(Handle, DXGI_FORMAT_R32G32_FLOAT, &Value);
    CHECK(Value == D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE);
    Functions.pfnCheckMultisampleQualityLevels(Handle, DXGI_FORMAT_R32G32_FLOAT, 1, 0, &Value);
    CHECK(Value == 1);
    Functions.pfnCheckMultisampleQualityLevels(Handle, DXGI_FORMAT_R32G32_FLOAT, 2, 0, &Value);
    CHECK(!Value);
    Functions.pfnCheckFormatSupport(Handle, DXGI_FORMAT_B8G8R8A8_UNORM, &Value);
    CHECK(Value == (D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET |
                    D3D10_DDI_FORMAT_SUPPORT_BLENDABLE));
    Functions.pfnCheckFormatSupport(Handle, DXGI_FORMAT_D32_FLOAT, &Value);
    CHECK(Value == D3D10_DDI_FORMAT_SUPPORT_NOT_SUPPORTED);
    Functions.pfnCheckMultisampleQualityLevels(Handle, DXGI_FORMAT_B8G8R8A8_UNORM, 1, 0, &Value);
    CHECK(Value == 1);
    Functions.pfnCheckMultisampleQualityLevels(Handle, DXGI_FORMAT_B8G8R8A8_UNORM, 4, 0, &Value);
    CHECK(!Value && !Errors);
    Device.GraphicsReady = FALSE;
}

int main(void)
{
    D3D10DDI_HRENDERTARGETVIEW View, Second, Empty = {0};
    FLOAT Color[4] = {1, 0, 0, 1};
    SIZE_T Bytes;
    UINT Before;

    Device.Core.handle = &Device;
    Other.Core.handle = &Other;
    Device.SetError = Other.SetError = SetError;
    Desc.hDrvResource.pDrvPrivate = (void *)&Slot;
    Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Desc.Tex2D.ArraySize = 1;
    Functions.pfnDestroyDevice = DestroyDevice;
    Lg110InstallViews(&Functions);
    TestDeviceDefaults();
    CHECK(Functions.pfnCalcPrivateRenderTargetViewSize && Functions.pfnCreateRenderTargetView);
    CHECK(Functions.pfnDestroyRenderTargetView && Functions.pfnClearRenderTargetView);
    CHECK(Functions.pfnDestroyDevice == DestroyDevice && !Functions.pfnDraw && Functions.pfnSetRenderTargets);
    Bytes = Functions.pfnCalcPrivateRenderTargetViewSize(Handle, &Desc);
    CHECK(Bytes && !Errors && !References);
    View.pDrvPrivate = malloc(Bytes);
    Second.pDrvPrivate = malloc(Bytes);
    CHECK(View.pDrvPrivate && Second.pDrvPrivate);
    memset(View.pDrvPrivate, 0xa5, Bytes);
    memset(Second.pDrvPrivate, 0x5a, Bytes);
    Functions.pfnCreateRenderTargetView(Handle, &Desc, Empty, Runtime);
    ExpectError(&Device, E_INVALIDARG);
    TestRejectedViews(View);
    Functions.pfnCreateRenderTargetView(Handle, &Desc, View, Runtime);
    Functions.pfnCreateRenderTargetView(Handle, &Desc, Second, Runtime);
    CHECK(!Errors && References == 6 && Resource.References == 2);
    Slot = NULL;
    Functions.pfnClearRenderTargetView(Foreign, View, Color);
    ExpectError(&Other, E_INVALIDARG);
    Functions.pfnDestroyRenderTargetView(Foreign, View);
    ExpectError(&Other, E_INVALIDARG);
    Functions.pfnClearRenderTargetView(Handle, View, NULL);
    ExpectError(&Device, E_INVALIDARG);
    CHECK(!Clears && !Releases);
    Functions.pfnDestroyRenderTargetView(Handle, Second);
    CHECK(!Errors && Releases == 1 && Resource.References == 1);
    TestColors(View);
    Before = Clears;
    ClearResult = DXGI_ERROR_DEVICE_REMOVED;
    Functions.pfnClearRenderTargetView(Handle, View, Color);
    ExpectError(&Device, D3DDDIERR_DEVICEREMOVED);
    ClearResult = DXGI_ERROR_WAS_STILL_DRAWING;
    Functions.pfnClearRenderTargetView(Handle, View, Color);
    ExpectError(&Device, DXGI_DDI_ERR_WASSTILLDRAWING);
    ClearResult = S_OK;
    CheckColor(View, Color, 0xffff0000);
    CHECK(Clears == Before + 3);
    Functions.pfnDestroyRenderTargetView(Handle, View);
    CHECK(!Errors && Releases == 2 && !Resource.References);
    Functions.pfnDestroyRenderTargetView(Handle, View);
    ExpectError(&Device, E_INVALIDARG);
    Functions.pfnClearRenderTargetView(Handle, View, Color);
    ExpectError(&Device, E_INVALIDARG);
    CHECK(Releases == 2 && Clears == Before + 3);
    free(Second.pDrvPrivate);
    free(View.pDrvPrivate);
    puts("LG110 WDDM 2.0 RTV ownership, errors and BGRA8 clear: PASS");
    return 0;
}
