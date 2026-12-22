/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise WDDM rasterizer ownership, RS arrays and IA topology
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "../umd.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(Test) do { if (!(Test)) { fprintf(stderr, "raster.c:%d: %s\n", __LINE__, #Test); exit(1); } } while (0)

static LG110_DEVICE Device, Other;
static LG110_RASTER_BINDINGS *Raster = &Device.Bindings.Raster;
static D3DWDDM2_0DDI_DEVICEFUNCS Functions;
static D3D10DDI_HDEVICE Handle = {&Device}, Foreign = {&Other};
static D3D10DDI_HRTRASTERIZERSTATE Runtime = {&Functions};
static HRESULT Error;
static void *Layer;

static VOID APIENTRY
SetError(D3D10DDI_HRTCORELAYER Core, HRESULT Status)
{
    CHECK(!Error && FAILED(Status));
    Error = Status;
    Layer = Core.handle;
}

static void
ExpectError(LG110_DEVICE *Owner, HRESULT Status)
{
    CHECK(Error == Status && Layer == Owner);
    Error = S_OK;
    Layer = NULL;
}

static void
CheckStates(void)
{
    D3DWDDM2_0DDI_RASTERIZER_DESC Desc = {.FillMode = D3D10_DDI_FILL_SOLID, .CullMode = D3D10_DDI_CULL_BACK,
                                         .DepthClipEnable = TRUE};
    D3D10DDI_HRASTERIZERSTATE Default, NoCull, Empty = {0};
    D3D10DDI_HRTRASTERIZERSTATE Missing = {0};
    LG110_RASTER_STATE *Object;
    SIZE_T Bytes;

    Bytes = Functions.pfnCalcPrivateRasterizerStateSize(Handle, &Desc);
    CHECK(Bytes == sizeof(LG110_RASTER_STATE));
    Default.pDrvPrivate = malloc(Bytes);
    NoCull.pDrvPrivate = Object = malloc(Bytes);
    CHECK(Default.pDrvPrivate && Object);
    memset(Object, 0xa5, Bytes);
    Functions.pfnCreateRasterizerState(Handle, &Desc, Default, Runtime);
    Functions.pfnSetRasterizerState(Handle, Default);
    CHECK(!Error && Raster->State == Default.pDrvPrivate && Raster->State->Owner == &Device);
    CHECK(Raster->State->Desc.FillMode == D3D10_DDI_FILL_SOLID && Raster->State->Desc.CullMode == D3D10_DDI_CULL_BACK);
    CHECK(Raster->State->Desc.DepthClipEnable && !Raster->State->Desc.ScissorEnable);
    Functions.pfnCreateRasterizerState(Handle, &Desc, NoCull, Missing);
    ExpectError(&Device, E_INVALIDARG);
    CHECK(!Object->Owner);
    Desc.ScissorEnable = TRUE;
    Functions.pfnCreateRasterizerState(Handle, &Desc, NoCull, Runtime);
    Functions.pfnSetRasterizerState(Handle, NoCull);
    CHECK(!Error && Raster->State == Object && Object->Desc.ScissorEnable);
    Functions.pfnDestroyRasterizerState(Handle, NoCull);
    CHECK(!Raster->State && !Object->Owner);
    Desc.CullMode = D3D10_DDI_CULL_NONE;
    Functions.pfnCreateRasterizerState(Handle, &Desc, NoCull, Runtime);
    Functions.pfnSetRasterizerState(Handle, NoCull);
    Desc.ScissorEnable = FALSE;
    CHECK(!Error && Raster->State == Object && Object->Desc.CullMode == D3D10_DDI_CULL_NONE);
    CHECK(Object->Desc.ScissorEnable && !Raster->State->Desc.ForcedSampleCount);
    Functions.pfnSetRasterizerState(Foreign, NoCull);
    ExpectError(&Other, E_INVALIDARG);
    Functions.pfnDestroyRasterizerState(Foreign, NoCull);
    ExpectError(&Other, E_INVALIDARG);
    CHECK(!Other.Bindings.Raster.State && Raster->State == Object && Object->Owner == &Device);
    Functions.pfnSetRasterizerState(Handle, Default);
    Functions.pfnDestroyRasterizerState(Handle, NoCull);
    Functions.pfnSetRasterizerState(Handle, NoCull);
    ExpectError(&Device, E_INVALIDARG);
    CHECK(Raster->State == Default.pDrvPrivate);
    Functions.pfnDestroyRasterizerState(Handle, NoCull);
    ExpectError(&Device, E_INVALIDARG);
    Functions.pfnSetRasterizerState(Handle, Empty);
    Functions.pfnDestroyRasterizerState(Handle, Default);
    CHECK(!Error && !Raster->State);
    free(NoCull.pDrvPrivate);
    free(Default.pDrvPrivate);
}

static void
CheckUnsupported(void)
{
    LG110_RASTER_STATE Object;
    D3D10DDI_HRASTERIZERSTATE State = {&Object};
    D3DWDDM2_0DDI_RASTERIZER_DESC Cases[11];

    memset(Cases, 0, sizeof(Cases));
    for (UINT i = 0; i < ARRAYSIZE(Cases); ++i)
    {
        Cases[i].FillMode = D3D10_DDI_FILL_SOLID;
        Cases[i].CullMode = D3D10_DDI_CULL_NONE;
        Cases[i].DepthClipEnable = TRUE;
    }
    Cases[0].FillMode = D3D10_DDI_FILL_WIREFRAME;
    Cases[1].CullMode = 0;
    Cases[2].DepthBias = 1;
    Cases[3].DepthBiasClamp = 1.0f;
    Cases[4].SlopeScaledDepthBias = -1.0f;
    Cases[5].DepthClipEnable = FALSE;
    Cases[6].MultisampleEnable = TRUE;
    Cases[7].AntialiasedLineEnable = TRUE;
    Cases[8].ForcedSampleCount = 1;
    Cases[9].ConservativeRasterizationMode = D3DWDDM2_0DDI_CONSERVATIVE_RASTERIZATION_ON;
    Cases[10].CullMode = D3D10_DDI_CULL_BACK + 1;
    for (UINT i = 0; i < ARRAYSIZE(Cases); ++i)
    {
        memset(&Object, 0xa5, sizeof(Object));
        Functions.pfnCreateRasterizerState(Handle, &Cases[i], State, Runtime);
        ExpectError(&Device, DXGI_DDI_ERR_UNSUPPORTED);
        CHECK(!Object.Owner && !Raster->State);
    }
}

static void
CheckViewports(void)
{
    D3D10_DDI_VIEWPORT Views[16] = {{-0.5f, 0.25f, 1920.5f, 1080, 0, 1}};
    UINT Tiny = 1;

    Views[15].TopLeftX = -32768;
    Views[15].TopLeftY = 32767;
    memcpy(&Views[15].Width, &Tiny, sizeof(Tiny));
    Functions.pfnSetViewports(Handle, 16, 0, Views);
    CHECK(!Error && Raster->ViewportCount == 16 && Raster->Viewports[15].Width == 0);
    CHECK(Raster->Viewports[0].TopLeftX == -0.5f && Raster->Viewports[0].TopLeftY == 0.25f);
    CHECK(Raster->Viewports[15].TopLeftX == -32768 && Raster->Viewports[15].TopLeftY == 32767);
    Views[0].Width = 128;
    Views[1].Height = -1;
    Functions.pfnSetViewports(Handle, 2, 14, Views);
    ExpectError(&Device, E_INVALIDARG);
    CHECK(Raster->ViewportCount == 16 && Raster->Viewports[0].Width == 1920.5f);
    Views[1] = Views[0];
    Views[1].MinDepth = 0.6f;
    Views[1].MaxDepth = 0.5f;
    Functions.pfnSetViewports(Handle, 2, 14, Views);
    ExpectError(&Device, E_INVALIDARG);
    Views[1] = Views[0];
    Views[1].TopLeftX = 32767;
    Functions.pfnSetViewports(Handle, 2, 14, Views);
    ExpectError(&Device, E_INVALIDARG);
    memset(&Views[1].TopLeftX, 0xff, sizeof(FLOAT));
    Functions.pfnSetViewports(Handle, 2, 14, Views);
    ExpectError(&Device, E_INVALIDARG);
    Functions.pfnSetViewports(Handle, 1, ~0u, Views);
    ExpectError(&Device, E_INVALIDARG);
    Functions.pfnSetViewports(Handle, 17, 0, Views);
    ExpectError(&Device, E_INVALIDARG);
    Functions.pfnSetViewports(Handle, 1, 0, NULL);
    ExpectError(&Device, E_INVALIDARG);
    CHECK(Raster->ViewportCount == 16 && Raster->Viewports[0].Width == 1920.5f);
    memset(&Views[1], 0xff, sizeof(Views[1]));
    Functions.pfnSetViewports(Handle, 2, 14, Views);
    CHECK(!Error && Raster->ViewportCount == 2 && Raster->Viewports[0].Width == 128);
    CHECK(!Raster->Viewports[1].Width && !Raster->Viewports[1].Height && isnan(Raster->Viewports[15].TopLeftX));
    Functions.pfnSetViewports(Handle, 1, 1, Views + 1);
    CHECK(!Error && Raster->ViewportCount == 1 && !Raster->Viewports[0].Width && !Raster->Viewports[0].Height);
    Functions.pfnSetViewports(Handle, 0, 1, NULL);
    CHECK(!Error && !Raster->ViewportCount);
}

static void
CheckScissors(void)
{
    D3D10_DDI_RECT Guard[16] = {{-5, -2, 320, 240}};
    D3D10_DDI_RECT Rect = {1, 2, 15, 34}, Empty = {0};

    Guard[15] = Guard[0];
    Functions.pfnSetScissorRects(Handle, 16, 0, Guard);
    CHECK(!Error && Raster->ScissorCount == 16 && !memcmp(Raster->Scissors, Guard, sizeof(Guard)));
    Functions.pfnSetScissorRects(Handle, 17, 0, Guard);
    ExpectError(&Device, E_INVALIDARG);
    Functions.pfnSetScissorRects(Handle, 1, ~0u, &Rect);
    ExpectError(&Device, E_INVALIDARG);
    Functions.pfnSetScissorRects(Handle, 1, 0, NULL);
    ExpectError(&Device, E_INVALIDARG);
    CHECK(Raster->ScissorCount == 16 && !memcmp(Raster->Scissors, Guard, sizeof(Guard)));
    Functions.pfnSetScissorRects(Handle, 1, 15, &Rect);
    Rect.right = 99;
    CHECK(!Error && Raster->ScissorCount == 1 && Raster->Scissors[0].right == 15);
    CHECK(!memcmp(&Raster->Scissors[15], &Empty, sizeof(Empty)));
    Functions.pfnSetScissorRects(Handle, 0, 1, NULL);
    CHECK(!Error && !Raster->ScissorCount && !memcmp(Raster->Scissors, &Empty, sizeof(Empty)));
}

static void
CheckTopology(void)
{
    Functions.pfnIaSetTopology(Handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_LINELIST_ADJ);
    CHECK(!Error && Raster->Topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_LINELIST_ADJ);
    Functions.pfnIaSetTopology(Handle, D3D11_DDI_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST);
    CHECK(!Error && Raster->Topology == D3D11_DDI_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST);
    Functions.pfnIaSetTopology(Handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    CHECK(!Error && Raster->Topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    Functions.pfnIaSetTopology(Handle, (D3D10_DDI_PRIMITIVE_TOPOLOGY)6);
    ExpectError(&Device, E_INVALIDARG);
    CHECK(Raster->Topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    Functions.pfnIaSetTopology(Handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    CHECK(!Error && Raster->Topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    Device.Closing = TRUE;
    Functions.pfnIaSetTopology(Handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_UNDEFINED);
    ExpectError(&Device, E_INVALIDARG);
    CHECK(Raster->Topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    Device.Closing = FALSE;
    Functions.pfnIaSetTopology(Handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_UNDEFINED);
    CHECK(!Error && Raster->Topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_UNDEFINED);
}

int main(void)
{
    Device.Core.handle = &Device;
    Other.Core.handle = &Other;
    Device.SetError = Other.SetError = SetError;
    Lg110InstallRaster(&Functions);
    CHECK(Functions.pfnCalcPrivateRasterizerStateSize && Functions.pfnCreateRasterizerState);
    CHECK(Functions.pfnDestroyRasterizerState && Functions.pfnSetRasterizerState);
    CHECK(Functions.pfnSetViewports && Functions.pfnSetScissorRects && Functions.pfnIaSetTopology);
    CHECK(!Functions.pfnDraw && !Functions.pfnSetRenderTargets);
    CheckStates();
    CheckUnsupported();
    CheckViewports();
    CheckScissors();
    CheckTopology();
    puts("LG110 WDDM 2.0 rasterizer, viewport, scissor and topology: PASS");
    return 0;
}
