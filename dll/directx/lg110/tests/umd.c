/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise adapter negotiation and the WDDM transfer callback boundary
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#define WIN32_NO_STATUS
#include "../view.h"
#include "../gfxsubmit.h"
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include "../draw.h"
#include "../layout.h"
#include "../resource.h"
#include "quad.h"
#include "input.h"
#include "copyplain.h"
#include "visual.h"
#include "visualps.h"
#include "pointer.h"
#include "blurcopy.h"
#include "picture.h"
#include "backdrop.h"
#include "material.h"
#include "copy.h"
#include "filterinner.h"
#include "filter.h"
#include "windowplain.h"
#include "window.h"
#include "chrome.h"
#include "border.h"
#include "progressive.h"
#include "shadow.h"
#include "kawase.h"
#include "../../../../base/system/dwm/kawase.h"
#include <stdlib.h>
#include <float.h>
#include <stdio.h>
#include <string.h>

#define CHECK(Test) do { if (!(Test)) { printf("umd.c:%d: %s\n", __LINE__, #Test); return 1; } } while (0)

int Authorize(const uint32_t *Words, unsigned Bytes, unsigned Submission);
int AuthorizeGfx(const uint32_t *Words, unsigned Bytes);
static D3DKMT_DEVICE_IDS Ids = {0x14, 0x7a25, 0, 0, 1, 0};
static D3DKMT_ADAPTERTYPE Type;
static NTSTATUS QueryResult, IdStatus, TypeStatus;
static UINT Queries, PrivateQueries;
static BOOL AdapterMmu, CopyMmu;
static HRESULT PrivateResult = E_NOTIMPL;
static LG110_ADAPTER_INFO Reply = {
    .LayoutSize = sizeof(LG110_LAYOUT), .PageBytes = LG110_LAYOUT_PAGE, .CommandBytes = LG110_COPY_IB_BYTES,
    .CopyReady = 1, .Signature = LG110_ADAPTER_SIGNATURE, .Version = LG110_ADAPTER_VERSION,
    .Size = sizeof(LG110_ADAPTER_INFO), .VendorId = 0x14, .DeviceId = 0x7a25, .RevisionId = 1
};
static UINT CopyNode = 2;

NTSTATUS APIENTRY
D3DKMTQueryAdapterInfo(const D3DKMT_QUERYADAPTERINFO *Query)
{
    ++Queries;
    if (QueryResult)
        return QueryResult;
    if (!Query || Query->hAdapter != 53 || !Query->pPrivateDriverData)
        return -1;
    if (Query->Type == KMTQAITYPE_PHYSICALADAPTERDEVICEIDS && Query->PrivateDriverDataSize == sizeof(D3DKMT_QUERY_DEVICE_IDS))
    {
        D3DKMT_QUERY_DEVICE_IDS *Data = Query->pPrivateDriverData;
        if (Data->PhysicalAdapterIndex)
            return -1;
        Data->DeviceIds = Ids;
        return IdStatus;
    }
    if (Query->Type == KMTQAITYPE_WDDM_2_0_CAPS && Query->PrivateDriverDataSize == sizeof(D3DKMT_WDDM_2_0_CAPS))
    {
        D3DKMT_WDDM_2_0_CAPS *Caps = Query->pPrivateDriverData;
        Caps->GpuMmuSupported = AdapterMmu;
        return 0;
    }
    if (Query->Type == KMTQAITYPE_NODEMETADATA && Query->PrivateDriverDataSize == sizeof(D3DKMT_NODEMETADATA))
    {
        D3DKMT_NODEMETADATA *Node = Query->pPrivateDriverData;
        UINT Index = Node->NodeOrdinalAndAdapterIndex;
        if (Index > 2)
            return -1;
        Node->NodeData.EngineType = Index == CopyNode || Index == 1 ? DXGK_ENGINE_TYPE_COPY : DXGK_ENGINE_TYPE_3D;
        Node->NodeData.GpuMmuSupported = Index == CopyNode ? CopyMmu : Index == 0;
        return 0;
    }
    if (Query->Type == KMTQAITYPE_ADAPTERTYPE && Query->PrivateDriverDataSize == sizeof(Type))
    {
        *(D3DKMT_ADAPTERTYPE *)Query->pPrivateDriverData = Type;
        return TypeStatus;
    }
    return -1;
}

static HRESULT APIENTRY
PrivateQuery(HANDLE Adapter, const D3DDDICB_QUERYADAPTERINFO *Args)
{
    LG110_ADAPTER_INFO *Info = Args->pPrivateDriverData;
    const LG110_ADAPTER_INFO Empty = {0};
    ++PrivateQueries;
    CHECK(Adapter == (HANDLE)53 && Info && Args->PrivateDriverDataSize == sizeof(*Info));
    CHECK(!memcmp(Info, &Empty, sizeof(Empty)));
    *Info = Reply;
    return PrivateResult;
}

static int
TestCaps(D3D10DDI_HADAPTER Adapter, PFND3D10_2DDI_GETCAPS GetCaps)
{
    D3D11DDI_3DPIPELINESUPPORT_CAPS Pipeline = {MAXDWORD};
    D3DWDDM2_0DDI_GPUVA_CAPS_DATA GpuVa = {MAXDWORD};
    D3DWDDM2_0DDI_MEMORY_ARCHITECTURE_CAPS Memory = {TRUE, TRUE};
    D3D10_2DDIARG_GETCAPS Caps = {D3D11DDICAPS_3DPIPELINESUPPORT, NULL, &Pipeline, sizeof(Pipeline)};
    const D3D10_2DDIARG_GETCAPS Queries[] = {
        {D3DWDDM2_0DDICAPS_MEMORY_ARCHITECTURE, NULL, &Memory, sizeof(Memory)},
        {D3DWDDM2_0DDICAPS_GPUVA_CAPS, NULL, &GpuVa, sizeof(GpuVa)}
    };
    LG110_GPU_SPAN Last = {0, LG110_LAYOUT_PAGE};
    uint32_t Words[16];
    UINT Index;

    CHECK(GetCaps(Adapter, &Caps) == S_OK && Pipeline.Caps == 0);
    for (Index = 0; Index < ARRAYSIZE(Queries); ++Index)
    {
        Caps = Queries[Index];
        --Caps.DataSize;
        CHECK(GetCaps(Adapter, &Caps) == E_INVALIDARG);
        Caps.DataSize += 2;
        CHECK(GetCaps(Adapter, &Caps) == E_INVALIDARG);
        --Caps.DataSize;
        Caps.pInfo = &Pipeline;
        CHECK(GetCaps(Adapter, &Caps) == E_INVALIDARG);
        Caps.pInfo = NULL;
        Caps.pData = NULL;
        CHECK(GetCaps(Adapter, &Caps) == E_INVALIDARG);
    }
    CHECK(Memory.UMA == TRUE && Memory.CacheCoherent == TRUE && GpuVa.MaxGPUVirtualAddressBitsPerResource == MAXDWORD);
    CHECK(GetCaps(Adapter, &Queries[0]) == S_OK && !Memory.UMA && !Memory.CacheCoherent);
    CHECK(GetCaps(Adapter, &Queries[1]) == S_OK && GpuVa.MaxGPUVirtualAddressBitsPerResource == 40);
    Last.GpuVa = (1ULL << GpuVa.MaxGPUVirtualAddressBitsPerResource) - (1u << 20) - Last.SizeBytes;
    CHECK(Lg110BuildXdmaFill(Words, ARRAYSIZE(Words), Last, 0, LG110_LAYOUT_PAGE) == 16 && Words[5] == 0xff);
    Last.GpuVa += LG110_LAYOUT_PAGE;
    CHECK(!Lg110BuildXdmaFill(Words, ARRAYSIZE(Words), Last, 0, LG110_LAYOUT_PAGE));
    Caps = Queries[1];
    Caps.Type = D3DWDDM2_0DDICAPS_D3D11_OPTIONS3;
    CHECK(GetCaps(Adapter, &Caps) == E_NOTIMPL && GpuVa.MaxGPUVirtualAddressBitsPerResource == 40);
    return 0;
}

static int
TestChild(void)
{
    D3D10DDIARG_OPENADAPTER Args = {0};
    D3DDDI_ADAPTERCALLBACKS Callbacks = {0};
    D3D10_2DDI_ADAPTERFUNCS Functions = {0};
    D3D10DDIARG_CALCPRIVATEDEVICESIZE Size = {NATIVE_WDDM20_INTERFACE, NATIVE_WDDM20_BUILD << 16, 0};
    const LG110_ADAPTER_INFO Valid = Reply;
    uint32_t *Fields[] = {&Reply.Signature, &Reply.Version, &Reply.Size, &Reply.VendorId, &Reply.DeviceId,
                          &Reply.RevisionId, &Reply.LayoutSize, &Reply.PageBytes, &Reply.CommandBytes, &Reply.CopyReady};
    UINT Index, Count = 7;

    Args.hRTAdapter.handle = (HANDLE)53;
    Args.pAdapterCallbacks = &Callbacks;
    Args.pAdapterFuncs_2 = &Functions;
    Callbacks.pfnQueryAdapterInfoCb = PrivateQuery;
    PrivateQueries = 0;
    PrivateResult = S_OK;
    Type.RenderSupported = 1;
    Ids.DeviceID = 0x7a36;
    CHECK(OpenAdapter10_2(&Args) == DXGI_ERROR_UNSUPPORTED && !PrivateQueries);
    Ids.DeviceID = 0x7a25;
    IdStatus = STATUS_DEVICE_REMOVED;
    CHECK(OpenAdapter10_2(&Args) == HRESULT_FROM_NT(IdStatus) && !PrivateQueries);
    IdStatus = STATUS_INVALID_PARAMETER;
    Reply.CopyReady = 0;
    CHECK(OpenAdapter10_2(&Args) == S_OK && PrivateQueries == 1);
    CHECK(Functions.pfnGetSupportedVersions(Args.hAdapter, &Count, NULL) == S_OK && !Count);
    Reply.CopyReady = 1;
    AdapterMmu = CopyMmu = TRUE;
    CHECK(!TestCaps(Args.hAdapter, Functions.pfnGetCaps));
    CHECK(Functions.pfnCalcPrivateDeviceSize(Args.hAdapter, &Size) == sizeof(LG110_DEVICE));
    Reply.GraphicsReady = 1;
    CHECK(!TestCaps(Args.hAdapter, Functions.pfnGetCaps));
    CHECK(Functions.pfnCalcPrivateDeviceSize(Args.hAdapter, &Size) == sizeof(LG110_DEVICE));
    ++Reply.Version;
    CHECK(!Functions.pfnCalcPrivateDeviceSize(Args.hAdapter, &Size));
    CHECK(Functions.pfnCloseAdapter(Args.hAdapter) == S_OK);
    AdapterMmu = CopyMmu = FALSE;
    Args.hAdapter.pDrvPrivate = NULL;
    memset(&Functions, 0, sizeof(Functions));
    Reply = Valid;
    Type.SoftwareDevice = 1;
    CHECK(OpenAdapter10_2(&Args) == DXGI_ERROR_UNSUPPORTED);
    Type.SoftwareDevice = Type.RenderSupported = 0;
    CHECK(OpenAdapter10_2(&Args) == DXGI_ERROR_UNSUPPORTED);
    Type.RenderSupported = 1;
    TypeStatus = STATUS_INVALID_PARAMETER;
    CHECK(FAILED(OpenAdapter10_2(&Args)));
    TypeStatus = 0;
    PrivateResult = E_OUTOFMEMORY;
    CHECK(OpenAdapter10_2(&Args) == E_OUTOFMEMORY);
    PrivateResult = S_FALSE;
    CHECK(FAILED(OpenAdapter10_2(&Args)));
    PrivateResult = S_OK;
    for (Index = 0; Index < ARRAYSIZE(Fields); ++Index)
    {
        ++*Fields[Index];
        CHECK(OpenAdapter10_2(&Args) == DXGI_ERROR_UNSUPPORTED);
        Reply = Valid;
    }
    memset(&Reply, 0, sizeof(Reply));
    CHECK(OpenAdapter10_2(&Args) == DXGI_ERROR_UNSUPPORTED);
    memcpy(&Reply, &Valid, 4 * sizeof(uint32_t));
    CHECK(OpenAdapter10_2(&Args) == DXGI_ERROR_UNSUPPORTED);
    CHECK(!Args.hAdapter.pDrvPrivate && !Functions.pfnCreateDevice);
    Reply = Valid;
    IdStatus = STATUS_NOT_SUPPORTED;
    CHECK(OpenAdapter10_2(&Args) == S_OK);
    CHECK(Functions.pfnCloseAdapter(Args.hAdapter) == S_OK);
    IdStatus = 0;
    PrivateResult = E_NOTIMPL;
    return 0;
}

static int
TestTiledLayout(void)
{
    static const LG110_TILED_LAYOUT Cases[] = {
        {1, 1, 256}, {1025, 1, 4352}, {64, 64, 256}, {64, 65, 256}, {4096, 4096, 65280},
        {0, 1, 256}, {1, 0, 256}, {4097, 1, 16640}, {1, 4097, 256}, {65, 4, 256},
        {1, 4, 264}, {1, 4, 65536}, {MAXDWORD, MAXDWORD, MAXDWORD}
    };
    UINT Index;
    CHECK(LG110_LAYOUT_TILED_BGRA8 == 3);
    for (Index = 0; Index < ARRAYSIZE(Cases); ++Index)
    {
        const LG110_TILED_LAYOUT Tile = Cases[Index];
        UINT Bytes = Lg110TiledTargetBytes(Tile);
        UINT Rounded = (Bytes + LG110_LAYOUT_PAGE - 1) & ~(LG110_LAYOUT_PAGE - 1);
        LG110_LAYOUT Layout = {LG110_LAYOUT_TILED_BGRA8, Tile.Width, Tile.Height, Tile.PitchBytes, Rounded};
        CHECK(Lg110ValidLayout(&Layout) == (Bytes != 0));
        Layout.Bytes = Rounded + LG110_LAYOUT_PAGE;
        CHECK(!Lg110ValidLayout(&Layout));
        if (Bytes)
        {
            Layout.Bytes = Rounded - 1;
            CHECK(!Lg110ValidLayout(&Layout));
            Layout.Bytes = Rounded - LG110_LAYOUT_PAGE;
            CHECK(!Lg110ValidLayout(&Layout));
        }
        else if (Tile.Height <= 4097 && Tile.PitchBytes <= 65536)
        {
            UINT Used = Tile.PitchBytes * ((Tile.Height + 3u) & ~3u);
            Layout.Bytes = (Used + LG110_LAYOUT_PAGE - 1) & ~(LG110_LAYOUT_PAGE - 1);
            CHECK(!Lg110ValidLayout(&Layout));
        }
    }
    return 0;
}

static int
TestAdapter(void)
{
    PFND3D10DDI_OPENADAPTER Open = OpenAdapter10_2;
    D3D10DDIARG_OPENADAPTER Args = {0}, Second;
    D3DDDI_ADAPTERCALLBACKS Callbacks = {0};
    D3D10_2DDI_ADAPTERFUNCS Functions = {0};
    D3D10DDIARG_CREATEDEVICE Create = {0};
    D3D10DDIARG_CALCPRIVATEDEVICESIZE Size = {0};
    D3D10_2DDIARG_GETCAPS Caps = {0};
    UINT32 Count = 7;
    UINT64 Version = 42;
    UINT Bits, Index;
    const D3D10_2DDICAPS_TYPE Kinds[] = {D3D11DDICAPS_3DPIPELINESUPPORT, D3D11DDICAPS_THREADING, D3D11DDICAPS_SHADER};

    CHECK(Open(NULL) == E_INVALIDARG && Open(&Args) == E_INVALIDARG);
    Args.hRTAdapter.handle = (HANDLE)53;
    Args.Interface = NATIVE_WDDM20_INTERFACE;
    Args.Version = NATIVE_WDDM20_BUILD << 16;
    Args.pAdapterCallbacks = &Callbacks;
    Args.pAdapterFuncs_2 = &Functions;
    CHECK(Open(&Args) == E_INVALIDARG && !Queries);
    Callbacks.pfnQueryAdapterInfoCb = PrivateQuery;
    QueryResult = -1;
    CHECK(FAILED(Open(&Args)));
    QueryResult = 1;
    CHECK(FAILED(Open(&Args)));
    QueryResult = 0;
    CHECK(Open(&Args) == DXGI_ERROR_UNSUPPORTED);
    Type.RenderSupported = Type.SoftwareDevice = 1;
    CHECK(Open(&Args) == DXGI_ERROR_UNSUPPORTED);
    Type.SoftwareDevice = 0;
    Ids.DeviceID = 0x7a36;
    CHECK(Open(&Args) == DXGI_ERROR_UNSUPPORTED);
    Ids.DeviceID = 0x7a25;
    Ids.RevisionID = 2;
    CHECK(Open(&Args) == DXGI_ERROR_UNSUPPORTED);
    Ids.RevisionID = 1;
    Ids.VendorID = 0;
    CHECK(Open(&Args) == DXGI_ERROR_UNSUPPORTED);
    CHECK(!Args.hAdapter.pDrvPrivate && !Functions.pfnCreateDevice);
    Ids.VendorID = 0x14;
    Queries = 0;
    CHECK(Open(&Args) == S_OK && Args.hAdapter.pDrvPrivate && Queries == 2);
    Second = Args;
    Second.Interface = D3D11_0_DDI_INTERFACE_VERSION;
    Second.Version = D3D11_0_DDI_BUILD_VERSION << 16;
    CHECK(Open(&Second) == S_OK && Second.hAdapter.pDrvPrivate != Args.hAdapter.pDrvPrivate);
    CHECK(Functions.pfnCloseAdapter(Second.hAdapter) == S_OK);
    CHECK(Functions.pfnGetSupportedVersions(Args.hAdapter, NULL, NULL) == E_INVALIDARG);
    CHECK(Functions.pfnGetSupportedVersions(Args.hAdapter, &Count, NULL) == S_OK && Count == 0);
    Count = 1;
    CHECK(Functions.pfnGetSupportedVersions(Args.hAdapter, &Count, &Version) == S_OK && !Count && Version == 42);
    Caps.pData = &Bits;
    Caps.DataSize = sizeof(Bits);
    for (Index = 0; Index < ARRAYSIZE(Kinds); ++Index)
    {
        Caps.Type = Kinds[Index];
        Bits = MAXDWORD;
        CHECK(Functions.pfnGetCaps(Args.hAdapter, &Caps) == S_OK && Bits == 0);
    }
    Bits = 19;
    Caps.DataSize--;
    CHECK(Functions.pfnGetCaps(Args.hAdapter, &Caps) == E_INVALIDARG && Bits == 19);
    Caps.Type = D3DWDDM2_0DDICAPS_GPUVA_CAPS;
    Caps.DataSize++;
    CHECK(Functions.pfnGetCaps(Args.hAdapter, &Caps) == DXGI_ERROR_UNSUPPORTED && Bits == 19);
    PrivateResult = S_OK;
    AdapterMmu = TRUE;
    CHECK(Functions.pfnGetCaps(Args.hAdapter, &Caps) == DXGI_ERROR_UNSUPPORTED && Bits == 19);
    CopyMmu = TRUE;
    Reply.CopyReady = 0;
    CHECK(Functions.pfnGetCaps(Args.hAdapter, &Caps) == DXGI_ERROR_UNSUPPORTED && Bits == 19);
    Reply.CopyReady = 1;
    AdapterMmu = CopyMmu = FALSE;
    PrivateResult = E_NOTIMPL;
    CHECK(!Functions.pfnCalcPrivateDeviceSize(Args.hAdapter, &Size));
    CHECK(Functions.pfnCreateDevice(Args.hAdapter, &Create) == DXGI_ERROR_UNSUPPORTED);
    CHECK(Functions.pfnCloseAdapter(Args.hAdapter) == S_OK);
    return 0;
}

static uint32_t Ib[LG110_COPY_IB_BYTES / 4];
static int Device;
static UINT Step, Submission, Fault;
enum { BgrxDraw = 9 };
enum { ProgressiveFirst = 45, ProgressiveLast = ProgressiveFirst + 2 * 5 - 1, ShadowSquare, ShadowRounded };
enum { KawaseEmpty = ShadowRounded + 1, KawaseReduce, KawaseDown, KawaseUp, KawaseMax, KawaseFinal };
enum { BackdropAcrylic = KawaseFinal + 1, BackdropGlass, BackdropMica, BackdropSolid };
enum { VisualBrush = BackdropSolid + 1, VisualOpaque, VisualPremultiplied, VisualStraight, VisualBlur, VisualClip, VisualDouble };
enum { RgInitial = VisualDouble + 1, RgPatch, RgRead, RgRegion };
enum { BgrxUpload = RgRegion + 1, BgrxCopy, BgrxRead };
enum { InvertSolid = BgrxRead + 1, InvertPointer };
static DECLSPEC_ALIGN(16) BYTE Staging[2][8388608];
static DECLSPEC_ALIGN(16) UINT Tiles[2][LG110_LAYOUT_PAGE / 4];
static BOOL Locked[4];
static BOOL UploadLive;
static char FailAt;
static BOOL Event(char Code);
static LG110_LAYOUT Surfaces[2];

static UINT
TileIndex(UINT X, UINT Y)
{
    static const BYTE Order[4][4] = {{0, 1, 4, 5}, {2, 3, 6, 7}, {8, 9, 12, 13}, {10, 11, 14, 15}};
    return Y / 4 * 512 + X / 4 * 16 + Order[Y % 4][X % 4];
}

static const LG110_TEXTURE_RECT DualRect = {
    {70, 9, 512}, 70, 9, 280, {3, 2, 69, 8}, {1, 0, 67, 6}, LG110_TEXTURE_POINT, LG110_TEXTURE_ALPHA, LG110_ALPHA_TEXTURE, 0, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0
};

static HRESULT APIENTRY
Lock(HANDLE Handle, D3DDDICB_LOCK2 *Args)
{
    if (Args->hAllocation != 1)
    {
        UINT Index = Args->hAllocation - 2;
        CHECK(Handle == &Device && Index < ARRAYSIZE(Locked) && !Locked[Index] && !Args->Flags.Value && !Args->pData);
        if (Event('L') || (Index == 1 && FailAt == 'w'))
            return E_OUTOFMEMORY;
        if (FailAt == 'l')
            return S_FALSE;
        Locked[Index] = TRUE;
        if (FailAt != 'n' && FailAt != 'u')
            Args->pData = (Index < 2 ? Staging[Index] : (BYTE *)Tiles[Index - 2]) + (FailAt == 'm' ? 4 : 0);
        return S_OK;
    }
    CHECK(Handle == &Device && Args->hAllocation == 1 && !Args->Flags.Value && (!Step || Step == 3));
    Step = 1;
    if (Fault == 1)
        return E_OUTOFMEMORY;
    Args->pData = Fault == 2 ? NULL : Ib;
    return S_OK;
}

static HRESULT APIENTRY
Unlock(HANDLE Handle, const D3DDDICB_UNLOCK2 *Args)
{
    if (Args->hAllocation != 1)
    {
        UINT Index = Args->hAllocation - 2;
        CHECK(Handle == &Device && Index < ARRAYSIZE(Locked) && Locked[Index]);
        if (Event('U') || FailAt == 'u')
            return DXGI_ERROR_DEVICE_REMOVED;
        Locked[Index] = FALSE;
        return S_OK;
    }
    CHECK(Handle == &Device && Args->hAllocation == 1 && (Step == 1 || Step == 2));
    if (Step == 2)
    {
        Event('B');
        return Fault == 3 ? DXGI_ERROR_DEVICE_REMOVED : S_OK;
    }
    Step = 2;
    return Fault == 3 ? DXGI_ERROR_DEVICE_REMOVED : S_OK;
}

static void
ExpectedKawase(LG110_TEXTURE_RECT *Rect)
{
    static const int Reduce[][3] = {{-1, -1, 1}, {1, -1, 1}, {-1, 1, 1}, {1, 1, 1}};
    static const int Down[][3] = {{0, 0, 4}, {-4, -4, 1}, {4, 4, 1}, {4, -4, 1}, {-4, 4, 1}};
    static const int Up[][3] = {
        {-8, 0, 1}, {-4, 4, 2}, {0, 8, 1}, {4, 4, 2}, {8, 0, 1}, {4, -4, 2}, {0, -8, 1}, {-4, -4, 2}
    };
    const int (*Taps)[3] = Submission == KawaseReduce ? Reduce : Submission == KawaseDown ? Down : Up;
    const FLOAT Divisor = Submission == KawaseReduce ? 4 : Submission == KawaseDown ? 8 : 12;
    LG110_FILTER_KERNEL *Kernel = &Rect->Kernel;
    Kernel->Count = Submission == KawaseEmpty ? 0 : Submission == KawaseReduce ? 4 : Submission == KawaseDown ? 5 :
                    Submission == KawaseMax ? 33 : 8;
    for (UINT i = 0; i < Kernel->Count; ++i)
    {
        FLOAT Tap[3];
        if (Submission == KawaseMax)
        {
            Tap[0] = ((FLOAT)i - 16) / 64;
            Tap[1] = (16 - (FLOAT)i) / 32;
            Tap[2] = i == 32 ? 0.5f : 1.f / 64;
        }
        else
        {
            Tap[0] = Taps[i][0] / 70.f;
            Tap[1] = Taps[i][1] / 9.f;
            Tap[2] = Taps[i][2] / Divisor;
        }
        memcpy(&Kernel->Pairs[i], Tap, sizeof(Tap));
    }
    Rect->Style.Mode = LG110_WINDOW_KAWASE;
    if (Submission == KawaseFinal)
    {
        const FLOAT Origin[] = {501, 509}, Span[] = {68, 8}, Scale = 2, Saturation = 1.5f;
        LG110_KAWASE *K = &Rect->Style.Kawase;
        K->Noise = 5;
        memcpy(K->Origin, Origin, sizeof(Origin));
        memcpy(K->Span, Span, sizeof(Span));
        memcpy(&K->Scale, &Scale, sizeof(Scale));
        memcpy(&K->Saturation, &Saturation, sizeof(Saturation));
    }
}

static void
ExpectedVisual(LG110_TEXTURE_RECT *Rect)
{
    LG110_VISUAL *V = &Rect->Style.Visual;
    const FLOAT Origin[] = {13, 8}, Span[] = {68, 8};
    const FLOAT Uv[] = {1.f / 68, 1.f / 8, 67.f / 68, 7.f / 8};
    Rect->NormalizedSource = 1;
    Rect->Blend = LG110_TEXTURE_PREMULTIPLIED;
    Rect->AlphaSource = LG110_ALPHA_WINDOW;
    Rect->AlphaBits = 0x3f400000;
    Rect->Style.Mode = LG110_WINDOW_VISUAL;
    memcpy(&Rect->Source, Uv, sizeof(Uv));
    memcpy(V->Origin, Origin, sizeof(Origin));
    memcpy(V->Span, Span, sizeof(Span));
    if (Submission == VisualBrush || Submission == VisualBlur)
    {
        const FLOAT Brush[] = {0.25f, 0.5f, 0.75f, 0.375f};
        memcpy(Rect->Style.Brush, Brush, sizeof(Brush));
        if (Submission == VisualBlur)
        {
            const FLOAT Client[] = {7, -3, 1.f / 64, 1.f / 7};
            const FLOAT Extent[] = {64.f / 70, 7.f / 9, 63.5f / 70, 6.5f / 9};
            V->Mode = LG110_VISUAL_BLUR;
            V->Saturation = 0x3fc00000;
            memcpy(Rect->Style.Client, Client, sizeof(Client));
            memcpy(Rect->Extent, Extent, sizeof(Extent));
        }
        else
        {
            V->Mode = LG110_VISUAL_BRUSH;
            Rect->SourceWidth = Rect->SourceHeight = 1;
            Rect->SourcePitchBytes = 8;
        }
        return;
    }
    V->Mode = Submission == VisualOpaque ? LG110_WINDOW_OPAQUE : Submission == VisualStraight ?
              LG110_WINDOW_STRAIGHT : LG110_WINDOW_PREMULTIPLIED;
    if (Submission == VisualPremultiplied)
    {
        const FLOAT Crop[] = {34.f / 70, 8.f / 9, 0, 0, 0, 0, 1, 1};
        memcpy(Rect->Crop, Crop, sizeof(Crop));
    }
    if (Submission == VisualStraight)
    {
        const FLOAT Crop[] = {0.5f, 0.75f, 0.125f, 0.0625f, 0.1875f, 0.125f, 0.5625f, 0.625f};
        memcpy(Rect->Crop, Crop, sizeof(Crop));
        Rect->Style.Srgb = 1;
        Rect->Filter = LG110_TEXTURE_POINT;
    }
    if (Submission == VisualClip || Submission == VisualDouble)
    {
        const FLOAT Matrix[][3] = {{1, 0, 0}, {-0.5f, 1, 0}, {-9, -8, 1}};
        const FLOAT Center[] = {33.5f, 4}, Half[] = {31.5f, 3}, Host[] = {47, 12, 35, 5};
        V->Radius = 0x40400000;
        memcpy(V->Host, Host, sizeof(Host));
        V->Count = 1;
        memcpy(V->Clip[0].Matrix, Matrix, sizeof(Matrix));
        memcpy(V->Clip[0].Center, Center, sizeof(Center));
        memcpy(V->Clip[0].Half, Half, sizeof(Half));
    }
    if (Submission == VisualDouble)
    {
        const FLOAT Matrix[][3] = {{0.5f, 0, 0}, {0, 1, 0}, {-6.5f, -8, 1}};
        const FLOAT Center[] = {17, 4}, Half[] = {16, 4}, Radii[][4] = {{0, 2, 5, 16}, {1, 4, 3, 2}};
        V->Count = 2;
        memcpy(V->Clip[1].Matrix, Matrix, sizeof(Matrix));
        memcpy(V->Clip[1].Center, Center, sizeof(Center));
        memcpy(V->Clip[1].Half, Half, sizeof(Half));
        memcpy(V->Clip[1].Radii, Radii, sizeof(Radii));
    }
}

static HRESULT APIENTRY
Submit(HANDLE Handle, const D3DDDICB_SUBMITCOMMAND *Args)
{
    CHECK(Step == 2 && Handle == &Device && Args->BroadcastContextCount == 1 && Args->BroadcastContext[0] == (HANDLE)61);
    CHECK(!Args->Flags.Value && !Args->PrivateDriverDataSize && !Args->pPrivateDriverData && !Args->NumPrimaries);
    CHECK(Args->Commands == 0x100000 && (!UploadLive || !Locked[0]));
    if (Submission == InvertPointer || Submission == BgrxDraw || (Submission >= 10 && Submission <= 14) ||
        (Submission >= 17 && Submission <= 41) || (Submission >= ProgressiveFirst && Submission <= VisualDouble))
    {
        static BYTE Expected[LG110_DRAW_STORAGE];
        LG110_TEXTURE_RECT Rect = {
            {70, 9, 512}, 70, 9, 280, {3, 2, 69, 8}, {3, 2, 69, 8}, LG110_TEXTURE_LINEAR, LG110_TEXTURE_OPAQUE, 0, 0, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0
        };
        LG110_GPU_SPAN Storage = {0x100000, sizeof(Ib)}, Target = {0x200000000ULL, LG110_LAYOUT_PAGE};
        LG110_GPU_SPAN Source = {0x100000000ULL, LG110_LAYOUT_PAGE};
        CHECK(!Locked[0] && !Locked[1] && Args->CommandLength == LG110_DRAW_WORDS * 4);
        if (Submission == BgrxDraw)
        {
            Rect.Bgrx8 = 1;
            CHECK(Surfaces[0].Kind == LG110_LAYOUT_BGRX8 && Ib[LG110_TEXTURE_IMAGE_OFFSET / 4 + 3] == 0x9000032e);
        }
        Rect.AlphaSource = (Submission == 11 || Submission == 17) ? LG110_ALPHA_ONE : Submission == 12 ? LG110_ALPHA_ZERO : LG110_ALPHA_TEXTURE;
        if (Submission == 14)
        {
            Rect.Destination = (LG110_TEX_BOX){3, 2, 60, 7};
            Rect.Source = (LG110_TEX_BOX){7, 3, 64, 8};
            Rect.AlphaSource = LG110_ALPHA_ONE;
        }
        if (Submission == 20 || Submission == 21)
        {
            Rect.AlphaSource = LG110_ALPHA_MODULATE;
            Rect.AlphaBits = 0x3ec00000;
            if (Submission == 20)
            {
                const FLOAT Window[] = {35, 9, 4, 1, 1.f / 70, 1.f / 9};
                memcpy(Rect.Window, Window, sizeof(Window));
            }
        }
        if (Submission >= 29 && Submission <= 31)
        {
            Rect.AlphaSource = LG110_ALPHA_WINDOW;
            Rect.AlphaBits = 0x3ec00000;
            if (Submission == 30)
            {
                const FLOAT Local[] = {35, 9, -17.5f, -4.5f, 17.5f, 4.5f, 8, 4.5f};
                memcpy(Rect.Coverage, Local, sizeof(Local));
            }
            if (Submission == 31)
            {
                const FLOAT Owner[] = {70, 9, -30, -5, 30, 5, 8, 5};
                const FLOAT Window[] = {35, 9, 4, 1, 1.f / 70, 1.f / 9};
                memcpy(Rect.Coverage, Owner, sizeof(Owner));
                memcpy(Rect.Window, Window, sizeof(Window));
            }
        }
        else if (Submission == ShadowSquare || Submission == ShadowRounded)
        {
            const FLOAT Screen[] = {3, 2, 69, 8}, Client[] = {-3, -1}, Capture[] = {5, 3}, Half[] = {27.5f, 4.5f};
            const FLOAT Radius = 4;
            Rect.SourceWidth = 72;
            Rect.SourceHeight = 2;
            Rect.SourcePitchBytes = 592;
            Rect.NormalizedSource = 1;
            memcpy(&Rect.Source, Screen, sizeof(Screen));
            Rect.Filter = LG110_TEXTURE_POINT;
            Rect.Blend = LG110_TEXTURE_ALPHA;
            Rect.AlphaSource = LG110_ALPHA_WINDOW;
            Rect.Style.Mode = LG110_WINDOW_SHADOW;
            memcpy(Rect.Style.Shadow.Client, Client, sizeof(Client));
            if (Submission == ShadowRounded)
            {
                memcpy(Rect.Style.Shadow.Capture, Capture, sizeof(Capture));
                memcpy(Rect.Style.Shadow.Half, Half, sizeof(Half));
                memcpy(&Rect.Style.Shadow.Radius, &Radius, sizeof(Radius));
            }
        }
        else if (Submission == InvertPointer)
        {
            Rect.Blend = LG110_TEXTURE_INVERT;
            CHECK(Ib[44] == 0x78622551u);
        }
        else if (Submission >= VisualBrush)
            ExpectedVisual(&Rect);
        else if (Submission >= BackdropAcrylic)
        {
            LG110_WINDOW_STYLE *Style = &Rect.Style;
            const FLOAT Screen[] = {3, 2, 69, 8}, Client[] = {33, 4, 34, 2};
            const FLOAT Brush[] = {0.25f, 0.5f, 0.75f, Submission == BackdropSolid ? 1 : 0.5f};
            const FLOAT Extra[] = {Submission == BackdropMica, Submission == BackdropGlass ? 1.5f : 1,
                                   Submission == BackdropAcrylic ? 0.25f : 0, Submission == BackdropGlass ? 0.75f : 1};
            Rect.NormalizedSource = 1;
            Rect.Blend = LG110_TEXTURE_PREMULTIPLIED;
            Rect.AlphaSource = LG110_ALPHA_WINDOW;
            Rect.AlphaBits = 0x3ec00000;
            Style->Mode = LG110_WINDOW_BACKDROP;
            Style->Backdrop.Radius = 0x40400000;
            Style->Backdrop.Glass = Submission == BackdropGlass;
            memcpy(&Rect.Source, Screen, sizeof(Screen));
            memcpy(Style->Client, Client, sizeof(Client));
            memcpy(Style->Brush, Brush, sizeof(Brush));
            memcpy(Style->Backdrop.Extra, Extra, sizeof(Extra));
            if (Submission == BackdropSolid)
            {
                Rect.SourceWidth = Rect.SourceHeight = 1;
                Rect.SourcePitchBytes = 8;
            }
            else
            {
                const FLOAT Capture[] = {-8, 4, 1.f / 70, 1.f / 9};
                const FLOAT Extent[] = {64.f / 70, 7.f / 9, 63.5f / 70, 6.5f / 9};
                memcpy(Rect.Capture, Capture, sizeof(Capture));
                memcpy(Rect.Extent, Extent, sizeof(Extent));
            }
        }
        else if (Submission >= ProgressiveFirst)
        {
            const FLOAT Uv[] = {1.f / 68, 1.f / 8, 67.f / 68, 7.f / 8};
            const FLOAT Crop[] = {32.f / 70, 5.f / 9, 7.f / 70, 2.f / 9,
                                  7.5f / 70, 2.5f / 9, 38.5f / 70, 6.5f / 9};
            const FLOAT Rows[] = {1, 8, 3, 13};
            Rect.NormalizedSource = 1;
            memcpy(&Rect.Source, Uv, sizeof(Uv));
            memcpy(Rect.Crop, Crop, sizeof(Crop));
            Rect.AlphaSource = LG110_ALPHA_WINDOW;
            if (Submission >= KawaseEmpty)
                ExpectedKawase(&Rect);
            else
            {
                Rect.Blend = LG110_TEXTURE_PREMULTIPLIED;
                Rect.Style.Mode = LG110_WINDOW_PROGRESSIVE;
                memcpy(&Rect.Style.Progressive, Rows, sizeof(Rows));
                Rect.Style.Progressive.Bottom = (Submission - ProgressiveFirst) / 5;
                Rect.Style.Progressive.Layer = (Submission - ProgressiveFirst) % 5;
            }
        }
        else if (Submission >= 40)
        {
            const FLOAT Caption[] = {70, 9, -22, -9, 30, 5, 8, 5};
            Rect.AlphaSource = LG110_ALPHA_WINDOW;
            Rect.AlphaBits = 0x3ec00000;
            Rect.Style.Mode = LG110_WINDOW_PREMULTIPLIED;
            if (Submission == 41)
                memcpy(Rect.Coverage, Caption, sizeof(Caption));
        }
        else if (Submission >= 35)
        {
            LG110_WINDOW_STYLE *Style = &Rect.Style;
            const FLOAT Brush[] = {0.25f, 0.5f, 0.75f, 1};
            const FLOAT Owner[] = {70, 9, -30, -5, 30, 5, 8, 5};
            const FLOAT Local[] = {35, 9, -17.5f, -4.5f, 17.5f, 4.5f, 8, 4.5f};
            const FLOAT Window[] = {35, 9, 4, 1, 1.f / 70, 1.f / 9};
            Rect.AlphaSource = LG110_ALPHA_WINDOW;
            Rect.AlphaBits = 0x3ec00000;
            Style->Keyed = 1;
            Style->Key[1] = 0x3f800000;
            Style->Mode = Submission == 35 ? LG110_WINDOW_OPAQUE : Submission == 36 ? LG110_WINDOW_STRAIGHT :
                          Submission == 37 ? LG110_WINDOW_PREMULTIPLIED : Submission == 38 ? LG110_WINDOW_GLASS : LG110_WINDOW_OPAQUE;
            if (Submission != 35)
            {
                memcpy(Rect.Coverage, Submission == 39 ? Local : Owner, sizeof(Owner));
                memcpy(Rect.Window, Window, sizeof(Window));
            }
            if (Submission == 36 || Submission == 39)
            {
                Style->Frame = 1;
                memcpy(Style->Size, Window, sizeof(Style->Size));
                memcpy(Style->Brush, Brush, sizeof(Brush));
                Style->Interior[2] = 0x41800000;
                Style->Client[1] = 0x40000000;
            }
            if (Submission == 37)
            {
                const FLOAT Crop[] = {0.5f, 0.75f, 0.125f, 0.0625f, 0.1875f, 0.125f, 0.5625f, 0.625f};
                memcpy(Rect.Crop, Crop, sizeof(Crop));
                Style->Srgb = 1;
            }
            if (Submission == 38)
            {
                memcpy(Style->Brush, Brush, 3 * sizeof(FLOAT));
                Style->Tint[0] = 0x3f800000;
                Style->Opacity = 0x3f000000;
            }
        }
        else if (Submission >= 27)
        {
            const FLOAT Crop[] = {0.25f, 0.5f, 0.125f, 0.0625f, 0.1875f, 0.125f, 0.5625f, 0.625f};
            memcpy(Rect.Crop, Crop, sizeof(Crop));
            unsigned Axis = Submission == 33 ? 0 : 1;
            if (Submission >= 33)
                Rect.Kernel.Mirror = LG110_MIRROR_X + Axis;
            Rect.Kernel.Count = Submission == 27 ? 1 : 3;
            Rect.Kernel.Center = 0x3f000000;
            Rect.Kernel.Pairs[0].Step[Axis] = 0x3dc00000;
            Rect.Kernel.Pairs[0].Weight = 0x3e400000;
            Rect.Kernel.Pairs[1].Step[Axis] = 0x3e600000;
            Rect.Kernel.Pairs[1].Weight = 0x3d800000;
        }
        else if (Submission >= 23)
        {
            Rect.AlphaSource = Submission & 1 ? LG110_ALPHA_SRGB : LG110_ALPHA_LITERAL;
            Rect.AlphaBits = 0x3ec00000;
            if (Submission <= 24)
            {
                const FLOAT Crop[] = {0.5f, 0.75f, 0.125f, 0.0625f, 0.1875f, 0.125f, 0.5625f, 0.625f};
                memcpy(Rect.Crop, Crop, sizeof(Crop));
            }
        }
        if (Submission == 22)
        {
            const FLOAT Screen[] = {-5, 6, 61, 12};
            const FLOAT Capture[] = {-8, 4, 1.f / 70, 1.f / 9};
            Rect.AlphaSource = LG110_ALPHA_BACKDROP;
            Rect.NormalizedSource = 1;
            memcpy(&Rect.Source, Screen, sizeof(Screen));
            memcpy(Rect.Capture, Capture, sizeof(Capture));
        }
        if (Submission == 18 || Submission == 22)
        {
            if (Submission == 18)
                Rect.AlphaSource = LG110_ALPHA_LITERAL;
            Rect.AlphaBits = 0x3ec00000;
            Rect.Extent[0] = 0x3e800000;
            Rect.Extent[1] = 0x3f000000;
            Rect.Extent[2] = 0x3e000000;
            Rect.Extent[3] = 0x3ec00000;
        }
        if (Submission == 13)
        {
            Rect.AlphaSource = LG110_ALPHA_LITERAL;
            Rect.AlphaBits = 0x3f000000;
        }
        CHECK(Lg110PackTextureRect(Expected, sizeof(Expected), Storage, Target, Source, &Rect));
        if (Submission == 17)
        {
            FLOAT SourceX[] = {3.f / 69, 1.f};
            memcpy(Expected + 87 * 4, SourceX, sizeof(FLOAT));
            memcpy(Expected + 89 * 4, SourceX + 1, sizeof(FLOAT));
        }
        CHECK(!memcmp(Ib, Expected, sizeof(Expected)));
    }
    else if (Submission >= 42 && Submission <= 44)
    {
        static BYTE Expected[LG110_DRAW_STORAGE];
        const FLOAT Coords[] = {3, 2, 69, 8}, Brush[] = {0.25f, 0.5f, 0.75f, 1};
        FLOAT Radius = Submission == 42 ? 0 : 4;
        FLOAT Shape[] = {1, 1, 8, 4, 35, 9, Radius, Radius};
        FLOAT Inner[] = {34, 8, Radius ? 3 : 0, Radius ? 3 : 0};
        LG110_TEXTURE_RECT R = {0};
        R.Target = (LG110_TILED_LAYOUT){70, 9, 512};
        R.Destination = (LG110_TEX_BOX){3, 2, 69, 8};
        R.NormalizedSource = 1;
        R.Style.Mode = LG110_WINDOW_BORDER;
        R.AlphaSource = LG110_ALPHA_WINDOW;
        R.AlphaBits = 0x3ec00000;
        memcpy(&R.Source, Coords, sizeof(Coords));
        memcpy(R.Style.Brush, Brush, sizeof(Brush));
        if (Submission == 44)
            Shape[5] = Shape[7] = 1;
        else
            memcpy(R.Style.Inner, Inner, sizeof(Inner));
        memcpy(R.Coverage, Shape, sizeof(Shape));
        CHECK(Lg110PackTextureRect(Expected, sizeof(Expected), (LG110_GPU_SPAN){0x100000, sizeof(Ib)},
                                   (LG110_GPU_SPAN){0x200000000ULL, LG110_LAYOUT_PAGE}, (LG110_GPU_SPAN){0}, &R));
        CHECK(!memcmp(Ib, Expected, sizeof(Expected)));
    }
    else if (Submission == 7)
    {
        LG110_TEXTURE_DRAW Expected;
        LG110_GPU_SPAN Storage = {0x100000, sizeof(Ib)}, Target = {0x400000000ULL, LG110_LAYOUT_PAGE};
        LG110_GPU_SPAN Source = {0x100000000ULL, LG110_LAYOUT_PAGE};
        CHECK(!Locked[0] && !Locked[3] && Args->CommandLength == sizeof(Expected.Ib));
        CHECK(Lg110BuildTextureRect(&Expected, Storage, Target, Source, &DualRect));
        CHECK(!memcmp(Ib, Expected.Ib, sizeof(Expected.Ib)));
        CHECK(!memcmp(Ib + LG110_TEXTURE_IMAGE_OFFSET / 4, Expected.Image, sizeof(Expected.Image)));
        CHECK(!memcmp(Ib + LG110_TEXTURE_SAMPLER_OFFSET / 4, Expected.Sampler, sizeof(Expected.Sampler)));
    }
    else if (Submission == 5 || Submission == 6 || Submission == 15 || Submission == 16 || Submission == InvertSolid)
    {
        LG110_DRAW Expected;
        LG110_TILED_LAYOUT Layout = {70, 9, 512};
        LG110_GPU_SPAN Storage = {0x100000, sizeof(Ib)}, Target = {0x200000000ULL, LG110_LAYOUT_PAGE};
        if (Submission == 6)
        {
            Target.GpuVa = 0x300000000ULL;
            CHECK(!Locked[2] && Surfaces[0].Kind == LG110_LAYOUT_BGRA8);
        }
        else
            CHECK(!Locked[1] && Surfaces[1].Kind == LG110_LAYOUT_TILED_BGRA8);
        CHECK(Args->CommandLength == sizeof(Expected.Ib));
        CHECK(Lg110BuildTiledRect(&Expected, Storage, Target, Layout, 0, 0, 70, 9, 0xff2751ad));
        if (Submission >= 15)
        {
            Expected.Ib[44] = Submission == InvertSolid ? 0x78622551u :
                              Submission == 15 ? 0x7cc22631 : 0x7cc22611;
            Expected.Ib[87] = 0x3e000000;
            Expected.Ib[90] = 0x3ec00000;
        }
        CHECK(!memcmp(Ib, Expected.Ib, sizeof(Expected.Ib)));
        CHECK(!memcmp(Ib + LG110_CODE_PAGE / 4, Expected.Vertex, sizeof(Expected.Vertex)));
        CHECK(!memcmp(Ib + LG110_CODE_PAGE / 2, Expected.Pixel, sizeof(Expected.Pixel)));
    }
    else if (Submission >= RgInitial && Submission <= RgRegion)
    {
        UINT Read = Submission >= RgRead, Partial = Submission == RgPatch || Submission == RgRegion;
        UINT Bytes = Partial ? 24 : 40, Rows = Partial ? 2 : 3;
        CHECK(UploadLive == !Read && !Locked[0] && !Locked[1] && Args->CommandLength == (Partial ? 24 : 32) * 4);
        for (UINT Row = 0; Row < Rows; ++Row)
        {
            const UINT *Packet = Ib + Row * 9;
            UINT TextureOffset = Row * 48 + (Partial ? 56 : 0);
            UINT StageOffset = Row * 256 + (Submission == RgRegion ? 16 : 0);
            CHECK(Packet[0] == 0x010801c0 && Packet[1] == 0x10000 + Bytes / 8);
            CHECK(Packet[2] == (Read ? TextureOffset : StageOffset) && Packet[3] == 1 + Read);
            CHECK(Packet[4] == (Read ? StageOffset : TextureOffset) && Packet[5] == 2 - Read);
            CHECK(Packet[6] == Bytes && Packet[7] == Bytes && !Packet[8]);
            memcpy(Staging[Packet[5] - 1] + Packet[4], Staging[Packet[3] - 1] + Packet[2], Bytes);
        }
        for (UINT i = Rows * 9; i < Args->CommandLength / 4; ++i)
            CHECK(Ib[i] == 0x80);
    }
    else if (Submission >= BgrxUpload && Submission <= BgrxRead)
    {
        UINT Read = Submission == BgrxRead;
        CHECK(UploadLive == (Submission == BgrxUpload) && !Locked[0] && !Locked[1] && Args->CommandLength == 32 * 4);
        for (UINT Row = 0; Row < 3; ++Row)
        {
            const UINT *Packet = Ib + Row * 9;
            CHECK(Packet[0] == 0x010801c0 && Packet[1] == 0x10003);
            CHECK(Packet[2] == Row * (Read ? 24 : 256) && Packet[3] == 1 + Read);
            CHECK(Packet[4] == Row * (Read ? 256 : 24) && Packet[5] == 2 - Read);
            CHECK(Packet[6] == 24 && Packet[7] == 24 && !Packet[8]);
            memcpy(Staging[Packet[5] - 1] + Packet[4], Staging[Packet[3] - 1] + Packet[2], 24);
        }
        for (UINT i = 27; i < 32; ++i)
            CHECK(Ib[i] == 0x80);
    }
    else if (Submission == 4)
    {
        UINT Row;
        CHECK(!UploadLive && Args->CommandLength == 32 * 4);
        for (Row = 0; Row < 3; ++Row)
        {
            const uint32_t *Packet = Ib + Row * 9;
            CHECK(Packet[0] == 0x010801c0 && Packet[1] == 0x10003);
            CHECK(Packet[2] == Row * 24 && Packet[3] == 1);
            CHECK(Packet[4] == Row * 256 && Packet[5] == 2);
            CHECK(Packet[6] == 24 && Packet[7] == 24 && !Packet[8]);
        }
        for (Row = 27; Row < 32; ++Row)
            CHECK(Ib[Row] == 0x80);
    }
    else if (Submission == 3)
    {
        UINT Row;
        CHECK(UploadLive && Args->CommandLength == 32 * 4);
        for (Row = 0; Row < 3; ++Row)
        {
            const uint32_t *Packet = Ib + Row * 9;
            CHECK(Packet[0] == 0x010801c0 && Packet[1] == 0x10002);
            CHECK(Packet[2] == Row * 256 && Packet[3] == 1);
            CHECK(Packet[4] == (5 + Row) * 7680 + 24 && Packet[5] == 2);
            CHECK(Packet[6] == 16 && Packet[7] == 16 && !Packet[8]);
        }
        for (Row = 27; Row < 32; ++Row)
            CHECK(Ib[Row] == 0x80);
    }
    else
    {
        CHECK(Args->CommandLength == (Submission == 2 ? 3232 : 24) * 4);
        CHECK(Authorize(Ib, Args->CommandLength, Submission));
        Ib[5] ^= 0x20000;
        CHECK(!Authorize(Ib, Args->CommandLength, Submission));
        Ib[5] ^= 0x20000;
    }
    Step = 3;
    if (Fault == 6)
        return E_OUTOFMEMORY;
    if (Fault == 4)
        return DXGI_ERROR_DEVICE_HUNG;
    return Fault == 5 ? S_FALSE : S_OK;
}

static int
TestTransfers(void)
{
    D3DDDI_DEVICECALLBACKS Callbacks = {0};
    LG110_TRANSFER Transfer = {&Callbacks, (HANDLE)61, {&Device, 1, {0x100000, sizeof(Ib)}}, FALSE, FALSE};
    LG110_RESIDENT_BUFFER Buffer = {&Device, 2, {0x100000000ULL, 8388608}};
    D3D10DDI_MIPINFO Mip = {1920, 1080, 1, 1920, 1080, 1};
    D3D11DDIARG_CREATERESOURCE Desc = {0};
    D3D10_DDI_BOX Box = {16, 21, 0, 656, 380, 1};
    LG110_TEXTURE Src, Dst;
    const UINT Color = 0xff2751ad;
    const HRESULT Errors[] = {S_OK, E_OUTOFMEMORY, E_FAIL, DXGI_ERROR_DEVICE_REMOVED, DXGI_ERROR_DEVICE_HUNG, E_FAIL};

    Desc.pMipInfoList = &Mip;
    Desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
    Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Desc.MiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED;
    CHECK(Lg110BindTexture(&Desc, &Buffer, 7680, &Src) == DXGI_ERROR_UNSUPPORTED);
    Desc.MiscFlags = 0;
    Desc.TextureLayout = D3DWDDM2_0DDI_TL_STANDARD_SWIZZLE_64K_TILE;
    CHECK(Lg110BindTexture(&Desc, &Buffer, 7680, &Src) == DXGI_ERROR_UNSUPPORTED);
    Desc.TextureLayout = D3DWDDM2_0DDI_TL_ROW_MAJOR;
    CHECK(Lg110BindTexture(&Desc, &Buffer, 7676, &Src) == E_INVALIDARG);
    CHECK(Lg110BindTexture(&Desc, &Buffer, 0, &Src) == E_INVALIDARG);
    CHECK(Lg110BindTexture(&Desc, &Buffer, 0xfffffffc, &Src) == E_INVALIDARG);
    Buffer.Span.SizeBytes = 8294399;
    CHECK(Lg110BindTexture(&Desc, &Buffer, 7680, &Src) == E_INVALIDARG);
    Buffer.Span.SizeBytes = 8388608;
    CHECK(Lg110BindTexture(&Desc, &Buffer, 7680, &Src) == S_OK);
    Buffer.Allocation = 3;
    Buffer.Span.GpuVa = 0x200000000ULL;
    CHECK(Lg110BindTexture(&Desc, &Buffer, 7680, &Dst) == S_OK);
    CHECK(Lg110SubmitFill(&Transfer, &Dst, Color) == DXGI_ERROR_UNSUPPORTED);
    Callbacks.pfnLock2Cb = Lock;
    Callbacks.pfnUnlock2Cb = Unlock;
    Callbacks.pfnSubmitCommandCb = Submit;
    CHECK(Lg110SubmitCopy(&Transfer, &Dst, 0, 0, &Dst, NULL) == E_INVALIDARG);
    CHECK(Lg110SubmitCopy(&Transfer, &Dst, MAXDWORD, 0, &Src, &Box) == E_INVALIDARG);
    CHECK(Lg110SubmitCopy(&Transfer, &Dst, 1, 0, &Src, &Box) == DXGI_ERROR_UNSUPPORTED);
    Transfer.Ib.Allocation = 2;
    CHECK(Lg110SubmitCopy(&Transfer, &Dst, 0, 0, &Src, NULL) == E_INVALIDARG);
    Transfer.Ib.Allocation = 1;
    Transfer.Ib.Span.GpuVa++;
    CHECK(Lg110SubmitFill(&Transfer, &Dst, Color) == E_INVALIDARG);
    Transfer.Ib.Span.GpuVa = Dst.Buffer.Span.GpuVa;
    CHECK(Lg110SubmitFill(&Transfer, &Dst, Color) == E_INVALIDARG);
    Transfer.Ib.Span.GpuVa = 0x100000;
    Transfer.Ib.Device = &Callbacks;
    CHECK(Lg110SubmitFill(&Transfer, &Dst, Color) == E_INVALIDARG);
    Transfer.Ib.Device = &Device;
    Src.Buffer.Span.GpuVa |= 1ULL << 49;
    CHECK(Lg110SubmitCopy(&Transfer, &Dst, 0, 0, &Src, NULL) == E_INVALIDARG);
    Src.Buffer.Span.GpuVa = 0x100000000ULL;
    Box.left = -1;
    CHECK(Lg110SubmitCopy(&Transfer, &Dst, 0, 0, &Src, &Box) == E_INVALIDARG);
    Box.left = 16;
    CHECK(!Step);
    for (Fault = 0; Fault < ARRAYSIZE(Errors); ++Fault)
    {
        Step = 0;
        Transfer.Busy = Transfer.UnlockPending = FALSE;
        CHECK(Lg110SubmitFill(&Transfer, &Dst, Color) == Errors[Fault]);
        CHECK(Step == (Fault == 1 ? 1 : Fault == 2 || Fault == 3 ? 2 : 3));
        CHECK(Transfer.Busy == (Fault != 1 && Fault != 2));
    }
    Step = Fault = 0;
    Transfer.Busy = FALSE;
    Submission = 1;
    CHECK(Lg110SubmitCopy(&Transfer, &Dst, 0, 0, &Src, NULL) == S_OK && Step == 3);
    CHECK(Lg110SubmitCopy(&Transfer, &Dst, 0, 0, &Src, NULL) == DXGI_ERROR_WAS_STILL_DRAWING);
    Mip.PhysicalWidth = Mip.TexelWidth = 1024;
    Desc.ByteStride = 7680;
    CHECK(Lg110BindTexture(&Desc, &Src.Buffer, 4096, &Src) == E_INVALIDARG);
    Desc.ByteStride = 4096;
    Buffer = Src.Buffer;
    CHECK(Lg110BindTexture(&Desc, &Buffer, 4096, &Src) == S_OK);
    Step = 0;
    Transfer.Busy = FALSE;
    Submission = 2;
    Transfer.Ib.Span.SizeBytes = 3232 * 4 - 1;
    CHECK(FAILED(Lg110SubmitCopy(&Transfer, &Dst, 82, 95, &Src, &Box)) && Step == 2 && !Transfer.Busy);
    Transfer.Ib.Span.SizeBytes = sizeof(Ib);
    Step = 0;
    CHECK(Lg110SubmitCopy(&Transfer, &Dst, 82, 95, &Src, &Box) == S_OK && Step == 3);
    return 0;
}

static int Cookies[2], Core;
static UINT64 LastSignal, PagingValue;
static char Trace[64];
static UINT EventCount, Errors;
static HRESULT LastError;
static BOOL Async, ContextLive, FenceLive;
static UINT64 FencePage;

static void
Begin(char Failure)
{
    Step = Fault = EventCount = Errors = 0;
    Trace[0] = 0;
    FailAt = Failure;
    LastError = S_OK;
}

static BOOL
Event(char Code)
{
    if (EventCount < sizeof(Trace) - 1)
    {
        Trace[EventCount++] = Code;
        Trace[EventCount] = 0;
    }
    return FailAt == Code;
}

static VOID APIENTRY
SetError(D3D10DDI_HRTCORELAYER Layer, HRESULT Error)
{
    ++Errors;
    LastError = Layer.handle == &Core && FAILED(Error) ? Error : S_FALSE;
}

static HRESULT APIENTRY
CreateQueue(HANDLE Handle, D3DDDICB_CREATEPAGINGQUEUE *Args)
{
    CHECK(Handle == &Device && Args->Priority == D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL && !Args->PhysicalAdapterIndex);
    if (Event('C'))
        return E_OUTOFMEMORY;
    Args->hPagingQueue = 70;
    Args->hSyncObject = FailAt == 'B' ? 0 : 71;
    return S_OK;
}

static HRESULT APIENTRY
DestroyQueue(HANDLE Handle, const D3DDDI_DESTROYPAGINGQUEUE *Args)
{
    CHECK(Handle == &Device && Args->hPagingQueue == 70 && !ContextLive && !FenceLive);
    return Event('X') ? E_FAIL : S_OK;
}


static HRESULT APIENTRY
CreateVirtual(D3D10DDI_HRTCORELAYER Layer, D3DWDDM2_0DDICB_CREATECONTEXTVIRTUAL *Args)
{
    CHECK(Layer.handle == &Core && !ContextLive && !Args->hContext);
    CHECK(Args->NodeOrdinal == CopyNode && Args->EngineAffinity == 1 && Args->ContextTypeFlags == 4);
    CHECK(!Args->Flags.Value && !Args->PrivateDriverDataSize && !Args->pPrivateDriverData);
    if (Event('V'))
        return E_OUTOFMEMORY;
    if (FailAt != 'v')
    {
        Args->hContext = (HANDLE)61;
        ContextLive = TRUE;
    }
    return S_OK;
}

static HRESULT APIENTRY
DestroyVirtual(HANDLE Handle, const D3DDDICB_DESTROYCONTEXT *Args)
{
    CHECK(Handle == &Device && Args->hContext == (HANDLE)61 && ContextLive && !FenceLive);
    if (Event('T') || FailAt == 'r')
        return E_FAIL;
    ContextLive = FALSE;
    return S_OK;
}

static HRESULT APIENTRY
CreateFence(HANDLE Handle, D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *Args)
{
    CHECK(Handle == &Device && ContextLive && !FenceLive && !Args->hSyncObject);
    CHECK(Args->Info.Type == D3DDDI_MONITORED_FENCE && !Args->Info.Flags.Value && !Args->Info.SharedHandle);
    CHECK(!Args->Info.MonitoredFence.InitialFenceValue && Args->Info.MonitoredFence.EngineAffinity == 1);
    CHECK(!Args->Info.MonitoredFence.FenceValueCPUVirtualAddress && !Args->Info.MonitoredFence.FenceValueGPUVirtualAddress);
    if (Event('K') || FailAt == 'r')
        return E_OUTOFMEMORY;
    if (FailAt == 'k')
        return S_OK;
    if (FailAt == 'a')
    {
        Args->hSyncObject = 71;
        return S_OK;
    }
    Args->hSyncObject = 72;
    Args->Info.MonitoredFence.FenceValueCPUVirtualAddress = FailAt == 'c' ? NULL : &FencePage;
    Args->Info.MonitoredFence.FenceValueGPUVirtualAddress = FailAt == 'g' ? 0 : 0x400000;
    FenceLive = TRUE;
    LastSignal = 0;
    return S_OK;
}

static HRESULT APIENTRY
DestroyFence(HANDLE Handle, const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *Args)
{
    CHECK(Handle == &Device && Args->hSyncObject == 72 && ContextLive && FenceLive);
    if (Event('Y'))
        return E_FAIL;
    FenceLive = FALSE;
    return S_OK;
}

static UINT Sizes[6];

static HRESULT APIENTRY
Allocate(HANDLE Handle, D3DDDICB_ALLOCATE *Args)
{
    D3DDDI_ALLOCATIONINFO *Info;
    const LG110_LAYOUT *Layout;
    CHECK(Args && Args->NumAllocations == 1 && Args->pAllocationInfo);
    Info = Args->pAllocationInfo;
    Layout = Info->pPrivateDriverData;
    CHECK(Handle == &Device && (!Args->hResource || Args->hResource == Cookies || Args->hResource == Cookies + 1));
    CHECK(!Args->hKMResource && !Args->PrivateDriverDataSize && !Args->pPrivateDriverData);
    CHECK(!Info->Flags.Value && !Info->pSystemMem && !Info->hAllocation);
    CHECK(Info->PrivateDriverDataSize == sizeof(*Layout) && Lg110ValidLayout(Layout));
    if (!Args->hResource && Layout->Kind == LG110_LAYOUT_TILED_BGRA8)
    {
        CHECK(Layout->Width == 70 && Layout->Height == 9 && Layout->Pitch == 512 && Layout->Bytes == sizeof(Tiles[0]));
        if (Event('K'))
            return E_OUTOFMEMORY;
        Info->hAllocation = Sizes[4] ? 5 : 4;
        CHECK(!Sizes[Info->hAllocation]);
        Sizes[Info->hAllocation] = Layout->Bytes;
        return S_OK;
    }
    if (!Args->hResource && (Layout->Kind == LG110_LAYOUT_BGRA8 || Layout->Kind == LG110_LAYOUT_RG32_FLOAT ||
                             Layout->Kind == LG110_LAYOUT_BGRX8))
    {
        CHECK(!UploadLive && !Locked[0] && Layout->Bytes <= sizeof(Staging[0]));
        if (Submission == BgrxUpload)
            CHECK(Layout->Kind == LG110_LAYOUT_BGRX8 && Layout->Width == 6 && Layout->Height == 3 && Layout->Pitch == 256);
        else if (Layout->Kind == LG110_LAYOUT_RG32_FLOAT)
            CHECK(Layout->Pitch == 256 && ((Layout->Width == 5 && Layout->Height == 3) ||
                                            (Layout->Width == 3 && Layout->Height == 2)));
        else
            CHECK((Layout->Width == 1920 && Layout->Height == 1080 && Layout->Pitch == 7680) ||
                  (Layout->Width == 4 && Layout->Height == 3 && Layout->Pitch == 256));
        if (Event('O'))
            return E_OUTOFMEMORY;
        UploadLive = TRUE;
        Info->hAllocation = 2;
        Sizes[2] = Layout->Bytes;
        return S_OK;
    }
    if (!Args->hResource)
    {
        CHECK(Layout->Kind == LG110_LAYOUT_COPY_IB && !Sizes[1]);
        if (Event('I'))
            return E_OUTOFMEMORY;
        Info->hAllocation = 1;
        Sizes[1] = Layout->Bytes;
        return S_OK;
    }
    Surfaces[Args->hResource == Cookies ? 0 : 1] = *Layout;
    if (Layout->Kind == LG110_LAYOUT_RG32_FLOAT)
    {
        CHECK(Layout->Bytes == LG110_LAYOUT_PAGE);
        CHECK((Layout->Width == 72 && Layout->Height == 2 && Layout->Pitch == 592) ||
              (Layout->Width == 5 && Layout->Height == 3 && (Layout->Pitch == 48 || Layout->Pitch == 256)));
    }
    else if (Layout->Height == 1)
        CHECK(Layout->Kind == LG110_LAYOUT_BGRA8 && Layout->Width == 1 && Layout->Pitch == 8 && Layout->Bytes == LG110_LAYOUT_PAGE);
    else if (Layout->Height == 9)
    {
        CHECK(Layout->Width == 70 && Layout->Bytes == LG110_LAYOUT_PAGE);
        CHECK(Layout->Kind == LG110_LAYOUT_BGRA8 || Layout->Kind == LG110_LAYOUT_TILED_BGRA8 ||
              Layout->Kind == LG110_LAYOUT_BGRX8);
    }
    else if (Layout->Height == 3)
    {
        if (Layout->Kind == LG110_LAYOUT_BGRX8)
            CHECK(Layout->Width == 6 && Layout->Pitch == (Args->hResource == Cookies ? 256 : 24));
        else
        {
            CHECK(Layout->Kind == LG110_LAYOUT_BGRA8);
            CHECK(Layout->Width == 5 || Layout->Width == 6);
            CHECK(Layout->Pitch == (Args->hResource == Cookies ? 24 : 256));
        }
    }
    else
        CHECK(Layout->Kind == LG110_LAYOUT_BGRA8 && Layout->Height == 1080 &&
              Layout->Pitch == (Layout->Width == 1024 ? 4096 : 7680));
    if (Event('A'))
        return E_OUTOFMEMORY;
    Args->hKMResource = Args->hResource == Cookies ? 102 : 103;
    if (FailAt != 'H')
        Info->hAllocation = Args->hKMResource - 100;
    Sizes[Info->hAllocation] = Layout->Bytes;
    return S_OK;
}

static HRESULT APIENTRY
MakeResident(HANDLE Handle, D3DDDI_MAKERESIDENT *Args)
{
    CHECK(Handle == &Device && Args && Args->hPagingQueue == 70 && Args->NumAllocations == 1);
    CHECK(Args->AllocationList && *Args->AllocationList >= 1 && *Args->AllocationList < ARRAYSIZE(Sizes));
    if (*Args->AllocationList == 1 && Event('J'))
        return E_OUTOFMEMORY;
    CHECK(!Args->PriorityList && !Args->Flags.Value);
    if (*Args->AllocationList != 1 && Event('R'))
        return E_OUTOFMEMORY;
    if (FailAt == 'N')
        Args->NumAllocations = 0;
    Args->PagingFenceValue = Async ? ++PagingValue : 0;
    return Async ? E_PENDING : S_OK;
}

static HRESULT APIENTRY
Map(HANDLE Handle, D3DDDI_MAPGPUVIRTUALADDRESS *Args)
{
    CHECK(Handle == &Device && Args->hPagingQueue == 70 && !Args->BaseAddress && !Args->OffsetInPages);
    CHECK(Args->MinimumAddress == 0x100000 && Args->MaximumAddress == 0xfffff00000ULL);
    CHECK(Args->hAllocation >= 1 && Args->hAllocation < ARRAYSIZE(Sizes));
    CHECK(Args->SizeInPages == Sizes[Args->hAllocation] / 4096 && !Args->DriverProtection);
    if (FailAt == 'x' && Args->hAllocation == 2)
    {
        if (Args->Protection.Write)
        {
            Event('X');
            return D3DDDIERR_NOTAVAILABLE;
        }
        CHECK(!Args->Protection.Value);
    }
    else
        CHECK(Args->Protection.Value == (Args->hAllocation != 1));
    if (Args->hAllocation == 1)
    {
        if (Event('G'))
            return E_FAIL;
        Args->VirtualAddress = 0x100000;
        return S_OK;
    }
    if (Event('M') || (Args->hAllocation >= 4 && FailAt == 'k'))
        return DXGI_ERROR_DEVICE_REMOVED;
    Args->VirtualAddress = (UINT64)(Args->hAllocation - 1) << 32;
    if (FailAt == 'V')
        Args->VirtualAddress++;
    if (FailAt == 'j')
        Args->VirtualAddress += 4096;
    Args->PagingFenceValue = Async && FailAt != 'Z' ? ++PagingValue : 0;
    return Async ? E_PENDING : S_OK;
}

static HRESULT APIENTRY
Signal(HANDLE Handle, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU *Args)
{
    CHECK(ContextLive && FenceLive && Handle == &Device && Step == 3 && Args->hContext == (HANDLE)61 && Args->ObjectCount == 1);
    CHECK(*Args->ObjectHandleArray == 72 && *Args->MonitoredFenceValueArray == LastSignal + 1);
    LastSignal = *Args->MonitoredFenceValueArray;
    return Event('S') ? E_FAIL : S_OK;
}

static HRESULT APIENTRY
WaitFence(HANDLE Handle, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *Args)
{
    CHECK(Handle == &Device && Args->ObjectCount == 1 && !Args->hAsyncEvent && !Args->Flags.Value);
    if (*Args->ObjectHandleArray == 71)
    {
        CHECK(Async && *Args->FenceValueArray == PagingValue && EventCount);
        return Event(Trace[EventCount - 1] == 'R' ? 'P' : 'Q') ? E_FAIL : S_OK;
    }
    CHECK(ContextLive && FenceLive && *Args->ObjectHandleArray == 72 && *Args->FenceValueArray == LastSignal && LastSignal);
    return Event('W') ? DXGI_ERROR_DEVICE_REMOVED : S_OK;
}

static HRESULT APIENTRY
FreeRange(HANDLE Handle, const D3DDDICB_FREEGPUVIRTUALADDRESS *Args)
{
    CHECK(Handle == &Device);
    if (Args->BaseAddress == 0x100000)
    {
        CHECK(Args->Size == Sizes[1]);
        return Event('f') ? E_FAIL : S_OK;
    }
    CHECK(FailAt == 'j' ? Args->BaseAddress == 0x200001000ULL :
          (Args->BaseAddress >= 0x100000000ULL && Args->BaseAddress <= 0x400000000ULL && !(UINT)Args->BaseAddress));
    CHECK(Args->Size == Sizes[(Args->BaseAddress >> 32) + 1]);
    CHECK(!Locked[(Args->BaseAddress >> 32) - 1]);
    return Event('F') ? E_FAIL : S_OK;
}

static HRESULT APIENTRY
Evict(HANDLE Handle, D3DDDICB_EVICT *Args)
{
    CHECK(Handle == &Device && Args->NumAllocations == 1 && !Args->Flags.Value);
    if (*Args->AllocationList == 1)
        return Event('e') ? E_FAIL : S_OK;
    CHECK(*Args->AllocationList >= 2 && *Args->AllocationList < ARRAYSIZE(Sizes));
    return Event('E') ? E_FAIL : S_OK;
}

static HRESULT APIENTRY
Deallocate(HANDLE Handle, const D3DDDICB_DEALLOCATE *Args)
{
    if (!Args->hResource)
    {
        CHECK(Handle == &Device && Args->NumAllocations == 1 && Args->HandleList);
        if (*Args->HandleList == 4 || *Args->HandleList == 5)
        {
            CHECK(Sizes[*Args->HandleList] && !Locked[*Args->HandleList - 2]);
            if (Event('q'))
                return E_FAIL;
            Sizes[*Args->HandleList] = 0;
            return S_OK;
        }
        if (*Args->HandleList == 2)
        {
            CHECK(UploadLive && !Locked[0]);
            if (Event('o'))
                return E_FAIL;
            UploadLive = FALSE;
            Sizes[2] = 0;
            return S_OK;
        }
        CHECK(*Args->HandleList == 1 && Sizes[1]);
        if (Event('d'))
            return E_FAIL;
        Sizes[1] = 0;
        return S_OK;
    }
    CHECK(Handle == &Device && !Args->HandleList && !Args->NumAllocations);
    CHECK(Args->hResource == Cookies || Args->hResource == Cookies + 1);
    return Event('D') ? E_FAIL : S_OK;
}

static int
TestShaderViews(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HDEVICE Foreign,
                D3D11DDIARG_CREATERESOURCE Desc)
{
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_BINDINGS *State = &Driver->Bindings;
    LG110_RESOURCE *Src = NULL, *Dst = NULL;
    D3D10DDI_HRESOURCE Source = {&Src}, Output = {&Dst};
    D3D10DDI_HRTRESOURCE SrcRuntime = {Cookies}, DstRuntime = {Cookies + 1};
    D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW View = {0};
    D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW Target = {0};
    D3D10DDI_HRTSHADERRESOURCEVIEW Runtime = {&View};
    D3D10DDI_HRTRENDERTARGETVIEW RtRuntime = {&Target};
    D3D10DDI_HDEPTHSTENCILVIEW Depth = {0};
    LG110_SRV A, B, Bad;
    D3D10DDI_HSHADERRESOURCEVIEW Views[] = {{&A}, {&B}, {&A}}, Invalid[] = {{NULL}, {&Bad}};
    PVOID Storage[2];
    D3D10DDI_HRENDERTARGETVIEW Rtv = {Storage};
    D3D10DDI_MIPINFO Small = {5, 3, 1, 5, 3, 1};
    const UINT Image[] = {0, 0x00a00001, 0x4000c005, 0x90000f2e, 0x0000c001, 0, 0, 0};
    UINT Index;

    View.hDrvResource = Source;
    View.Format = Target.Format = Desc.Format;
    View.ResourceDimension = Target.ResourceDimension = Desc.ResourceDimension;
    View.Tex2D.ArraySize = View.Tex2D.MipLevels = Target.Tex2D.ArraySize = 1;
    Target.hDrvResource = Output;
    CHECK(F->pfnCalcPrivateShaderResourceViewSize(Handle, &View) == sizeof(A));
    Begin(0);
    Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
    F->pfnCreateResource(Handle, &Desc, Source, SrcRuntime);
    F->pfnCreateShaderResourceView(Handle, &View, Invalid[1], Runtime);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !Bad.Owner);
    F->pfnDestroyResource(Handle, Source);
    CHECK(!Driver->LiveResources && !strcmp(Trace, "ARMFED"));
    Begin(0);
    Desc.BindFlags |= D3D10_DDI_BIND_SHADER_RESOURCE;
    F->pfnCreateResource(Handle, &Desc, Output, DstRuntime);
    F->pfnCreateRenderTargetView(Handle, &Target, Rtv, RtRuntime);
    Desc.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    Desc.pMipInfoList = &Small;
    F->pfnCreateResource(Handle, &Desc, Source, SrcRuntime);
    CHECK(!Errors && Src && Dst && Driver->LiveResources == 2 && !strcmp(Trace, "ARMARM"));
    for (Index = 0; Index < 7; ++Index)
    {
        D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW D = View;
        switch (Index)
        {
            case 0: D.Format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
            case 1: D.Tex2D.MostDetailedMip = 1; break;
            case 2: D.Tex2D.MipLevels = 2; break;
            case 3: D.Tex2D.FirstArraySlice = 1; break;
            case 4: D.Tex2D.ArraySize = 2; break;
            case 5: D.Tex2D.PlaneSlice = 1; break;
            default: D.ResourceDimension = D3D10DDIRESOURCE_BUFFER; break;
        }
        Begin(0);
        F->pfnCreateShaderResourceView(Handle, &D, Invalid[1], Runtime);
        CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Bad.Owner && !Bad.Source);
    }
    Begin(0);
    F->pfnCreateShaderResourceView(Foreign, &View, Invalid[1], Runtime);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !Bad.Owner);
    Begin(0);
    F->pfnCreateShaderResourceView(Handle, &View, Views[0], Runtime);
    View.hDrvResource = Output;
    F->pfnCreateShaderResourceView(Handle, &View, Views[1], Runtime);
    CHECK(!Errors && A.Source == Src && B.Source == Dst && !memcmp(A.Image, Image, sizeof(Image)));
    CHECK(B.Image[1] == 0x00a00002 && B.Image[2] == 0x410e0780 && B.Image[4] == 0x00f00001);
    F->pfnResourceReadAfterWriteHazard(Handle, Output);
    F->pfnShaderResourceViewReadAfterWriteHazard(Handle, Views[0], Source);
    CHECK(!Errors && !EventCount);
    F->pfnShaderResourceViewReadAfterWriteHazard(Handle, Views[0], Output);
    F->pfnResourceReadAfterWriteHazard(Foreign, Output);
    CHECK(Errors == 2 && LastError == E_INVALIDARG);
    Begin(0);
    Driver->Transfer.Busy = TRUE;
    F->pfnShaderResourceViewReadAfterWriteHazard(Handle, Views[0], Source);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_WASSTILLDRAWING && !EventCount);
    Driver->Transfer.Busy = FALSE;
    Begin(0);
    F->pfnDestroyResource(Handle, Source);
    F->pfnDestroyResource(Handle, Output);
    CHECK(!Src && !Dst && Driver->LiveResources == 2 && !EventCount);
    F->pfnPsSetShaderResources(Handle, 0, 3, Views);
    F->pfnPsSetShaderResources(Handle, 127, 1, Views + 1);
    CHECK(!Errors && State->Resources[0] == &A && State->Resources[1] == &B && State->Resources[2] == &A);
    F->pfnPsSetShaderResources(Handle, 0, 2, Invalid);
    F->pfnPsSetShaderResources(Handle, 127, 2, Views);
    F->pfnPsSetShaderResources(Handle, 0, MAXDWORD, Views);
    F->pfnPsSetShaderResources(Foreign, 0, 1, Views);
    F->pfnDestroyShaderResourceView(Foreign, Views[0]);
    CHECK(Errors == 5 && LastError == E_INVALIDARG && State->Resources[0] == &A && State->Resources[127] == &B);
    Begin(0);
    F->pfnSetRenderTargets(Handle, &Rtv, 1, 7, Depth, NULL, NULL, 1, 0, 1, 0);
    CHECK(!Errors && State->Output && !State->Resources[1] && !State->Resources[127] && State->Resources[0] == &A);
    F->pfnPsSetShaderResources(Handle, 0, 3, Views);
    CHECK(!Errors && !State->Resources[1] && State->Resources[2] == &A);
    F->pfnSetRenderTargets(Handle, NULL, 0, 8, Depth, NULL, NULL, 0, 1, 0, 1);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && State->Output);
    Begin(0);
    F->pfnSetRenderTargets(Handle, NULL, 0, 8, Depth, NULL, NULL, 0, 0, 0, 0);
    F->pfnPsSetShaderResources(Handle, 1, 1, Views + 1);
    F->pfnPsSetShaderResources(Handle, 0, 1, Invalid);
    CHECK(!Errors && !State->Output && !State->Resources[0] && State->Resources[1] == &B);
    F->pfnDestroyShaderResourceView(Handle, Views[1]);
    CHECK(!State->Resources[1] && !EventCount && Driver->LiveResources == 2);
    F->pfnSetRenderTargets(Handle, &Rtv, 1, 7, Depth, NULL, NULL, 1, 0, 1, 0);
    F->pfnDestroyRenderTargetView(Handle, Rtv);
    CHECK(!Errors && !State->Output && Driver->LiveResources == 1 && !strcmp(Trace, "FED"));
    CHECK(Lg110CloseResources(Driver) == DXGI_ERROR_WAS_STILL_DRAWING);
    Begin('E');
    F->pfnDestroyShaderResourceView(Handle, Views[0]);
    CHECK(Errors == 1 && LastError == E_FAIL && !State->Resources[2] && !A.Owner && !A.Source && !A.Image[1]);
    CHECK(!Driver->LiveResources && Driver->Retired && !strcmp(Trace, "FE"));
    Begin(0);
    CHECK(Lg110DrainResources(Driver) == S_OK && !Driver->Retired && !strcmp(Trace, "ED"));
    F->pfnDestroyShaderResourceView(Handle, Views[0]);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !Step);
    return 0;
}

static const D3D11_1_DDI_BLEND_DESC InvertDesc = {
    .RenderTarget = {{
        .BlendEnable = TRUE, .RenderTargetWriteMask = 15,
        .SrcBlend = D3D10_DDI_BLEND_INV_DEST_COLOR, .DestBlend = D3D10_DDI_BLEND_INV_SRC_COLOR,
        .BlendOp = D3D10_DDI_BLEND_OP_ADD, .SrcBlendAlpha = D3D10_DDI_BLEND_ZERO,
        .DestBlendAlpha = D3D10_DDI_BLEND_ONE, .BlendOpAlpha = D3D10_DDI_BLEND_OP_ADD
    }}
};

static int
RejectBlend(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, const D3D11_1_DDI_BLEND_DESC *Desc)
{
    LG110_BLEND Blend;
    D3D10DDI_HBLENDSTATE Object = {&Blend};
    D3D10DDI_HRTBLENDSTATE Runtime = {&Blend};
    CHECK(!Errors);
    Begin(0);
    memset(&Blend, 0xff, sizeof(Blend));
    F->pfnCreateBlendState(Handle, Desc, Object, Runtime);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Blend.Owner && !Blend.Control);
    CHECK(!((LG110_DEVICE *)Handle.pDrvPrivate)->Bindings.Blend && !EventCount && !Step);
    Begin(0);
    return 0;
}

static int
TestCompositionStates(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HDEVICE Foreign)
{
    LG110_BINDINGS *State = &((LG110_DEVICE *)Handle.pDrvPrivate)->Bindings;
    LG110_SAMPLER Linear, Point, Bad;
    D3D10DDI_HSAMPLER Samplers[] = {{&Linear}, {&Point}}, Invalid[] = {{NULL}, {&Bad}};
    D3D10_DDI_SAMPLER_DESC S = {0};
    D3D10DDI_HRTSAMPLER Runtime = {&S};
    D3D11_1_DDI_BLEND_DESC Desc = {0};
    D3D11_1_DDI_RENDER_TARGET_BLEND_DESC *Rt = Desc.RenderTarget;
    D3D10DDI_HRTBLENDSTATE BlendRuntime = {&Desc};
    LG110_BLEND Blend;
    D3D10DDI_HBLENDSTATE Object = {&Blend}, Empty = {0};
    FLOAT Factors[] = {1, 1, 1, 1};
    const UINT Controls[] = {0x78000000, 0x7cc22631, 0x7cc22611};
    const LG110_GPU_SPAN Storage = {0x100300000ULL, LG110_DRAW_STORAGE};
    const LG110_GPU_SPAN Surface = {0x100200000ULL, LG110_DRAW_TARGET};
    static uint32_t Snapshot[LG110_DRAW_STORAGE / 4];
    LG110_DRAW Draw;
    UINT Index;

    Begin(0);
    S.Filter = D3D10_DDI_FILTER_MIN_MAG_MIP_LINEAR;
    S.AddressU = S.AddressV = S.AddressW = D3D10_DDI_TEXTURE_ADDRESS_CLAMP;
    S.ComparisonFunc = D3D10_DDI_COMPARISON_NEVER;
    S.MinLOD = -FLT_MAX;
    S.MaxLOD = FLT_MAX;
    CHECK(F->pfnCalcPrivateSamplerSize(Handle, &S) == sizeof(Linear));
    F->pfnCreateSampler(Handle, &S, Samplers[0], Runtime);
    S.Filter = D3D10_DDI_FILTER_MIN_MAG_MIP_POINT;
    S.MinLOD = 0;
    F->pfnCreateSampler(Handle, &S, Samplers[1], Runtime);
    F->pfnPsSetSamplers(Handle, 0, 2, Samplers);
    F->pfnPsSetSamplers(Handle, 15, 1, Samplers);
    CHECK(!Errors && State->Samplers[0] == &Linear && State->Samplers[1] == &Point && State->Samplers[15] == &Linear);
    CHECK(Linear.Descriptor[0] == 0x92 && Linear.Descriptor[1] == 0x00f00000 &&
          Linear.Descriptor[2] == 0x20500000 && !Linear.Descriptor[3] && Point.Descriptor[2] == 0x20000000);
    S.AddressV = D3D10_DDI_TEXTURE_ADDRESS_WRAP;
    F->pfnCreateSampler(Handle, &S, Invalid[1], Runtime);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Bad.Owner);
    Begin(0);
    F->pfnPsSetSamplers(Handle, 0, 2, Invalid);
    F->pfnPsSetSamplers(Handle, 15, 2, Samplers);
    F->pfnPsSetSamplers(Foreign, 0, 1, Samplers);
    F->pfnDestroySampler(Foreign, Samplers[1]);
    CHECK(Errors == 4 && LastError == E_INVALIDARG && State->Samplers[0] == &Linear && State->Samplers[1] == &Point);
    Begin(0);
    F->pfnPsSetSamplers(Handle, 1, 1, Invalid);
    CHECK(!State->Samplers[1]);
    F->pfnDestroySampler(Handle, Samplers[0]);
    F->pfnDestroySampler(Handle, Samplers[1]);
    CHECK(!Errors && !State->Samplers[0] && !State->Samplers[15] && !EventCount);

    CHECK(Lg110BuildRect(&Draw, Storage, Surface, 17, 29, 198, 116, 0xff336699));
    memcpy(Snapshot, Draw.Ib, sizeof(Draw.Ib));
    memcpy(Snapshot + LG110_CODE_PAGE / 4, Draw.Vertex, sizeof(Draw.Vertex));
    memcpy(Snapshot + LG110_CODE_PAGE / 2, Draw.Pixel, sizeof(Draw.Pixel));
    CHECK(AuthorizeGfx(Snapshot, sizeof(Draw.Ib)));
    Rt->RenderTargetWriteMask = 15;
    Rt->BlendOp = Rt->BlendOpAlpha = D3D10_DDI_BLEND_OP_ADD;
    Rt->SrcBlendAlpha = D3D10_DDI_BLEND_ONE;
    Rt->DestBlend = Rt->DestBlendAlpha = D3D10_DDI_BLEND_INV_SRC_ALPHA;
    CHECK(F->pfnCalcPrivateBlendStateSize(Handle, &Desc) == sizeof(Blend));
    for (Index = 0; Index < ARRAYSIZE(Controls); ++Index)
    {
        Rt->BlendEnable = Index != 0;
        Rt->SrcBlend = Index == 1 ? D3D10_DDI_BLEND_SRC_ALPHA : D3D10_DDI_BLEND_ONE;
        F->pfnCreateBlendState(Handle, &Desc, Object, BlendRuntime);
        F->pfnSetBlendState(Handle, Object, Factors, MAXDWORD);
        CHECK(!Errors && State->Blend == &Blend && Blend.Control == Controls[Index] && State->SampleMask == MAXDWORD);
        Snapshot[4 + 40] = State->Blend->Control;
        CHECK(AuthorizeGfx(Snapshot, sizeof(Draw.Ib)) == (Index == 0));
        F->pfnSetBlendState(Foreign, Object, Factors, 0);
        CHECK(Errors == 1 && LastError == E_INVALIDARG && State->Blend == &Blend);
        Begin(0);
        F->pfnDestroyBlendState(Handle, Object);
        CHECK(!Errors && !State->Blend && !Blend.Owner);
    }
    CHECK(!((LG110_DEVICE *)Handle.pDrvPrivate)->GraphicsReady && !RejectBlend(F, Handle, &InvertDesc));
    Snapshot[44] = LG110_BLEND_INVERT;
    CHECK(!AuthorizeGfx(Snapshot, sizeof(Draw.Ib)));
    F->pfnSetBlendState(Handle, Empty, Factors, 0);
    CHECK(!Errors && !State->Blend && !State->SampleMask && !EventCount && !Step && !F->pfnDraw);
    F->pfnSetBlendState(Handle, Empty, Factors, MAXDWORD);
    return 0;
}

static int
TestBufferCopies(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle)
{
    static const D3D10_DDI_BOX Invalid[] = {
        {-1, 0, 0, 1, 1, 1}, {0, 0, 0, 33, 1, 1}, {0, 1, 0, 1, 2, 1},
        {0, 0, 1, 1, 1, 2}, {0, 0, 0, 1, 2, 1}, {0, 0, 0, 1, 1, 2}
    };
    static const D3D10_DDI_BOX Empty[] = {
        {5, 0, 0, 5, 1, 1}, {5, 0, 0, 3, 1, 1}, {0, 0, 0, 4, 0, 1}, {0, 0, 0, 4, 1, 0}
    };
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_RESOURCE *A = NULL, *B = NULL;
    D3D10DDI_HRESOURCE Src = {&A}, Dst = {&B};
    D3D10DDI_HRTRESOURCE SrcRt = {Cookies}, DstRt = {Cookies + 1};
    BYTE Data[32], Expected[48];
    D3D10DDI_MIPINFO Shape = {32, 1, 1, 32, 1, 1};
    D3D10_DDIARG_SUBRESOURCE_UP Initial = {Data, 0, 0};
    D3D11DDIARG_CREATERESOURCE Buffer = {0};
    D3D10_DDI_BOX Full = {0, 0, 0, 32, 1, 1}, Part = {3, 0, 0, 16, 1, 1}, Last = {31, 0, 0, 32, 1, 1};
    BYTE *Bytes;

    Begin(0);
    for (UINT i = 0; i < sizeof(Data); ++i)
        Data[i] = (BYTE)(i + 1);
    Buffer.pMipInfoList = &Shape;
    Buffer.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    Buffer.BindFlags = D3D10_DDI_BIND_INDEX_BUFFER;
    Buffer.MipLevels = Buffer.ArraySize = Buffer.SampleDesc.Count = 1;
    Buffer.Usage = D3D10_DDI_USAGE_IMMUTABLE;
    Buffer.pInitialDataUP = &Initial;
    F->pfnCreateResource(Handle, &Buffer, Src, SrcRt);
    Buffer.Usage = D3D10_DDI_USAGE_DEFAULT;
    Buffer.pInitialDataUP = NULL;
    Shape.TexelWidth = Shape.PhysicalWidth = sizeof(Expected);
    F->pfnCreateResource(Handle, &Buffer, Dst, DstRt);
    CHECK(!Errors && A && B && Driver->LiveResources == 2);
    Bytes = (BYTE *)(B + 1);
    memset(Bytes, 0xcc, sizeof(Expected));
    memset(Expected, 0xcc, sizeof(Expected));
    F->pfnResourceCopyRegion(Handle, Dst, 0, 0, 0, 0, Src, 0, &Full, 0);
    memcpy(Expected, Data, sizeof(Data));
    CHECK(!Errors && !memcmp(Bytes, Expected, sizeof(Expected)));
    F->pfnResourceCopyRegion(Handle, Dst, 0, 35, 0, 0, Src, 0, &Part, D3DDDI_COPY_NO_OVERWRITE);
    memcpy(Expected + 35, Data + 3, 13);
    CHECK(!Errors && !memcmp(Bytes, Expected, sizeof(Expected)));
    Lg110ResourceCopyRegion(Handle, Dst, 0, 47, 0, 0, Src, 0, &Last);
    Expected[47] = Data[31];
    CHECK(!Errors && !memcmp(Bytes, Expected, sizeof(Expected)));
    F->pfnResourceCopyRegion(Handle, Dst, 0, 16, 0, 0, Src, 0, NULL, 0);
    memcpy(Expected + 16, Data, sizeof(Data));
    CHECK(!Errors && !memcmp(Bytes, Expected, sizeof(Expected)));
    F->pfnResourceCopyRegion(Handle, Dst, 0, 1, 0, 0, Dst, 0, &Full, 0);
    memmove(Expected + 1, Expected, 32);
    CHECK(!Errors && !memcmp(Bytes, Expected, sizeof(Expected)));
    F->pfnResourceCopyRegion(Handle, Dst, 0, 0, 0, 0, Dst, 0, &Part, 0);
    memmove(Expected, Expected + 3, 13);
    CHECK(!Errors && !memcmp(Bytes, Expected, sizeof(Expected)));
    for (UINT i = 0; i < ARRAYSIZE(Empty); ++i)
        F->pfnResourceCopyRegion(Handle, Dst, 0, 0, 0, 0, Src, 0, &Empty[i], 0);
    CHECK(!Errors && !memcmp(Bytes, Expected, sizeof(Expected)));
    for (UINT i = 0; i < ARRAYSIZE(Invalid); ++i)
    {
        F->pfnResourceCopyRegion(Handle, Dst, 0, 0, 0, 0, Src, 0, &Invalid[i], 0);
        CHECK(Errors == i + 1 && LastError == E_INVALIDARG);
    }
    Begin(0);
    F->pfnResourceCopy(Handle, Dst, Src);
    F->pfnResourceCopy(Handle, Dst, Dst);
    F->pfnResourceCopyRegion(Handle, Src, 0, 0, 0, 0, Dst, 0, &Part, 0);
    F->pfnResourceCopyRegion(Handle, Dst, 0, 36, 0, 0, Src, 0, &Part, 0);
    F->pfnResourceCopyRegion(Handle, Dst, 0, MAXDWORD, 0, 0, Src, 0, &Last, 0);
    F->pfnResourceCopyRegion(Handle, Dst, 0, 0, 1, 0, Src, 0, &Part, 0);
    F->pfnResourceCopyRegion(Handle, Dst, 0, 0, 0, 1, Src, 0, &Part, 0);
    F->pfnResourceCopyRegion(Handle, Dst, 0, 0, 0, 0, Src, 1, &Part, 0);
    F->pfnResourceCopyRegion(Handle, Dst, 1, 0, 0, 0, Src, 0, &Part, 0);
    CHECK(Errors == 9 && LastError == E_INVALIDARG && !Step && !EventCount);
    CHECK(!memcmp(Bytes, Expected, sizeof(Expected)) && !memcmp(A + 1, Data, sizeof(Data)));
    Begin(0);
    F->pfnDestroyResource(Handle, Src);
    F->pfnDestroyResource(Handle, Dst);
    CHECK(!Errors && !A && !B && !Driver->LiveResources && !Step && !EventCount);
    return 0;
}

static int
TestCopies(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D11DDIARG_CREATERESOURCE Desc)
{
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_RESOURCE *SrcSlot = NULL, *DstSlot = NULL;
    D3D10DDI_HRESOURCE Src = {&SrcSlot}, Dst = {&DstSlot};
    D3D10DDI_HRTRESOURCE SrcRuntime = {Cookies}, DstRuntime = {Cookies + 1};
    D3D10DDI_MIPINFO Mip = {5, 3, 1, 5, 3, 1};
    D3D10_DDI_BOX Odd = {1, 1, 0, 4, 3, 1}, Scroll = {0, 0, 0, 4, 2, 1};
    D3D10_DDI_BOX Back = {1, 1, 0, 5, 3, 1}, Bad = {1, 1, 0, 6, 3, 1};
    D3D10DDI_MAPPED_SUBRESOURCE Data = {0};
    PFND3D11_1DDI_RESOURCECOPYREGION Region = F->pfnResourceCopyRegion;
    BYTE Original[72], Expected[768];
    UINT I;

    Desc.pMipInfoList = &Mip;
    Begin(0);
    F->pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    Desc.Usage = D3D10_DDI_USAGE_STAGING;
    Desc.MapFlags = LG110_CPU_ACCESS_READ;
    F->pfnCreateResource(Handle, &Desc, Dst, DstRuntime);
    CHECK(!Errors && SrcSlot && DstSlot && Driver->LiveResources == 2);
    for (I = 0; I < sizeof(Original); ++I)
        Original[I] = (BYTE)(I + 1);
    memcpy(Staging[0], Original, sizeof(Original));
    memset(Staging[1], 0xcc, sizeof(Expected));
    memset(Expected, 0xcc, sizeof(Expected));
    for (I = 0; I < 3; ++I)
        memcpy(Expected + I * 256, Original + I * 24, 20);
    Begin(0);
    F->pfnResourceCopy(Handle, Dst, Src);
    CHECK(!Errors && !Step && !strcmp(Trace, "LLUU") && !memcmp(Staging[1], Expected, sizeof(Expected)));
    Begin(0);
    for (I = 0; I < 3; ++I)
        memset(Staging[0] + I * 24, 0, 20);
    F->pfnResourceCopy(Handle, Src, Dst);
    CHECK(!Errors && !Step && !strcmp(Trace, "LLUU") && !memcmp(Staging[0], Original, sizeof(Original)));
    Begin(0);
    Region(Handle, Dst, 0, 0, 0, 0, Src, 0, &Odd, 1);
    for (I = 0; I < 2; ++I)
        memcpy(Expected + I * 256, Original + (I + 1) * 24 + 4, 12);
    CHECK(!Errors && !Step && !strcmp(Trace, "LLUU") && !memcmp(Staging[1], Expected, sizeof(Expected)));
    Begin(0);
    Region(Handle, Dst, 0, 1, 1, 0, Src, 0, &Scroll, 2);
    for (I = 0; I < 2; ++I)
        memcpy(Expected + (I + 1) * 256 + 4, Original + I * 24, 16);
    CHECK(!Errors && !Step && !strcmp(Trace, "LLUU") && !memcmp(Staging[1], Expected, sizeof(Expected)));
    Begin(0);
    Region(Handle, Dst, 0, 0, 0, 0, Src, 0, &Bad, 0);
    Region(Handle, Dst, 0, 3, 0, 0, Src, 0, &Odd, 0);
    Region(Handle, Dst, 0, 0, MAXDWORD, 0, Src, 0, &Odd, 0);
    Region(Handle, Dst, 0, 0, 0, 0, Src, 0, &Odd, 3);
    Region(Handle, Dst, 0, 0, 0, 0, Src, 0, &Odd, 8);
    CHECK(Errors == 5 && !EventCount && !Step && !memcmp(Staging[1], Expected, sizeof(Expected)));

    Begin(0);
    Region(Handle, Src, 0, 1, 1, 0, Src, 0, &Scroll, 0);
    memcpy(Expected, Original, sizeof(Original));
    memcpy(Expected + 28, Original, 16);
    memcpy(Expected + 52, Original + 24, 16);
    CHECK(!Errors && !Step && !strcmp(Trace, "LU") && !memcmp(Staging[0], Expected, sizeof(Original)));
    Begin(0);
    Region(Handle, Src, 0, 0, 0, 0, Src, 0, &Back, 4);
    CHECK(!Errors && !Step && !strcmp(Trace, "LU") && !memcmp(Staging[0], Original, 16));
    CHECK(!memcmp(Staging[0] + 24, Original + 24, 16));
    Begin(0);
    Region(Handle, Src, 0, 0, 0, 0, Src, 0, NULL, 0);
    CHECK(!Errors && !Step && !EventCount);
    memcpy(Staging[0], Original, sizeof(Original));
    Region(Handle, Src, 0, 1, 0, 0, Src, 0, &Scroll, 0);
    for (I = 0; I < 2; ++I)
        CHECK(!memcmp(Staging[0] + I * 24 + 4, Original + I * 24, 16));
    CHECK(!Errors && !Step && !strcmp(Trace, "LU"));

    Begin('L');
    F->pfnResourceCopy(Handle, Dst, Src);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !strcmp(Trace, "L"));
    Begin(0);
    F->pfnResourceCopy(Handle, Src, Dst);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !EventCount);
    Begin(0);
    Region(Handle, Dst, 0, 0, 0, 0, Src, 0, &Odd, 0);
    CHECK(!Errors && !strcmp(Trace, "LLUU"));
    F->pfnStagingResourceMap(Handle, Dst, 0, D3D10_DDI_MAP_READ, 0, &Data);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !Data.pData && !Locked[1]);
    Begin(0);
    Region(Handle, Dst, 0, 0, 0, 0, Src, 0, NULL, 0);
    F->pfnStagingResourceMap(Handle, Dst, 0, D3D10_DDI_MAP_READ, 0, &Data);
    CHECK(!Errors && Data.pData == Staging[1] && Data.RowPitch == 256 && Data.DepthPitch == 768);
    for (I = 0; I < 3; ++I)
        CHECK(!memcmp((const BYTE *)Data.pData + I * Data.RowPitch, Staging[0] + I * 24, 20));
    F->pfnStagingResourceUnmap(Handle, Dst, 0);
    CHECK(!Errors && !strcmp(Trace, "LLUULU"));
    Begin('w');
    F->pfnResourceCopy(Handle, Dst, Src);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !strcmp(Trace, "LLU") && !Locked[0] && !Locked[1]);
    Begin('U');
    F->pfnResourceCopy(Handle, Dst, Src);
    CHECK(Errors == 1 && LastError == D3DDDIERR_DEVICEREMOVED && !strcmp(Trace, "LLUU"));
    CHECK(Locked[0] && Locked[1] && Driver->PendingUnlock);
    F->pfnResourceCopy(Handle, Dst, Src);
    CHECK(Errors == 2 && !Step && !strcmp(Trace, "LLUU"));
    F->pfnDestroyResource(Handle, Src);
    F->pfnDestroyResource(Handle, Dst);
    CHECK(!SrcSlot && !DstSlot && Driver->Retired && !Driver->LiveResources && !strchr(Trace, 'F'));
    Begin(0);
    CHECK(F->pfnFlush(Handle, 0, 0) && !strcmp(Trace, "UUFEDFED") && !Driver->PendingUnlock && !Driver->Retired);

    Mip.TexelWidth = Mip.PhysicalWidth = 6;
    Begin(0);
    F->pfnCreateResource(Handle, &Desc, Dst, DstRuntime);
    Desc.Usage = D3D10_DDI_USAGE_DEFAULT;
    Desc.MapFlags = 0;
    F->pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    CHECK(!Errors && SrcSlot && DstSlot);
    Submission = 4;
    Begin(0);
    F->pfnResourceCopy(Handle, Dst, Src);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    Begin(0);
    Fault = 1;
    memset(Staging[1], 0xfd, sizeof(Expected));
    F->pfnResourceCopy(Handle, Dst, Src);
    CHECK(!Errors && Step == 1 && !strcmp(Trace, "LLUU") && !Driver->Transfer.Busy);
    for (I = 0; I < 3; ++I)
        CHECK(!memcmp(Staging[1] + I * 256, Staging[0] + I * 24, 24) && Staging[1][I * 256 + 24] == 0xfd);
    Begin(0);
    Driver->Transfer.Ib.Span.SizeBytes = 64;
    Region(Handle, Dst, 0, 0, 0, 0, Src, 0, NULL, 5);
    Driver->Transfer.Ib.Span.SizeBytes = sizeof(Ib);
    CHECK(!Errors && Step == 2 && !strcmp(Trace, "LLUU"));
    Begin(0);
    Fault = 6;
    Region(Handle, Dst, 0, 0, 0, 0, Src, 0, NULL, 6);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && Step == 3 && !EventCount && Driver->Transfer.Busy);
    CHECK(Driver->TransferError == E_OUTOFMEMORY && !Driver->Signaled);
    Region(Handle, Dst, 0, 0, 0, 0, Src, 0, &Odd, 0);
    CHECK(Errors == 2 && LastError == E_OUTOFMEMORY && !EventCount);
    Fault = 0;
    CHECK(!F->pfnFlush(Handle, 0, 0) && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Begin(0);
    F->pfnDestroyResource(Handle, Dst);
    F->pfnDestroyResource(Handle, Src);
    CHECK(!Errors && !Driver->LiveResources && !strcmp(Trace, "FEDFED"));
    return 0;
}

static int
TestUpload(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HDEVICE Foreign,
           D3D11DDIARG_CREATERESOURCE Desc)
{
    static const struct { char Fault; HRESULT Status; const char *Trace; } Failures[] = {
        {'O', E_OUTOFMEMORY, "O"}, {'R', E_OUTOFMEMORY, "ORo"},
        {'M', D3DDDIERR_DEVICEREMOVED, "ORMEo"}, {'L', E_OUTOFMEMORY, "ORMLFEo"},
        {'n', E_FAIL, "ORMLUFEo"}
    };
    static const D3D10_DDI_BOX Invalid[] = {
        {-1, 0, 0, 1, 1, 1}, {0, -1, 0, 1, 1, 1}, {0, 0, 1, 2, 1, 2},
        {0, 0, 0, 1921, 1, 1}, {0, 0, 0, 2, 1081, 1}, {6, 5, 0, 6, 8, 1}, {6, 8, 0, 10, 5, 1}
    };
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_RESOURCE *Slot = NULL;
    D3D10DDI_HRESOURCE Dst = {&Slot};
    D3D10DDI_HRTRESOURCE Runtime = {Cookies + 1};
    D3D10_DDIARG_SUBRESOURCE_UP Initial = {Staging[1], 7696, 0};
    D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW View = {0};
    LG110_SRV Sampled;
    D3D10DDI_HSHADERRESOURCEVIEW Srv = {&Sampled};
    D3D10DDI_HRTSHADERRESOURCEVIEW ViewRuntime = {&View};
    PFND3D11_1DDI_RESOURCEUPDATESUBRESOURCEUP Update = F->pfnResourceUpdateSubresourceUP;
    D3D10_DDI_BOX Box = {6, 5, 0, 10, 8, 1}, Pixel = {7, 5, 0, 8, 6, 1};
    BYTE Source[2 * 21 + 16];
    UINT Index;

    CHECK(Update && F->pfnDefaultConstantBufferUpdateSubresourceUP);
    for (Index = 0; Index < sizeof(Source); ++Index)
        Source[Index] = (BYTE)(Index + 1);
    for (Index = 0; Index < 1080; ++Index)
        memset(Staging[1] + Index * 7696, Index % 251, 7680);
    Desc.pInitialDataUP = &Initial;
    Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
    Begin(0);
    Initial.SysMemPitch = 7679;
    F->pfnCreateResource(Handle, &Desc, Dst, Runtime);
    CHECK(!Slot && !Driver->LiveResources && Errors == 1 && LastError == E_INVALIDARG && !EventCount);
    Initial.SysMemPitch = 7696;
    Begin('O');
    F->pfnCreateResource(Handle, &Desc, Dst, Runtime);
    CHECK(!Slot && !Driver->LiveResources && Errors == 1 && LastError == E_OUTOFMEMORY && !strcmp(Trace, "ARMOFED"));
    Begin(0);
    Submission = 1;
    F->pfnCreateResource(Handle, &Desc, Dst, Runtime);
    CHECK(Slot && Driver->LiveResources == 1 && !Errors && !UploadLive && Step == 3 && !strcmp(Trace, "ARMORMLUSWFEo"));
    for (Index = 0; Index < 1080; ++Index)
        CHECK(!memcmp(Staging[0] + Index * 7680, Staging[1] + Index * 7696, 7680));
    Begin(0);
    Staging[1][1079 * 7696 + 7679] ^= 0xff;
    Update(Handle, Dst, 0, NULL, Staging[1], 7696, 0, 0);
    CHECK(!Errors && Step == 3 && !UploadLive && !strcmp(Trace, "ORMLUSWFEo"));
    CHECK(Staging[0][8294399] == Staging[1][1079 * 7696 + 7679]);
    View.hDrvResource = Dst;
    View.Format = Desc.Format;
    View.ResourceDimension = Desc.ResourceDimension;
    View.Tex2D.ArraySize = View.Tex2D.MipLevels = 1;
    F->pfnCreateShaderResourceView(Handle, &View, Srv, ViewRuntime);
    F->pfnShaderResourceViewReadAfterWriteHazard(Handle, Srv, Dst);
    F->pfnPsSetShaderResources(Handle, 0, 1, &Srv);
    CHECK(!Errors && Driver->Bindings.Resources[0] == &Sampled && Sampled.Source == Slot && !strcmp(Trace, "ORMLUSWFEo"));
    F->pfnDestroyShaderResourceView(Handle, Srv);
    CHECK(!Errors && !Driver->Bindings.Resources[0] && Driver->LiveResources == 1);

    Begin(0);
    Update(Foreign, Dst, 0, &Box, Source, 21, 0, 0);
    Update(Handle, Dst, 1, &Box, Source, 21, 0, 0);
    Update(Handle, Dst, 0, &Box, NULL, 21, 0, 0);
    Update(Handle, Dst, 0, &Box, Source, 15, 0, 0);
    Update(Handle, Dst, 0, &Box, Source, 0, 0, 0);
    Update(Handle, Dst, 0, &Box, (const void *)(UINT_PTR)-8, 21, 0, 0);
    for (Index = 0; Index < ARRAYSIZE(Invalid); ++Index)
        Update(Handle, Dst, 0, &Invalid[Index], Source, 21, 0, 0);
    CHECK(Errors == 6 + ARRAYSIZE(Invalid) && LastError == E_INVALIDARG && !EventCount);
    Update(Handle, Dst, 0, &Box, Source, 21, 0, 1);
    CHECK(LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step && !EventCount);
    Driver->Transfer.Busy = TRUE;
    Update(Handle, Dst, 0, &Box, Source, 21, 0, 0);
    CHECK(LastError == DXGI_DDI_ERR_WASSTILLDRAWING && !EventCount);
    Driver->Transfer.Busy = FALSE;
    Submission = 3;
    Begin(0);
    Async = TRUE;
    memset(Staging[0], 0xcc, 768);
    Update(Handle, Dst, 0, &Box, Source, 21, 1, 0);
    Async = FALSE;
    CHECK(!Errors && Step == 3 && !UploadLive && !strcmp(Trace, "ORPMQLUSWFEo"));
    for (Index = 0; Index < 3; ++Index)
        CHECK(!memcmp(Staging[0] + Index * 256, Source + Index * 21, 16) && Staging[0][Index * 256 + 16] == 0xcc);
    Begin(0);
    memset(Staging[1] + 5 * 7680 + 24, 0xcd, 12);
    Update(Handle, Dst, 0, &Pixel, Source, 0, 0, 0);
    CHECK(!Errors && !Step && !strcmp(Trace, "LU") && !memcmp(Staging[1] + 5 * 7680 + 28, Source, 4));
    CHECK(Staging[1][5 * 7680 + 27] == 0xcd && Staging[1][5 * 7680 + 32] == 0xcd);
    Begin('U');
    Update(Handle, Dst, 0, &Pixel, Source, 0, 0, 0);
    CHECK(Errors == 1 && Locked[1] && Driver->PendingUnlock && !strcmp(Trace, "LU"));
    Update(Handle, Dst, 0, &Box, Source, 21, 0, 0);
    CHECK(Errors == 2 && LastError == E_INVALIDARG && !strcmp(Trace, "LU"));
    Begin(0);
    CHECK(F->pfnFlush(Handle, 0, 0) && !Locked[1] && !strcmp(Trace, "U"));
    for (Index = 0; Index < ARRAYSIZE(Failures); ++Index)
    {
        Begin(Failures[Index].Fault);
        Update(Handle, Dst, 0, &Box, Source, 21, 0, 0);
        CHECK(Errors == 1 && LastError == Failures[Index].Status && !strcmp(Trace, Failures[Index].Trace));
        CHECK(!Step && !UploadLive && !Driver->Retired && Slot && Driver->LiveResources == 1);
    }
    Begin('U');
    Update(Handle, Dst, 0, &Box, Source, 21, 0, 0);
    CHECK(Errors == 1 && LastError == D3DDDIERR_DEVICEREMOVED && !Step && Locked[0] && UploadLive && Driver->Retired);
    Begin(0);
    CHECK(F->pfnFlush(Handle, 0, 0) && !strcmp(Trace, "UFEo") && !UploadLive && !Driver->PendingUnlock);
    Begin(0);
    Fault = 1;
    Update(Handle, Dst, 0, &Box, Source, 21, 0, 0);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && Step == 1 && !UploadLive && !strcmp(Trace, "ORMLUFEo"));
    Begin('o');
    Update(Handle, Dst, 0, &Box, Source, 21, 0, 0);
    CHECK(Errors == 1 && LastError == E_FAIL && UploadLive && Driver->Retired && !strcmp(Trace, "ORMLUSWFEo"));
    Begin(0);
    CHECK(F->pfnFlush(Handle, 0, 0) && !UploadLive && !strcmp(Trace, "o"));
    F->pfnDestroyResource(Handle, Dst);
    CHECK(!Slot && !Driver->LiveResources && !Errors);

    Desc.Usage = D3D10_DDI_USAGE_STAGING;
    Desc.BindFlags = 0;
    Desc.MapFlags = LG110_CPU_ACCESS_READ;
    Initial.pSysMem = Staging[0];
    Begin(0);
    F->pfnCreateResource(Handle, &Desc, Dst, Runtime);
    CHECK(Slot && !Errors && !Step && !strcmp(Trace, "ARMLU"));
    CHECK(!memcmp(Staging[1] + 7680, Staging[0] + 7696, 7680));
    Update(Handle, Dst, 0, &Box, Source, 21, 0, 0);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !strcmp(Trace, "ARMLU"));
    F->pfnDestroyResource(Handle, Dst);
    CHECK(!Slot && !Driver->LiveResources);

    Desc.Usage = D3D10_DDI_USAGE_DEFAULT;
    Desc.MapFlags = 0;
    Initial.pSysMem = Staging[1];
    Submission = 1;
    Begin('W');
    F->pfnCreateResource(Handle, &Desc, Dst, Runtime);
    CHECK(!Slot && !Driver->LiveResources && Driver->Retired && UploadLive && Driver->Signaled && Step == 3);
    CHECK(Errors == 1 && LastError == D3DDDIERR_DEVICEREMOVED && !strchr(Trace, 'F'));
    Begin('W');
    F->pfnDestroyDevice(Handle);
    CHECK(Errors == 1 && Driver->Commands && UploadLive && Driver->Retired && !strcmp(Trace, "W"));
    Begin(0);
    F->pfnDestroyDevice(Handle);
    CHECK(!Errors && !Driver->Commands && !UploadLive && !Driver->Retired && !strcmp(Trace, "WFEDFEofedYTX"));
    return 0;
}

static int
TestStaging(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HDEVICE Foreign,
            D3D11DDIARG_CREATERESOURCE Desc)
{
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_RESOURCE *SrcSlot = NULL, *DstSlot = NULL;
    D3D10DDI_HRESOURCE Src = {&SrcSlot}, Dst = {&DstSlot};
    D3D10DDI_HRTRESOURCE SrcRuntime = {Cookies}, DstRuntime = {Cookies + 1};
    D3D10DDI_MIPINFO Mip = *Desc.pMipInfoList;
    D3D10DDI_MAPPED_SUBRESOURCE Data = {Ib, 1, 2};
    PFND3D10DDI_RESOURCEMAP MapCpu = F->pfnStagingResourceMap;
    PFND3D10DDI_RESOURCEUNMAP Unmap = F->pfnStagingResourceUnmap;
    const UINT NoWait = D3D10_DDI_MAP_FLAG_DONOTWAIT;

    CHECK(MapCpu && Unmap && F->pfnFlush && !F->pfnDynamicResourceMapDiscard);
    Begin(0);
    CHECK(F->pfnFlush(Handle, 0, 0) && F->pfnFlush(Handle, 4, D3D11_1DDI_FLUSH_UNLESS_NO_COMMANDS));
    CHECK(!Errors && !Step && !EventCount);
    CHECK(!F->pfnFlush(Handle, 1, 0) && !F->pfnFlush(Handle, 0, 4));
    CHECK(Errors == 2 && !EventCount);
    Desc.pMipInfoList = &Mip;
    Desc.MapFlags = 1;
    Begin(0);
    F->pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    Desc.Usage = D3D10_DDI_USAGE_STAGING;
    Desc.MapFlags = 0;
    F->pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    Desc.MapFlags = 4;
    F->pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    CHECK(!SrcSlot && Errors == 3 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !EventCount);

    Begin(0);
    Desc.MapFlags = 1;
    F->pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    Desc.Usage = D3D10_DDI_USAGE_DEFAULT;
    Desc.MapFlags = 0;
    F->pfnCreateResource(Handle, &Desc, Dst, DstRuntime);
    CHECK(!Errors && SrcSlot && DstSlot && !strcmp(Trace, "ARMARM"));
    Begin(0);
    MapCpu(Handle, Dst, 0, D3D10_DDI_MAP_READ, 0, &Data);
    CHECK(!Data.pData && !Data.RowPitch && !Data.DepthPitch);
    MapCpu(Foreign, Src, 0, D3D10_DDI_MAP_WRITE, 0, &Data);
    MapCpu(Handle, Src, 1, D3D10_DDI_MAP_WRITE, 0, &Data);
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_WRITE, 1, &Data);
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_WRITE, 0, NULL);
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_READ, 0, &Data);
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_READWRITE, 0, &Data);
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &Data);
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_WRITE_NOOVERWRITE, 0, &Data);
    Unmap(Handle, Src, 0);
    CHECK(Errors == 10 && LastError == E_INVALIDARG && !EventCount && !Data.pData);
    Begin(0);
    Driver->Transfer.Busy = TRUE;
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_WRITE, NoWait, &Data);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_WASSTILLDRAWING && !Data.pData);
    CHECK(!F->pfnFlush(Handle, 0, 0) && Driver->Transfer.Busy && !EventCount);
    Driver->Transfer.Busy = FALSE;

    Begin('L');
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_WRITE, 0, &Data);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !Data.pData && !strcmp(Trace, "L"));
    Begin('l');
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_WRITE, 0, &Data);
    CHECK(Errors == 1 && LastError == E_FAIL && !Data.pData && !strcmp(Trace, "L"));
    Begin('n');
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_WRITE, 0, &Data);
    CHECK(Errors == 1 && LastError == E_FAIL && !Locked[0] && !strcmp(Trace, "LU"));
    Begin('m');
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_WRITE, 0, &Data);
    CHECK(Errors == 1 && LastError == E_FAIL && !Data.pData && !Locked[0] && !strcmp(Trace, "LU"));
    Begin('u');
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_WRITE, 0, &Data);
    CHECK(Errors == 1 && LastError == D3DDDIERR_DEVICEREMOVED && Locked[0] && !strcmp(Trace, "LU"));
    CHECK(!Data.pData && !Data.RowPitch && !Data.DepthPitch);
    Begin(0);
    CHECK(F->pfnFlush(Handle, 0, 0) && !Locked[0] && !strcmp(Trace, "U"));
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_WRITE, NoWait, &Data);
    CHECK(!Errors && Data.pData == Staging[0] && Data.RowPitch == 7680 && Data.DepthPitch == 8294400);
    ((BYTE *)Data.pData)[Data.DepthPitch - 1] = 0xaf;
    CHECK(Staging[0][8294399] == 0xaf && Locked[0]);
    CHECK(F->pfnFlush(Handle, 0, D3DWDDM1_3DDI_TRIM_MEMORY) && !strcmp(Trace, "UL"));
    Begin(0);
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_WRITE, 0, &Data);
    Unmap(Handle, Src, 1);
    F->pfnResourceCopy(Handle, Dst, Src);
    F->pfnResourceCopyRegion(Handle, Src, 0, 0, 0, 0, Dst, 0, NULL, 0);
    CHECK(Errors == 4 && !Data.pData && !Data.RowPitch && !Data.DepthPitch && !EventCount && !Step);
    Begin('U');
    Unmap(Handle, Src, 0);
    CHECK(Errors == 1 && LastError == D3DDDIERR_DEVICEREMOVED && Locked[0]);
    F->pfnResourceCopy(Handle, Dst, Src);
    CHECK(Errors == 2 && !Step && !F->pfnFlush(Handle, 4, 0) && !strcmp(Trace, "UU"));
    Begin(0);
    Unmap(Handle, Src, 0);
    CHECK(!Errors && !Locked[0] && !strcmp(Trace, "U"));
    Submission = 1;
    F->pfnResourceCopy(Handle, Dst, Src);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "USW"));
    F->pfnDestroyResource(Handle, Src);
    F->pfnDestroyResource(Handle, Dst);
    CHECK(!Errors && !strcmp(Trace, "USWFEDFED"));

    Begin(0);
    F->pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    Desc.Usage = D3D10_DDI_USAGE_STAGING;
    Desc.MapFlags = 2;
    F->pfnCreateResource(Handle, &Desc, Dst, DstRuntime);
    F->pfnResourceCopy(Handle, Dst, Src);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "ARMARMSW"));
    MapCpu(Handle, Dst, 0, D3D10_DDI_MAP_READ, 0, &Data);
    CHECK(!Errors && Data.pData == Staging[1] && Data.RowPitch == 7680 && Data.DepthPitch == 8294400);
    Unmap(Handle, Dst, 0);
    CHECK(!Errors && !Locked[1] && !strcmp(Trace, "ARMARMSWLU"));
    Driver->Transfer.Busy = Driver->Signaled = TRUE;
    Begin(0);
    MapCpu(Handle, Dst, 0, D3D10_DDI_MAP_READ, NoWait, &Data);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_WASSTILLDRAWING && !Data.pData && !EventCount);
    CHECK(Driver->Transfer.Busy && Driver->Signaled);
    Begin(0);
    MapCpu(Handle, Dst, 0, D3D10_DDI_MAP_WRITE, 0, &Data);
    MapCpu(Handle, Dst, 0, D3D10_DDI_MAP_READWRITE, 0, &Data);
    CHECK(Errors == 2 && !Data.pData && !EventCount);
    Begin(0);
    MapCpu(Handle, Dst, 0, D3D10_DDI_MAP_READ, 0, &Data);
    CHECK(Data.pData == Staging[1] && Locked[1] && !Driver->Signaled && !Driver->Transfer.Busy);
    Unmap(Handle, Dst, 0);
    F->pfnDestroyResource(Handle, Dst);
    F->pfnDestroyResource(Handle, Src);
    CHECK(!Errors && !strcmp(Trace, "WLUFEDFED"));

    Begin(0);
    Desc.MapFlags = 3;
    Mip.TexelWidth = Mip.PhysicalWidth = 1919;
    F->pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_READWRITE, 0, &Data);
    CHECK(!Errors && Data.pData == Staging[0] && Data.RowPitch == 7680 && Data.DepthPitch == 8294400);
    Begin('U');
    F->pfnDestroyResource(Handle, Src);
    CHECK(!SrcSlot && Errors == 1 && Locked[0] && Driver->Retired && !strcmp(Trace, "U"));
    CHECK(!F->pfnFlush(Handle, 0, 0) && !strcmp(Trace, "UU") && Locked[0]);
    Begin('E');
    CHECK(!F->pfnFlush(Handle, 4, 0) && !Locked[0] && !strcmp(Trace, "UFE") && Driver->Retired);
    Begin(0);
    CHECK(F->pfnFlush(Handle, 0, D3DWDDM1_3DDI_TRIM_MEMORY) && !Driver->Retired && !strcmp(Trace, "ED"));
    CHECK(F->pfnFlush(Handle, 0, 0) && !Errors && !Driver->LiveResources && !strcmp(Trace, "ED"));

    Begin(0);
    F->pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    F->pfnCreateResource(Handle, &Desc, Dst, DstRuntime);
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_READ, 0, &Data);
    MapCpu(Handle, Dst, 0, D3D10_DDI_MAP_WRITE, 0, &Data);
    CHECK(!Errors && Locked[0] && Locked[1] && !strcmp(Trace, "ARMARMLL"));
    Begin('U');
    Unmap(Handle, Src, 0);
    Unmap(Handle, Dst, 0);
    CHECK(Errors == 2 && Driver->PendingUnlock && !strcmp(Trace, "UU"));
    Begin(0);
    Unmap(Handle, Dst, 0);
    CHECK(Locked[0] && !Locked[1] && !strcmp(Trace, "U"));
    CHECK(F->pfnFlush(Handle, 0, 0) && !Locked[0] && !Driver->PendingUnlock && !strcmp(Trace, "UU"));
    MapCpu(Handle, Src, 0, D3D10_DDI_MAP_READ, 0, &Data);
    F->pfnDestroyResource(Handle, Dst);
    CHECK(!Errors && Locked[0] && !strcmp(Trace, "UULFED"));
    Begin('U');
    F->pfnDestroyResource(Handle, Src);
    F->pfnDestroyDevice(Handle);
    CHECK(Errors == 2 && Driver->Closing && Driver->Retired && Locked[0] && !strcmp(Trace, "UU"));
    Begin(0);
    F->pfnDestroyDevice(Handle);
    CHECK(!Errors && !Driver->PendingUnlock && !Driver->Retired && !Locked[0] && !strcmp(Trace, "UFEDfedYTX"));
    return 0;
}

static int
TestReadback(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle)
{
    D3D10DDI_MIPINFO Mip = {70, 9, 1, 70, 9, 1};
    D3D11DDIARG_CREATERESOURCE Desc = {0};
    LG110_RESOURCE *Target = NULL, *Stage = NULL;
    D3D10DDI_HRESOURCE Src = {&Target}, Dst = {&Stage};
    D3D10DDI_HRTRESOURCE SrcRuntime = {Cookies}, DstRuntime = {Cookies + 1};
    D3D10DDI_MAPPED_SUBRESOURCE Data = {0};
    UINT Pixels[9][73];

    Begin(0);
    Desc.pMipInfoList = &Mip;
    Desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
    Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
    F->pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    Desc.Usage = D3D10_DDI_USAGE_STAGING;
    Desc.BindFlags = 0;
    Desc.MapFlags = LG110_CPU_ACCESS_READ;
    F->pfnCreateResource(Handle, &Desc, Dst, DstRuntime);
    CHECK(!Errors && Target && Stage && Surfaces[0].Kind == LG110_LAYOUT_TILED_BGRA8);
    CHECK(Surfaces[1].Kind == LG110_LAYOUT_BGRA8 && Surfaces[1].Pitch == 512);
    memset(Staging[1], 0xcd, Surfaces[1].Bytes);
    for (UINT Frame = 0; Frame < 2; ++Frame)
    {
        for (UINT Y = 0; Y < Mip.TexelHeight; ++Y)
            for (UINT X = 0; X < Mip.TexelWidth; ++X)
                Pixels[Y][X] = ((Frame * 128 + X) << 24) | (Y << 16) | (X << 8) | (X + Y);
        Begin(0);
        F->pfnResourceUpdateSubresourceUP(Handle, Src, 0, NULL, Pixels, sizeof(Pixels[0]), 0, 0);
        CHECK(!Errors && !strcmp(Trace, "LU"));
        if (Frame)
        {
            Begin('w');
            F->pfnResourceCopy(Handle, Dst, Src);
            CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !strcmp(Trace, "LLU"));
            Begin(0);
            F->pfnStagingResourceMap(Handle, Dst, 0, D3D10_DDI_MAP_READ, 0, &Data);
            CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !EventCount);
            CHECK(!Data.pData && !Data.RowPitch && !Data.DepthPitch);
        }
        Begin(0);
        F->pfnResourceCopy(Handle, Dst, Src);
        F->pfnStagingResourceMap(Handle, Dst, 0, D3D10_DDI_MAP_READ, 0, &Data);
        CHECK(!Errors && Data.pData == Staging[1] && Data.RowPitch == 512 && Data.DepthPitch == 9 * Data.RowPitch);
        for (UINT Y = 0; Y < Mip.TexelHeight; ++Y)
        {
            const BYTE *Row = (const BYTE *)Data.pData + Y * Data.RowPitch;
            CHECK(!memcmp(Row, Pixels[Y], Mip.TexelWidth * sizeof(UINT)));
            for (UINT I = Mip.TexelWidth * sizeof(UINT); I < Data.RowPitch; ++I)
                CHECK(Row[I] == 0xcd);
        }
        F->pfnStagingResourceUnmap(Handle, Dst, 0);
        CHECK(!Errors && !Locked[0] && !Locked[1] && !strcmp(Trace, "LLUULU"));
    }
    F->pfnDestroyResource(Handle, Dst);
    F->pfnDestroyResource(Handle, Src);
    CHECK(!Errors && !Target && !Stage);
    return 0;
}

static int
TestRg32(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle)
{
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_RESOURCE *A = NULL, *B = NULL;
    D3D10DDI_HRESOURCE Stage = {&A}, Image = {&B};
    D3D10DDI_HRTRESOURCE StageRt = {Cookies}, ImageRt = {Cookies + 1};
    D3D10DDI_MIPINFO Mip = {5, 3, 1, 5, 3, 1};
    D3D11DDIARG_CREATERESOURCE Desc = {0};
    D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW View = {0};
    LG110_SRV Srv;
    D3D10DDI_HSHADERRESOURCEVIEW ShaderView = {&Srv};
    D3D10DDI_HRTSHADERRESOURCEVIEW Runtime = {&View};
    D3D10DDI_MAPPED_SUBRESOURCE Map = {0};
    BYTE Source[3][43], Patch[2][25], Expected[3][48];
    D3D10_DDIARG_SUBRESOURCE_UP Initial = {Source, 39, 0};
    D3D10_DDI_BOX Box = {1, 1, 0, 4, 3, 1};
    LG110_TEXTURE Bound;
    LG110_RESIDENT_BUFFER Buffer = {&Device, 3, {0x200000000ULL, LG110_LAYOUT_PAGE}};

    Desc.pMipInfoList = &Mip;
    Desc.ResourceDimension = View.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
    Desc.Format = DXGI_FORMAT_R32G32_FLOAT;
    Begin(0);
    F->pfnCreateResource(Handle, &Desc, Image, ImageRt);
    Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
    F->pfnCreateResource(Handle, &Desc, Image, ImageRt);
    Desc.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    Desc.MiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED;
    F->pfnCreateResource(Handle, &Desc, Image, ImageRt);
    CHECK(Errors == 3 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !B && !EventCount);
    Desc.MiscFlags = 0;
    CHECK(Lg110BindTexture(&Desc, &Buffer, 32, &Bound) == E_INVALIDARG);
    CHECK(Lg110BindTexture(&Desc, &Buffer, 44, &Bound) == E_INVALIDARG);
    CHECK(Lg110BindTexture(&Desc, &Buffer, 40, &Bound) == S_OK && Bound.Rg32Float && Bound.Width == 5);
    CHECK(Lg110SubmitFill(&Driver->Transfer, &Bound, 0) == DXGI_ERROR_UNSUPPORTED && !Step);
    Mip.TexelWidth = Mip.PhysicalWidth = 4097;
    CHECK(Lg110CheckTexture(&Desc) == E_INVALIDARG);
    Mip.TexelWidth = Mip.PhysicalWidth = Mip.TexelHeight = Mip.PhysicalHeight = 4096;
    CHECK(Lg110CheckTexture(&Desc) == S_OK);
    Mip.TexelHeight = Mip.PhysicalHeight = 4097;
    CHECK(Lg110CheckTexture(&Desc) == E_INVALIDARG);
    Mip = (D3D10DDI_MIPINFO){5, 3, 1, 5, 3, 1};
    Desc.ByteStride = 48;
    Desc.pInitialDataUP = &Initial;
    Begin(0);
    F->pfnCreateResource(Handle, &Desc, Image, ImageRt);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !B && !EventCount);
    Initial.SysMemPitch = sizeof(Source[0]);
    for (UINT i = 0; i < sizeof(Source); ++i) ((BYTE *)Source)[i] = (BYTE)(i + 1);
    for (UINT i = 0; i < sizeof(Patch); ++i) ((BYTE *)Patch)[i] = (BYTE)(255 - i);
    memset(Expected, 0xcd, sizeof(Expected));
    memset(Staging[1], 0xcd, sizeof(Expected));
    for (UINT y = 0; y < 3; ++y) memcpy(Expected[y], Source[y], 40);
    Begin('O');
    F->pfnCreateResource(Handle, &Desc, Image, ImageRt);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !B && !Driver->LiveResources && !strcmp(Trace, "ARMOFED"));
    Begin(0);
    Submission = RgInitial;
    F->pfnCreateResource(Handle, &Desc, Image, ImageRt);
    CHECK(!Errors && B && Driver->LiveResources == 1 && !UploadLive && !strcmp(Trace, "ARMORMLUSWFEo"));
    CHECK(Surfaces[1].Kind == LG110_LAYOUT_RG32_FLOAT && B->Texture.Width == 5 && B->Texture.Pitch == 48);
    CHECK(!memcmp(Staging[1], Expected, sizeof(Expected)));
    Begin(0);
    F->pfnResourceUpdateSubresourceUP(Handle, Image, 0, &Box, Patch, 23, 0, 0);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !Step && !EventCount);
    Begin(0);
    Submission = RgPatch;
    F->pfnResourceUpdateSubresourceUP(Handle, Image, 0, &Box, Patch, sizeof(Patch[0]), 0, 0);
    CHECK(!Errors && !UploadLive && !strcmp(Trace, "ORMLUSWFEo"));
    for (UINT y = 0; y < 2; ++y) memcpy(Expected[y + 1] + 8, Patch[y], 24);
    CHECK(!memcmp(Staging[1], Expected, sizeof(Expected)));

    Desc.pInitialDataUP = NULL;
    Desc.ByteStride = 0;
    Desc.Usage = D3D10_DDI_USAGE_STAGING;
    Desc.BindFlags = 0;
    Desc.MapFlags = LG110_CPU_ACCESS_READ | LG110_CPU_ACCESS_WRITE;
    Begin(0);
    F->pfnCreateResource(Handle, &Desc, Stage, StageRt);
    CHECK(!Errors && A && A->Texture.Rg32Float && A->Texture.Pitch == 256 && !strcmp(Trace, "ARM"));
    memset(Staging[0], 0xcc, 768);
    Begin(0);
    Submission = RgRead;
    F->pfnResourceCopy(Handle, Stage, Image);
    F->pfnStagingResourceMap(Handle, Stage, 0, D3D10_DDI_MAP_READ, 0, &Map);
    CHECK(!Errors && Map.pData == Staging[0] && Map.RowPitch == 256 && Map.DepthPitch == 768);
    for (UINT y = 0; y < 3; ++y)
        CHECK(!memcmp(Staging[0] + y * 256, Expected[y], 40) && Staging[0][y * 256 + 40] == 0xcc);
    F->pfnStagingResourceUnmap(Handle, Stage, 0);
    CHECK(!Errors && !strcmp(Trace, "SWLU"));
    for (UINT FaultIndex = 0; FaultIndex < 2; ++FaultIndex)
    {
        Begin(0);
        Submission = RgRegion;
        Fault = FaultIndex;
        memset(Staging[0], 0xcc, 768);
        F->pfnResourceCopyRegion(Handle, Stage, 0, 2, 0, 0, Image, 0, &Box, 0);
        CHECK(!Errors && !Driver->Transfer.Busy && !strcmp(Trace, FaultIndex ? "LLUU" : "SW"));
        for (UINT y = 0; y < 2; ++y)
            CHECK(!memcmp(Staging[0] + y * 256 + 16, Patch[y], 24) && Staging[0][y * 256 + 15] == 0xcc &&
                  Staging[0][y * 256 + 40] == 0xcc);
    }
    Begin(0);
    Box = (D3D10_DDI_BOX){2, 0, 0, 5, 2, 1};
    F->pfnResourceCopyRegion(Handle, Stage, 0, 1, 1, 0, Stage, 0, &Box, 0);
    CHECK(!Errors && !Step && !strcmp(Trace, "LU"));
    for (UINT y = 0; y < 2; ++y) CHECK(!memcmp(Staging[0] + (y + 1) * 256 + 8, Patch[y], 24));
    F->pfnDestroyResource(Handle, Stage);

    Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Desc.Usage = D3D10_DDI_USAGE_DEFAULT;
    Desc.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    Desc.MapFlags = 0;
    F->pfnCreateResource(Handle, &Desc, Stage, StageRt);
    CHECK(!Errors && A && !A->Texture.Rg32Float);
    Begin(0);
    F->pfnResourceCopy(Handle, Image, Stage);
    F->pfnResourceCopyRegion(Handle, Stage, 0, 0, 0, 0, Image, 0, &Box, 0);
    CHECK(Errors == 2 && LastError == E_INVALIDARG && !Step && !EventCount);
    Begin(0);
    View.Tex2D.ArraySize = View.Tex2D.MipLevels = 1;
    View.hDrvResource = Image;
    View.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    F->pfnCreateShaderResourceView(Handle, &View, ShaderView, Runtime);
    View.hDrvResource = Stage;
    View.Format = DXGI_FORMAT_R32G32_FLOAT;
    F->pfnCreateShaderResourceView(Handle, &View, ShaderView, Runtime);
    CHECK(Errors == 2 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Srv.Source && A->References == 1 && B->References == 1);
    Begin(0);
    F->pfnDestroyResource(Handle, Stage);
    F->pfnDestroyResource(Handle, Image);
    CHECK(!Errors && !A && !B && !Driver->LiveResources && !Driver->Retired && !strcmp(Trace, "FEDFED"));
    return 0;
}

static int
TestBgrx(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle)
{
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_RESOURCE *A = NULL, *B = NULL;
    D3D10DDI_HRESOURCE Peer = {&A}, Image = {&B};
    D3D10DDI_HRTRESOURCE PeerRt = {Cookies}, ImageRt = {Cookies + 1};
    D3D10DDI_MIPINFO Mip = {6, 3, 1, 6, 3, 1};
    D3D11DDIARG_CREATERESOURCE Desc = {0};
    D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW View = {0};
    LG110_SRV Srv;
    D3D10DDI_HSHADERRESOURCEVIEW ShaderView = {&Srv};
    D3D10DDI_HRTSHADERRESOURCEVIEW Runtime = {&View};
    D3D10DDI_MAPPED_SUBRESOURCE Map = {0};
    LG110_LAYOUT Layout = {LG110_LAYOUT_BGRX8, 6, 3, 256, LG110_LAYOUT_PAGE};
    D3DDDI_OPENALLOCATIONINFO Info = {0};
    D3D10DDIARG_OPENRESOURCE Open = {0};
    UINT Pixels[3][7], Patch = 0x00123456;
    D3D10_DDIARG_SUBRESOURCE_UP Initial = {Pixels, sizeof(Pixels[0]), 0};
    D3D10_DDI_BOX Box = {1, 1, 0, 2, 2, 1};

    Desc.pMipInfoList = &Mip;
    Desc.ResourceDimension = View.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
    Desc.Format = View.Format = DXGI_FORMAT_B8G8R8X8_UNORM;
    View.Tex2D.ArraySize = View.Tex2D.MipLevels = 1;
    Begin(0);
    F->pfnCreateResource(Handle, &Desc, Image, ImageRt);
    Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
    F->pfnCreateResource(Handle, &Desc, Image, ImageRt);
    Desc.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE | D3D10_DDI_BIND_PRESENT;
    Desc.MiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED;
    F->pfnCreateResource(Handle, &Desc, Image, ImageRt);
    CHECK(Errors == 3 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !B && !EventCount);

    Begin(0);
    for (UINT y = 0; y < 3; ++y)
        for (UINT x = 0; x < 7; ++x)
            Pixels[y][x] = (x << 24) | (y << 16) | (x + 1);
    Desc.MiscFlags = 0;
    Desc.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    Desc.pInitialDataUP = &Initial;
    Submission = BgrxUpload;
    F->pfnCreateResource(Handle, &Desc, Image, ImageRt);
    CHECK(!Errors && B && B->Bgrx8 && !B->Tiled && !B->Render && !B->Texture.Rg32Float && !UploadLive);
    CHECK(Surfaces[1].Kind == LG110_LAYOUT_BGRX8 && B->Texture.Pitch == 24 && Step == 3);
    for (UINT y = 0; y < 3; ++y)
        CHECK(!memcmp(Staging[1] + y * 24, Pixels[y], 24));
    Begin(0);
    F->pfnResourceUpdateSubresourceUP(Handle, Image, 0, &Box, &Patch, 0, 0, 0);
    CHECK(!Errors && !strcmp(Trace, "LU"));
    Pixels[1][1] = Patch;
    Desc.pInitialDataUP = NULL;
    Desc.Usage = D3D10_DDI_USAGE_STAGING;
    Desc.BindFlags = 0;
    Desc.MapFlags = LG110_CPU_ACCESS_READ;
    F->pfnCreateResource(Handle, &Desc, Peer, PeerRt);
    CHECK(!Errors && A && A->Bgrx8 && Surfaces[0].Kind == LG110_LAYOUT_BGRX8);
    Begin(0);
    Submission = BgrxRead;
    F->pfnResourceCopy(Handle, Peer, Image);
    F->pfnStagingResourceMap(Handle, Peer, 0, D3D10_DDI_MAP_READ, 0, &Map);
    CHECK(!Errors && Map.pData == Staging[0] && Map.RowPitch == 256 && Step == 3);
    for (UINT y = 0; y < 3; ++y)
        CHECK(!memcmp(Staging[0] + y * Map.RowPitch, Pixels[y], 24));
    F->pfnStagingResourceUnmap(Handle, Peer, 0);
    F->pfnDestroyResource(Handle, Peer);
    CHECK(!Errors && !A);

    Info.hAllocation = 2;
    Info.pPrivateDriverData = &Layout;
    Info.PrivateDriverDataSize = sizeof(Layout);
    Open.pOpenAllocationInfo = &Info;
    Open.NumAllocations = 1;
    Open.hKMResource.handle = 102;
    for (UINT ReadOnly = 0; ReadOnly <= 1; ++ReadOnly)
    {
        Begin(ReadOnly ? 'x' : 0);
        Sizes[2] = Layout.Bytes;
        F->pfnOpenResource(Handle, &Open, Peer, PeerRt);
        CHECK(!Errors && A && A->Shared && A->Bgrx8 && A->ReadOnly == ReadOnly && !A->Tiled && !A->Render);
        CHECK(A->BindFlags == D3D10_DDI_BIND_SHADER_RESOURCE && !strcmp(Trace, ReadOnly ? "RXM" : "RM"));
        View.hDrvResource = Peer;
        F->pfnCreateShaderResourceView(Handle, &View, ShaderView, Runtime);
        CHECK(!Errors && Srv.Source == A && Srv.Image[3] == 0x9000032e && A->References == 2);
        F->pfnDestroyShaderResourceView(Handle, ShaderView);
        Begin(0);
        memset(Staging[1], 0xcc, 72);
        Submission = BgrxCopy;
        F->pfnResourceCopy(Handle, Image, Peer);
        CHECK(!Errors && !strcmp(Trace, "SW") && Step == 3);
        for (UINT y = 0; y < 3; ++y)
            CHECK(!memcmp(Staging[1] + y * 24, Staging[0] + y * 256, 24));
        Begin(0);
        F->pfnResourceUpdateSubresourceUP(Handle, Peer, 0, &Box, Pixels[0], 0, 0, 0);
        F->pfnResourceCopyRegion(Handle, Peer, 0, 2, 1, 0, Image, 0, &Box, 0);
        if (ReadOnly)
            CHECK(Errors == 2 && LastError == E_ACCESSDENIED && !EventCount && !Step);
        else
            CHECK(!Errors && !strcmp(Trace, "LULLUU") && !memcmp(Staging[0] + 260, Pixels[0], 4) &&
                  !memcmp(Staging[0] + 264, &Patch, 4));
        Begin(0);
        F->pfnDestroyResource(Handle, Peer);
        CHECK(!Errors && !A && !strcmp(Trace, "FED"));
    }

    Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Desc.Usage = D3D10_DDI_USAGE_DEFAULT;
    Desc.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    Desc.MapFlags = 0;
    F->pfnCreateResource(Handle, &Desc, Peer, PeerRt);
    CHECK(!Errors && A && !A->Bgrx8);
    Begin(0);
    F->pfnResourceCopy(Handle, Image, Peer);
    F->pfnResourceCopyRegion(Handle, Peer, 0, 0, 0, 0, Image, 0, &Box, 0);
    CHECK(Errors == 2 && LastError == E_INVALIDARG && !Step && !EventCount);
    Begin(0);
    F->pfnCreateShaderResourceView(Handle, &View, ShaderView, Runtime);
    View.hDrvResource = Image;
    View.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    F->pfnCreateShaderResourceView(Handle, &View, ShaderView, Runtime);
    CHECK(Errors == 2 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Srv.Source && A->References == 1 && B->References == 1);
    Begin(0);
    F->pfnDestroyResource(Handle, Peer);
    F->pfnDestroyResource(Handle, Image);
    CHECK(!Errors && !A && !B && !Driver->LiveResources && !Driver->Retired && !strcmp(Trace, "FEDFED"));
    return 0;
}

static int
TestVertexBuffers(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle)
{
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_BINDINGS *State = &Driver->Bindings;
    LG110_DEVICE Peer = {.Core = Driver->Core, .SetError = Driver->SetError};
    D3D10DDI_HDEVICE Foreign = {&Peer};
    LG110_RESOURCE *A = NULL, *B = NULL, *Other = NULL;
    D3D10DDI_HRESOURCE Buffers[] = {{&A}, {&B}, {&A}}, Empty = {0}, Invalid[] = {{&B}, {&Other}};
    D3D10DDI_HRTRESOURCE First = {Cookies}, Second = {Cookies + 1};
    UINT Strides[] = {16, 0, 2048}, Offsets[] = {4, 8, 12};
    BYTE Data[32], Patch[] = {0xaa, 0xbb, 0xcc};
    D3D10_DDIARG_SUBRESOURCE_UP Initial = {Data, 0, 0};
    D3D10DDI_MIPINFO Shape = {32, 1, 1, 32, 1, 1};
    D3D11DDIARG_CREATERESOURCE Desc = {0};
    D3D10_DDI_BOX Box = {5, 0, 0, 8, 1, 1};
    PFND3D10DDI_IA_SETVERTEXBUFFERS Bind = F->pfnIaSetVertexBuffers;

    CHECK(Bind && Driver->GraphicsReady && !Driver->LiveResources);
    for (UINT i = 0; i < sizeof(Data); ++i)
        Data[i] = (BYTE)(i + 1);
    Desc.pMipInfoList = &Shape;
    Desc.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
    Desc.BindFlags = D3D10_DDI_BIND_VERTEX_BUFFER;
    Desc.Usage = D3D10_DDI_USAGE_IMMUTABLE;
    Begin(0);
    F->pfnCreateResource(Handle, &Desc, Buffers[0], First);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !A);
    Desc.Usage = D3D10_DDI_USAGE_DYNAMIC;
    F->pfnCreateResource(Handle, &Desc, Buffers[0], First);
    CHECK(Errors == 2 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !A);
    Begin(0);
    Desc.Usage = D3D10_DDI_USAGE_DEFAULT;
    Desc.pInitialDataUP = &Initial;
    F->pfnCreateResource(Handle, &Desc, Buffers[0], First);
    Desc.Usage = D3D10_DDI_USAGE_IMMUTABLE;
    Desc.BindFlags |= D3D10_DDI_BIND_INDEX_BUFFER;
    F->pfnCreateResource(Handle, &Desc, Buffers[1], Second);
    CHECK(!Errors && A && B && !A->Immutable && B->Immutable && A->BufferBytes == sizeof(Data));
    CHECK(!memcmp(A + 1, Data, sizeof(Data)) && !memcmp(B + 1, Data, sizeof(Data)));
    Bind(Handle, 29, 3, Buffers, Strides, Offsets);
    F->pfnIaSetIndexBuffer(Handle, Buffers[1], DXGI_FORMAT_R16_UINT, 2);
    CHECK(!Errors && State->IndexBuffer == B && State->VertexBuffers[29] == A &&
          State->VertexBuffers[30] == B && State->VertexBuffers[31] == A);
    for (UINT i = 0; i < 3; ++i)
        CHECK(State->VertexStrides[29 + i] == Strides[i] && State->VertexOffsets[29 + i] == Offsets[i]);
    F->pfnResourceUpdateSubresourceUP(Handle, Buffers[0], 0, &Box, Patch, 0, 0, 0);
    CHECK(!Errors && !memcmp((BYTE *)(State->VertexBuffers[29] + 1) + 5, Patch, sizeof(Patch)));
    CHECK(!memcmp(A + 1, Data, 5) && !memcmp((BYTE *)(A + 1) + 8, Data + 8, 24));
    F->pfnResourceUpdateSubresourceUP(Handle, Buffers[1], 0, &Box, Patch, 0, 0, 0);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !memcmp(B + 1, Data, sizeof(Data)));
    Begin(0);
    F->pfnCreateResource(Foreign, &Desc, Invalid[1], First);
    CHECK(!Errors && Other && Peer.LiveResources == 1);
    Bind(Handle, 29, 2, Invalid, Strides, Offsets);
    CHECK(State->VertexBuffers[29] == A && State->VertexBuffers[30] == B);
    F->pfnDestroyResource(Foreign, Invalid[1]);
    CHECK(!Other && !Peer.LiveResources);
    F->pfnResourceCopyRegion(Handle, Buffers[0], 0, 5, 0, 0, Buffers[1], 0, &Box, 0);
    CHECK(!Errors && !memcmp(State->VertexBuffers[31] + 1, Data, sizeof(Data)));
    Desc.BindFlags = D3D10_DDI_BIND_INDEX_BUFFER;
    F->pfnCreateResource(Handle, &Desc, Invalid[1], First);
    CHECK(!Errors && Other);
    Bind(Handle, 29, 2, Invalid, Strides, Offsets);
    Bind(Handle, 31, 2, Buffers + 1, Strides, Offsets);
    Bind(Handle, MAXDWORD, 1, Buffers, Strides, Offsets);
    Bind(Handle, 32, 0, NULL, NULL, NULL);
    Bind(Handle, 29, 1, Buffers + 1, NULL, Offsets);
    Bind(Handle, 29, 1, Buffers + 1, Strides, NULL);
    Strides[1] = 2049;
    Bind(Handle, 29, 2, Buffers + 1, Strides, Offsets);
    CHECK(!Errors && State->VertexBuffers[29] == A && State->VertexBuffers[30] == B && State->VertexBuffers[31] == A);
    CHECK(State->VertexStrides[30] == 0 && State->VertexOffsets[30] == 8 && State->VertexOffsets[31] == 12);
    Bind(Handle, 30, 1, &Empty, Strides, Offsets);
    CHECK(!State->VertexBuffers[30] && !State->VertexStrides[30] && !State->VertexOffsets[30] && State->IndexBuffer == B);
    Bind(Handle, 0, 1, Buffers + 1, Strides, Offsets);
    F->pfnDestroyResource(Handle, Buffers[0]);
    Bind(Handle, 0, 1, Buffers, Strides, Offsets);
    CHECK(!A && !State->VertexBuffers[29] && !State->VertexBuffers[31] && !State->VertexStrides[31] &&
          !State->VertexOffsets[29] && State->VertexBuffers[0] == B && State->IndexBuffer == B);
    F->pfnDestroyResource(Handle, Buffers[1]);
    F->pfnDestroyResource(Handle, Invalid[1]);
    CHECK(!Errors && !B && !Other && !State->IndexBuffer && !Driver->LiveResources && !Step && !EventCount);
    for (UINT i = 0; i < 32; ++i)
        CHECK(!State->VertexBuffers[i] && !State->VertexStrides[i] && !State->VertexOffsets[i]);
    return 0;
}

static int
TestDualResources(D3D10_2DDI_ADAPTERFUNCS *Adapter, D3D10DDI_HADAPTER Open, D3D10DDIARG_CREATEDEVICE *Create)
{
    D3DWDDM2_0DDI_DEVICEFUNCS *F = (D3DWDDM2_0DDI_DEVICEFUNCS *)Create->p11DeviceFuncs;
    D3D10DDI_HDEVICE Handle = Create->hDrvDevice;
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_RESOURCE *A = NULL, *B = NULL;
    D3D10DDI_HRESOURCE First = {(PVOID)&A}, Second = {(PVOID)&B};
    D3D10DDI_HRTRESOURCE FirstRuntime = {Cookies}, SecondRuntime = {Cookies + 1};
    D3D10DDI_MIPINFO Mip = {70, 9, 1, 70, 9, 1};
    D3D11DDIARG_CREATERESOURCE Desc = {0};
    D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW View = {0};
    D3D10DDI_HRTSHADERRESOURCEVIEW Runtime = {&View};
    LG110_SRV Srv;
    D3D10DDI_HSHADERRESOURCEVIEW ShaderView = {&Srv};
    D3D10_DDI_BOX Box = {3, 2, 0, 4, 3, 1};
    const LG110_TEXTURE *Output, *Input;
    UINT *LinearA = (UINT *)Staging[0], *LinearB = (UINT *)Staging[1];
    UINT X, Y, Pixel = 0xff020304;
    HRESULT Status;

    Begin(0);
    Reply.GraphicsReady = 1;
    CHECK(Adapter->pfnCreateDevice(Open, Create) == S_OK && Driver->GraphicsReady);
    CHECK(!Driver->InverseBlendReady && !RejectBlend(F, Handle, &InvertDesc));
    CHECK(!TestReadback(F, Handle));
    CHECK(!TestRg32(F, Handle));
    CHECK(!TestBgrx(F, Handle));
    CHECK(!TestVertexBuffers(F, Handle));
    Begin(0);
    Desc.pMipInfoList = &Mip;
    Desc.ResourceDimension = View.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
    Desc.Format = View.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
    F->pfnCreateResource(Handle, &Desc, First, FirstRuntime);
    F->pfnCreateResource(Handle, &Desc, Second, SecondRuntime);
    CHECK(!Errors && A && B && Driver->LiveResources == 2 && Sizes[4] && Sizes[5]);
    View.hDrvResource = First;
    View.Tex2D.ArraySize = View.Tex2D.MipLevels = 1;
    F->pfnCreateShaderResourceView(Handle, &View, ShaderView, Runtime);
    CHECK(!Errors && Srv.Source == A && !Srv.Image[0] && (Srv.Image[1] & 255) == 1 && Srv.Image[4] == ((70u << 13) | 1));
    memset(Tiles, 0xac, sizeof(Tiles));
    for (Y = 0; Y < 9; ++Y)
        for (X = 0; X < 70; ++X)
        {
            LinearA[Y * 70 + X] = 0x11223344;
            LinearB[Y * 70 + X] = 1000 * (Y + 1) + X;
        }
    Begin(0);
    CHECK(Lg110PrepareDraw(Driver, A, A, NULL, &Output, &Input) == E_INVALIDARG && !Output && !Input);
    CHECK(Lg110PrepareDraw(Driver, B, A, NULL, &Output, NULL) == E_INVALIDARG && !Output);
    CHECK(Lg110FinishDraw(A, NULL, S_OK) == E_FAIL && !EventCount);
    Submission = 6;
    CHECK(Lg110ClearTarget(Driver, A, 0xff2751ad) == S_OK && !strcmp(Trace, "SW"));
    for (Y = 0; Y < 9; ++Y)
        for (X = 0; X < 70; ++X)
            Tiles[0][TileIndex(X, Y)] = 0xff2751ad;
    Begin(0);
    F->pfnResourceUpdateSubresourceUP(Handle, First, 0, &Box, &Pixel, 0, 0, 0);
    CHECK(!Errors && !strcmp(Trace, "LU") && Tiles[0][TileIndex(3, 2)] == Pixel && LinearA[143] == 0x11223344);
    Begin('L');
    CHECK(Lg110PrepareDraw(Driver, B, Srv.Source, NULL, &Output, &Input) == E_OUTOFMEMORY && !Output && !Input);
    CHECK(!strcmp(Trace, "L") && !Driver->Transfer.Busy);
    Begin(0);
    CHECK(Lg110PrepareDraw(Driver, B, Srv.Source, NULL, &Output, &Input) == S_OK && !strcmp(Trace, "LLUULLUU"));
    CHECK(Output->Buffer.Allocation == 5 && Output->Pitch == 512 && Input->Buffer.Allocation == 2 && Input->Pitch == 280);
    for (Y = 0; Y < 9; ++Y)
        for (X = 0; X < 70; ++X)
        {
            CHECK(LinearA[Y * 70 + X] == (X == 3 && Y == 2 ? Pixel : 0xff2751ad));
            CHECK(Tiles[1][TileIndex(X, Y)] == LinearB[Y * 70 + X]);
        }
    CHECK(Tiles[1][TileIndex(70, 8)] == 0xacacacac && Tiles[1][TileIndex(0, 9)] == 0xacacacac);
    Begin(0);
    Submission = 7;
    Fault = 1;
    Status = Lg110SubmitTextureRect(&Driver->Transfer, &Output->Buffer, Input, &DualRect);
    CHECK(Lg110FinishDraw(B, NULL, Status) == E_OUTOFMEMORY && !Driver->Transfer.Busy);
    F->pfnResourceReadAfterWriteHazard(Handle, Second);
    CHECK(!Errors && !EventCount);
    Begin(0);
    CHECK(Lg110PrepareDraw(Driver, B, A, NULL, &Output, &Input) == S_OK && !EventCount);
    Status = Lg110SubmitTextureRect(&Driver->Transfer, &Output->Buffer, Input, &DualRect);
    CHECK(Lg110FinishDraw(B, NULL, Status) == S_OK && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Tiles[1][TileIndex(3, 2)] = 0xffabcdef;
    Begin(0);
    F->pfnResourceCopyRegion(Handle, First, 0, 1, 0, 0, Second, 0, &Box, 0);
    CHECK(!Errors && !strcmp(Trace, "LLUU") && LinearA[1] == 0xffabcdef && LinearA[0] == 0xff2751ad);
    Begin(0);
    CHECK(Lg110PrepareDraw(Driver, A, NULL, NULL, &Output, NULL) == S_OK && Output->Buffer.Allocation == 4);
    CHECK(!strcmp(Trace, "LLUU") && Tiles[0][TileIndex(1, 0)] == 0xffabcdef && Tiles[0][TileIndex(3, 2)] == Pixel);
    Begin('w');
    F->pfnResourceReadAfterWriteHazard(Handle, Second);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !strcmp(Trace, "LLU") && !Locked[3]);
    Begin(0);
    F->pfnResourceReadAfterWriteHazard(Handle, Second);
    F->pfnResourceReadAfterWriteHazard(Handle, Second);
    CHECK(!Errors && !strcmp(Trace, "LLUU") && LinearB[143] == 0xffabcdef && LinearB[144] == 3004);
    Begin('L');
    F->pfnResourceUpdateSubresourceUP(Handle, Second, 0, &Box, &Pixel, 0, 0, 0);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !strcmp(Trace, "L"));
    Begin(0);
    F->pfnResourceCopyRegion(Handle, Second, 0, 70, 0, 0, First, 0, &Box, 0);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !EventCount);
    CHECK(Lg110PrepareDraw(Driver, B, NULL, NULL, &Output, NULL) == S_OK && !EventCount);
    Begin(0);
    F->pfnResourceUpdateSubresourceUP(Handle, Second, 0, &Box, &Pixel, 0, 0, 0);
    CHECK(!Errors && LinearB[143] == Pixel && !strcmp(Trace, "LU"));
    Begin('U');
    CHECK(FAILED(Lg110PrepareDraw(Driver, B, NULL, NULL, &Output, &Input)) && !Output && !Input && Driver->PendingUnlock);
    Begin(0);
    CHECK(Lg110PrepareDraw(Driver, B, NULL, NULL, &Output, &Input) == S_OK && !Input && !Driver->PendingUnlock);
    CHECK(!strcmp(Trace, "UULLUU") && Tiles[1][TileIndex(3, 2)] == Pixel);
    Begin(0);
    Submission = 6;
    CHECK(Lg110ClearTarget(Driver, A, 0xff2751ad) == S_OK);
    Tiles[0][TileIndex(1, 0)] = 0xff2751ad;
    Begin(0);
    F->pfnShaderResourceViewReadAfterWriteHazard(Handle, ShaderView, First);
    F->pfnShaderResourceViewReadAfterWriteHazard(Handle, ShaderView, First);
    CHECK(!Errors && !strcmp(Trace, "LLUU") && LinearA[1] == 0xff2751ad);
    Begin(0);
    F->pfnDestroyResource(Handle, First);
    CHECK(!Errors && !A && Driver->LiveResources == 2 && !EventCount);
    CHECK(Lg110PrepareDraw(Driver, B, Srv.Source, NULL, &Output, &Input) == S_OK && Input->Buffer.Allocation == 2);
    Begin('q');
    F->pfnDestroyShaderResourceView(Handle, ShaderView);
    CHECK(Errors == 1 && Driver->Retired && Sizes[4] && Driver->LiveResources == 1 && !strcmp(Trace, "FEq"));
    Begin(0);
    CHECK(F->pfnFlush(Handle, 0, 0) && !Sizes[4] && !Driver->Retired && !strcmp(Trace, "qFED"));
    F->pfnDestroyResource(Handle, Second);
    CHECK(!Errors && !Sizes[5] && !Driver->LiveResources && !Driver->Retired);
    F->pfnDestroyDevice(Handle);
    CHECK(!Errors && !Driver->PagingQueue);
    Reply.GraphicsReady = 0;
    return 0;
}

static int
TestCompletion(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle)
{
    D3DWDDM2_0DDIARG_CREATEQUERY Desc = {D3D10DDI_QUERY_EVENT, 0, 1};
    D3D10DDI_HRTQUERY Runtime = {&Desc};
    D3D10DDI_HQUERY Query;
    BOOL Done = FALSE;
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_DEVICE Other = {.Core = Device->Core, .SetError = Device->SetError};
    D3D10DDI_HDEVICE Foreign = {&Other};
    SIZE_T Size;
    CHECK(F->pfnCalcPrivateQuerySize && F->pfnCreateQuery && F->pfnQueryGetData && F->pfnQueryEnd && F->pfnDestroyQuery);
    Begin(0);
    Size = F->pfnCalcPrivateQuerySize(Handle, &Desc);
    CHECK(Size && (Query.pDrvPrivate = calloc(1, Size)));
    F->pfnCreateQuery(Handle, &Desc, Query, Runtime);
    CHECK(!Errors);
    F->pfnQueryGetData(Handle, Query, &Done, sizeof(Done), 0);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !Done);
    Begin(0);
    F->pfnQueryEnd(Handle, Query);
    F->pfnQueryGetData(Handle, Query, NULL, 0, D3D10_DDI_GET_DATA_DO_NOT_FLUSH);
    F->pfnQueryGetData(Handle, Query, &Done, sizeof(Done), 0);
    CHECK(!Errors && Done && !Step && !EventCount);
    Done = FALSE;
    F->pfnQueryGetData(Handle, Query, &Done, 1, 0);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !Done);
    Begin(0);
    F->pfnQueryEnd(Foreign, Query);
    CHECK(Errors == 1 && LastError == E_INVALIDARG);
    Begin(0);
    Device->TransferError = DXGI_ERROR_DEVICE_REMOVED;
    F->pfnQueryEnd(Handle, Query);
    CHECK(Errors == 1 && LastError == D3DDDIERR_DEVICEREMOVED);
    Device->TransferError = S_OK;
    Begin(0);
    F->pfnQueryGetData(Handle, Query, &Done, sizeof(Done), 0);
    CHECK(Errors == 1 && LastError == D3DDDIERR_DEVICEREMOVED && !Done);
    Begin(0);
    F->pfnQueryEnd(Handle, Query);
    F->pfnQueryGetData(Handle, Query, &Done, sizeof(Done), 0);
    CHECK(!Errors && Done && !Step && !EventCount);
    F->pfnDestroyQuery(Handle, Query);
    free(Query.pDrvPrivate);
    Desc.Query = D3D10DDI_QUERY_OCCLUSION;
    CHECK(!Errors && !F->pfnCalcPrivateQuerySize(Handle, &Desc));
    return 0;
}

static void
BindDrawBlend(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HBLENDSTATE Object, BOOL Premultiplied)
{
    D3D11_1_DDI_BLEND_DESC Desc = {0};
    D3D11_1_DDI_RENDER_TARGET_BLEND_DESC *Rt = Desc.RenderTarget;
    D3D10DDI_HRTBLENDSTATE Runtime = {Object.pDrvPrivate};
    Rt->RenderTargetWriteMask = 15;
    Rt->BlendEnable = TRUE;
    Rt->SrcBlend = Premultiplied ? D3D10_DDI_BLEND_ONE : D3D10_DDI_BLEND_SRC_ALPHA;
    Rt->SrcBlendAlpha = D3D10_DDI_BLEND_ONE;
    Rt->BlendOp = Rt->BlendOpAlpha = D3D10_DDI_BLEND_OP_ADD;
    Rt->DestBlend = Rt->DestBlendAlpha = D3D10_DDI_BLEND_INV_SRC_ALPHA;
    F->pfnCreateBlendState(Handle, &Desc, Object, Runtime);
    F->pfnSetBlendState(Handle, Object, NULL, MAXDWORD);
}

static int
TestProgressive(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Constants)
{
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_BLEND Blend;
    D3D10DDI_HBLENDSTATE Object = {&Blend};
    FLOAT State[70][4] = {
        {2, 1, 70, 9}, {70, 9}, [4] = {0, 3}, [9] = {13},
        [12] = {32.f / 70, 5.f / 9, 38.5f / 70, 6.5f / 9},
        [13] = {7.f / 70, 2.f / 9, 7.5f / 70, 2.5f / 9}
    };
    static const struct { UINT Vector, Component; FLOAT Value; } Invalid[] = {
        {8, 0, 1}, {8, 0, -1}, {9, 0, 0}, {9, 0, 32769}, {9, 1, 0.5f}, {9, 1, 2},
        {9, 2, -1}, {9, 2, 1.5f}, {9, 2, 5}
    };

    BindDrawBlend(F, Handle, Object, TRUE);
    CHECK(!Errors);
    Submission = ProgressiveFirst;
    for (UINT i = 0; i < ARRAYSIZE(Invalid); ++i)
    {
        FLOAT *Field = &State[Invalid[i].Vector][Invalid[i].Component];
        FLOAT Saved = *Field;
        *Field = Invalid[i].Value;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        CHECK(!Errors);
        F->pfnDraw(Handle, 4, 0);
        CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step && !EventCount && !Driver->Transfer.Busy);
        *Field = Saved;
        Begin(0);
    }
    for (UINT Bottom = 0; Bottom < 2; ++Bottom)
        for (UINT Layer = 0; Layer < 5; ++Layer)
        {
            Submission = ProgressiveFirst + Bottom * 5 + Layer;
            State[9][1] = (FLOAT)Bottom;
            State[9][2] = (FLOAT)Layer;
            F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
            F->pfnDraw(Handle, 4, 0);
            CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
            Begin(0);
        }
    F->pfnDestroyBlendState(Handle, Object);
    CHECK(!Errors && !Driver->Bindings.Blend);
    return 0;
}

static int
TestKawase(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Constants)
{
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    FLOAT State[70][4] = {
        {2, 1, 70, 9}, {70, 9}, [4] = {499, 508}, [9] = {5, 1.5f, 2},
        [12] = {32.f / 70, 5.f / 9, 38.5f / 70, 6.5f / 9},
        [13] = {7.f / 70, 2.f / 9, 7.5f / 70, 2.5f / 9}
    };
    FLOAT *Filter = State[11], (*Taps)[4] = State + 18;
    static const struct { UINT Vector, Component; FLOAT Value; } Invalid[] = {
        {11, 2, -1}, {11, 2, 1.5f}, {11, 2, 34}, {9, 0, 0}, {9, 0, 6}, {9, 2, 0}, {9, 2, 1.5f},
        {4, 0, -3}, {4, 1, -2}, {4, 0, 0.5f}
    };

    for (Submission = KawaseEmpty; Submission <= KawaseFinal; ++Submission)
    {
        State[8][2] = Submission == KawaseFinal;
        if (Submission == KawaseReduce)
        {
            Filter[0] = 1.f / 70;
            Filter[1] = 1.f / 9;
            Filter[2] = 4;
            for (UINT i = 0; i < 4; ++i)
            {
                Taps[i][0] = (i & 1) ? 1 : -1;
                Taps[i][1] = (i & 2) ? 1 : -1;
                Taps[i][2] = 0.25f;
            }
        }
        else if (Submission == KawaseMax)
        {
            Filter[0] = 1.f / 64;
            Filter[1] = 1.f / 32;
            Filter[2] = 33;
            for (UINT i = 0; i < 33; ++i)
            {
                Taps[i][0] = (FLOAT)i - 16;
                Taps[i][1] = 16 - (FLOAT)i;
                Taps[i][2] = i == 32 ? 0.5f : 1.f / 64;
            }
        }
        else if (Submission != KawaseEmpty)
        {
            FLOAT Distance = 0.5f * DwmKawaseStep(DWM_KAWASE_STRENGTH).Offset;
            Filter[0] = Distance / 70;
            Filter[1] = Distance / 9;
            Filter[2] = (FLOAT)DwmKawaseTaps(Submission == KawaseDown, Taps);
        }
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        F->pfnDraw(Handle, 4, 0);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
        Begin(0);
    }
    Submission = KawaseFinal;
    for (UINT i = 0; i < ARRAYSIZE(Invalid); ++i)
    {
        FLOAT *Field = &State[Invalid[i].Vector][Invalid[i].Component];
        FLOAT Saved = *Field;
        *Field = Invalid[i].Value;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        CHECK(!Errors);
        F->pfnDraw(Handle, 4, 0);
        CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step && !EventCount && !Driver->Transfer.Busy);
        *Field = Saved;
        Begin(0);
    }
    return 0;
}

static int
TestBackdrop(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Constants, BOOL Solid)
{
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_BLEND Blend;
    D3D10DDI_HBLENDSTATE Object = {&Blend};
    FLOAT State[70][4] = {
        {-4, -1, 70, 9}, {70, 9}, {74, 10, 0.375f, 3}, {33, 4, 34, 2}, {-8, 4, 1.f / 70, 1.f / 9},
        {0.25f, 0.5f, 0.75f, 0.5f}, [12] = {64.f / 70, 7.f / 9, 63.5f / 70, 6.5f / 9}
    };
    if (Solid)
    {
        ZeroMemory(State[4], sizeof(State[4]));
        ZeroMemory(State[12], sizeof(State[12]));
        State[5][3] = 1;
    }
    BindDrawBlend(F, Handle, Object, TRUE);
    CHECK(!Errors);
    for (Submission = Solid ? BackdropSolid : BackdropAcrylic; Submission <= (Solid ? BackdropSolid : BackdropMica); ++Submission)
    {
        State[8][0] = Submission == BackdropGlass ? -1 : 0;
        State[9][0] = Submission == BackdropMica;
        State[9][1] = Submission == BackdropGlass ? 1.5f : 1;
        State[9][2] = Submission == BackdropAcrylic ? 0.25f : 0;
        State[9][3] = Submission == BackdropGlass ? 0.75f : 1;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        F->pfnDraw(Handle, 4, 0);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
        Begin(0);
    }
    F->pfnDestroyBlendState(Handle, Object);
    CHECK(!Errors && !Driver->Bindings.Blend);
    return 0;
}

static int
TestVisual(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Constants,
           D3D10DDI_HSHADERRESOURCEVIEW Source, BOOL Brush)
{
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_BLEND Blend;
    D3D10DDI_HBLENDSTATE Object = {&Blend};
    FLOAT State[70][4] = {
        [1] = {70, 9}, [2] = {34, 8, 0.75f}, [3] = {7, -3, 64, 7}, [4] = {11, 7}, [5] = {0.25f, 0.5f, 0.75f, 0.375f},
        [12] = {64.f / 70, 7.f / 9, 63.5f / 70, 6.5f / 9}, [13] = {0, 0, 0.1875f, 0.125f}, [17] = {9, 4, 76, 16},
        [52] = {2}, {0, 1}, {0, 0, 1}, {2, 1, 0, 1},
        [56] = {1}, {-0.5f, 1}, {0, 0, 1}, {-9, -8, 1, 1}, [60] = {2, 1, 65, 7},
        [63] = {0.5f}, {0, 1}, {0, 0, 1}, {-6.5f, -8, 1, 1}, [67] = {1, 0, 33, 8}, {-1, 2, 5, 20}, {1, 7, 3, 2}
    };
    BindDrawBlend(F, Handle, Object, TRUE);
    CHECK(!Errors);
    for (Submission = Brush ? VisualBrush : VisualOpaque; Submission <= (Brush ? VisualBrush : VisualDouble); ++Submission)
    {
        BOOL Blur = Submission == VisualBlur;
        UINT64 Fence = LastSignal;
        State[8][0] = Brush || Blur ? 2 : 0;
        State[8][1] = Submission == VisualDouble ? 2 : Submission == VisualClip;
        State[8][2] = Blur;
        State[8][3] = Submission == VisualStraight;
        State[9][0] = State[8][1] ? 3 : 0;
        State[9][1] = Blur ? 1.5f : 0;
        State[9][3] = Submission == VisualStraight ? 2 : Submission == VisualPremultiplied || State[8][1];
        State[12][2] = Submission == VisualStraight ? 0.5625f : 63.5f / 70;
        State[12][3] = Submission == VisualStraight ? 0.625f : 6.5f / 9;
        State[13][0] = Submission == VisualStraight ? 0.125f : 0;
        State[13][1] = Submission == VisualStraight ? 0.0625f : 0;
        State[51][0] = Submission == VisualStraight ? 0.5f : Submission == VisualPremultiplied ? 34.f / 70 : 0;
        State[51][1] = Submission == VisualStraight ? 0.75f : Submission == VisualPremultiplied ? 8.f / 9 : 0;
        State[51][2] = State[51][3] = Submission == VisualStraight;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        CHECK(!Errors);
        if (Blur)
        {
            D3D10DDI_HSHADERRESOURCEVIEW Views[] = {{0}, Source};
            F->pfnDraw(Handle, 4, 0);
            CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step && !EventCount && LastSignal == Fence);
            Begin(0);
            F->pfnPsSetShaderResources(Handle, 0, 2, Views);
        }
        F->pfnDraw(Handle, 4, 0);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && LastSignal == Fence + 1 && !Driver->Transfer.Busy);
        if (Blur)
        {
            D3D10DDI_HSHADERRESOURCEVIEW Views[] = {Source, {0}};
            F->pfnPsSetShaderResources(Handle, 0, 2, Views);
            CHECK(!Errors && Driver->Bindings.Resources[0] == Source.pDrvPrivate && !Driver->Bindings.Resources[1]);
        }
        Begin(0);
    }
    if (!Brush)
    {
        UINT64 Fence = LastSignal;
        for (UINT Plane = 0; Plane < 2; ++Plane)
        {
            FLOAT *Edges = State[60 + Plane * 7];
            FLOAT Saved = Edges[Plane + 2];
            Edges[Plane + 2] = Edges[Plane];
            F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
            F->pfnDraw(Handle, 4, 0);
            CHECK(!Errors && !Step && !EventCount && LastSignal == Fence && !Driver->Transfer.Busy);
            Edges[Plane + 2] = Saved;
        }
    }
    F->pfnDestroyBlendState(Handle, Object);
    CHECK(!Errors && !Driver->Bindings.Blend);
    return 0;
}

static int
TestShadow(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Constants)
{
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_RESOURCE *Table = NULL;
    D3D10DDI_HRESOURCE Input = {&Table};
    D3D10DDI_MIPINFO Mip = {72, 2, 1, 72, 2, 1};
    D3D11DDIARG_CREATERESOURCE Desc = {0};
    D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW View = {0};
    LG110_SRV Srv;
    D3D10DDI_HSHADERRESOURCEVIEW Source = {&Srv};
    LG110_BLEND Blend;
    D3D10DDI_HBLENDSTATE Object = {&Blend};
    const UINT Image[] = {0, 0x1cb00001, 0x40008048, 0x9000022c, (74u << 13) | 1, 0, 0, 0};
    FLOAT State[70][4] = {{-3, -1, 70, 9}, {70, 9}, {55, 9}, {-3, -1}, {5, 3}};
    static const FLOAT Invalid[][2] = {{-4, -1}, {-3, -65}, {4, -1}, {-3, 3}, {0.5f, 0}};

    Begin(0);
    Desc.pMipInfoList = &Mip;
    Desc.ResourceDimension = View.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
    Desc.Format = View.Format = DXGI_FORMAT_R32G32_FLOAT;
    Desc.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    Desc.ByteStride = 592;
    F->pfnCreateResource(Handle, &Desc, Input, (D3D10DDI_HRTRESOURCE){Cookies});
    CHECK(!Errors && Table && Table->Texture.Rg32Float && !Table->Tiled && !Table->Render && !Table->Shared);
    View.hDrvResource = Input;
    View.Tex2D.ArraySize = View.Tex2D.MipLevels = 1;
    F->pfnCreateShaderResourceView(Handle, &View, Source, (D3D10DDI_HRTSHADERRESOURCEVIEW){&View});
    F->pfnPsSetShaderResources(Handle, 0, 1, &Source);
    CHECK(!Errors && Srv.Source == Table && !memcmp(Srv.Image, Image, sizeof(Image)));
    F->pfnDestroyResource(Handle, Input);
    BindDrawBlend(F, Handle, Object, FALSE);
    CHECK(!Errors && !Table && Srv.Source->References == 1 && !Driver->Bindings.Samplers[0] && !strcmp(Trace, "ARM"));
    Begin(0);
    for (Submission = ShadowSquare; Submission <= ShadowRounded; ++Submission)
    {
        State[9][0] = Submission == ShadowSquare ? 0 : 4;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        F->pfnDraw(Handle, 4, 0);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
        Begin(0);
    }
    for (UINT i = 0; i < ARRAYSIZE(Invalid); ++i)
    {
        memcpy(State[3], Invalid[i], sizeof(Invalid[i]));
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        F->pfnDraw(Handle, 4, 0);
        CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step && !EventCount && !Driver->Transfer.Busy);
        Begin(0);
    }
    F->pfnDestroyBlendState(Handle, Object);
    F->pfnDestroyShaderResourceView(Handle, Source);
    CHECK(!Errors && !Driver->Bindings.Resources[0] && !strcmp(Trace, "FED"));
    return 0;
}

static int
TestInputLayout(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle)
{
    D3D10DDIARG_INPUT_ELEMENT_DESC Elements[] = {
        {0, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D10_DDI_INPUT_PER_VERTEX_DATA, 0, 0},
        {0, 16, DXGI_FORMAT_R32G32_FLOAT, D3D10_DDI_INPUT_PER_VERTEX_DATA, 0, 1}
    };
    D3D10DDIARG_CREATEELEMENTLAYOUT Desc = {Elements, ARRAYSIZE(Elements)};
    D3D10DDI_HRTELEMENTLAYOUT Runtime = {Elements};
    D3D10DDI_HELEMENTLAYOUT Layout;
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    CHECK(F->pfnCalcPrivateElementLayoutSize && F->pfnCreateElementLayout && F->pfnDestroyElementLayout);
    SIZE_T Size = F->pfnCalcPrivateElementLayoutSize(Handle, &Desc);
    CHECK(Size && (Layout.pDrvPrivate = calloc(1, Size)));
    Begin(0);
    Elements[1].InputRegister = 0;
    F->pfnCreateElementLayout(Handle, &Desc, Layout, Runtime);
    CHECK(Errors == 1 && LastError == E_INVALIDARG);
    Begin(0);
    Elements[1].InputRegister = 1;
    Elements[1].InputSlot = 32;
    F->pfnCreateElementLayout(Handle, &Desc, Layout, Runtime);
    CHECK(Errors == 1 && LastError == E_INVALIDARG);
    Begin(0);
    Elements[1].InputSlot = 0;
    Elements[1].InputSlotClass = D3D10_DDI_INPUT_PER_INSTANCE_DATA;
    F->pfnCreateElementLayout(Handle, &Desc, Layout, Runtime);
    CHECK(Errors == 1 && LastError == E_INVALIDARG);
    Begin(0);
    Elements[1].InputSlotClass = D3D10_DDI_INPUT_PER_VERTEX_DATA;
    Elements[1].Format = DXGI_FORMAT_UNKNOWN;
    F->pfnCreateElementLayout(Handle, &Desc, Layout, Runtime);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED);
    Begin(0);
    Elements[1].Format = DXGI_FORMAT_R32G32_FLOAT;
    F->pfnCreateElementLayout(Handle, &Desc, Layout, Runtime);
    F->pfnIaSetInputLayout(Handle, Layout);
    CHECK(!Errors && Driver->Bindings.InputLayout == Layout.pDrvPrivate);
    F->pfnDestroyElementLayout(Handle, Layout);
    CHECK(!Errors && !Driver->Bindings.InputLayout);
    free(Layout.pDrvPrivate);
    return 0;
}

static int
TestInputDraw(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HSHADER Previous)
{
    FLOAT Vertices[][6] = {
        {0}, {0}, {-1, 1, 0, 1, 0, 0}, {1, 1, 0, 1, 1, 0},
        {-1, -1, 0, 1, 0, 1}, {1, -1, 0, 1, 1, 1}
    };
    USHORT Indices[] = {0, 1, 2, 2, 1, 3, 2, 3, 4, 4, 3, 5};
    D3D11_1DDIARG_SIGNATURE_ENTRY2 In[] = {{0, 0, 15, 0, 0, 0}, {0, 1, 3, 0, 0, 0}};
    D3D11_1DDIARG_SIGNATURE_ENTRY2 Out[] = {{D3D10_SB_NAME_POSITION, 0, 15, 0, 0, 0}, {0, 1, 3, 0, 0, 0}};
    D3D11_1DDIARG_STAGE_IO_SIGNATURES Io = {{.pInputSignature = In}, 2, {.pOutputSignature = Out}, 2};
    D3D10DDIARG_INPUT_ELEMENT_DESC Elements[] = {
        {3, 16, DXGI_FORMAT_R32G32_FLOAT, D3D10_DDI_INPUT_PER_VERTEX_DATA, 0, 1},
        {3, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D10_DDI_INPUT_PER_VERTEX_DATA, 0, 0}
    };
    D3D10DDIARG_CREATEELEMENTLAYOUT Desc = {Elements, ARRAYSIZE(Elements)};
    D3D10DDI_HELEMENTLAYOUT Layout = {calloc(1, F->pfnCalcPrivateElementLayoutSize(Handle, &Desc))};
    D3D10DDI_HSHADER Vs = {calloc(1, F->pfnCalcPrivateShaderSize(Handle, InputVs, &Io))};
    LG110_RESOURCE *VerticesSlot = NULL, *IndicesSlot = NULL;
    D3D10DDI_HRESOURCE Vb = {&VerticesSlot}, IbHandle = {&IndicesSlot};
    D3D10DDI_MIPINFO Size = {sizeof(Vertices), 1, 1, sizeof(Vertices), 1, 1};
    D3D10_DDIARG_SUBRESOURCE_UP Initial = {Vertices, 0, 0};
    D3D11DDIARG_CREATERESOURCE Buffer = {0};
    UINT Stride = sizeof(Vertices[0]), Offset = Stride;
    CHECK(Layout.pDrvPrivate && Vs.pDrvPrivate && F->pfnIaSetVertexBuffers);
    Begin(0);
    F->pfnCreateElementLayout(Handle, &Desc, Layout, (D3D10DDI_HRTELEMENTLAYOUT){Elements});
    F->pfnCreateVertexShader(Handle, InputVs, Vs, (D3D10DDI_HRTSHADER){&Io}, &Io);
    CHECK(!Errors);
    F->pfnVsSetShader(Handle, Vs);
    F->pfnIaSetInputLayout(Handle, Layout);
    Buffer.pMipInfoList = &Size;
    Buffer.pInitialDataUP = &Initial;
    Buffer.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    Buffer.Usage = D3D10_DDI_USAGE_IMMUTABLE;
    Buffer.MipLevels = Buffer.ArraySize = Buffer.SampleDesc.Count = 1;
    Buffer.BindFlags = D3D10_DDI_BIND_VERTEX_BUFFER;
    F->pfnCreateResource(Handle, &Buffer, Vb, (D3D10DDI_HRTRESOURCE){Cookies});
    F->pfnIaSetVertexBuffers(Handle, 3, 1, &Vb, &Stride, &Offset);
    CHECK(!Errors && VerticesSlot);
    F->pfnDraw(Handle, 4, 1);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    Begin(0);
    Initial.pSysMem = Indices;
    Size.TexelWidth = Size.PhysicalWidth = sizeof(Indices);
    Buffer.BindFlags = D3D10_DDI_BIND_INDEX_BUFFER;
    F->pfnCreateResource(Handle, &Buffer, IbHandle, (D3D10DDI_HRTRESOURCE){Cookies + 1});
    F->pfnIaSetIndexBuffer(Handle, IbHandle, DXGI_FORMAT_R16_UINT, 0);
    F->pfnIaSetTopology(Handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    F->pfnDrawIndexed(Handle, 6, 0, 1);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    Begin(0);
    F->pfnDrawIndexedInstanced(Handle, 6, 1, 6, -1, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    Begin(0);
    F->pfnDrawIndexed(Handle, 6, 0, 2);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step);
    Begin(0);
    F->pfnDestroyElementLayout(Handle, Layout);
    F->pfnDrawIndexed(Handle, 6, 0, 1);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step);
    Begin(0);
    F->pfnIaSetTopology(Handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    F->pfnVsSetShader(Handle, Previous);
    F->pfnDestroyShader(Handle, Vs);
    F->pfnDestroyResource(Handle, Vb);
    F->pfnDestroyResource(Handle, IbHandle);
    CHECK(!Errors && !VerticesSlot && !IndicesSlot);
    free(Vs.pDrvPrivate);
    free(Layout.pDrvPrivate);
    return 0;
}

static int
TestIndexed(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Constants)
{
    USHORT Short[] = {99, 98, 0, 1, 2, 2, 1, 3};
    UINT Long[] = {98, 0, 1, 2, 3, MAXDWORD, 0, 1, MAXDWORD, 0, 1, 2, MAXDWORD, 2, 1, 3};
    const USHORT Bad[] = {0, 1, 2};
    D3D10_DDIARG_SUBRESOURCE_UP Initial = {Short, 0, 0};
    D3D10DDI_MIPINFO Shape = {sizeof(Short), 1, 1, sizeof(Short), 1, 1};
    D3D11DDIARG_CREATERESOURCE Buffer = {0};
    LG110_RESOURCE *Slot = NULL;
    D3D10DDI_HRESOURCE Input = {&Slot}, Empty = {0};
    D3D10DDI_HRTRESOURCE Cookie = {Cookies};
    D3D10_DDI_BOX Region = {10, 0, 0, 16, 1, 1};
    CHECK(F->pfnIaSetIndexBuffer && F->pfnDrawIndexed);
    Begin(0);
    Buffer.pMipInfoList = &Shape;
    Buffer.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    Buffer.BindFlags = D3D10_DDI_BIND_INDEX_BUFFER;
    Buffer.MipLevels = Buffer.ArraySize = Buffer.SampleDesc.Count = 1;
    Buffer.pInitialDataUP = &Initial;
    F->pfnCreateResource(Handle, &Buffer, Input, Cookie);
    CHECK(!Errors && Slot);
    F->pfnIaSetIndexBuffer(Handle, Input, DXGI_FORMAT_R16_UINT, 2);
    F->pfnIaSetTopology(Handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    F->pfnDrawIndexed(Handle, 6, 1, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    Begin(0);
    F->pfnDrawIndexed(Handle, 6, 0x80000001u, 37);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    Begin(0);
    F->pfnDrawIndexed(Handle, 6, 20, 0);
    CHECK(!Errors && !Step);
    USHORT Degenerate[] = {99, 98, 0, 0, 3, 0, 3, 3};
    F->pfnResourceUpdateSubresourceUP(Handle, Input, 0, NULL, Degenerate, 0, 0, 0);
    F->pfnDrawIndexed(Handle, 6, 1, 0);
    CHECK(!Errors && !Step);
    USHORT Cut[] = {98, 0, 1, 2, 0xffff, 2, 1, 3};
    F->pfnResourceUpdateSubresourceUP(Handle, Input, 0, NULL, Cut, 0, 0, 0);
    F->pfnDrawIndexed(Handle, 7, 0, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    Begin(0);
    F->pfnResourceUpdateSubresourceUP(Handle, Input, 0, NULL, Short, 0, 0, 0);
    CHECK(!Errors);
    Begin(0);
    F->pfnIaSetIndexBuffer(Handle, Constants, DXGI_FORMAT_R16_UINT, 0);
    F->pfnIaSetIndexBuffer(Handle, Input, DXGI_FORMAT_R32_FLOAT, 0);
    F->pfnIaSetIndexBuffer(Handle, Input, DXGI_FORMAT_R16_UINT, 1);
    F->pfnVsSetConstantBuffers(Handle, 0, 1, &Input, NULL, NULL);
    CHECK(Errors == 4 && LastError == E_INVALIDARG && !Step);
    Begin(0);
    F->pfnResourceUpdateSubresourceUP(Handle, Input, 0, &Region, Bad, 0, 0, 0);
    CHECK(!Errors);
    F->pfnDrawIndexed(Handle, 6, 1, 0);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step);
    Begin(0);
    F->pfnResourceUpdateSubresourceUP(Handle, Input, 0, &Region, Short + 5, 0, 0, 0);
    F->pfnDrawIndexed(Handle, 6, 1, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    Begin(0);
    F->pfnDestroyResource(Handle, Input);
    F->pfnDrawIndexed(Handle, 6, 1, 0);
    CHECK(!Errors && !Step && !Slot);
    Begin(0);
    Initial.pSysMem = Long;
    Shape.TexelWidth = Shape.PhysicalWidth = sizeof(Long);
    Buffer.Usage = D3D10_DDI_USAGE_IMMUTABLE;
    F->pfnCreateResource(Handle, &Buffer, Input, Cookie);
    F->pfnIaSetIndexBuffer(Handle, Input, DXGI_FORMAT_R32_UINT, 4);
    F->pfnIaSetTopology(Handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    F->pfnDrawIndexed(Handle, 4, 0, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    Begin(0);
    F->pfnDrawIndexed(Handle, 8, 0, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    Begin(0);
    F->pfnDrawIndexed(Handle, 7, 8, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    Begin(0);
    CHECK(F->pfnDrawIndexedInstanced && F->pfnDrawInstanced);
    F->pfnDrawIndexedInstanced(Handle, 4, 0, 0, 0, 1);
    F->pfnDrawInstanced(Handle, 4, 0, 7, 1);
    CHECK(!Errors && !Step);
    F->pfnDrawIndexedInstanced(Handle, 4, 1, 0, 4, 1);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    Begin(0);
    F->pfnDrawInstanced(Handle, 4, 2, 7, 1);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SWSW"));
    Begin(0);
    F->pfnResourceUpdateSubresourceUP(Handle, Input, 0, NULL, Long, 0, 0, 0);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !Step);
    Begin(0);
    F->pfnIaSetIndexBuffer(Handle, Empty, DXGI_FORMAT_UNKNOWN, 0);
    F->pfnDrawIndexed(Handle, 0, MAXDWORD, 0);
    CHECK(!Errors && !Step);
    F->pfnDrawIndexed(Handle, 4, 0, 0);
    CHECK(!Errors && !Step);
    Begin(0);
    F->pfnDestroyResource(Handle, Input);
    CHECK(!Errors && !Slot);
    return 0;
}

static int
TestInvertDraw(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, UINT Pass)
{
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    BOOL *Gates[] = {&Driver->GraphicsReady, &Driver->InverseBlendReady};
    const BOOL Denied[] = {FALSE, 2};
    LG110_BLEND Blend;
    D3D10DDI_HBLENDSTATE Object = {&Blend};
    D3D10DDI_HRTBLENDSTATE Runtime = {&Blend};

    CHECK(!Errors && Driver->GraphicsReady && Driver->InverseBlendReady && !Driver->Bindings.Blend);
    if (Pass == InvertSolid)
    {
        for (UINT i = 0; i < 10; ++i)
        {
            D3D11_1_DDI_BLEND_DESC Desc = InvertDesc;
            D3D11_1_DDI_RENDER_TARGET_BLEND_DESC *Rt = Desc.RenderTarget;
            switch (i)
            {
                case 0: Rt->SrcBlend = D3D10_DDI_BLEND_ONE; break;
                case 1: Rt->DestBlend = D3D10_DDI_BLEND_INV_SRC_ALPHA; break;
                case 2: Rt->SrcBlendAlpha = D3D10_DDI_BLEND_ONE; break;
                case 3: Rt->DestBlendAlpha = D3D10_DDI_BLEND_INV_SRC_ALPHA; break;
                case 4: Rt->BlendOp = D3D10_DDI_BLEND_OP_SUBTRACT; break;
                case 5: Rt->BlendOpAlpha = D3D10_DDI_BLEND_OP_SUBTRACT; break;
                case 6: Rt->RenderTargetWriteMask = 7; break;
                case 7: Rt->LogicOpEnable = TRUE; break;
                case 8: Desc.AlphaToCoverageEnable = TRUE; break;
                case 9: Desc.IndependentBlendEnable = TRUE; break;
            }
            CHECK(!RejectBlend(F, Handle, &Desc));
        }
    }
    Begin(0);
    F->pfnCreateBlendState(Handle, &InvertDesc, Object, Runtime);
    CHECK(!Errors && Blend.Owner == Driver && Blend.Control == LG110_BLEND_INVERT);
    for (UINT i = 0; i < ARRAYSIZE(Gates); ++i)
    {
        for (UINT j = 0; j < ARRAYSIZE(Denied); ++j)
        {
            *Gates[i] = Denied[j];
            CHECK(!RejectBlend(F, Handle, &InvertDesc));
            F->pfnSetBlendState(Handle, Object, NULL, 0);
            CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Driver->Bindings.Blend &&
                  Driver->Bindings.SampleMask == MAXDWORD && !Step && !EventCount);
            Begin(0);
        }
        *Gates[i] = TRUE;
    }
    F->pfnSetBlendState(Handle, Object, NULL, MAXDWORD);
    CHECK(!Errors && Driver->Bindings.Blend == &Blend && Driver->Bindings.Blend->Control == LG110_BLEND_INVERT);
    Submission = Pass;
    Driver->GraphicsReady = FALSE;
    F->pfnDraw(Handle, 4, 0);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !Step && !EventCount && !Driver->Transfer.Busy);
    Driver->GraphicsReady = TRUE;
    for (UINT j = 0; j < ARRAYSIZE(Denied); ++j)
    {
        Begin(0);
        Driver->InverseBlendReady = Denied[j];
        F->pfnDraw(Handle, 4, 0);
        CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step && !EventCount && !Driver->Transfer.Busy);
    }
    Driver->InverseBlendReady = TRUE;
    Begin(0);
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    F->pfnDestroyBlendState(Handle, Object);
    CHECK(!Errors && !Driver->Bindings.Blend && !Blend.Owner);
    return 0;
}

static int
TestPipeline(D3DWDDM2_0DDI_DEVICEFUNCS *F, D3D10DDI_HDEVICE Handle, D3D10DDI_HRENDERTARGETVIEW View)
{
    static const UINT Brush[] = {
        0x40, 16, 0x04000059, 0x00208e46, 0, 70, 0x03000065, 0x001020f2, 0,
        0x06000036, 0x001020f2, 0, 0x00208e46, 0, 5, 0x0100003e
    };
    static const UINT Sample[] = {
        0x40, 25, 0x0300005a, 0x00106000, 2, 0x04001858, 0x00107000, 3, 0x5555,
        0x03000065, 0x001020f2, 0, 0x03001062, 0x00101032, 1, 0x09000045, 0x001020f2,
        0, 0x00101046, 1, 0x00107e46, 3, 0x00106000, 2, 0x0100003e
    };
    D3D11_1DDIARG_SIGNATURE_ENTRY2 Id = {D3D10_SB_NAME_VERTEX_ID, 0, 1, 0, 0, 0};
    D3D11_1DDIARG_SIGNATURE_ENTRY2 Varyings[] = {
        {D3D10_SB_NAME_POSITION, 0, 15, 0, 0, 0}, {0, 1, 3, 0, 0, 0}, {0, 1, 12, 0, 0, 0}
    };
    D3D11_1DDIARG_SIGNATURE_ENTRY2 Color = {0, 0, 15, 0, 0, 0};
    D3D11_1DDIARG_STAGE_IO_SIGNATURES VsIo = {{.pInputSignature = &Id}, 1, {.pOutputSignature = Varyings}, 3};
    D3D11_1DDIARG_STAGE_IO_SIGNATURES PsIo = {{.pInputSignature = Varyings}, 3, {.pOutputSignature = &Color}, 1};
    D3D10DDI_HRTSHADER Runtime = {&VsIo};
    D3D10DDI_HSHADER Vs, Ps;
    D3D10_DDI_VIEWPORT Viewport = {0, 0, 70, 9, 0, 1};
    D3D10DDI_HDEPTHSTENCILVIEW Depth = {0};
    D3D10DDI_HELEMENTLAYOUT Empty = {0};
    FLOAT State[70][4] = {{0, 0, 70, 9}, {70, 9}, [5] = {39.0f / 255, 81.0f / 255, 173.0f / 255, 1}};
    D3D10DDI_MIPINFO Shape = {sizeof(State), 1, 1, sizeof(State), 1, 1}, Mip = {70, 9, 1, 70, 9, 1};
    D3D11DDIARG_CREATERESOURCE Buffer = {0}, Texture = {0};
    LG110_RESOURCE *Slot = NULL, *TextureSlot = NULL;
    D3D10DDI_HRESOURCE Constants = {&Slot}, Input = {&TextureSlot};
    D3D10DDI_HRTRESOURCE Cookie = {Cookies};
    D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW SourceDesc = {0};
    D3D10DDI_HRTSHADERRESOURCEVIEW ViewRuntime = {&SourceDesc};
    LG110_SRV Source;
    D3D10DDI_HSHADERRESOURCEVIEW SourceView = {&Source};
    LG110_SAMPLER Sampler;
    D3D10DDI_HSAMPLER Filter = {&Sampler};
    D3D10_DDI_SAMPLER_DESC S = {0};
    D3D10DDI_HRTSAMPLER SamplerRuntime = {&S};
    D3DWDDM2_0DDI_RASTERIZER_DESC R = {0};
    LG110_RASTER_STATE Raster;
    D3D10DDI_HRASTERIZERSTATE Rs = {&Raster};
    D3D10DDI_HRTRASTERIZERSTATE RasterRuntime = {&R};
    RECT Scissor = {3, 2, 69, 8};
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    SIZE_T Size;
    Begin(0);
    CHECK(F->pfnCalcPrivateShaderSize && F->pfnCreatePixelShader && F->pfnCreateVertexShader && F->pfnDraw);
    Size = F->pfnCalcPrivateShaderSize(Handle, Quad, &VsIo);
    CHECK(Size && Size == F->pfnCalcPrivateShaderSize(Handle, Brush, &PsIo));
    Vs.pDrvPrivate = calloc(1, Size);
    Ps.pDrvPrivate = calloc(1, Size);
    CHECK(Vs.pDrvPrivate && Ps.pDrvPrivate);
    F->pfnCreateVertexShader(Handle, Quad, Vs, Runtime, &VsIo);
    F->pfnCreatePixelShader(Handle, Brush, Ps, Runtime, &PsIo);
    F->pfnVsSetShader(Handle, Vs);
    F->pfnPsSetShader(Handle, Ps);
    CHECK(!Errors && Driver->Bindings.VertexShader == Vs.pDrvPrivate && Driver->Bindings.PixelShader == Ps.pDrvPrivate);
    F->pfnVsSetShader(Handle, Ps);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && Driver->Bindings.VertexShader == Vs.pDrvPrivate);
    Begin(0);
    Buffer.pMipInfoList = &Shape;
    Buffer.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    Buffer.BindFlags = D3D10_DDI_BIND_CONSTANT_BUFFER;
    Buffer.MipLevels = Buffer.ArraySize = Buffer.SampleDesc.Count = 1;
    F->pfnCreateResource(Handle, &Buffer, Constants, Cookie);
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    F->pfnVsSetConstantBuffers(Handle, 0, 1, &Constants, NULL, NULL);
    F->pfnPsSetConstantBuffers(Handle, 0, 1, &Constants, NULL, NULL);
    F->pfnSetViewports(Handle, 1, 0, &Viewport);
    F->pfnSetRenderTargets(Handle, &View, 1, 0, Depth, NULL, NULL, 0, 0, 0, 0);
    F->pfnIaSetInputLayout(Handle, Empty);
    F->pfnIaSetTopology(Handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    CHECK(!Errors);
    F->pfnDraw(Handle, 3, 0);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step);
    Begin(0);
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Begin(0);
    F->pfnDraw(Handle, 4, 4);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW"));
    for (UINT Front = 0; Front < 2; ++Front)
    {
        for (UINT Cull = D3D10_DDI_CULL_NONE; Cull <= D3D10_DDI_CULL_BACK; ++Cull)
        {
            BOOL Visible = Cull == D3D10_DDI_CULL_NONE || (Cull == D3D10_DDI_CULL_FRONT) == Front;
            Begin(0);
            R.FillMode = D3D10_DDI_FILL_SOLID;
            R.CullMode = Cull;
            R.FrontCounterClockwise = Front;
            R.DepthClipEnable = TRUE;
            F->pfnCreateRasterizerState(Handle, &R, Rs, RasterRuntime);
            F->pfnSetRasterizerState(Handle, Rs);
            F->pfnDraw(Handle, 4, 0);
            CHECK(!Errors && Step == (Visible ? 3 : 0) && !strcmp(Trace, Visible ? "SW" : ""));
            F->pfnDestroyRasterizerState(Handle, Rs);
            CHECK(!Errors && !Driver->Bindings.Raster.State);
        }
    }
    ZeroMemory(&R, sizeof(R));
    CHECK(!TestInputLayout(F, Handle));
    CHECK(!TestIndexed(F, Handle, Constants));
    CHECK(!TestInputDraw(F, Handle, Vs));
    for (Submission = 15; Submission <= 16; ++Submission)
    {
        D3D11_1_DDI_BLEND_DESC Desc = {0};
        D3D11_1_DDI_RENDER_TARGET_BLEND_DESC *Rt = Desc.RenderTarget;
        LG110_BLEND Blend;
        D3D10DDI_HBLENDSTATE Object = {&Blend};
        D3D10DDI_HRTBLENDSTATE RuntimeBlend = {&Desc};
        Begin(0);
        Rt->RenderTargetWriteMask = 15;
        Rt->BlendEnable = TRUE;
        Rt->SrcBlend = Submission == 15 ? D3D10_DDI_BLEND_SRC_ALPHA : D3D10_DDI_BLEND_ONE;
        Rt->SrcBlendAlpha = D3D10_DDI_BLEND_ONE;
        Rt->BlendOp = Rt->BlendOpAlpha = D3D10_DDI_BLEND_OP_ADD;
        Rt->DestBlend = Rt->DestBlendAlpha = D3D10_DDI_BLEND_INV_SRC_ALPHA;
        F->pfnCreateBlendState(Handle, &Desc, Object, RuntimeBlend);
        F->pfnSetBlendState(Handle, Object, NULL, MAXDWORD);
        State[5][0] = 0.125f;
        State[5][3] = 0.375f;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        F->pfnDraw(Handle, 4, 0);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
        F->pfnDestroyBlendState(Handle, Object);
    }
    CHECK(!TestInvertDraw(F, Handle, InvertSolid));
    F->pfnDestroyShader(Handle, Ps);
    CHECK(!Driver->Bindings.PixelShader);
    PsIo.NumInputSignatureEntries = 2;
    F->pfnCreatePixelShader(Handle, Sample, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    Texture.pMipInfoList = &Mip;
    Texture.ResourceDimension = SourceDesc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Texture.MipLevels = Texture.ArraySize = Texture.SampleDesc.Count = 1;
    Texture.Format = SourceDesc.Format = DXGI_FORMAT_B8G8R8X8_UNORM;
    Texture.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    F->pfnCreateResource(Handle, &Texture, Input, Cookie);
    SourceDesc.hDrvResource = Input;
    SourceDesc.Tex2D.ArraySize = SourceDesc.Tex2D.MipLevels = 1;
    F->pfnCreateShaderResourceView(Handle, &SourceDesc, SourceView, ViewRuntime);
    F->pfnPsSetShaderResources(Handle, 3, 1, &SourceView);
    S.Filter = D3D10_DDI_FILTER_MIN_MAG_MIP_LINEAR;
    S.AddressU = S.AddressV = S.AddressW = D3D10_DDI_TEXTURE_ADDRESS_CLAMP;
    F->pfnCreateSampler(Handle, &S, Filter, SamplerRuntime);
    F->pfnPsSetSamplers(Handle, 2, 1, &Filter);
    R.FillMode = D3D10_DDI_FILL_SOLID;
    R.CullMode = D3D10_DDI_CULL_NONE;
    R.DepthClipEnable = R.ScissorEnable = TRUE;
    F->pfnCreateRasterizerState(Handle, &R, Rs, RasterRuntime);
    F->pfnSetRasterizerState(Handle, Rs);
    CHECK(!Errors);
    Begin(0);
    Submission = BgrxDraw;
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && !Step && !EventCount);
    F->pfnSetScissorRects(Handle, 1, 0, &Scissor);
    CHECK(Source.Image[3] == 0x9000032e);
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    F->pfnDestroyShaderResourceView(Handle, SourceView);
    F->pfnDestroyResource(Handle, Input);
    Texture.Format = SourceDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    F->pfnCreateResource(Handle, &Texture, Input, Cookie);
    F->pfnCreateShaderResourceView(Handle, &SourceDesc, SourceView, ViewRuntime);
    F->pfnPsSetShaderResources(Handle, 3, 1, &SourceView);
    CHECK(!Errors && Source.Image[3] == 0x90000f2e);
    Begin(0);
    Submission = 10;
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Begin(0);
    F->pfnDestroyShader(Handle, Ps);
    PsIo.NumInputSignatureEntries = 3;
    F->pfnCreatePixelShader(Handle, CopyPlain, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    F->pfnPsSetShaderResources(Handle, 0, 1, &SourceView);
    F->pfnPsSetSamplers(Handle, 0, 1, &Filter);
    CHECK(!Errors);
    Submission = 11;
    State[2][2] = 1;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Begin(0);
    Submission = 12;
    State[2][2] = 0;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Begin(0);
    Submission = 13;
    State[2][2] = 0.5f;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Begin(0);
    State[2][2] = 1;
    Submission = 17;
    State[0][2] = 69;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Begin(0);
    F->pfnDestroyShader(Handle, Vs);
    F->pfnCreateVertexShader(Handle, Layer, Vs, Runtime, &VsIo);
    F->pfnVsSetShader(Handle, Vs);
    State[0][2] = State[2][0] = 60;
    State[0][3] = State[2][1] = 7;
    State[17][0] = 4;
    State[17][1] = 1;
    State[17][2] = 70;
    State[17][3] = 9;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    Submission = 14;
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Begin(0);
    F->pfnDestroyShader(Handle, Vs);
    F->pfnDestroyShader(Handle, Ps);
    F->pfnCreateVertexShader(Handle, Visual, Vs, Runtime, &VsIo);
    F->pfnVsSetShader(Handle, Vs);
    F->pfnCreatePixelShader(Handle, BlurCopyPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    State[2][0] = 35;
    State[2][1] = 9;
    State[2][2] = 0.375f;
    State[52][0] = 2;
    State[53][1] = State[54][2] = State[55][3] = 1;
    State[12][0] = 0.25f;
    State[12][1] = 0.5f;
    State[12][2] = 0.125f;
    State[12][3] = 0.375f;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    CHECK(!Errors);
    Submission = 18;
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Begin(0);
    F->pfnDestroyShader(Handle, Ps);
    F->pfnCreatePixelShader(Handle, PointerPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    Submission = 19;
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    CHECK(!TestInvertDraw(F, Handle, InvertPointer));
    Begin(0);
    F->pfnDestroyShader(Handle, Ps);
    F->pfnCreatePixelShader(Handle, PictureLayerPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    Submission = 20;
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Begin(0);
    State[17][2] = 0;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    Submission = 21;
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Begin(0);
    F->pfnDestroyShader(Handle, Ps);
    F->pfnCreatePixelShader(Handle, BackdropPlainPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    State[4][0] = -8;
    State[4][1] = 4;
    State[4][2] = 1.f / 70;
    State[4][3] = 1.f / 9;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    Submission = 22;
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    Begin(0);
    F->pfnDestroyShader(Handle, Ps);
    F->pfnCreatePixelShader(Handle, CopyPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    State[12][2] = 0.5625f;
    State[12][3] = 0.625f;
    State[13][0] = 0.125f;
    State[13][1] = 0.0625f;
    State[13][2] = 0.1875f;
    State[13][3] = 0.125f;
    for (Submission = 23; Submission <= 26; ++Submission)
    {
        State[51][0] = Submission <= 24 ? 0.5f : 0;
        State[51][1] = 0.75f;
        State[51][2] = Submission & 1;
        State[51][3] = Submission <= 24;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        F->pfnDraw(Handle, 4, 0);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
        Begin(0);
    }
    F->pfnDestroyShader(Handle, Ps);
    F->pfnCreatePixelShader(Handle, FilterInnerPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    CHECK(!Errors);
    State[11][1] = 0.0625f;
    State[18][0] = 0.5f;
    State[19][0] = 0.1875f;
    State[19][1] = 1.5f;
    State[20][0] = 0.0625f;
    State[20][1] = 3.5f;
    for (Submission = 27; Submission <= 28; ++Submission)
    {
        State[11][2] = Submission == 27 ? 1 : 3;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        F->pfnDraw(Handle, 4, 0);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
        Begin(0);
    }
    State[11][2] = 34;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    F->pfnDraw(Handle, 4, 0);
    CHECK(Errors == 1 && !Step && !Driver->Transfer.Busy);
    Begin(0);
    F->pfnDestroyShader(Handle, Ps);
    F->pfnCreatePixelShader(Handle, FilterPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    CHECK(!Errors);
    State[11][2] = 3;
    for (Submission = 32; Submission <= 34; ++Submission)
    {
        State[8][0] = Submission != 32;
        State[11][0] = Submission == 33 ? 0.0625f : 0;
        State[11][1] = Submission == 33 ? 0 : 0.0625f;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        F->pfnDraw(Handle, 4, 0);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
        Begin(0);
    }
    State[11][0] = 0.0625f;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    F->pfnDraw(Handle, 4, 0);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step);
    Begin(0);
    F->pfnDestroyShader(Handle, Ps);
    F->pfnCreatePixelShader(Handle, WindowPlainPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    CHECK(!Errors);
    for (Submission = 29; Submission <= 31; ++Submission)
    {
        State[2][3] = Submission == 29 ? 0 : 8;
        State[4][2] = Submission == 31 ? 60 : 0;
        State[4][3] = 10;
        State[17][2] = Submission == 31 ? 70 : 0;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        F->pfnDraw(Handle, 4, 0);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
        Begin(0);
    }
    State[4][3] = 0;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && !Step && !EventCount);
    F->pfnDestroyShader(Handle, Ps);
    F->pfnCreatePixelShader(Handle, WindowPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    CHECK(!Errors);
    State[3][2] = 16;
    State[4][3] = 10;
    State[5][0] = 0.25f;
    State[5][1] = 0.5f;
    State[5][2] = 0.75f;
    State[5][3] = 1;
    State[6][0] = State[7][1] = State[8][3] = 1;
    State[9][0] = 0.5f;
    State[15][1] = 2;
    for (Submission = 35; Submission <= 39; ++Submission)
    {
        State[2][3] = Submission == 35 ? 0 : 8;
        State[17][2] = Submission == 35 ? 0 : 70;
        State[8][0] = Submission == 39 ? 2 : Submission == 37 || Submission == 38;
        State[8][1] = Submission == 37 || Submission == 38;
        State[8][2] = Submission == 36;
        State[9][2] = Submission != 35;
        State[9][3] = Submission == 37;
        State[51][0] = Submission == 37 ? 0.5f : 0;
        State[51][2] = State[51][3] = Submission == 37;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        F->pfnDraw(Handle, 4, 0);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
        Begin(0);
    }
    F->pfnDestroyShader(Handle, Ps);
    F->pfnDestroyShader(Handle, Vs);
    F->pfnCreateVertexShader(Handle, Quad, Vs, Runtime, &VsIo);
    F->pfnVsSetShader(Handle, Vs);
    F->pfnCreatePixelShader(Handle, ChromePS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    CHECK(!Errors);
    State[0][2] = 70;
    State[0][3] = 9;
    State[2][0] = State[2][1] = 0;
    State[3][0] = -8;
    State[3][1] = 4;
    State[3][2] = 52;
    State[3][3] = 14;
    for (Submission = 40; Submission <= 41; ++Submission)
    {
        State[2][3] = Submission == 40 ? 0 : 8;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        F->pfnDraw(Handle, 4, 0);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
        Begin(0);
    }
    State[3][2] = State[3][0];
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
    F->pfnDraw(Handle, 4, 0);
    CHECK(!Errors && !Step && !EventCount);
    F->pfnDestroyShader(Handle, Ps);
    F->pfnCreatePixelShader(Handle, BorderPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    CHECK(!Errors);
    State[3][1] = -4;
    State[3][2] = 70;
    for (Submission = 42; Submission <= 44; ++Submission)
    {
        State[2][3] = Submission == 42 ? 0 : 4;
        State[3][3] = Submission == 44 ? 2 : 18;
        F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, State, 0, 0, 0);
        F->pfnDraw(Handle, 4, 0);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
        Begin(0);
    }
    F->pfnDestroyShader(Handle, Ps);
    CHECK(Size == F->pfnCalcPrivateShaderSize(Handle, ProgressivePS, &PsIo));
    F->pfnCreatePixelShader(Handle, ProgressivePS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    CHECK(!Errors && Driver->Bindings.PixelShader == Ps.pDrvPrivate);
    CHECK(!TestProgressive(F, Handle, Constants));
    F->pfnDestroyShader(Handle, Ps);
    CHECK(Size == F->pfnCalcPrivateShaderSize(Handle, KawasePS, &PsIo));
    F->pfnCreatePixelShader(Handle, KawasePS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    CHECK(!Errors && Driver->Bindings.PixelShader == Ps.pDrvPrivate);
    CHECK(!TestKawase(F, Handle, Constants));
    F->pfnDestroyShader(Handle, Ps);
    CHECK(Size == F->pfnCalcPrivateShaderSize(Handle, BackdropPS, &PsIo));
    F->pfnCreatePixelShader(Handle, BackdropPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    CHECK(!Errors && Driver->Bindings.PixelShader == Ps.pDrvPrivate);
    CHECK(!TestBackdrop(F, Handle, Constants, FALSE));
    F->pfnDestroyResource(Handle, Input);
    F->pfnDestroyShaderResourceView(Handle, SourceView);
    CHECK(!Errors && !Driver->Bindings.Resources[0] && !strcmp(Trace, "FED"));
    Begin(0);
    F->pfnDraw(Handle, 4, 0);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step && !EventCount);
    Begin(0);
    UINT ZeroPixel = 0;
    D3D10_DDIARG_SUBRESOURCE_UP Blank = {&ZeroPixel, sizeof(ZeroPixel), 0};
    Mip = (D3D10DDI_MIPINFO){1, 1, 1, 1, 1, 1};
    Texture.pInitialDataUP = &Blank;
    memset(Staging[0], 0xcc, 8);
    F->pfnCreateResource(Handle, &Texture, Input, Cookie);
    F->pfnCreateShaderResourceView(Handle, &SourceDesc, SourceView, ViewRuntime);
    F->pfnPsSetShaderResources(Handle, 0, 1, &SourceView);
    CHECK(!Errors && !strcmp(Trace, "ARMLU") && !memcmp(Staging[0], &ZeroPixel, 4) && Staging[0][4] == 0xcc);
    Begin(0);
    CHECK(!TestBackdrop(F, Handle, Constants, TRUE));
    F->pfnDestroyShader(Handle, Ps);
    F->pfnDestroyShader(Handle, Vs);
    CHECK(Size == F->pfnCalcPrivateShaderSize(Handle, VisualPS, &PsIo));
    F->pfnCreateVertexShader(Handle, Visual, Vs, Runtime, &VsIo);
    F->pfnVsSetShader(Handle, Vs);
    F->pfnCreatePixelShader(Handle, VisualPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    CHECK(!Errors && Driver->Bindings.PixelShader == Ps.pDrvPrivate);
    LG110_SAMPLER Point;
    D3D10DDI_HSAMPLER Nearest = {&Point};
    S.Filter = D3D10_DDI_FILTER_MIN_MAG_MIP_POINT;
    F->pfnCreateSampler(Handle, &S, Nearest, SamplerRuntime);
    F->pfnPsSetSamplers(Handle, 1, 1, &Nearest);
    CHECK(!TestVisual(F, Handle, Constants, SourceView, TRUE));
    F->pfnDestroyResource(Handle, Input);
    F->pfnDestroyShaderResourceView(Handle, SourceView);
    Mip = (D3D10DDI_MIPINFO){70, 9, 1, 70, 9, 1};
    Texture.pInitialDataUP = NULL;
    F->pfnCreateResource(Handle, &Texture, Input, Cookie);
    F->pfnCreateShaderResourceView(Handle, &SourceDesc, SourceView, ViewRuntime);
    F->pfnPsSetShaderResources(Handle, 0, 1, &SourceView);
    CHECK(!Errors && !strcmp(Trace, "FEDARM"));
    Begin(0);
    CHECK(!TestVisual(F, Handle, Constants, SourceView, FALSE));
    F->pfnDestroySampler(Handle, Nearest);
    F->pfnDestroyShader(Handle, Ps);
    F->pfnDestroyShader(Handle, Vs);
    F->pfnCreateVertexShader(Handle, Quad, Vs, Runtime, &VsIo);
    F->pfnVsSetShader(Handle, Vs);
    CHECK(Size == F->pfnCalcPrivateShaderSize(Handle, ShadowPS, &PsIo));
    F->pfnCreatePixelShader(Handle, ShadowPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(Handle, Ps);
    FLOAT ShadowState[70][4] = {{0, 0, 70, 9}, {70, 9}};
    F->pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Constants, 0, NULL, ShadowState, 0, 0, 0);
    CHECK(!Errors && Driver->Bindings.PixelShader == Ps.pDrvPrivate);
    F->pfnDraw(Handle, 4, 0);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step && !EventCount);
    Begin(0);
    F->pfnDestroyResource(Handle, Input);
    F->pfnDestroyShaderResourceView(Handle, SourceView);
    F->pfnDestroySampler(Handle, Filter);
    CHECK(!Errors && !Driver->Bindings.Resources[0] && !Driver->Bindings.Samplers[0]);
    CHECK(!TestShadow(F, Handle, Constants));
    F->pfnDestroyResource(Handle, Constants);
    F->pfnDestroyRasterizerState(Handle, Rs);
    F->pfnDestroyShader(Handle, Vs);
    F->pfnDestroyShader(Handle, Ps);
    free(Vs.pDrvPrivate);
    free(Ps.pDrvPrivate);
    CHECK(!Errors && !Driver->Bindings.PixelShader && !Driver->Bindings.VertexShader && Driver->LiveResources == 1);
    Submission = 5;
    return 0;
}

static int
TestTiledResources(D3D10_2DDI_ADAPTERFUNCS *Adapter, D3D10DDI_HADAPTER Open, D3D10DDIARG_CREATEDEVICE *Create)
{
    D3DWDDM2_0DDI_DEVICEFUNCS *F = (D3DWDDM2_0DDI_DEVICEFUNCS *)Create->p11DeviceFuncs;
    D3D10DDI_HDEVICE Handle = Create->hDrvDevice;
    LG110_DEVICE *Driver = Handle.pDrvPrivate;
    LG110_RESOURCE *ASlot = NULL, *BSlot = NULL;
    D3D10DDI_HRESOURCE A = {(PVOID)&ASlot}, B = {(PVOID)&BSlot};
    D3D10DDI_HRTRESOURCE ARuntime = {Cookies}, BRuntime = {Cookies + 1};
    D3D10DDI_MIPINFO Mip = {70, 9, 1, 70, 9, 1};
    D3D11DDIARG_CREATERESOURCE Desc = {0};
    D3D10DDI_MAPPED_SUBRESOURCE Data = {0};
    D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW ViewDesc = {0};
    D3D10DDI_HRTRENDERTARGETVIEW RuntimeView = {Cookies + 1};
    PVOID Storage[2];
    D3D10DDI_HRENDERTARGETVIEW View = {(PVOID)Storage};
    FLOAT Color[] = {39.0f / 255, 81.0f / 255, 173.0f / 255, 1};
    UINT Pixels[9][73], Expected[LG110_LAYOUT_PAGE / 4];
    D3D10_DDIARG_SUBRESOURCE_UP Initial = {Pixels, sizeof(Pixels[0]), 0};
    D3D10_DDI_BOX Box = {1, 1, 0, 68, 8, 1};
    UINT X, Y;

    Desc.pMipInfoList = &Mip;
    Desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
    Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
    Begin(0);
    Reply.GraphicsReady = 2;
    Reply.InverseBlendReady = 1;
    CHECK(Adapter->pfnCreateDevice(Open, Create) == S_OK);
    CHECK(!Driver->GraphicsReady && !Driver->InverseBlendReady && !RejectBlend(F, Handle, &InvertDesc));
    F->pfnCreateResource(Handle, &Desc, B, BRuntime);
    CHECK(!Errors && BSlot && Surfaces[1].Kind == LG110_LAYOUT_BGRA8 && Surfaces[1].Pitch == 280);
    F->pfnDestroyResource(Handle, B);
    F->pfnDestroyDevice(Handle);
    CHECK(!Errors && !Driver->LiveResources && !Driver->PagingQueue);

    Begin(0);
    Reply.GraphicsReady = 1;
    Reply.InverseBlendReady = 2;
    CHECK(Adapter->pfnCreateDevice(Open, Create) == S_OK && Driver->GraphicsReady);
    CHECK(!Driver->InverseBlendReady && !RejectBlend(F, Handle, &InvertDesc));
    F->pfnDestroyDevice(Handle);
    CHECK(!Errors && !Driver->LiveResources && !Driver->PagingQueue);

    Begin(0);
    Reply.InverseBlendReady = 1;
    CHECK(Adapter->pfnCreateDevice(Open, Create) == S_OK && F->pfnDraw);
    CHECK(Driver->GraphicsReady && Driver->InverseBlendReady);
    Desc.TextureLayout = D3DWDDM2_0DDI_TL_ROW_MAJOR;
    F->pfnCreateResource(Handle, &Desc, B, BRuntime);
    CHECK(!Errors && BSlot && Surfaces[1].Kind == LG110_LAYOUT_BGRA8);
    F->pfnDestroyResource(Handle, B);
    Desc.TextureLayout = D3DWDDM2_0DDI_TL_UNDEFINED;
    Desc.BindFlags |= D3D10_DDI_BIND_SHADER_RESOURCE;
    Begin('K');
    F->pfnCreateResource(Handle, &Desc, B, BRuntime);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !BSlot && !Driver->LiveResources && !strcmp(Trace, "ARMKFED"));
    Begin('k');
    F->pfnCreateResource(Handle, &Desc, B, BRuntime);
    CHECK(Errors == 1 && !BSlot && !Sizes[4] && !Driver->LiveResources && !strcmp(Trace, "ARMKRMEqFED"));
    Begin(0);
    F->pfnCreateResource(Handle, &Desc, B, BRuntime);
    CHECK(!Errors && BSlot && Surfaces[1].Kind == LG110_LAYOUT_BGRA8 && Sizes[4] && !strcmp(Trace, "ARMKRM"));
    F->pfnDestroyResource(Handle, B);
    CHECK(!Errors && !Sizes[4] && !Driver->LiveResources);
    Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
    Begin('j');
    F->pfnCreateResource(Handle, &Desc, B, BRuntime);
    CHECK(Errors == 1 && LastError == E_FAIL && !BSlot && !Driver->LiveResources && !strcmp(Trace, "ARMFED"));
    Begin(0);
    F->pfnCreateResource(Handle, &Desc, B, BRuntime);
    CHECK(!Errors && BSlot && Surfaces[1].Kind == LG110_LAYOUT_TILED_BGRA8 && Surfaces[1].Pitch == 512);
    F->pfnDestroyResource(Handle, B);

    memset(Expected, 0xac, sizeof(Expected));
    memcpy(Staging[1], Expected, sizeof(Expected));
    for (Y = 0; Y < 9; ++Y)
        for (X = 0; X < 70; ++X)
            Expected[TileIndex(X, Y)] = Pixels[Y][X] = 1000 * (Y + 1) + X;
    Desc.pInitialDataUP = &Initial;
    Begin('L');
    F->pfnCreateResource(Handle, &Desc, B, BRuntime);
    CHECK(Errors == 1 && !BSlot && !Driver->LiveResources && !strcmp(Trace, "ARMLFED"));
    Begin(0);
    F->pfnCreateResource(Handle, &Desc, B, BRuntime);
    CHECK(!Errors && BSlot && !strcmp(Trace, "ARMLU") && !memcmp(Staging[1], Expected, sizeof(Expected)));
    Desc.pInitialDataUP = NULL;
    F->pfnCreateResource(Handle, &Desc, A, ARuntime);
    CHECK(!Errors && ASlot && Surfaces[0].Kind == LG110_LAYOUT_TILED_BGRA8);
    memset(Staging[0], 0xac, sizeof(Expected));
    Begin(0);
    F->pfnResourceCopy(Handle, A, B);
    CHECK(!Errors && !Step && !strcmp(Trace, "LLUU") && !memcmp(Staging[0], Expected, sizeof(Expected)));
    F->pfnDestroyResource(Handle, A);
    Desc.Usage = D3D10_DDI_USAGE_STAGING;
    Desc.MapFlags = LG110_CPU_ACCESS_READ | LG110_CPU_ACCESS_WRITE;
    Desc.BindFlags = 0;
    F->pfnCreateResource(Handle, &Desc, A, ARuntime);
    CHECK(!Errors && ASlot && Surfaces[0].Kind == LG110_LAYOUT_BGRA8 && Surfaces[0].Pitch == 512);
    Begin('L');
    F->pfnResourceCopy(Handle, A, B);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY);
    Begin(0);
    F->pfnStagingResourceMap(Handle, A, 0, D3D10_DDI_MAP_READWRITE, 0, &Data);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !Data.pData && !EventCount);
    Begin(0);
    F->pfnStagingResourceMap(Handle, A, 0, D3D10_DDI_MAP_WRITE, 0, &Data);
    CHECK(!Errors && Data.pData == Staging[0] && Data.DepthPitch == 9 * 512);
    memset(Data.pData, 0x4c, Data.DepthPitch);
    F->pfnStagingResourceUnmap(Handle, A, 0);
    F->pfnStagingResourceMap(Handle, A, 0, D3D10_DDI_MAP_READ, 0, &Data);
    CHECK(!Errors && Data.pData == Staging[0] && *(UINT *)Data.pData == 0x4c4c4c4c);
    F->pfnStagingResourceUnmap(Handle, A, 0);
    CHECK(!Errors && !strcmp(Trace, "LULU"));
    Begin(0);
    F->pfnResourceCopyRegion(Handle, B, 0, 4, 2, 0, A, 0, &Box, 0);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !EventCount);
    Begin('w');
    F->pfnResourceCopy(Handle, B, A);
    CHECK(Errors == 1 && !Locked[0] && !Locked[1] && !strcmp(Trace, "LLU"));
    Begin(0);
    F->pfnResourceCopyRegion(Handle, B, 0, 3, 2, 0, B, 0, &Box, 0);
    for (Y = 0; Y < 7; ++Y)
        for (X = 0; X < 67; ++X)
            Expected[TileIndex(X + 3, Y + 2)] = Pixels[Y + 1][X + 1];
    CHECK(!Errors && !strcmp(Trace, "LU") && !memcmp(Staging[1], Expected, sizeof(Expected)));
    F->pfnResourceCopyRegion(Handle, B, 0, 3, 1, 0, B, 0, &Box, 0);
    for (Y = 1; Y < 8; ++Y)
        for (X = 68; X > 1; --X)
            Expected[TileIndex(X + 1, Y)] = Expected[TileIndex(X - 1, Y)];
    CHECK(!Errors && !memcmp(Staging[1], Expected, sizeof(Expected)));
    F->pfnResourceUpdateSubresourceUP(Handle, B, 0, &Box, Pixels, sizeof(Pixels[0]), 0, 0);
    for (Y = 0; Y < 7; ++Y)
        for (X = 0; X < 67; ++X)
            Expected[TileIndex(X + 1, Y + 1)] = Pixels[Y][X];
    CHECK(!Errors && !Step && !memcmp(Staging[1], Expected, sizeof(Expected)));
    for (UINT Top = 0; Top < 4; ++Top)
        for (UINT Left = 0; Left < 4; ++Left)
            for (UINT Tail = 0; Tail < 8; ++Tail)
            {
                static const UINT Widths[] = {1, 3, 4, 7};
                UINT Right = Tail < 4 ? 64 + Tail : Left + Widths[Tail - 4];
                UINT Bottom = Tail < 4 ? 8 - Tail : Top + 4;
                D3D10_DDI_BOX Region = {Left, Top, 0, Right, Bottom, 1};
                UINT DestX = 3 - Left, DestY = 1;
                memset(Staging[0], 0x7d, sizeof(Expected));
                Begin(0);
                F->pfnResourceCopyRegion(Handle, A, 0, DestX, DestY, 0, B, 0, &Region, 0);
                CHECK(!Errors && !Step && !strcmp(Trace, "LLUU"));
                for (Y = 0; Y < 9; ++Y)
                    for (X = 0; X < 128; ++X)
                    {
                        BOOL In = X >= DestX && Y >= DestY && X - DestX < Right - Left && Y - DestY < Bottom - Top;
                        UINT Pixel = In ? Expected[TileIndex(X - DestX + Left, Y - DestY + Top)] : 0x7d7d7d7d;
                        CHECK(((UINT *)Staging[0])[Y * 128 + X] == Pixel);
                    }
            }
    Begin(0);
    memset(Staging[0], 0x7d, sizeof(Expected));
    F->pfnResourceCopy(Handle, A, B);
    F->pfnStagingResourceMap(Handle, A, 0, D3D10_DDI_MAP_READWRITE, 0, &Data);
    CHECK(!Errors && Data.pData == Staging[0] && Data.RowPitch == 512 && !Step);
    for (Y = 0; Y < 9; ++Y)
    {
        UINT *Row = (UINT *)((BYTE *)Data.pData + (SIZE_T)Y * Data.RowPitch);
        for (X = 0; X < 128; ++X)
            CHECK(Row[X] == (X < 70 ? Expected[TileIndex(X, Y)] : 0x7d7d7d7d));
        memcpy(Row, Pixels[Y], 70 * sizeof(UINT));
    }
    F->pfnStagingResourceUnmap(Handle, A, 0);
    F->pfnResourceCopyRegion(Handle, B, 0, 0, 0, 0, A, 0, &Box, 0);
    for (Y = 0; Y < 7; ++Y)
        for (X = 0; X < 67; ++X)
            Expected[TileIndex(X, Y)] = Pixels[Y + 1][X + 1];
    CHECK(!Errors && !Step && !memcmp(Staging[1], Expected, sizeof(Expected)));
    F->pfnDestroyResource(Handle, A);
    Desc.Usage = D3D10_DDI_USAGE_DEFAULT;
    Desc.MapFlags = 0;
    Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
    Desc.TextureLayout = D3DWDDM2_0DDI_TL_ROW_MAJOR;
    F->pfnCreateResource(Handle, &Desc, A, ARuntime);
    CHECK(!Errors && ASlot && Surfaces[0].Pitch == 280 && Surfaces[0].Kind == LG110_LAYOUT_BGRA8);
    F->pfnResourceCopy(Handle, A, B);
    CHECK(!Errors && !Step);
    for (Y = 0; Y < 9; ++Y)
        for (X = 0; X < 70; ++X)
            CHECK(((UINT *)Staging[0])[Y * 70 + X] == Expected[TileIndex(X, Y)]);
    F->pfnDestroyResource(Handle, A);
    ViewDesc.hDrvResource = B;
    ViewDesc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    ViewDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    ViewDesc.Tex2D.ArraySize = 1;
    F->pfnCreateRenderTargetView(Handle, &ViewDesc, View, RuntimeView);
    F->pfnDestroyResource(Handle, B);
    CHECK(!Errors && !BSlot && Driver->LiveResources == 1);
    Submission = 5;
    Begin(0);
    Fault = 1;
    F->pfnClearRenderTargetView(Handle, View, Color);
    CHECK(Errors == 1 && LastError == E_OUTOFMEMORY && !EventCount && !Driver->Transfer.Busy && !LastSignal);
    Begin(0);
    F->pfnClearRenderTargetView(Handle, View, Color);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver->Transfer.Busy);
    CHECK(!TestPipeline(F, Handle, View));
    CHECK(!TestCompletion(F, Handle));
    Begin('W');
    F->pfnClearRenderTargetView(Handle, View, Color);
    CHECK(Errors == 1 && Driver->Transfer.Busy && Driver->Signaled && !strcmp(Trace, "SW"));
    F->pfnDestroyRenderTargetView(Handle, View);
    CHECK(Errors == 2 && Driver->Retired && !Driver->LiveResources && !strcmp(Trace, "SWW"));
    Begin(0);
    F->pfnDestroyDevice(Handle);
    CHECK(!Errors && !Driver->Retired && !Driver->PagingQueue && !Driver->GraphicsReady && !strcmp(Trace, "WFEDfedYTX"));
    CHECK(!Driver->InverseBlendReady);
    Reply.InverseBlendReady = 0;
    Reply.GraphicsReady = 0;
    return 0;
}

static int
TestResources(void)
{
    static const struct
    {
        char Failure;
        const char *Order;
        HRESULT Error;
    } Cases[] = {
        {'A', "A", E_OUTOFMEMORY}, {'H', "AD", E_FAIL},
        {'R', "ARD", E_OUTOFMEMORY}, {'N', "ARD", E_FAIL}, {'P', "ARPED", E_FAIL},
        {'M', "ARPMED", D3DDDIERR_DEVICEREMOVED}, {'V', "ARPMED", E_FAIL},
        {'Z', "ARPMFED", E_FAIL}, {'Q', "ARPMQFED", E_FAIL}
    };
    D3DDDI_DEVICECALLBACKS Callbacks = {0};
    D3D10DDIARG_OPENADAPTER Open = {0};
    D3DDDI_ADAPTERCALLBACKS AdapterCallbacks = {0};
    D3D10_2DDI_ADAPTERFUNCS AdapterFunctions = {0};
    D3DWDDM2_0DDI_DEVICEFUNCS Functions = {0};
    D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS Layer = {0};
    D3D10DDIARG_CREATEDEVICE Create = {0};
    D3D11DDI_DEVICEFUNCS Legacy = {0};
    D3D10DDI_MIPINFO Mip = {1920, 1080, 1, 1920, 1080, 1};
    D3D11DDIARG_CREATERESOURCE Desc = {0};
    D3D10_DDI_BOX Box = {16, 21, 0, 656, 380, 1};
    LG110_DEVICE Driver = {0}, Other = {0};
    D3D10DDI_HDEVICE Handle = {&Driver}, Foreign = {&Other};
    LG110_RESOURCE *SrcSlot = NULL, *DstSlot = NULL;
    D3D10DDI_HRESOURCE Src = {&SrcSlot}, Dst = {&DstSlot};
    D3D10DDI_HRTRESOURCE SrcRuntime = {Cookies}, DstRuntime = {Cookies + 1};
    UINT Index;

    AdapterCallbacks.pfnQueryAdapterInfoCb = PrivateQuery;
    Open.hRTAdapter.handle = (HANDLE)53;
    Open.pAdapterCallbacks = &AdapterCallbacks;
    Open.pAdapterFuncs_2 = &AdapterFunctions;
    CHECK(OpenAdapter10_2(&Open) == S_OK);
    Driver.Adapter = Open.hAdapter;
    Legacy.pfnResourceCopyRegion = Lg110ResourceCopyRegion;
    Callbacks.pfnAllocateCb = Allocate;
    Callbacks.pfnMakeResidentCb = MakeResident;
    Callbacks.pfnMapGpuVirtualAddressCb = Map;
    Callbacks.pfnWaitForSynchronizationObjectFromCpuCb = WaitFence;
    Callbacks.pfnSignalSynchronizationObjectFromGpuCb = Signal;
    Callbacks.pfnLock2Cb = Lock;
    Callbacks.pfnUnlock2Cb = Unlock;
    Callbacks.pfnSubmitCommandCb = Submit;
    Callbacks.pfnFreeGpuVirtualAddressCb = FreeRange;
    Callbacks.pfnEvictCb = Evict;
    Callbacks.pfnDeallocateCb = Deallocate;
    Create.hDrvDevice = Handle;
    Create.hRTDevice.handle = &Device;
    Create.hRTCoreLayer.handle = &Core;
    Create.p11UMCallbacks = (const D3D11DDI_CORELAYER_DEVICECALLBACKS *)&Layer;
    Create.p11DeviceFuncs = (D3D11DDI_DEVICEFUNCS *)&Functions;
    Create.pKTCallbacks = &Callbacks;
    Create.Interface = NATIVE_WDDM20_INTERFACE;
    Create.Version = NATIVE_WDDM20_BUILD << 16;
    Begin(0);
    CHECK(Lg110OpenResources(&Create) == E_INVALIDARG && !EventCount);
    Layer.pfnSetErrorCb = SetError;
    Create.Interface = D3D11_0_DDI_INTERFACE_VERSION;
    CHECK(Lg110OpenResources(&Create) == DXGI_DDI_ERR_UNSUPPORTED && !EventCount);
    Create.Interface = NATIVE_WDDM20_INTERFACE;
    CHECK(Lg110OpenResources(&Create) == DXGI_DDI_ERR_UNSUPPORTED && !EventCount);
    Callbacks.pfnCreatePagingQueueCb = CreateQueue;
    Callbacks.pfnDestroyPagingQueueCb = DestroyQueue;
    Callbacks.pfnCreateSynchronizationObject2Cb = CreateFence;
    Callbacks.pfnDestroySynchronizationObjectCb = DestroyFence;
    Callbacks.pfnDestroyContextCb = DestroyVirtual;
    CHECK(Lg110OpenResources(&Create) == DXGI_DDI_ERR_UNSUPPORTED && !EventCount);
    Layer.pfnCreateContextVirtualCb = CreateVirtual;
    CHECK(Lg110OpenResources(&Create) == DXGI_DDI_ERR_UNSUPPORTED && !EventCount);
    AdapterMmu = TRUE;
    CHECK(FAILED(Lg110OpenResources(&Create)) && !EventCount);
    CopyMmu = TRUE;
    CopyNode = 3;
    CHECK(FAILED(Lg110OpenResources(&Create)) && !EventCount);
    CopyNode = 2;
    Callbacks.pfnDestroySynchronizationObjectCb = NULL;
    CHECK(Lg110OpenResources(&Create) == DXGI_DDI_ERR_UNSUPPORTED && !EventCount);
    Callbacks.pfnDestroySynchronizationObjectCb = DestroyFence;
    Callbacks.pfnCreateSynchronizationObject2Cb = NULL;
    CHECK(Lg110OpenResources(&Create) == DXGI_DDI_ERR_UNSUPPORTED && !EventCount);
    Callbacks.pfnCreateSynchronizationObject2Cb = CreateFence;
    Callbacks.pfnDestroyContextCb = NULL;
    CHECK(Lg110OpenResources(&Create) == DXGI_DDI_ERR_UNSUPPORTED && !EventCount);
    Callbacks.pfnDestroyContextCb = DestroyVirtual;
    Callbacks.pfnSignalSynchronizationObjectFromGpuCb = NULL;
    CHECK(Lg110OpenResources(&Create) == DXGI_DDI_ERR_UNSUPPORTED && !EventCount);
    Callbacks.pfnSignalSynchronizationObjectFromGpuCb = Signal;
    Begin('C');
    CHECK(Lg110OpenResources(&Create) == E_OUTOFMEMORY && !Driver.PagingQueue && !strcmp(Trace, "C"));
    Begin('B');
    CHECK(Lg110OpenResources(&Create) == E_FAIL && !Driver.PagingQueue && !strcmp(Trace, "CX"));
    {
        static const struct { char Fault; HRESULT Expected; const char *Order; } Failures[] = {
            {'V', E_OUTOFMEMORY, "CVX"}, {'v', E_FAIL, "CVX"}, {'K', E_OUTOFMEMORY, "CVKTX"},
            {'k', E_FAIL, "CVKTX"}, {'a', E_FAIL, "CVKTX"}, {'c', E_FAIL, "CVKYTX"}, {'g', E_FAIL, "CVKYTX"},
            {'I', E_OUTOFMEMORY, "CVKIYTX"}, {'J', E_OUTOFMEMORY, "CVKIJdYTX"}, {'G', E_FAIL, "CVKIJGedYTX"}
        };
        for (Index = 0; Index < ARRAYSIZE(Failures); ++Index)
        {
            Begin(Failures[Index].Fault);
            CHECK(Lg110OpenResources(&Create) == Failures[Index].Expected);
            CHECK(!strcmp(Trace, Failures[Index].Order) && !ContextLive && !FenceLive);
            CHECK(!Driver.Transfer.Context && !Driver.CopyFence && !Driver.PagingQueue && !Driver.PagingFence);
        }
    }
    Begin('r');
    CHECK(Lg110OpenResources(&Create) == E_FAIL && !strcmp(Trace, "CVKT"));
    CHECK(Driver.PagingQueue && ContextLive && !FenceLive && !Functions.pfnResourceCopy);
    CHECK(Lg110OpenResources(&Create) == E_INVALIDARG);
    Begin(0);
    CHECK(Lg110CloseResources(&Driver) == S_OK && !strcmp(Trace, "TX"));
    Begin(0);
    CHECK(!Functions.pfnCreateResource && !Functions.pfnResourceCopy && !Functions.pfnDestroyDevice);
    {
        D3D10DDIARG_CALCPRIVATEDEVICESIZE Size = {NATIVE_WDDM20_INTERFACE, NATIVE_WDDM20_BUILD << 16, 0};
        UINT32 Count = 0;
        UINT64 Version = 0;
        CHECK(!AdapterFunctions.pfnCalcPrivateDeviceSize(Open.hAdapter, &Size));
        CHECK(AdapterFunctions.pfnCreateDevice(Open.hAdapter, &Create) == DXGI_ERROR_UNSUPPORTED);
        PrivateResult = S_OK;
        CHECK(AdapterFunctions.pfnGetSupportedVersions(Open.hAdapter, &Count, NULL) == S_OK && Count == 1);
        CHECK(AdapterFunctions.pfnGetSupportedVersions(Open.hAdapter, &Count, &Version) == S_OK);
        CHECK(Version == (((UINT64)Size.Interface << 32) | Size.Version));
        CHECK(AdapterFunctions.pfnCalcPrivateDeviceSize(Open.hAdapter, &Size) == sizeof(Driver));
        memset(&Driver, 0xaa, sizeof(Driver));
        CHECK(AdapterFunctions.pfnCreateDevice(Open.hAdapter, &Create) == S_OK && !strcmp(Trace, "CVKIJG"));
        CHECK(Driver.Adapter.pDrvPrivate == Open.hAdapter.pDrvPrivate);
    }
    CHECK(Functions.pfnVsSetConstantBuffers && Functions.pfnPsSetConstantBuffers &&
          Functions.pfnDefaultConstantBufferUpdateSubresourceUP);
    CHECK(Functions.pfnCalcPrivateResourceSize && Functions.pfnCreateResource && Functions.pfnDestroyResource);
    CHECK(Functions.pfnResourceCopy && Functions.pfnResourceCopyRegion && Functions.pfnDestroyDevice && !Functions.pfnDraw);
    CHECK(Lg110OpenResources(&Create) == E_INVALIDARG && !strcmp(Trace, "CVKIJG"));
    CHECK(Driver.Transfer.Context == (HANDLE)61 && Driver.CopyFence == 72 && !Driver.CopyValue);
    CHECK(Driver.Transfer.Ib.Allocation == 1 && Driver.Transfer.Ib.Span.GpuVa == 0x100000 &&
          Driver.Transfer.Ib.Span.SizeBytes == sizeof(Ib));
    {
        BYTE Data[512] = {1};
        D3D10DDI_MIPINFO Shape = {512, 1, 1, 512, 1, 1};
        D3D10_DDIARG_SUBRESOURCE_UP Initial = {Data, 0, 0};
        D3D11DDIARG_CREATERESOURCE Buffer = {0};
        D3D10_DDI_BOX Region = {256, 0, 0, 272, 1, 1};
        UINT First = 16, Count = 16;
        LG110_CONSTANT_RANGE *Vs = Driver.Bindings.VertexConstants;
        LG110_CONSTANT_RANGE *Ps = Driver.Bindings.PixelConstants;
        Begin(0);
        Buffer.pMipInfoList = &Shape;
        Buffer.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
        Buffer.BindFlags = D3D10_DDI_BIND_CONSTANT_BUFFER;
        Buffer.MipLevels = Buffer.ArraySize = Buffer.SampleDesc.Count = 1;
        Buffer.pInitialDataUP = &Initial;
        Functions.pfnCreateResource(Handle, &Buffer, Src, SrcRuntime);
        Functions.pfnCreateResource(Handle, &Buffer, Dst, DstRuntime);
        CHECK(!Errors && SrcSlot && DstSlot && Driver.LiveResources == 2);
        Functions.pfnVsSetConstantBuffers(Handle, 0, 1, &Src, NULL, NULL);
        Functions.pfnPsSetConstantBuffers(Handle, 13, 1, &Dst, &First, &Count);
        CHECK(!Errors && Vs[0].Bytes == 512 && Ps[13].Bytes == 256 && Vs[0].Data[0] == 1);
        Data[0] = 77;
        Functions.pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Src, 0, &Region, Data, 0, 0, 0);
        CHECK(!Errors && Vs[0].Data[0] == 1 && Vs[0].Data[256] == 77 && !Ps[13].Data[0]);
        Functions.pfnResourceCopy(Handle, Dst, Src);
        CHECK(!Errors && Ps[13].Data[0] == 77);
        Functions.pfnDefaultConstantBufferUpdateSubresourceUP(Handle, Src, 0, NULL, Data, 0, 0, 0);
        CHECK(!Errors && Vs[0].Data[0] == 77 && !Vs[0].Data[256]);
        First = 1;
        Functions.pfnPsSetConstantBuffers(Handle, 13, 1, &Src, &First, &Count);
        CHECK(Errors == 1 && LastError == E_INVALIDARG && Ps[13].Data[0] == 77);
        Functions.pfnDestroyResource(Handle, Src);
        Functions.pfnDestroyResource(Handle, Dst);
        CHECK(!Vs[0].Data && !Ps[13].Data && !Driver.LiveResources && !EventCount);
    }
    Other.SetError = SetError;
    Other.Core.handle = &Core;
    Desc.pMipInfoList = &Mip;
    Desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
    Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    CHECK(Functions.pfnCalcPrivateResourceSize(Handle, &Desc) == sizeof(SrcSlot));
    Desc.ByteStride = 123;
    Begin(0);
    Functions.pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !EventCount && !SrcSlot);
    Desc.ByteStride = 0;
    Desc.BindFlags = D3D10_DDI_BIND_DEPTH_STENCIL;
    Begin(0);
    Functions.pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !EventCount && !SrcSlot);
    Desc.BindFlags = 0;
    Async = TRUE;
    for (Index = 0; Index < ARRAYSIZE(Cases); ++Index)
    {
        Begin(Cases[Index].Failure);
        Functions.pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
        CHECK(Errors == 1 && LastError == Cases[Index].Error && !SrcSlot && !Driver.Retired);
        CHECK(!strcmp(Trace, Cases[Index].Order));
    }
    Async = FALSE;
    {
        D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW ViewDesc = {0};
        D3D10DDI_HRTRENDERTARGETVIEW RuntimeView = {Cookies + 1};
        PVOID Storage[2];
        D3D10DDI_HRENDERTARGETVIEW View = {Storage};
        FLOAT Color[] = {39.0f / 255, 81.0f / 255, 173.0f / 255, 1};
        ViewDesc.hDrvResource = Dst;
        ViewDesc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
        ViewDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        ViewDesc.Tex2D.ArraySize = 1;
        CHECK(Functions.pfnCalcPrivateRenderTargetViewSize(Handle, &ViewDesc) == sizeof(Storage));
        Begin(0);
        Functions.pfnCreateResource(Handle, &Desc, Dst, DstRuntime);
        Functions.pfnCreateRenderTargetView(Handle, &ViewDesc, View, RuntimeView);
        CHECK(Errors == 1 && LastError == E_INVALIDARG && !Step);
        Functions.pfnDestroyResource(Handle, Dst);
        CHECK(!Driver.LiveResources && !strcmp(Trace, "ARMFED"));
        Begin(0);
        Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
        Functions.pfnCreateResource(Handle, &Desc, Dst, DstRuntime);
        Functions.pfnCreateRenderTargetView(Handle, &ViewDesc, View, RuntimeView);
        Functions.pfnDestroyResource(Handle, Dst);
        CHECK(!Errors && !DstSlot && Driver.LiveResources == 1 && !strcmp(Trace, "ARM"));
        CHECK(Lg110CloseResources(&Driver) == DXGI_ERROR_WAS_STILL_DRAWING);
        Submission = 0;
        Functions.pfnClearRenderTargetView(Handle, View, Color);
        CHECK(!Errors && Step == 3 && !strcmp(Trace, "ARMSW") && !Driver.Transfer.Busy);
        Functions.pfnDestroyRenderTargetView(Handle, View);
        CHECK(!Errors && !Driver.LiveResources && !strcmp(Trace, "ARMSWFED"));
        Desc.BindFlags = 0;
    }
    CHECK(Functions.pfnCalcPrivateShaderResourceViewSize && Functions.pfnCreateShaderResourceView &&
          Functions.pfnDestroyShaderResourceView && Functions.pfnPsSetShaderResources && Functions.pfnSetRenderTargets);
    CHECK(Functions.pfnCalcPrivateSamplerSize && Functions.pfnCreateSampler && Functions.pfnDestroySampler &&
          Functions.pfnPsSetSamplers && Functions.pfnCalcPrivateBlendStateSize && Functions.pfnCreateBlendState &&
          Functions.pfnDestroyBlendState && Functions.pfnSetBlendState);
    CHECK(Functions.pfnResourceReadAfterWriteHazard && Functions.pfnShaderResourceViewReadAfterWriteHazard);
    CHECK(!TestShaderViews(&Functions, Handle, Foreign, Desc));
    CHECK(!TestCompositionStates(&Functions, Handle, Foreign));
    CHECK(!TestBufferCopies(&Functions, Handle));
    CHECK(!TestCopies(&Functions, Handle, Desc));
    Begin(0);
    CHECK(Lg110CloseResources(&Driver) == S_OK && !strcmp(Trace, "fedYTX"));
    CHECK(Lg110OpenResources(&Create) == S_OK && !Driver.TransferError);
    CHECK(!TestUpload(&Functions, Handle, Foreign, Desc));
    Begin(0);
    CHECK(Lg110OpenResources(&Create) == S_OK && !strcmp(Trace, "CVKIJG"));
    CHECK(!TestStaging(&Functions, Handle, Foreign, Desc));
    Begin(0);
    CHECK(Lg110OpenResources(&Create) == S_OK && !strcmp(Trace, "CVKIJG"));
    Begin(0);
    Functions.pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    CHECK(!Errors && SrcSlot && !strcmp(Trace, "ARM"));
    Begin('F');
    Functions.pfnDestroyResource(Handle, Src);
    CHECK(Errors == 1 && LastError == E_FAIL && !SrcSlot && !Driver.LiveResources);
    CHECK(Driver.Retired && !strcmp(Trace, "F"));
    Begin('E');
    CHECK(Lg110CloseResources(&Driver) == E_FAIL && Driver.PagingQueue && Driver.Retired && !strcmp(Trace, "E"));
    Functions.pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    CHECK(Errors == 1 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !SrcSlot && !strcmp(Trace, "E"));
    Begin('D');
    CHECK(Lg110CloseResources(&Driver) == E_FAIL && Driver.PagingQueue && Driver.Retired && !strcmp(Trace, "ED"));
    Begin(0);
    CHECK(Lg110CloseResources(&Driver) == S_OK && !Driver.PagingQueue && !Driver.Retired && !strcmp(Trace, "DfedYTX"));
    Begin(0);
    CHECK(Lg110OpenResources(&Create) == S_OK && !strcmp(Trace, "CVKIJG"));
    CHECK(Driver.Transfer.Ib.Allocation == 1 && Driver.Transfer.Ib.Span.GpuVa == 0x100000 &&
          Driver.Transfer.Ib.Span.SizeBytes == sizeof(Ib));
    Functions.pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    CHECK(!Errors && SrcSlot && !strcmp(Trace, "CVKIJGARM"));
    Begin('E');
    Functions.pfnDestroyResource(Handle, Src);
    CHECK(Errors == 1 && LastError == E_FAIL && !SrcSlot && Driver.Retired && !strcmp(Trace, "FE"));
    Begin('E');
    CHECK(Lg110DrainResources(&Driver) == E_FAIL && Driver.Retired && !strcmp(Trace, "E"));
    Begin(0);
    CHECK(Lg110DrainResources(&Driver) == S_OK && !Driver.Retired && !strcmp(Trace, "ED"));
    CHECK(Lg110DrainResources(&Driver) == S_OK && !strcmp(Trace, "ED"));
    Async = TRUE;
    Begin(0);
    Functions.pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    CHECK(SrcSlot && !Errors && !strcmp(Trace, "ARPMQ"));
    Async = FALSE;
    Begin(0);
    Functions.pfnCreateResource(Handle, &Desc, Dst, DstRuntime);
    CHECK(DstSlot && !Errors && !strcmp(Trace, "ARM"));
    CHECK(Driver.LiveResources == 2 && Lg110CloseResources(&Driver) == DXGI_ERROR_WAS_STILL_DRAWING);
    Begin(0);
    Functions.pfnResourceCopy(Foreign, Dst, Src);
    Functions.pfnResourceCopy(Handle, Src, Src);
    Functions.pfnResourceCopyRegion(Handle, Dst, 1, 0, 0, 0, Src, 0, NULL, 0);
    Functions.pfnResourceCopyRegion(Handle, Dst, 0, 0, 0, 1, Src, 0, NULL, 0);
    Legacy.pfnResourceCopyRegion(Handle, Dst, 0, 0, 0, 0, Src, 1, NULL);
    CHECK(Errors == 5 && LastError == E_INVALIDARG && !Step && !EventCount);
    Functions.pfnResourceCopyRegion(Handle, Dst, 0, 0, 0, 0, Src, 0, NULL, 8);
    CHECK(Errors == 6 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step);
    Driver.CopyFence = Driver.PagingFence;
    Functions.pfnResourceCopy(Handle, Dst, Src);
    CHECK(Errors == 7 && LastError == DXGI_DDI_ERR_UNSUPPORTED && !Step);
    Driver.CopyFence = 72;
    Driver.Transfer.Busy = TRUE;
    Functions.pfnResourceCopy(Handle, Dst, Src);
    CHECK(Errors == 8 && LastError == DXGI_DDI_ERR_WASSTILLDRAWING && !Step);
    CHECK(Lg110DrainResources(&Driver) == DXGI_ERROR_WAS_STILL_DRAWING && !EventCount);
    CHECK(Driver.Transfer.Busy && !Driver.TransferError);
    Driver.Transfer.Busy = FALSE;
    Submission = 1;
    Begin(0);
    Functions.pfnResourceCopy(Handle, Dst, Src);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && !Driver.Transfer.Busy && LastSignal == 1);
    Begin('D');
    Functions.pfnDestroyResource(Handle, Src);
    CHECK(Errors == 1 && LastError == E_FAIL && !SrcSlot && Driver.Retired && !strcmp(Trace, "FED"));
    Begin(0);
    CHECK(Lg110DrainResources(&Driver) == S_OK && !Driver.Retired && !strcmp(Trace, "D"));
    Functions.pfnResourceCopy(Handle, Dst, Src);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !Step);
    Mip.PhysicalWidth = Mip.TexelWidth = 1024;
    Begin(0);
    Functions.pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    CHECK(!Errors && SrcSlot && !strcmp(Trace, "ARM"));
    Functions.pfnResourceCopy(Handle, Dst, Src);
    CHECK(Errors == 1 && LastError == E_INVALIDARG && !Step);
    Submission = 2;
    Begin(0);
    Legacy.pfnResourceCopyRegion(Handle, Dst, 0, 82, 95, 0, Src, 0, &Box);
    CHECK(!Errors && Step == 3 && !strcmp(Trace, "SW") && LastSignal == 2);
    Begin('W');
    Functions.pfnResourceCopyRegion(Handle, Dst, 0, 82, 95, 0, Src, 0, &Box, 0);
    CHECK(Errors == 1 && LastError == D3DDDIERR_DEVICEREMOVED && Driver.Transfer.Busy && LastSignal == 3);
    CHECK(!strcmp(Trace, "SW"));
    Begin('W');
    Functions.pfnResourceCopyRegion(Handle, Dst, 0, 82, 95, 0, Src, 0, &Box, 0);
    CHECK(Errors == 1 && !Step && !EventCount);
    Functions.pfnDestroyResource(Handle, Src);
    Functions.pfnDestroyResource(Handle, Dst);
    CHECK(!SrcSlot && !DstSlot && Driver.Retired && Errors == 3 && !strcmp(Trace, "WW"));
    Begin(0);
    CHECK(!Functions.pfnFlush(Handle, 0, 0) && !Driver.Retired && !Driver.Transfer.Busy);
    CHECK(Errors == 1 && LastError == D3DDDIERR_DEVICEREMOVED && !strcmp(Trace, "WFEDFED") && LastSignal == 3);
    CHECK(Lg110DrainResources(&Driver) == S_OK && !strcmp(Trace, "WFEDFED"));
    Begin('e');
    CHECK(Lg110CloseResources(&Driver) == E_FAIL && !strcmp(Trace, "fe") && Driver.Retired);
    CHECK(!Driver.Commands && !Driver.Transfer.Ib.Allocation && !Driver.Transfer.Ib.Span.GpuVa);
    Begin('d');
    CHECK(Lg110CloseResources(&Driver) == E_FAIL && !strcmp(Trace, "ed") && Driver.Retired);
    Begin('Y');
    CHECK(Lg110CloseResources(&Driver) == E_FAIL && !strcmp(Trace, "dY") && FenceLive && ContextLive);
    Begin('T');
    CHECK(Lg110CloseResources(&Driver) == E_FAIL && !strcmp(Trace, "YT") && !FenceLive && ContextLive);
    CHECK(!Driver.CopyFence && Driver.Transfer.Context && Driver.PagingQueue);
    Begin('X');
    CHECK(Lg110CloseResources(&Driver) == E_FAIL && Driver.PagingQueue && !strcmp(Trace, "TX"));
    Begin(0);
    CHECK(Lg110CloseResources(&Driver) == S_OK && !Driver.PagingQueue && !strcmp(Trace, "X"));

    Begin(0);
    CHECK(Lg110OpenResources(&Create) == S_OK && !Driver.CopyValue && !Driver.TransferError);
    CHECK(Driver.CopyFence == 72 && Driver.Transfer.Context == (HANDLE)61);
    CHECK(Driver.Transfer.Ib.Allocation == 1 && Driver.Transfer.Ib.Span.GpuVa == 0x100000 &&
          Driver.Transfer.Ib.Span.SizeBytes == sizeof(Ib));
    Functions.pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    Mip.PhysicalWidth = Mip.TexelWidth = 1920;
    Functions.pfnCreateResource(Handle, &Desc, Dst, DstRuntime);
    CHECK(!Errors && !strcmp(Trace, "CVKIJGARMARM"));
    Begin('S');
    Functions.pfnResourceCopyRegion(Handle, Dst, 0, 82, 95, 0, Src, 0, &Box, 0);
    CHECK(Errors == 1 && LastError == E_FAIL && Driver.Transfer.Busy && !Driver.Signaled && LastSignal == 1);
    FailAt = 0;
    Functions.pfnDestroyResource(Handle, Dst);
    Functions.pfnDestroyResource(Handle, Src);
    Functions.pfnDestroyDevice(Handle);
    CHECK(!Driver.PagingQueue && !Driver.Retired && !Driver.Transfer.Busy);
    CHECK(Errors == 1 && !strcmp(Trace, "SSWFEDFEDfedYTX") && LastSignal == 2);
    CHECK(!ContextLive && !FenceLive && !Driver.Transfer.Context && !Driver.CopyFence);
    Begin(0);
    CHECK(Lg110OpenResources(&Create) == S_OK);
    Functions.pfnCreateResource(Handle, &Desc, Src, SrcRuntime);
    Functions.pfnCreateResource(Handle, &Desc, Dst, DstRuntime);
    Begin(0);
    Fault = 3;
    Functions.pfnResourceCopy(Handle, Dst, Src);
    CHECK(Errors == 1 && LastError == D3DDDIERR_DEVICEREMOVED && !LastSignal && Step == 2);
    Functions.pfnDestroyResource(Handle, Src);
    CHECK(Driver.Retired && !strcmp(Trace, "B") && !LastSignal);
    Fault = 0;
    Functions.pfnDestroyResource(Handle, Dst);
    CHECK(!Driver.Retired && !strcmp(Trace, "BBFEDFED") && !LastSignal);
    Functions.pfnDestroyDevice(Handle);
    CHECK(!Driver.Commands && !Driver.PagingQueue && !strcmp(Trace, "BBFEDFEDfedYTX"));
    CHECK(!TestTiledResources(&AdapterFunctions, Open.hAdapter, &Create));
    CHECK(!TestDualResources(&AdapterFunctions, Open.hAdapter, &Create));
    CHECK(AdapterFunctions.pfnCloseAdapter(Open.hAdapter) == S_OK);
    return 0;
}

int main(void)
{
    if (TestAdapter() || TestChild() || TestTiledLayout() || TestTransfers() || TestResources())
        return 1;
    puts("LG110 adapter, virtual COPY context, monitored fence, staging Map/Unmap, Flush, BGRA8 initial data, "
         "UpdateSubresourceUP, pitched/overlapping copies, BGRA8 SRV/RTV hazards, PS samplers, OM blend, solid/PointerPS invert, "
         "TILED4 RTV, BGRX8 shared imports and sampling, R32G32_FLOAT uploads and copies, RECTLIST clear, QuadVS, LayerVS, SolidPS, CopyPlainPS, "
         "BorderPS, ProgressivePS, KawasePS, BackdropPS, VisualPS, ShadowPS, "
         "clipped Draw, linear readback, resource lifetime, D3D11 DDIs and KMD validation: PASS");
    return 0;
}
