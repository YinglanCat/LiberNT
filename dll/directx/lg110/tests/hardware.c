/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Verify LG110 draws, sharing and blending through the installed WDDM stack
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "../umd.h"
#include "../layout.h"
#include "../../d3dumdrt/d3dumdrt.h"
#include <dwmframe.h>
#include "quad.h"
#include "copyplain.h"
#include "windowplain.h"
#include "filter.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define REQUIRE(Test) do { if (!(Test)) { \
    printf("hardware.c:%d: %s failed\n", __LINE__, #Test); \
    if (Error == S_OK) Record(E_FAIL, #Test); \
    goto Cleanup; \
} } while (0)
#define CALL(Expression) do { Record((Expression), #Expression); REQUIRE(Error == S_OK); } while (0)
#define RUN(Table, Expression) do { (Table).Expression; if (Error != S_OK) { \
    printf("hardware.c:%d: %s failed\n", __LINE__, #Expression); goto Cleanup; \
} } while (0)
#define DDI(Expression) RUN(Producer.Ddi, Expression)
#define ALLOCATE(Object, Size) do { \
    SIZE_T Bytes_ = (Size); \
    REQUIRE(Error == S_OK && Bytes_); \
    (Object).pDrvPrivate = calloc(1, Bytes_); \
    if (!(Object).pDrvPrivate) { Record(E_OUTOFMEMORY, #Object); goto Cleanup; } \
} while (0)

typedef struct _TEST_DEVICE
{
    D3DKMT_HANDLE Kmt;
    HANDLE Runtime;
    D3DDDI_DEVICECALLBACKS Kernel;
    D3DWDDM2_0DDI_DEVICEFUNCS Ddi;
    D3D10DDI_HDEVICE Handle;
    BOOL Created;
} TEST_DEVICE;

static TEST_DEVICE Producer, Peer;
static __typeof__(&D3DUmdRtRegisterResource) RegisterResource;
static __typeof__(&D3DUmdRtReleaseResource) ReleaseResource;
static __typeof__(&D3DUmdRtAdoptResource) AdoptResource;
static __typeof__(&D3DUmdRtGetResourceHandles) GetResourceHandles;
static HRESULT Error;
static const char *FirstFailure;

static VOID
Record(HRESULT Status, const char *Operation)
{
    if (Status != S_OK)
    {
        printf("LG110 %s: %08x\n", Operation, (UINT)Status);
        if (Error == S_OK)
        {
            Error = Status;
            FirstFailure = Operation;
        }
    }
}

static HRESULT
KmtResult(NTSTATUS Status)
{
    if (Status == 0)
        return S_OK;
    return Status < 0 ? HRESULT_FROM_NT(Status) : E_FAIL;
}

static VOID APIENTRY
SetError(D3D10DDI_HRTCORELAYER Layer, HRESULT Status)
{
    if (Layer.handle == &Producer)
        Record(Status, "producer SetError");
    else if (Layer.handle == &Peer)
        Record(Status, "peer SetError");
    else
        Record(E_INVALIDARG, "SetError layer");
}

static HRESULT APIENTRY
Query(HANDLE Handle, const D3DDDICB_QUERYADAPTERINFO *Args)
{
    D3DKMT_QUERYADAPTERINFO Info = {0};
    if (!Handle || (ULONG_PTR)Handle > MAXDWORD || !Args)
        return E_INVALIDARG;
    Info.hAdapter = (D3DKMT_HANDLE)(ULONG_PTR)Handle;
    Info.Type = KMTQAITYPE_UMDRIVERPRIVATE;
    Info.pPrivateDriverData = Args->pPrivateDriverData;
    Info.PrivateDriverDataSize = Args->PrivateDriverDataSize;
    return KmtResult(D3DKMTQueryAdapterInfo(&Info));
}

static HRESULT APIENTRY
CreateContext(D3D10DDI_HRTCORELAYER Layer, D3DWDDM2_0DDICB_CREATECONTEXTVIRTUAL *Args)
{
    D3DDDICB_CREATECONTEXTVIRTUAL Request = {0};
    TEST_DEVICE *Side = Layer.handle;
    HRESULT Status;
    if ((Side != &Producer && Side != &Peer) || !Side->Runtime || !Args)
        return E_INVALIDARG;
    if (!Side->Kernel.pfnCreateContextVirtualCb)
        return E_NOINTERFACE;
    Request.NodeOrdinal = Args->NodeOrdinal;
    Request.EngineAffinity = Args->EngineAffinity;
    Request.Flags = Args->Flags;
    Request.pPrivateDriverData = Args->pPrivateDriverData;
    Request.PrivateDriverDataSize = Args->PrivateDriverDataSize;
    Status = Side->Kernel.pfnCreateContextVirtualCb(Side->Runtime, &Request);
    if (Status == S_OK)
        Args->hContext = Request.hContext;
    return Status;
}

enum { Target, Staging, Constants, Texture, Shared, Index16, Index32, ResourceCount };
enum { Width = 256, Height = 256, TexWidth = 128, TexHeight = 64, Left = 79, Top = 83 };
enum Readback { Solid, SourceBefore, Sampled, SourceAfter, Straight, PeerClear, Premultiplied,
                PlainWindow, DiscardWindow, RoundedWindow, MirrorX, MirrorY, IndexedClear };
static const D3D10_DDI_RECT WindowClip = {Left + 3, Top + 2, Left + 99, Top + 52};
static const FLOAT Capture[] = {Left + 16, Top + 8, 96, 48};
static const FLOAT Radius = 30, PlainAlpha = 0.6f, RoundedAlpha = 0.8f;
enum { CropX = 13, CropY = 7, CropWidth = 32, CropHeight = 16 };
static const D3D10_DDI_RECT FilterClips[] = {
    {Left - 2, Top - 1, Left + 7, Top + 5},
    {Left + 13, Top + 6, Left + 19, Top + 9},
    {Left + 25, Top + 11, Left + 34, Top + 18}
};

static const DWM_DX_SHARED_SURFACE_INFO SharedInfo = {
    DWM_DX_SURFACE_INFO_MAGIC, DWM_DX_SURFACE_INFO_VERSION_GPU, Width, Height, 0, DWM_DX_FORMAT_B8G8R8A8_UNORM
};

static UINT
Texel(UINT X, UINT Y)
{
    return ((0x40u + X) << 24) | ((2 * X + 1) << 16) | ((4 * Y + 2) << 8) | ((13 * X + 29 * Y) & 255);
}

static double
WindowCoverage(UINT X, UINT Y, enum Readback Kind)
{
    double OriginX = Capture[0] + (Kind == DiscardWindow ? TexWidth : 0);
    double HalfX = Capture[2] * 0.5, HalfY = Capture[3] * 0.5;
    double Rx = min(Radius, HalfX), Ry = min(Radius, HalfY);
    double Dx = fabs(X + 0.5 - OriginX - HalfX) - HalfX;
    double Dy = fabs(Y + 0.5 - Capture[1] - HalfY) - HalfY;
    double Distance = max(Dx, Dy);
    if (Dx + Rx > 0 && Dy + Ry > 0)
    {
        double U = (Dx + Rx) / Rx, V = (Dy + Ry) / Ry;
        double K0 = sqrt(U * U + V * V);
        double K1 = sqrt(U * U / (Rx * Rx) + V * V / (Ry * Ry));
        Distance = K0 * (K0 - 1) / max(K1, 1e-4);
    }
    return min(1.0, max(0.0, 0.5 - Distance));
}

static UINT
WindowPixel(UINT Sample, double Alpha)
{
    UINT Result = (UINT)(255 * Alpha + 0.5) << 24;
    for (UINT Shift = 0; Shift < 24; Shift += 8)
        Result |= (UINT)(((Sample >> Shift) & 255) * Alpha + 0.5) << Shift;
    return Result;
}

static UINT
FilterPixel(int X, int Y, BOOL Vertical)
{
    int Size = Vertical ? CropHeight : CropWidth;
    UINT Result = 0;
    /* At texel centers, 3.25 and one period + 5.5 split into weights 3:1 and 1:1; /17 avoids UNORM ties. */
    for (UINT Shift = 0; Shift < 32; Shift += 8)
    {
        UINT Sum = 5 * ((Texel(CropX + X, CropY + Y) >> Shift) & 255);
        for (int Sign = -1; Sign <= 1; Sign += 2)
            for (int Offset = 3; Offset <= 6; ++Offset)
            {
                int Tap = (Vertical ? Y : X) + Sign * Offset;
                int Edge = Tap < 0 ? -1 - Tap : Tap >= Size ? 2 * Size - 1 - Tap : Tap;
                UINT Color = Texel(CropX + (Vertical ? X : Edge), CropY + (Vertical ? Edge : Y));
                Sum += ((Color >> Shift) & 255) * (Offset == 3 ? 3 : 1);
            }
        Result |= ((Sum + 8) / 17) << Shift;
    }
    return Result;
}

static BOOL
ReadPixels(TEST_DEVICE *Side, D3D10DDI_HRESOURCE Stage, D3D10DDI_HRESOURCE Image, enum Readback Kind)
{
    static const char *const Names[] = {"solid target", "source before draw", "sampled target", "source after draw",
                                       "shared straight alpha", "shared peer clear", "shared premultiplied alpha",
                                       "WindowPlainPS opacity", "WindowPlainPS all discard", "WindowPlainPS clipped corners",
                                       "FilterPS mirror X", "FilterPS mirror Y", "DrawIndexed clear"};
    D3D10DDI_HDEVICE Device = Side->Handle;
    D3D10DDI_MAPPED_SUBRESOURCE Data = {0};
    BOOL Source = Kind == SourceBefore || Kind == SourceAfter;
    UINT Columns = Source ? TexWidth : Width, Rows = Source ? TexHeight : Height;
    UINT X, Y, Bad = 0;
    UINT Clipped = 0, Discarded = 0, Partial = 0, Full = 0, Filtered = 0;
    BOOL Mapped = FALSE, Passed = FALSE;

    if (Source)
        RUN(Side->Ddi, pfnResourceCopyRegion(Device, Stage, 0, 0, 0, 0, Image, 0, NULL, 0));
    else
        RUN(Side->Ddi, pfnResourceCopy(Device, Stage, Image));
    RUN(Side->Ddi, pfnStagingResourceMap(Device, Stage, 0, D3D10_DDI_MAP_READ, 0, &Data));
    Mapped = TRUE;
    REQUIRE(Data.pData && Data.RowPitch >= Width * sizeof(UINT) && !(Data.RowPitch % sizeof(UINT)) &&
            Data.RowPitch <= Data.DepthPitch / Height);
    for (Y = 0; Y < Rows; ++Y)
    {
        const UINT *Row = (const UINT *)((const BYTE *)Data.pData + (SIZE_T)Y * Data.RowPitch);
        for (X = 0; X < Columns; ++X)
        {
            UINT Expected;
            BOOL Inside = X >= Left && X < Left + TexWidth && Y >= Top && Y < Top + TexHeight;
            if (Source)
                Expected = Texel(X, Y);
            else if (Kind == IndexedClear)
                Expected = 0xff0000ff;
            else if (Kind == Straight)
                Expected = Inside ? 0xff5500aa : 0xff0000ff;
            else if (Kind == PeerClear)
                Expected = 0x99009900;
            else if (Kind == Premultiplied)
                Expected = Inside ? 0xbb006655 : 0x99009900;
            else if (Kind == Sampled && Inside)
                Expected = Texel(X - Left, Y - Top) | 0xff000000u;
            else if (Kind == MirrorX || Kind == MirrorY)
            {
                int U = (int)X - Left, V = (int)Y - Top;
                if ((U >= 0 && U < 7 && V >= 0 && V < 5) ||
                    (U >= 13 && U < 19 && V >= 6 && V < 9) ||
                    (U >= 25 && U < CropWidth && V >= 11 && V < CropHeight))
                {
                    Expected = FilterPixel(U, V, Kind == MirrorY);
                    ++Filtered;
                }
                else
                    Expected = 0xff0000ff;
            }
            else if (Kind >= PlainWindow && Kind <= RoundedWindow && Inside)
            {
                double Alpha = PlainAlpha;
                if (Kind == RoundedWindow && ((LONG)X < WindowClip.left || (LONG)X >= WindowClip.right ||
                                              (LONG)Y < WindowClip.top || (LONG)Y >= WindowClip.bottom))
                    ++Clipped;
                else if (Kind != PlainWindow)
                {
                    double Coverage = WindowCoverage(X, Y, Kind);
                    if (Coverage == 0)
                        ++Discarded;
                    else
                    {
                        if (Coverage < 1) ++Partial;
                        else ++Full;
                        Alpha = RoundedAlpha * Coverage;
                    }
                }
                Expected = WindowPixel(Texel(X - Left, Y - Top), Alpha);
            }
            else
                Expected = X >= 17 && X < 198 && Y >= 29 && Y < 116 ? 0xffff0000 : 0xff0000ff;
            if (Row[X] != Expected && ++Bad <= 4)
                printf("%s (%u,%u): %08x expected %08x\n", Names[Kind], X, Y, Row[X], Expected);
        }
    }
    printf("LG110 WDDM %s: %u/%u mismatched pixels\n", Names[Kind], Bad, Rows * Columns);
    if (Kind == MirrorX || Kind == MirrorY)
        REQUIRE(Filtered == 88);
    if (Kind == DiscardWindow || Kind == RoundedWindow)
    {
        printf("%s: %u clipped, %u discarded, %u partial, %u full\n", Names[Kind], Clipped, Discarded, Partial, Full);
        if (Kind == DiscardWindow)
            REQUIRE(Discarded == TexWidth * TexHeight);
        else
            REQUIRE(Clipped == 3392 && Discarded == 1366 && Partial == 90 && Full == 3344);
    }
    Passed = !Bad;
    if (Bad) Record(E_FAIL, Names[Kind]);
Cleanup:
    if (Mapped)
        Side->Ddi.pfnStagingResourceUnmap(Device, Stage, 0);
    return Passed && Error == S_OK;
}

static BOOL
OpenShared(D3D10DDI_HRESOURCE *Export, D3D10DDI_HRESOURCE *Import)
{
    D3DKMT_QUERYRESOURCEINFO QueryInfo = {0};
    D3DKMT_OPENRESOURCE Open = {0};
    D3DKMT_DESTROYALLOCATION Pending = {0};
    D3DDDI_OPENALLOCATIONINFO Allocation = {0};
    D3D10DDIARG_OPENRESOURCE Args = {0};
    DWM_DX_SHARED_SURFACE_INFO Info = {0};
    LG110_LAYOUT Layout = {0};
    BOOL Adopted = FALSE;

    REQUIRE(Peer.Ddi.pfnCalcPrivateOpenedResourceSize && Peer.Ddi.pfnOpenResource);
    QueryInfo.hDevice = Peer.Kmt;
    CALL(GetResourceHandles(Producer.Runtime, Export, NULL, &QueryInfo.hGlobalShare));
    REQUIRE(QueryInfo.hGlobalShare);
    CALL(KmtResult(D3DKMTQueryResourceInfo(&QueryInfo)));
    REQUIRE(QueryInfo.NumAllocations == 1 && QueryInfo.PrivateRuntimeDataSize == sizeof(Info) &&
            !QueryInfo.ResourcePrivateDriverDataSize && QueryInfo.TotalPrivateDriverDataSize == sizeof(Layout));
    Open.hDevice = Peer.Kmt;
    Open.hGlobalShare = QueryInfo.hGlobalShare;
    Open.NumAllocations = 1;
    Open.pOpenAllocationInfo = &Allocation;
    Open.pPrivateRuntimeData = &Info;
    Open.PrivateRuntimeDataSize = sizeof(Info);
    Open.pTotalPrivateDriverDataBuffer = &Layout;
    Open.TotalPrivateDriverDataBufferSize = sizeof(Layout);
    CALL(KmtResult(D3DKMTOpenResource(&Open)));
    Pending.hDevice = Peer.Kmt;
    Pending.hResource = Open.hResource;
    REQUIRE(Open.hResource && Open.NumAllocations == 1 && Allocation.hAllocation &&
            Open.PrivateRuntimeDataSize == sizeof(Info) && !memcmp(&Info, &SharedInfo, sizeof(Info)) &&
            !Open.ResourcePrivateDriverDataSize && Open.TotalPrivateDriverDataBufferSize == sizeof(Layout) &&
            Allocation.pPrivateDriverData == &Layout && Allocation.PrivateDriverDataSize == sizeof(Layout) &&
            Lg110ValidLayout(&Layout) && Layout.Kind == LG110_LAYOUT_BGRA8 && Layout.Width == Width && Layout.Height == Height);
    Args.NumAllocations = Open.NumAllocations;
    Args.pOpenAllocationInfo = &Allocation;
    Args.hKMResource.handle = Open.hResource;
    ALLOCATE(*Import, Peer.Ddi.pfnCalcPrivateOpenedResourceSize(Peer.Handle, &Args));
    CALL(AdoptResource(Peer.Runtime, Import, Open.hResource, Open.hGlobalShare, Allocation.hAllocation));
    Adopted = TRUE;
    Pending.hResource = 0;
    RUN(Peer.Ddi, pfnOpenResource(Peer.Handle, &Args, *Import, (D3D10DDI_HRTRESOURCE){Import}));
    return TRUE;
Cleanup:
    if (Pending.hResource) Record(KmtResult(D3DKMTDestroyAllocation(&Pending)), "D3DKMTDestroyAllocation");
    if (Adopted) Record(ReleaseResource(Peer.Runtime, Import), "peer release failed import");
    free(Import->pDrvPrivate);
    Import->pDrvPrivate = NULL;
    return FALSE;
}

static BOOL
BlendRect(D3D10DDI_HRESOURCE Buffer, FLOAT State[][4], BOOL Premultiply)
{
    const FLOAT Factors[4] = {1, 1, 1, 1};
    D3D11_1_DDI_BLEND_DESC Desc = {0};
    D3D11_1_DDI_RENDER_TARGET_BLEND_DESC *Rt = Desc.RenderTarget;
    D3D10DDI_HDEVICE Device = Producer.Handle;
    D3D10DDI_HBLENDSTATE Blend = {0};
    BOOL Live = FALSE, Passed = FALSE;

    Rt->BlendEnable = TRUE;
    Rt->RenderTargetWriteMask = 0xf;
    Rt->SrcBlend = Premultiply ? D3D10_DDI_BLEND_ONE : D3D10_DDI_BLEND_SRC_ALPHA;
    Rt->SrcBlendAlpha = D3D10_DDI_BLEND_ONE;
    Rt->DestBlend = Rt->DestBlendAlpha = D3D10_DDI_BLEND_INV_SRC_ALPHA;
    Rt->BlendOp = Rt->BlendOpAlpha = D3D10_DDI_BLEND_OP_ADD;
    ALLOCATE(Blend, Producer.Ddi.pfnCalcPrivateBlendStateSize(Device, &Desc));
    DDI(pfnCreateBlendState(Device, &Desc, Blend, (D3D10DDI_HRTBLENDSTATE){&Blend}));
    Live = TRUE;
    DDI(pfnSetBlendState(Device, Blend, Factors, MAXDWORD));
    State[5][0] = Premultiply ? 0 : 1;
    State[5][1] = 0;
    State[5][2] = Premultiply ? 1.0f / 3 : 0;
    State[5][3] = 1.0f / 3;
    DDI(pfnDefaultConstantBufferUpdateSubresourceUP(Device, Buffer, 0, NULL, State, 0, 0, 0));
    DDI(pfnDraw(Device, 4, 0));
    DDI(pfnSetBlendState(Device, (D3D10DDI_HBLENDSTATE){0}, Factors, MAXDWORD));
    REQUIRE(Producer.Ddi.pfnFlush(Device, 0, 0) && Error == S_OK);
    Passed = TRUE;
Cleanup:
    if (Live) Producer.Ddi.pfnDestroyBlendState(Device, Blend);
    free(Blend.pDrvPrivate);
    return Passed && Error == S_OK;
}

static BOOL
SharedBlend(D3D10DDI_HRESOURCE *Resources, D3D10DDI_HSHADER Brush, FLOAT State[][4])
{
    D3D10DDI_HDEVICE Device = Producer.Handle;
    D3D10DDI_HRESOURCE Import = {0}, Stage = {0};
    D3D10DDI_MIPINFO Image = {Width, Height, 1, Width, Height, 1};
    D3D11DDIARG_CREATERESOURCE Desc = {0};
    D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW ViewDesc = {0};
    D3D10DDI_HRENDERTARGETVIEW View = {0}, PeerView = {0};
    FLOAT Blue[] = {0, 0, 1, 1}, Green[] = {0, 0.6f, 0, 0.6f};
    BOOL Imported = FALSE, Registered = FALSE, StageLive = FALSE, ViewLive = FALSE, PeerViewLive = FALSE;
    BOOL Passed = FALSE;

    REQUIRE(Peer.Ddi.pfnCalcPrivateResourceSize && Peer.Ddi.pfnCreateResource &&
            Peer.Ddi.pfnDestroyResource && Peer.Ddi.pfnResourceCopy && Peer.Ddi.pfnStagingResourceMap &&
            Peer.Ddi.pfnStagingResourceUnmap && Peer.Ddi.pfnCalcPrivateRenderTargetViewSize &&
            Peer.Ddi.pfnCreateRenderTargetView && Peer.Ddi.pfnDestroyRenderTargetView && Peer.Ddi.pfnClearRenderTargetView);
    REQUIRE(Peer.Ddi.pfnFlush && Producer.Ddi.pfnFlush &&
            Producer.Ddi.pfnCalcPrivateBlendStateSize && Producer.Ddi.pfnCreateBlendState &&
            Producer.Ddi.pfnSetBlendState && Producer.Ddi.pfnDestroyBlendState);
    REQUIRE(OpenShared(&Resources[Shared], &Import));
    Imported = TRUE;
    Desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Desc.pMipInfoList = &Image;
    Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
    Desc.Usage = D3D10_DDI_USAGE_STAGING;
    Desc.MapFlags = LG110_CPU_ACCESS_READ;
    ALLOCATE(Stage, Peer.Ddi.pfnCalcPrivateResourceSize(Peer.Handle, &Desc));
    CALL(RegisterResource(Peer.Runtime, &Stage, (D3DKMT_CREATEALLOCATIONFLAGS){0}, NULL, 0));
    Registered = TRUE;
    RUN(Peer.Ddi, pfnCreateResource(Peer.Handle, &Desc, Stage, (D3D10DDI_HRTRESOURCE){&Stage}));
    StageLive = TRUE;
    ViewDesc.hDrvResource = Resources[Shared];
    ViewDesc.Format = Desc.Format;
    ViewDesc.ResourceDimension = Desc.ResourceDimension;
    ViewDesc.Tex2D.ArraySize = 1;
    ALLOCATE(View, Producer.Ddi.pfnCalcPrivateRenderTargetViewSize(Device, &ViewDesc));
    DDI(pfnCreateRenderTargetView(Device, &ViewDesc, View, (D3D10DDI_HRTRENDERTARGETVIEW){&View}));
    ViewLive = TRUE;
    ViewDesc.hDrvResource = Import;
    ALLOCATE(PeerView, Peer.Ddi.pfnCalcPrivateRenderTargetViewSize(Peer.Handle, &ViewDesc));
    RUN(Peer.Ddi, pfnCreateRenderTargetView(Peer.Handle, &ViewDesc, PeerView, (D3D10DDI_HRTRENDERTARGETVIEW){&PeerView}));
    PeerViewLive = TRUE;
    DDI(pfnSetRenderTargets(Device, &View, 1, 0, (D3D10DDI_HDEPTHSTENCILVIEW){0}, NULL, NULL, 0, 0, 0, 0));
    DDI(pfnPsSetShader(Device, Brush));
    DDI(pfnClearRenderTargetView(Device, View, Blue));
    REQUIRE(BlendRect(Resources[Constants], State, FALSE));
    REQUIRE(ReadPixels(&Peer, Stage, Import, Straight));
    RUN(Peer.Ddi, pfnClearRenderTargetView(Peer.Handle, PeerView, Green));
    REQUIRE(Peer.Ddi.pfnFlush(Peer.Handle, 0, 0) && Error == S_OK);
    REQUIRE(ReadPixels(&Producer, Resources[Staging], Resources[Shared], PeerClear));
    REQUIRE(BlendRect(Resources[Constants], State, TRUE));
    Passed = ReadPixels(&Peer, Stage, Import, Premultiplied);
Cleanup:
    if (PeerViewLive) Peer.Ddi.pfnDestroyRenderTargetView(Peer.Handle, PeerView);
    if (ViewLive) Producer.Ddi.pfnDestroyRenderTargetView(Device, View);
    free(PeerView.pDrvPrivate);
    free(View.pDrvPrivate);
    if (StageLive) Peer.Ddi.pfnDestroyResource(Peer.Handle, Stage);
    if (Registered) Record(ReleaseResource(Peer.Runtime, &Stage), "peer release staging");
    free(Stage.pDrvPrivate);
    if (Imported)
    {
        Peer.Ddi.pfnDestroyResource(Peer.Handle, Import);
        Record(ReleaseResource(Peer.Runtime, &Import), "peer release import");
        free(Import.pDrvPrivate);
    }
    return Passed && Error == S_OK;
}

static BOOL
DrawFilters(D3D10DDI_HRESOURCE *Resources, D3D10DDI_HRENDERTARGETVIEW View, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *Io)
{
    const D3DWDDM2_0DDI_DEVICEFUNCS *Ddi = &Producer.Ddi;
    D3D10DDI_HDEVICE Device = Producer.Handle;
    D3D10DDI_HSHADER Shader = {0};
    D3D10DDI_HSAMPLER Linear = {0};
    D3D10_DDI_SAMPLER_DESC Desc = {0};
    FLOAT Blue[] = {0, 0, 1, 1};
    FLOAT State[70][4] = {
        {Left, Top, Left + CropWidth, Top + CropHeight}, {Width, Height},
        [8] = {1}, [11] = {0, 0, 3},
        [12] = {(FLOAT)CropWidth / TexWidth, (FLOAT)CropHeight / TexHeight,
                (CropX + CropWidth - 0.5f) / TexWidth, (CropY + CropHeight - 0.5f) / TexHeight},
        [13] = {(FLOAT)CropX / TexWidth, (FLOAT)CropY / TexHeight, (CropX + 0.5f) / TexWidth, (CropY + 0.5f) / TexHeight},
        [18] = {5.f / 17}, [19] = {4.f / 17, 3.25f}, [20] = {2.f / 17}
    };
    BOOL ShaderLive = FALSE, SamplerLive = FALSE, Passed = FALSE;

    ALLOCATE(Shader, Ddi->pfnCalcPrivateShaderSize(Device, FilterPS, Io));
    DDI(pfnCreatePixelShader(Device, FilterPS, Shader, (D3D10DDI_HRTSHADER){&Shader}, Io));
    ShaderLive = TRUE;
    Desc.Filter = D3D10_DDI_FILTER_MIN_MAG_MIP_LINEAR;
    Desc.AddressU = Desc.AddressV = Desc.AddressW = D3D10_DDI_TEXTURE_ADDRESS_CLAMP;
    ALLOCATE(Linear, Ddi->pfnCalcPrivateSamplerSize(Device, &Desc));
    DDI(pfnCreateSampler(Device, &Desc, Linear, (D3D10DDI_HRTSAMPLER){&Linear}));
    SamplerLive = TRUE;
    DDI(pfnPsSetShader(Device, Shader));
    DDI(pfnPsSetSamplers(Device, 0, 1, &Linear));
    for (UINT Axis = 0; Axis < 2; ++Axis)
    {
        printf("LG110 WDDM FilterPS mirror %c: %u scissor draws\n", Axis ? 'Y' : 'X', (UINT)ARRAYSIZE(FilterClips));
        State[11][0] = Axis ? 0 : 1.f / TexWidth;
        State[11][1] = Axis ? 1.f / TexHeight : 0;
        State[20][1] = 2 * (Axis ? CropHeight : CropWidth) + 5.5f;
        DDI(pfnDefaultConstantBufferUpdateSubresourceUP(Device, Resources[Constants], 0, NULL, State, 0, 0, 0));
        DDI(pfnClearRenderTargetView(Device, View, Blue));
        for (UINT i = 0; i < ARRAYSIZE(FilterClips); ++i)
        {
            DDI(pfnSetScissorRects(Device, 1, 0, &FilterClips[i]));
            DDI(pfnDraw(Device, 4, 0));
        }
        REQUIRE(ReadPixels(&Producer, Resources[Staging], Resources[Target], Axis ? MirrorY : MirrorX));
    }
    Passed = TRUE;
Cleanup:
    if (SamplerLive) Ddi->pfnDestroySampler(Device, Linear);
    if (ShaderLive) Ddi->pfnDestroyShader(Device, Shader);
    free(Linear.pDrvPrivate);
    free(Shader.pDrvPrivate);
    return Passed && Error == S_OK;
}

static BOOL
DrawWindowsAndFilters(D3D10DDI_HRESOURCE *Resources, D3D10DDI_HRENDERTARGETVIEW View,
                      FLOAT State[][4], const D3D11_1DDIARG_STAGE_IO_SIGNATURES *Io)
{
    const D3DWDDM2_0DDI_DEVICEFUNCS *Ddi = &Producer.Ddi;
    D3D10DDI_HDEVICE Device = Producer.Handle;
    D3D10DDI_HSHADER Shader = {0};
    D3D10DDI_HRASTERIZERSTATE Raster = {0};
    D3DWDDM2_0DDI_RASTERIZER_DESC Desc = {0};
    BOOL ShaderLive = FALSE, RasterLive = FALSE, Passed = FALSE;

    REQUIRE(Ddi->pfnCalcPrivateRasterizerStateSize && Ddi->pfnCreateRasterizerState && Ddi->pfnSetRasterizerState &&
            Ddi->pfnSetScissorRects && Ddi->pfnDestroyRasterizerState);
    ALLOCATE(Shader, Ddi->pfnCalcPrivateShaderSize(Device, WindowPlainPS, Io));
    DDI(pfnCreatePixelShader(Device, WindowPlainPS, Shader, (D3D10DDI_HRTSHADER){&Shader}, Io));
    ShaderLive = TRUE;
    DDI(pfnPsSetShader(Device, Shader));
    State[2][0] = TexWidth;
    State[2][1] = TexHeight;
    State[2][2] = PlainAlpha;
    State[2][3] = 0;
    DDI(pfnDefaultConstantBufferUpdateSubresourceUP(Device, Resources[Constants], 0, NULL, State, 0, 0, 0));
    DDI(pfnDraw(Device, 4, 0));
    REQUIRE(ReadPixels(&Producer, Resources[Staging], Resources[Target], PlainWindow));

    /* Keep the quad visible but put the capture rectangle beyond every lane. */
    State[2][2] = RoundedAlpha;
    State[2][3] = Radius;
    memcpy(State[4], Capture, sizeof(Capture));
    State[4][0] += TexWidth;
    DDI(pfnDefaultConstantBufferUpdateSubresourceUP(Device, Resources[Constants], 0, NULL, State, 0, 0, 0));
    DDI(pfnDraw(Device, 4, 0));
    REQUIRE(ReadPixels(&Producer, Resources[Staging], Resources[Target], DiscardWindow));

    Desc.FillMode = D3D10_DDI_FILL_SOLID;
    Desc.CullMode = D3D10_DDI_CULL_NONE;
    Desc.DepthClipEnable = Desc.ScissorEnable = TRUE;
    ALLOCATE(Raster, Ddi->pfnCalcPrivateRasterizerStateSize(Device, &Desc));
    DDI(pfnCreateRasterizerState(Device, &Desc, Raster, (D3D10DDI_HRTRASTERIZERSTATE){&Raster}));
    RasterLive = TRUE;
    DDI(pfnSetRasterizerState(Device, Raster));
    DDI(pfnSetScissorRects(Device, 1, 0, &WindowClip));
    State[4][0] = Capture[0];
    DDI(pfnDefaultConstantBufferUpdateSubresourceUP(Device, Resources[Constants], 0, NULL, State, 0, 0, 0));
    DDI(pfnDraw(Device, 4, 0));
    REQUIRE(ReadPixels(&Producer, Resources[Staging], Resources[Target], RoundedWindow));
    REQUIRE(DrawFilters(Resources, View, Io));
    DDI(pfnSetScissorRects(Device, 0, 1, NULL));
    DDI(pfnSetRasterizerState(Device, (D3D10DDI_HRASTERIZERSTATE){0}));
    Passed = TRUE;
Cleanup:
    if (RasterLive) Ddi->pfnDestroyRasterizerState(Device, Raster);
    if (ShaderLive) Ddi->pfnDestroyShader(Device, Shader);
    free(Raster.pDrvPrivate);
    free(Shader.pDrvPrivate);
    return Passed && Error == S_OK;
}

static BOOL
DrawIndexedQuads(D3D10DDI_HRESOURCE *Resources, D3D10DDI_HRENDERTARGETVIEW View, FLOAT *Background)
{
    static const struct
    {
        UINT Buffer;
        DXGI_FORMAT Format;
        D3D10_DDI_PRIMITIVE_TOPOLOGY Topology;
        UINT ByteOffset, StartIndex, Count;
    } Cases[] = {
        {Index16, DXGI_FORMAT_R16_UINT, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST, 4, 1, 6},
        {Index16, DXGI_FORMAT_R16_UINT, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, 2, 10, 4},
        {Index32, DXGI_FORMAT_R32_UINT, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST, 8, 2, 6},
        {Index32, DXGI_FORMAT_R32_UINT, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, 12, 9, 4}
    };
    D3D10DDI_HDEVICE Device = Producer.Handle;
    BOOL Passed = FALSE;
    for (UINT i = 0; i < ARRAYSIZE(Cases); ++i)
    {
        printf("LG110 WDDM DrawIndexed R%u_UINT %s: byte offset=%u start index=%u count=%u base=0\n",
               Cases[i].Format == DXGI_FORMAT_R16_UINT ? 16u : 32u,
               Cases[i].Topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST ? "TRIANGLELIST" : "TRIANGLESTRIP",
               Cases[i].ByteOffset, Cases[i].StartIndex, Cases[i].Count);
        DDI(pfnClearRenderTargetView(Device, View, Background));
        REQUIRE(ReadPixels(&Producer, Resources[Staging], Resources[Target], IndexedClear));
        DDI(pfnIaSetIndexBuffer(Device, Resources[Cases[i].Buffer], Cases[i].Format, Cases[i].ByteOffset));
        DDI(pfnIaSetTopology(Device, Cases[i].Topology));
        DDI(pfnDrawIndexed(Device, Cases[i].Count, Cases[i].StartIndex, 0));
        REQUIRE(ReadPixels(&Producer, Resources[Staging], Resources[Target], Solid));
    }
    Passed = TRUE;
Cleanup:
    Producer.Ddi.pfnIaSetIndexBuffer(Device, (D3D10DDI_HRESOURCE){0}, DXGI_FORMAT_UNKNOWN, 0);
    return Passed && Error == S_OK;
}

static BOOL
DrawAndRead(D3D10DDI_HDEVICE Device)
{
    const D3DWDDM2_0DDI_DEVICEFUNCS *Ddi = &Producer.Ddi;
    static const UINT Brush[] = {
        0x40, 16, 0x04000059, 0x00208e46, 0, 70, 0x03000065, 0x001020f2, 0,
        0x06000036, 0x001020f2, 0, 0x00208e46, 0, 5, 0x0100003e
    };
    D3D11_1DDIARG_SIGNATURE_ENTRY2 Id = {D3D10_SB_NAME_VERTEX_ID, 0, 1, 0, 0, 0};
    D3D11_1DDIARG_SIGNATURE_ENTRY2 Varyings[] = {
        {D3D10_SB_NAME_POSITION, 0, 15, 0, 0, 0}, {0, 1, 3, 0, 0, 0}, {0, 1, 12, 0, 0, 0}
    };
    D3D11_1DDIARG_SIGNATURE_ENTRY2 Color = {0, 0, 15, 0, 0, 0};
    D3D11_1DDIARG_STAGE_IO_SIGNATURES VsIo = {{.pInputSignature = &Id}, 1, {.pOutputSignature = Varyings}, 3};
    D3D11_1DDIARG_STAGE_IO_SIGNATURES PsIo = {{.pInputSignature = Varyings}, 3, {.pOutputSignature = &Color}, 1};
    D3D10DDI_HSHADER Vs = {0}, Ps = {0}, Copy = {0};
    D3D10_DDI_VIEWPORT Viewport = {0, 0, Width, Height, 0, 1};
    D3D10DDI_HRESOURCE Resources[ResourceCount] = {0};
    D3D10DDI_MIPINFO Image = {Width, Height, 1, Width, Height, 1};
    D3D10DDI_MIPINFO Input = {TexWidth, TexHeight, 1, TexWidth, TexHeight, 1};
    static UINT Pixels[TexHeight][TexWidth + 3];
    D3D10_DDIARG_SUBRESOURCE_UP Initial = {Pixels, sizeof(Pixels[0]), 0};
    USHORT ShortIndices[] = {99, 98, 97, 0, 1, 2, 2, 1, 3, 96, 95, 0, 1, 2, 3};
    UINT LongIndices[] = {99, 98, 97, 96, 0, 1, 2, 2, 1, 3, 95, 94, 0, 1, 2, 3};
    FLOAT State[70][4] = {{17, 29, 198, 116}, {Width, Height}, [2] = {0, 0, 1}, [5] = {1, 0, 0, 1}};
    FLOAT Background[] = {0, 0, 1, 1};
    D3D10DDI_MIPINFO Buffer = {sizeof(State), 1, 1, sizeof(State), 1, 1};
    D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW ViewDesc = {0};
    D3D10DDI_HRENDERTARGETVIEW View = {0};
    D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW SrvDesc = {0};
    D3D10DDI_HSHADERRESOURCEVIEW Srv = {0};
    D3D10_DDI_SAMPLER_DESC SamplerDesc = {0};
    D3D10DDI_HSAMPLER Sampler = {0};
    BOOL Passed = FALSE, ViewLive = FALSE, VsLive = FALSE, PsLive = FALSE;
    BOOL CopyLive = FALSE, SrvLive = FALSE, SamplerLive = FALSE;
    UINT Registered = 0, Live = 0, Index, X, Y;
    REQUIRE(Ddi->pfnDraw && Ddi->pfnDrawIndexed && Ddi->pfnIaSetIndexBuffer &&
            Ddi->pfnResourceCopy && Ddi->pfnResourceCopyRegion &&
            Ddi->pfnStagingResourceMap && Ddi->pfnStagingResourceUnmap);
    REQUIRE(Ddi->pfnCalcPrivateResourceSize && Ddi->pfnCreateResource && Ddi->pfnDestroyResource &&
            Ddi->pfnDefaultConstantBufferUpdateSubresourceUP && Ddi->pfnVsSetConstantBuffers && Ddi->pfnPsSetConstantBuffers);
    REQUIRE(Ddi->pfnCalcPrivateRenderTargetViewSize && Ddi->pfnCreateRenderTargetView && Ddi->pfnDestroyRenderTargetView &&
            Ddi->pfnClearRenderTargetView && Ddi->pfnSetRenderTargets && Ddi->pfnSetViewports && Ddi->pfnIaSetTopology);
    REQUIRE(Ddi->pfnCalcPrivateShaderSize && Ddi->pfnCreateVertexShader && Ddi->pfnCreatePixelShader &&
            Ddi->pfnDestroyShader && Ddi->pfnVsSetShader && Ddi->pfnPsSetShader);
    REQUIRE(Ddi->pfnCalcPrivateShaderResourceViewSize && Ddi->pfnCreateShaderResourceView &&
            Ddi->pfnDestroyShaderResourceView && Ddi->pfnPsSetShaderResources);
    REQUIRE(Ddi->pfnCalcPrivateSamplerSize && Ddi->pfnCreateSampler && Ddi->pfnDestroySampler && Ddi->pfnPsSetSamplers);
    for (Y = 0; Y < TexHeight; ++Y)
        for (X = 0; X < TexWidth; ++X)
            Pixels[Y][X] = Texel(X, Y);
    for (Index = 0; Index < ARRAYSIZE(Resources); ++Index)
    {
        D3D11DDIARG_CREATERESOURCE Desc = {0};
        D3D10DDI_MIPINFO Indices;
        D3D10_DDIARG_SUBRESOURCE_UP IndexData = {0};
        D3DKMT_CREATEALLOCATIONFLAGS Flags = {0};
        D3D10DDI_HRTRESOURCE Cookie = {Resources + Index};
        Desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
        Desc.pMipInfoList = &Image;
        Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
        if (Index == Target)
            Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
        else if (Index == Staging)
        {
            Desc.Usage = D3D10_DDI_USAGE_STAGING;
            Desc.MapFlags = LG110_CPU_ACCESS_READ;
        }
        else if (Index == Constants)
        {
            Desc.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
            Desc.pMipInfoList = &Buffer;
            Desc.Format = DXGI_FORMAT_UNKNOWN;
            Desc.BindFlags = D3D10_DDI_BIND_CONSTANT_BUFFER;
        }
        else if (Index == Index16 || Index == Index32)
        {
            UINT Bytes = Index == Index16 ? sizeof(ShortIndices) : sizeof(LongIndices);
            Indices = (D3D10DDI_MIPINFO){Bytes, 1, 1, Bytes, 1, 1};
            IndexData.pSysMem = Index == Index16 ? (VOID *)ShortIndices : (VOID *)LongIndices;
            Desc.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
            Desc.pMipInfoList = &Indices;
            Desc.pInitialDataUP = &IndexData;
            Desc.Format = DXGI_FORMAT_UNKNOWN;
            Desc.Usage = Index == Index16 ? D3D10_DDI_USAGE_DEFAULT : D3D10_DDI_USAGE_IMMUTABLE;
            Desc.BindFlags = D3D10_DDI_BIND_INDEX_BUFFER;
        }
        else if (Index == Shared)
        {
            Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
            Desc.MiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED;
            Flags.CreateShared = 1;
        }
        else
        {
            Desc.pMipInfoList = &Input;
            Desc.pInitialDataUP = &Initial;
            Desc.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
        }
        ALLOCATE(Resources[Index], Ddi->pfnCalcPrivateResourceSize(Device, &Desc));
        CALL(RegisterResource(Producer.Runtime, Cookie.handle, Flags, Flags.CreateShared ? &SharedInfo : NULL,
                              Flags.CreateShared ? sizeof(SharedInfo) : 0));
        ++Registered;
        DDI(pfnCreateResource(Device, &Desc, Resources[Index], Cookie));
        ++Live;
    }
    ViewDesc.hDrvResource = Resources[Target];
    ViewDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    ViewDesc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    ViewDesc.Tex2D.ArraySize = 1;
    ALLOCATE(View, Ddi->pfnCalcPrivateRenderTargetViewSize(Device, &ViewDesc));
    DDI(pfnCreateRenderTargetView(Device, &ViewDesc, View, (D3D10DDI_HRTRENDERTARGETVIEW){&View}));
    ViewLive = TRUE;
    ALLOCATE(Vs, Ddi->pfnCalcPrivateShaderSize(Device, Quad, &VsIo));
    ALLOCATE(Ps, Ddi->pfnCalcPrivateShaderSize(Device, Brush, &PsIo));
    DDI(pfnCreateVertexShader(Device, Quad, Vs, (D3D10DDI_HRTSHADER){&Vs}, &VsIo));
    VsLive = TRUE;
    DDI(pfnCreatePixelShader(Device, Brush, Ps, (D3D10DDI_HRTSHADER){&Ps}, &PsIo));
    PsLive = TRUE;
    DDI(pfnDefaultConstantBufferUpdateSubresourceUP(Device, Resources[Constants], 0, NULL, State, 0, 0, 0));
    DDI(pfnVsSetConstantBuffers(Device, 0, 1, &Resources[Constants], NULL, NULL));
    DDI(pfnPsSetConstantBuffers(Device, 0, 1, &Resources[Constants], NULL, NULL));
    DDI(pfnVsSetShader(Device, Vs));
    DDI(pfnPsSetShader(Device, Ps));
    DDI(pfnSetViewports(Device, 1, 0, &Viewport));
    DDI(pfnSetRenderTargets(Device, &View, 1, 0, (D3D10DDI_HDEPTHSTENCILVIEW){0}, NULL, NULL, 0, 0, 0, 0));
    DDI(pfnIaSetTopology(Device, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP));
    DDI(pfnClearRenderTargetView(Device, View, Background));
    DDI(pfnDraw(Device, 4, 0));
    REQUIRE(ReadPixels(&Producer, Resources[Staging], Resources[Target], Solid));
    REQUIRE(DrawIndexedQuads(Resources, View, Background));
    REQUIRE(ReadPixels(&Producer, Resources[Staging], Resources[Texture], SourceBefore));

    SrvDesc.hDrvResource = Resources[Texture];
    SrvDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    SrvDesc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    SrvDesc.Tex2D.ArraySize = SrvDesc.Tex2D.MipLevels = 1;
    ALLOCATE(Srv, Ddi->pfnCalcPrivateShaderResourceViewSize(Device, &SrvDesc));
    DDI(pfnCreateShaderResourceView(Device, &SrvDesc, Srv, (D3D10DDI_HRTSHADERRESOURCEVIEW){&Srv}));
    SrvLive = TRUE;
    SamplerDesc.Filter = D3D10_DDI_FILTER_MIN_MAG_MIP_POINT;
    SamplerDesc.AddressU = SamplerDesc.AddressV = SamplerDesc.AddressW = D3D10_DDI_TEXTURE_ADDRESS_CLAMP;
    ALLOCATE(Sampler, Ddi->pfnCalcPrivateSamplerSize(Device, &SamplerDesc));
    DDI(pfnCreateSampler(Device, &SamplerDesc, Sampler, (D3D10DDI_HRTSAMPLER){&Sampler}));
    SamplerLive = TRUE;
    ALLOCATE(Copy, Ddi->pfnCalcPrivateShaderSize(Device, CopyPlain, &PsIo));
    DDI(pfnCreatePixelShader(Device, CopyPlain, Copy, (D3D10DDI_HRTSHADER){&Copy}, &PsIo));
    CopyLive = TRUE;
    State[0][0] = Left;
    State[0][1] = Top;
    State[0][2] = Left + TexWidth;
    State[0][3] = Top + TexHeight;
    DDI(pfnDefaultConstantBufferUpdateSubresourceUP(Device, Resources[Constants], 0, NULL, State, 0, 0, 0));
    DDI(pfnPsSetShader(Device, Copy));
    DDI(pfnPsSetShaderResources(Device, 0, 1, &Srv));
    DDI(pfnPsSetSamplers(Device, 0, 1, &Sampler));
    DDI(pfnDraw(Device, 4, 0));
    REQUIRE(ReadPixels(&Producer, Resources[Staging], Resources[Target], Sampled));
    REQUIRE(DrawWindowsAndFilters(Resources, View, State, &PsIo));
    REQUIRE(ReadPixels(&Producer, Resources[Staging], Resources[Texture], SourceAfter));
    Passed = SharedBlend(Resources, Ps, State);
Cleanup:
    if (CopyLive) Ddi->pfnDestroyShader(Device, Copy);
    if (SamplerLive) Ddi->pfnDestroySampler(Device, Sampler);
    if (SrvLive) Ddi->pfnDestroyShaderResourceView(Device, Srv);
    if (PsLive) Ddi->pfnDestroyShader(Device, Ps);
    if (VsLive) Ddi->pfnDestroyShader(Device, Vs);
    if (ViewLive) Ddi->pfnDestroyRenderTargetView(Device, View);
    free(Copy.pDrvPrivate);
    free(Sampler.pDrvPrivate);
    free(Srv.pDrvPrivate);
    free(Ps.pDrvPrivate);
    free(Vs.pDrvPrivate);
    free(View.pDrvPrivate);
    for (Index = ARRAYSIZE(Resources); Index-- > 0; )
    {
        if (Index < Live) Ddi->pfnDestroyResource(Device, Resources[Index]);
        if (Index < Registered) Record(ReleaseResource(Producer.Runtime, Resources + Index), "D3DUmdRtReleaseResource");
        free(Resources[Index].pDrvPrivate);
    }
    return Passed && Error == S_OK;
}

int main(void)
{
    D3DKMT_ADAPTERINFO *Adapters = NULL;
    D3DKMT_ENUMADAPTERS2 Enum = {0};
    D3DKMT_HANDLE Adapter = 0;
    TEST_DEVICE *Sides[] = {&Producer, &Peer};
    D3D10DDIARG_OPENADAPTER Open = {0};
    D3D10_2DDI_ADAPTERFUNCS Functions = {0};
    D3DDDI_ADAPTERCALLBACKS Callbacks = {0};
    D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS Layer = {0};
    D3D10DDIARG_CALCPRIVATEDEVICESIZE Size = {NATIVE_WDDM20_INTERFACE, NATIVE_WDDM20_BUILD << 16, 0};
    HMODULE Library = NULL, Driver = NULL;
    PFND3D10DDI_OPENADAPTER Entry;
    __typeof__(&D3DUmdRtCreateDeviceCallbacks) Start;
    __typeof__(&D3DUmdRtDestroyDeviceCallbacks) Stop = NULL;
    BOOL Passed = FALSE;
    HRESULT Status;
    UINT Index, Capacity, Count = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    CALL(KmtResult(D3DKMTEnumAdapters2(&Enum)));
    Capacity = Enum.NumAdapters;
    REQUIRE(Capacity);
    Adapters = calloc(Capacity, sizeof(*Adapters));
    REQUIRE(Adapters);
    Enum.pAdapters = Adapters;
    CALL(KmtResult(D3DKMTEnumAdapters2(&Enum)));
    Count = min(Enum.NumAdapters, Capacity);
    REQUIRE(Count == Enum.NumAdapters);
    for (Index = 0; Index < Count; ++Index)
    {
        D3DKMT_UMDFILENAMEINFO Name = {0};
        D3DKMT_QUERYADAPTERINFO Info = {0};
        const WCHAR *Base;
        Info.hAdapter = Adapters[Index].hAdapter;
        Info.Type = KMTQAITYPE_UMDRIVERNAME;
        Info.pPrivateDriverData = &Name;
        Info.PrivateDriverDataSize = sizeof(Name);
        Name.Version = KMTUMDVERSION_DX11;
        Status = KmtResult(D3DKMTQueryAdapterInfo(&Info));
        if (Status != S_OK)
        {
            printf("Adapter %u UMDRIVERNAME: %08x\n", Index, (UINT)Status);
            continue;
        }
        Name.UmdFileName[ARRAYSIZE(Name.UmdFileName) - 1] = 0;
        Base = wcsrchr(Name.UmdFileName, L'\\');
        if (!_wcsicmp(Base ? Base + 1 : Name.UmdFileName, L"lg110um.dll"))
        {
            Adapter = Info.hAdapter;
            printf("LG110 adapter LUID %08x:%08x\n", (UINT)Adapters[Index].AdapterLuid.HighPart,
                   (UINT)Adapters[Index].AdapterLuid.LowPart);
            break;
        }
    }
    REQUIRE(Adapter);
    Library = LoadLibraryExW(L"d3dumdrt.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!Library) Record(HRESULT_FROM_WIN32(GetLastError()), "load d3dumdrt.dll");
    REQUIRE(Library);
    Driver = LoadLibraryExW(L"lg110um.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!Driver) Record(HRESULT_FROM_WIN32(GetLastError()), "load lg110um.dll");
    REQUIRE(Driver);
    Start = (void *)GetProcAddress(Library, "D3DUmdRtCreateDeviceCallbacks");
    Stop = (void *)GetProcAddress(Library, "D3DUmdRtDestroyDeviceCallbacks");
    RegisterResource = (void *)GetProcAddress(Library, "D3DUmdRtRegisterResource");
    ReleaseResource = (void *)GetProcAddress(Library, "D3DUmdRtReleaseResource");
    AdoptResource = (void *)GetProcAddress(Library, "D3DUmdRtAdoptResource");
    GetResourceHandles = (void *)GetProcAddress(Library, "D3DUmdRtGetResourceHandles");
    Entry = (void *)GetProcAddress(Driver, "OpenAdapter10_2");
    REQUIRE(Start && Stop && Entry && RegisterResource && ReleaseResource && AdoptResource && GetResourceHandles);
    Callbacks.pfnQueryAdapterInfoCb = Query;
    Open.hRTAdapter.handle = (HANDLE)(ULONG_PTR)Adapter;
    Open.Interface = Size.Interface;
    Open.Version = Size.Version;
    Open.pAdapterCallbacks = &Callbacks;
    Open.pAdapterFuncs_2 = &Functions;
    CALL(Entry(&Open));
    REQUIRE(Open.hAdapter.pDrvPrivate && Functions.pfnCalcPrivateDeviceSize && Functions.pfnCreateDevice &&
            Functions.pfnCloseAdapter);
    Layer.pfnCreateContextVirtualCb = CreateContext;
    Layer.pfnSetErrorCb = SetError;
    for (Index = 0; Index < ARRAYSIZE(Sides); ++Index)
    {
        TEST_DEVICE *Side = Sides[Index];
        D3DKMT_CREATEDEVICE Device = {0};
        D3D10DDIARG_CREATEDEVICE Create = {0};
        ALLOCATE(Side->Handle, Functions.pfnCalcPrivateDeviceSize(Open.hAdapter, &Size));
        Device.hAdapter = Adapter;
        CALL(KmtResult(D3DKMTCreateDevice(&Device)));
        REQUIRE(Device.hDevice);
        Side->Kmt = Device.hDevice;
        CALL(Start(Adapter, Side->Kmt, &Side->Kernel, &Side->Runtime));
        REQUIRE(Side->Runtime && Side->Kernel.pfnCreateContextVirtualCb);
        Create.hDrvDevice = Side->Handle;
        Create.hRTDevice.handle = Side->Runtime;
        Create.Interface = Size.Interface;
        Create.Version = Size.Version;
        Create.pKTCallbacks = &Side->Kernel;
        Create.p11DeviceFuncs = (D3D11DDI_DEVICEFUNCS *)&Side->Ddi;
        Create.hRTCoreLayer.handle = Side;
        Create.p11UMCallbacks = (D3D11DDI_CORELAYER_DEVICECALLBACKS *)&Layer;
        Status = Functions.pfnCreateDevice(Open.hAdapter, &Create);
        Side->Created = Status == S_OK;
        Record(Status, "pfnCreateDevice");
        REQUIRE(Error == S_OK && Side->Ddi.pfnDestroyDevice);
    }
    REQUIRE(Producer.Kmt != Peer.Kmt && Producer.Runtime != Peer.Runtime);
    Passed = DrawAndRead(Producer.Handle);
Cleanup:
    for (Index = ARRAYSIZE(Sides); Index-- > 0; )
    {
        TEST_DEVICE *Side = Sides[Index];
        if (Side->Created && Side->Ddi.pfnDestroyDevice) Side->Ddi.pfnDestroyDevice(Side->Handle);
        free(Side->Handle.pDrvPrivate);
        if (Side->Runtime && Stop)
            Record(Stop(Side->Runtime), Side == &Peer ? "peer D3DUmdRtDestroyDeviceCallbacks" :
                                                      "producer D3DUmdRtDestroyDeviceCallbacks");
        if (Side->Kmt)
            Record(KmtResult(D3DKMTDestroyDevice(&(D3DKMT_DESTROYDEVICE){Side->Kmt})), "D3DKMTDestroyDevice");
    }
    if (Open.hAdapter.pDrvPrivate && Functions.pfnCloseAdapter)
        Record(Functions.pfnCloseAdapter(Open.hAdapter), "pfnCloseAdapter");
    if (Driver) FreeLibrary(Driver);
    if (Library) FreeLibrary(Library);
    for (Index = 0; Index < Count; ++Index)
        Record(KmtResult(D3DKMTCloseAdapter(&(D3DKMT_CLOSEADAPTER){Adapters[Index].hAdapter})), "D3DKMTCloseAdapter");
    free(Adapters);
    if (FirstFailure) printf("LG110 WDDM first failure: %s (%08x)\n", FirstFailure, (UINT)Error);
    puts(Passed && !Error ? "LG110 WDDM readback PASS" : "LG110 WDDM readback FAILED");
    return Passed && !Error ? 0 : 1;
}
