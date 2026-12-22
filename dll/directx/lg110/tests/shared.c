/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise shared BGRA8 storage across two WDDM runtime devices
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "../present.h"
#include "../gfxsubmit.h"
#include "../layout.h"
#include "quad.h"
#include "windowplain.h"
#include "window.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(Test) do { if (!(Test)) { fprintf(stderr, "shared.c:%d: %s\n", __LINE__, #Test); exit(1); } } while (0)

typedef struct _SESSION
{
    LG110_DEVICE Driver;
    D3DWDDM2_0DDI_DEVICEFUNCS Ddi;
    DXGI1_1_DDI_BASE_FUNCTIONS Dxgi;
    D3D10DDI_HDEVICE Handle;
    LG110_RESOURCE *Slot;
    D3D10DDI_HRESOURCE Resource;
    D3D10DDI_HRTRESOURCE Cookie;
    D3DKMT_HANDLE Local;
    UINT64 Base;
    HRESULT Error, DenyWrite, LockError;
    UINT WriteMaps, ReadMaps, Locks;
    BOOL DenyRead;
    UINT Allocations, Releases, Waits, Completions, Presents;
    UINT64 SignalValue;
    BOOL Mapped, Resident, Locked, TileLive, FailMap, FailRelease;
    DECLSPEC_ALIGN(16) UINT Tiles[LG110_LAYOUT_PAGE / 4];
    DECLSPEC_ALIGN(16) UINT Ib[LG110_COPY_IB_BYTES / 4];
} SESSION;

static SESSION Producer, Consumer;
static DECLSPEC_ALIGN(16) UINT Pixels[LG110_LAYOUT_PAGE / 4];
static LG110_LAYOUT Exported;
static UINT64 Fence;

HRESULT
Lg110FindCopyNode(D3D10DDI_HADAPTER Adapter, UINT *Ordinal)
{
    CHECK(Adapter.pDrvPrivate && Ordinal);
    *Ordinal = 0;
    return S_OK;
}

static VOID APIENTRY
Error(D3D10DDI_HRTCORELAYER Layer, HRESULT Result)
{
    ((SESSION *)Layer.handle)->Error = Result;
}

static HRESULT APIENTRY
Queue(HANDLE Device, D3DDDICB_CREATEPAGINGQUEUE *Args)
{
    CHECK(Device && Args->Priority == D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL);
    Args->hPagingQueue = 1;
    Args->hSyncObject = 2;
    return S_OK;
}

static HRESULT APIENTRY
CloseQueue(HANDLE Device, const D3DDDI_DESTROYPAGINGQUEUE *Args)
{
    CHECK(Device && Args->hPagingQueue == 1);
    return S_OK;
}

static HRESULT APIENTRY
Context(D3D10DDI_HRTCORELAYER Layer, D3DWDDM2_0DDICB_CREATECONTEXTVIRTUAL *Args)
{
    CHECK(Layer.handle && Args->ContextTypeFlags == LG110_CONTEXT_COPY);
    Args->hContext = (HANDLE)(ULONG_PTR)3;
    return S_OK;
}

static HRESULT APIENTRY
CloseContext(HANDLE Device, const D3DDDICB_DESTROYCONTEXT *Args)
{
    CHECK(Device && Args->hContext == (HANDLE)(ULONG_PTR)3);
    return S_OK;
}

static HRESULT APIENTRY
MakeFence(HANDLE Device, D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *Args)
{
    CHECK(Device && Args->Info.Type == D3DDDI_MONITORED_FENCE);
    Args->hSyncObject = 4;
    Args->Info.MonitoredFence.FenceValueCPUVirtualAddress = &Fence;
    Args->Info.MonitoredFence.FenceValueGPUVirtualAddress = 0x200000;
    return S_OK;
}

static HRESULT APIENTRY
CloseFence(HANDLE Device, const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *Args)
{
    CHECK(Device && Args->hSyncObject == 4);
    return S_OK;
}

static HRESULT APIENTRY
Allocate(HANDLE Device, D3DDDICB_ALLOCATE *Args)
{
    SESSION *S = Device;
    D3DDDI_ALLOCATIONINFO *Info = Args->pAllocationInfo;
    const LG110_LAYOUT *Layout = Info->pPrivateDriverData;
    CHECK(Args->NumAllocations == 1 && !Args->PrivateDriverDataSize && !Args->pPrivateDriverData);
    CHECK(Info->PrivateDriverDataSize == sizeof(*Layout) && Lg110ValidLayout(Layout));
    ++S->Allocations;
    if (Args->hResource)
    {
        CHECK(S == &Producer && Args->hResource == S->Cookie.handle && Layout->Kind == LG110_LAYOUT_BGRA8);
        Exported = *Layout;
        Info->hAllocation = S->Local;
        Args->hKMResource = 71;
    }
    else if (Layout->Kind == LG110_LAYOUT_COPY_IB)
        Info->hAllocation = 5;
    else
    {
        CHECK(Layout->Kind == LG110_LAYOUT_TILED_BGRA8 && Layout->Bytes == sizeof(S->Tiles) && !S->TileLive);
        Info->hAllocation = 6;
        S->TileLive = TRUE;
    }
    return S_OK;
}

static HRESULT APIENTRY
Deallocate(HANDLE Device, const D3DDDICB_DEALLOCATE *Args)
{
    SESSION *S = Device;
    if (Args->hResource)
    {
        CHECK(Args->hResource == S->Cookie.handle && !Args->NumAllocations && !Args->HandleList);
        CHECK(!S->Mapped && !S->Resident && !S->Locked);
        if (S->FailRelease)
            return E_FAIL;
        ++S->Releases;
    }
    else
    {
        CHECK(Args->NumAllocations == 1 && Args->HandleList);
        if (Args->HandleList[0] == 6)
        {
            CHECK(S->TileLive);
            S->TileLive = FALSE;
        }
        else
            CHECK(Args->HandleList[0] == 5);
    }
    return S_OK;
}

static HRESULT APIENTRY
Resident(HANDLE Device, D3DDDI_MAKERESIDENT *Args)
{
    SESSION *S = Device;
    CHECK(Args->NumAllocations == 1 && Args->hPagingQueue == 1);
    if (*Args->AllocationList == S->Local)
    {
        CHECK(!S->Resident);
        S->Resident = TRUE;
        Args->PagingFenceValue = 11;
        return E_PENDING;
    }
    CHECK(*Args->AllocationList == 5 || *Args->AllocationList == 6);
    return S_OK;
}

static HRESULT APIENTRY
Map(HANDLE Device, D3DDDI_MAPGPUVIRTUALADDRESS *Args)
{
    SESSION *S = Device;
    if (Args->hAllocation == S->Local)
    {
        CHECK(!S->Mapped && S->Resident && Args->SizeInPages == 4 && !Args->BaseAddress);
        CHECK(!Args->VirtualAddress && !Args->PagingFenceValue && !Args->OffsetInPages);
        if (Args->Protection.Write)
        {
            ++S->WriteMaps;
            if (S->DenyWrite)
                return S->DenyWrite;
        }
        else
        {
            CHECK(S->DenyWrite && !Args->Protection.Value);
            ++S->ReadMaps;
            if (S->DenyRead)
                return E_ACCESSDENIED;
        }
        if (S->FailMap)
            return E_OUTOFMEMORY;
        S->Mapped = TRUE;
        Args->VirtualAddress = S->Base;
        Args->PagingFenceValue = 12;
        return E_PENDING;
    }
    CHECK(Args->hAllocation == 5 || Args->hAllocation == 6);
    CHECK(Args->Protection.Value == (Args->hAllocation != 5));
    Args->VirtualAddress = Args->hAllocation == 5 ? 0x100000 : S->Base + 0x100000;
    return S_OK;
}

static HRESULT APIENTRY
FreeVa(HANDLE Device, const D3DDDICB_FREEGPUVIRTUALADDRESS *Args)
{
    SESSION *S = Device;
    if (Args->BaseAddress == S->Base)
    {
        CHECK(S->Mapped && S->Resident && !S->Locked && Args->Size == LG110_LAYOUT_PAGE);
        S->Mapped = FALSE;
    }
    else
        CHECK(Args->BaseAddress == 0x100000 || Args->BaseAddress == S->Base + 0x100000);
    return S_OK;
}

static HRESULT APIENTRY
Evict(HANDLE Device, D3DDDICB_EVICT *Args)
{
    SESSION *S = Device;
    CHECK(Args->NumAllocations == 1);
    if (*Args->AllocationList == S->Local)
    {
        CHECK(!S->Mapped && S->Resident);
        S->Resident = FALSE;
    }
    return S_OK;
}

static HRESULT APIENTRY
Lock(HANDLE Device, D3DDDICB_LOCK2 *Args)
{
    SESSION *S = Device;
    if (Args->hAllocation == S->Local)
    {
        CHECK(S->Mapped && !S->Locked && !S->Driver.Transfer.Busy);
        ++S->Locks;
        if (FAILED(S->LockError))
            return S->LockError;
        S->Locked = TRUE;
        Args->pData = Pixels;
    }
    else
    {
        CHECK(Args->hAllocation == 5 || (Args->hAllocation == 6 && S->TileLive));
        Args->pData = Args->hAllocation == 5 ? S->Ib : S->Tiles;
    }
    return S_OK;
}

static HRESULT APIENTRY
Unlock(HANDLE Device, const D3DDDICB_UNLOCK2 *Args)
{
    SESSION *S = Device;
    if (Args->hAllocation == S->Local)
    {
        CHECK(S->Locked);
        S->Locked = FALSE;
    }
    return S_OK;
}

static HRESULT APIENTRY
Submit(HANDLE Device, const D3DDDICB_SUBMITCOMMAND *Args)
{
    SESSION *S = Device;
    CHECK(Args->Commands == 0x100000 && Args->CommandLength == LG110_DRAW_WORDS * 4);
    CHECK(S->TileLive && S->Ib[54] == S->Base + 0x100000 && !S->Locked);
    if (S->Ib[96] == 0x1820 && (S->Ib[8192 + 11] == 0xd9010210 || S->Ib[LG110_WINDOW_DATA_OFFSET / 4]))
    {
        CHECK(S->Ib[84] == 1 && S->Ib[85] == 0x10002 && !(S->Ib[44] & 1));
        CHECK(S->Ib[LG110_TEXTURE_IMAGE_OFFSET / 4] == S->Base + 0x200000);
    }
    else if (S->Ib[96] == 0x1820)
    {
        static UINT Expected[LG110_DRAW_STORAGE / 4];
        const LG110_TEXTURE_RECT Resolve = {{5, 3, 256}, 5, 3, 24, {1, 0, 2, 1}, {1, 0, 2, 1},
                                            LG110_TEXTURE_POINT, LG110_TEXTURE_OPAQUE, LG110_ALPHA_TEXTURE,
                                            0, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0};
        CHECK(Lg110PackTextureRect(Expected, sizeof(Expected), S->Driver.Transfer.Ib.Span,
                                    S->Slot->Render->Texture.Buffer.Span, S->Slot->Texture.Buffer.Span, &Resolve));
        CHECK(!memcmp(S->Ib, Expected, sizeof(Expected)));
    }
    else if (S->Ib[44] == LG110_BLEND_STRAIGHT)
    {
        CHECK(S->Ib[84] == 1 && S->Ib[85] == 0x10002);
        CHECK(S->Ib[87] == 0x3f800000 && !S->Ib[88] && !S->Ib[89] && S->Ib[90] == 0x3f000000);
        CHECK(S->Tiles[1] == Pixels[1]);
    }
    return S_OK;
}

static HRESULT APIENTRY
Signal(HANDLE Device, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU *Args)
{
    SESSION *S = Device;
    CHECK(S && *Args->ObjectHandleArray == 4 && S->Driver.Transfer.Busy && !S->SignalValue);
    S->SignalValue = *Args->MonitoredFenceValueArray;
    CHECK(S->SignalValue == S->Completions + 1);
    return S_OK;
}

static HRESULT APIENTRY
Wait(HANDLE Device, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *Args)
{
    SESSION *S = Device;
    if (*Args->ObjectHandleArray == 2)
    {
        CHECK(*Args->FenceValueArray == (S->Mapped ? 12 : 11));
        ++S->Waits;
    }
    else
    {
        CHECK(*Args->ObjectHandleArray == 4 && S->Driver.Signaled && S->Driver.Transfer.Busy);
        CHECK(S->SignalValue && *Args->FenceValueArray == S->SignalValue);
        S->SignalValue = 0;
        if (S->Ib[96] == 0x1820 && S->Ib[8192 + 11] != 0xd9010210 && !S->Ib[LG110_WINDOW_DATA_OFFSET / 4])
            S->Tiles[1] = Pixels[1];
        else if (S->Ib[44] == LG110_BLEND_STRAIGHT)
        {
            UINT Dst = S->Tiles[1];
            CHECK((Dst >> 24) == 255);
            S->Tiles[1] = 0xff000000 | ((((Dst >> 16) & 255) + 255) / 2 << 16) | ((Dst & 0xfefe) >> 1);
        }
        ++S->Completions;
    }
    return S_OK;
}

static HRESULT APIENTRY
Present(HANDLE Device, DXGIDDICB_PRESENT *Call)
{
    SESSION *S = Device;
    CHECK(Call->hSrcAllocation == S->Local && Call->hContext == S->Driver.Transfer.Context);
    CHECK(!S->Locked && !S->Driver.Transfer.Busy && !S->SignalValue);
    ++S->Presents;
    return S_OK;
}

static int
Start(SESSION *S, UINT Local, UINT Base)
{
    static D3DDDI_DEVICECALLBACKS Callbacks;
    DXGI_DDI_BASE_CALLBACKS Dxgi = {0};
    D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS Layer = {0};
    D3D10DDIARG_CREATEDEVICE Args = {0};
    S->Handle.pDrvPrivate = &S->Driver;
    S->Driver.Adapter.pDrvPrivate = S;
    S->Driver.GraphicsReady = TRUE;
    S->Cookie.handle = &S->Resource;
    S->Resource.pDrvPrivate = &S->Slot;
    S->Local = Local;
    S->Base = Base;
    Layer.pfnSetErrorCb = Error;
    Layer.pfnCreateContextVirtualCb = Context;
    Callbacks.pfnCreatePagingQueueCb = Queue;
    Callbacks.pfnDestroyPagingQueueCb = CloseQueue;
    Callbacks.pfnDestroyContextCb = CloseContext;
    Callbacks.pfnCreateSynchronizationObject2Cb = MakeFence;
    Callbacks.pfnDestroySynchronizationObjectCb = CloseFence;
    Callbacks.pfnAllocateCb = Allocate;
    Callbacks.pfnDeallocateCb = Deallocate;
    Callbacks.pfnMakeResidentCb = Resident;
    Callbacks.pfnMapGpuVirtualAddressCb = Map;
    Callbacks.pfnEvictCb = Evict;
    Callbacks.pfnFreeGpuVirtualAddressCb = FreeVa;
    Callbacks.pfnLock2Cb = Lock;
    Callbacks.pfnUnlock2Cb = Unlock;
    Callbacks.pfnSubmitCommandCb = Submit;
    Callbacks.pfnSignalSynchronizationObjectFromGpuCb = Signal;
    Callbacks.pfnWaitForSynchronizationObjectFromCpuCb = Wait;
    Args.hDrvDevice = S->Handle;
    Args.hRTDevice.handle = Args.hRTCoreLayer.handle = S;
    Args.pKTCallbacks = &Callbacks;
    Args.p11UMCallbacks = (const D3D11DDI_CORELAYER_DEVICECALLBACKS *)&Layer;
    Args.p11DeviceFuncs = (D3D11DDI_DEVICEFUNCS *)&S->Ddi;
    Args.Interface = NATIVE_WDDM20_INTERFACE;
    Args.Version = NATIVE_WDDM20_BUILD << 16;
    CHECK(Lg110OpenResources(&Args) == S_OK);
    Lg110InstallPipeline(&S->Ddi);
    Dxgi.pfnPresentCb = Present;
    Args.DXGIBaseDDI.pDXGIDDIBaseFunctions2 = &S->Dxgi;
    Args.DXGIBaseDDI.pDXGIBaseCallbacks = &Dxgi;
    Lg110InstallPresent(&Args);
    CHECK(S->Ddi.pfnCalcPrivateOpenedResourceSize && S->Ddi.pfnOpenResource);
    return 0;
}

static int
TestOpen(SESSION *S)
{
    BYTE Data[sizeof(LG110_LAYOUT) + 1];
    D3DDDI_OPENALLOCATIONINFO Info = {0};
    D3D10DDIARG_OPENRESOURCE Args = {0};
    UINT Index;

    Args.pOpenAllocationInfo = &Info;
    Args.pPrivateDriverData = Data;
    Args.NumAllocations = 1;
    Info.hAllocation = S->Local;
    Info.pPrivateDriverData = Data + 1;
    Info.PrivateDriverDataSize = sizeof(Exported);
    CHECK(S->Ddi.pfnCalcPrivateOpenedResourceSize(S->Handle, &Args) == sizeof(S->Slot));
    S->Ddi.pfnOpenResource(S->Handle, &Args, S->Resource, S->Cookie);
    CHECK(S->Error == E_INVALIDARG && !S->Slot && !S->Releases && !S->Waits);
    Args.hKMResource.handle = 72;
    for (Index = 0; Index < 12; ++Index)
    {
        LG110_LAYOUT Layout = Exported;
        D3DDDI_OPENALLOCATIONINFO Item = Info;
        D3D10DDIARG_OPENRESOURCE Bad = Args;
        Bad.pOpenAllocationInfo = &Item;
        switch (Index)
        {
            case 0: Bad.NumAllocations = 0; break;
            case 1: Bad.NumAllocations = 2; break;
            case 2: Bad.PrivateDriverDataSize = sizeof(Layout); break;
            case 3: Bad.pOpenAllocationInfo = NULL; break;
            case 4: Item.hAllocation = 0; break;
            case 5: Item.hAllocation = S->Driver.Transfer.Ib.Allocation; break;
            case 6: Item.pPrivateDriverData = NULL; break;
            case 7: --Item.PrivateDriverDataSize; break;
            case 8: Layout.Pitch = 8; break;
            case 9: Layout.Bytes += LG110_LAYOUT_PAGE; break;
            case 10: Layout = (LG110_LAYOUT){LG110_LAYOUT_COPY_IB, 0, 0, 0, LG110_COPY_IB_BYTES}; break;
            default: Layout = (LG110_LAYOUT){LG110_LAYOUT_TILED_BGRA8, 5, 3, 256, LG110_LAYOUT_PAGE}; break;
        }
        S->Error = S_OK;
        memcpy(Data + 1, &Layout, sizeof(Layout));
        S->Ddi.pfnOpenResource(S->Handle, &Bad, S->Resource, S->Cookie);
        CHECK(FAILED(S->Error) && !S->Slot && !S->Driver.LiveResources && !S->Waits && S->Releases == Index + 1);
    }
    memcpy(Data + 1, &Exported, sizeof(Exported));
    S->FailMap = S->FailRelease = TRUE;
    S->Error = S_OK;
    S->Ddi.pfnOpenResource(S->Handle, &Args, S->Resource, S->Cookie);
    CHECK(S->Error == E_FAIL && !S->Slot && !S->Resident && S->Driver.Retired && S->Waits == 1);
    S->FailMap = S->FailRelease = FALSE;
    S->Error = S_OK;
    CHECK(S->Ddi.pfnFlush(S->Handle, 0, 0) && !S->Driver.Retired && S->Releases == 13);
    S->Ddi.pfnOpenResource(S->Handle, &Args, S->Resource, S->Cookie);
    CHECK(S->Error == S_OK && S->Slot && S->Mapped && S->Resident && S->Waits == 3);
    CHECK(S->Allocations == 1 && S->Driver.LiveResources == 1);
    memset(Data, 0, sizeof(Data));
    return 0;
}

static int
TestReadOnly(void)
{
    static SESSION Reader;
    SESSION *S = &Reader;
    D3DDDI_OPENALLOCATIONINFO Info = {0};
    D3D10DDIARG_OPENRESOURCE Args = {0};
    D3D10_DDI_BOX Box = {0, 0, 0, 1, 1, 1};
    const LG110_TEXTURE *Texture;
    LG110_RESOURCE *Ref;
    UINT Pixel = 0xff778899;

    CHECK(!Start(S, 37, 0xc00000));
    Args.hKMResource.handle = 73;
    Args.NumAllocations = 1;
    Args.pOpenAllocationInfo = &Info;
    Info.hAllocation = S->Local;
    Info.pPrivateDriverData = &Exported;
    Info.PrivateDriverDataSize = sizeof(Exported);
    S->DenyWrite = E_ACCESSDENIED;
    S->DenyRead = TRUE;
    S->Ddi.pfnOpenResource(S->Handle, &Args, S->Resource, S->Cookie);
    CHECK(S->Error == E_ACCESSDENIED && S->WriteMaps == 1 && S->ReadMaps == 1);
    CHECK(!S->Slot && !S->Resident && !S->Mapped && S->Releases == 1 && S->Waits == 1);
    S->DenyRead = FALSE;
    S->DenyWrite = D3DDDIERR_NOTAVAILABLE;
    S->Error = S_OK;
    S->Ddi.pfnOpenResource(S->Handle, &Args, S->Resource, S->Cookie);
    CHECK(S->Error == S_OK && S->Slot && S->Slot->BindFlags == D3D10_DDI_BIND_SHADER_RESOURCE);
    CHECK(S->WriteMaps == 2 && S->ReadMaps == 2 && S->Waits == 3 && S->Resident && S->Mapped);
    CHECK(Lg110ReferenceView(&S->Driver, S->Resource, D3D10_DDI_BIND_SHADER_RESOURCE, &Ref, &Texture) == S_OK);
    CHECK(Texture->Buffer.Span.GpuVa == S->Base && Lg110ResolveSurface(Ref, FALSE) == S_OK);
    Lg110ReleaseTarget(Ref);
    CHECK(FAILED(Lg110ReferenceView(&S->Driver, S->Resource, D3D10_DDI_BIND_RENDER_TARGET, &Ref, NULL)));
    CHECK(S->Slot->ReadOnly && Lg110ResolveSurface(S->Slot, TRUE) == E_ACCESSDENIED);
    CHECK(FAILED(Lg110ReferenceView(&S->Driver, S->Resource, D3D10_DDI_BIND_RENDER_TARGET |
                                   D3D10_DDI_BIND_SHADER_RESOURCE, &Ref, NULL)));
    S->Slot->BindFlags |= D3D10_DDI_BIND_RENDER_TARGET;
    CHECK(Lg110PrepareDraw(&S->Driver, S->Slot, NULL, NULL, &Texture, NULL) == E_ACCESSDENIED && !Texture);
    CHECK(!S->TileLive && S->Allocations == 1);
    CHECK(Lg110ClearTarget(&S->Driver, S->Slot, Pixel) == E_ACCESSDENIED);
    S->Slot->BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    S->Ddi.pfnResourceUpdateSubresourceUP(S->Handle, S->Resource, 0, &Box, &Pixel, 0, 0, 0);
    CHECK(S->Error == E_ACCESSDENIED && Pixels[0] == 1);
    S->Error = S_OK;
    S->Ddi.pfnResourceCopyRegion(S->Handle, S->Resource, 0, 1, 0, 0, S->Resource, 0, &Box, 0);
    CHECK(S->Error == E_ACCESSDENIED && Pixels[1] == 2);
    CHECK(!S->Locks && !S->TileLive && !S->Completions && S->Allocations == 1);
    S->Error = S_OK;
    S->Ddi.pfnDestroyResource(S->Handle, S->Resource);
    CHECK(S->Error == S_OK && !S->Slot && !S->Mapped && !S->Resident && S->Releases == 2);
    CHECK(Lg110CloseResources(&S->Driver) == S_OK);
    return 0;
}

static int
TestPublish(SESSION *S)
{
    const LG110_TEXTURE *Target;
    const LG110_TILED_LAYOUT Layout = {5, 3, 256};
    RECT Rect = {1, 0, 2, 1};
    HRESULT Status;
    LG110_DRAW_REGION Region = {Rect, TRUE};
    UINT Locks = S->Locks, Completions = S->Completions;
    S->Tiles[0] = 0xabcdef01;
    S->Tiles[1] = 0;
    CHECK(Lg110PrepareDraw(&S->Driver, S->Slot, NULL, &Region, &Target, NULL) == S_OK);
    CHECK(Target->Pitch == 256 && Target->Buffer.Allocation == 6 && S->TileLive);
    CHECK(S->Completions == Completions + 1 && S->Locks == Locks);
    CHECK(S->Tiles[0] == 0xabcdef01 && S->Tiles[1] == Pixels[1]);
    Status = Lg110SubmitTiledRect(&S->Driver.Transfer, &Target->Buffer, Layout, &Rect, 0xff778899);
    CHECK(Status == S_OK && S->Driver.Transfer.Busy);
    CHECK(Lg110ResolveSurface(S->Slot, TRUE) == DXGI_ERROR_WAS_STILL_DRAWING);
    UINT Outside = Pixels[0];
    S->Tiles[0] = 0xdeadc0de;
    S->Tiles[1] = 0xff778899;
    CHECK(Lg110FinishDraw(S->Slot, &Region, Status) == S_OK && !S->Driver.Transfer.Busy);
    CHECK(Pixels[0] == Outside && S->Locks == Locks + 1);
    Region.ReadDestination = FALSE;
    CHECK(Lg110PrepareDraw(&S->Driver, S->Slot, NULL, &Region, &Target, NULL) == S_OK);
    CHECK(S->Completions == Completions + 2 && S->Locks == Locks + 1);
    Region.ReadDestination = TRUE;
    S->Slot->Texture.Buffer.Span.GpuVa += 4096;
    S->Tiles[1] = 0;
    CHECK(Lg110PrepareDraw(&S->Driver, S->Slot, NULL, &Region, &Target, NULL) == S_OK);
    CHECK(S->Locks == Locks + 2 && S->Completions == Completions + 2);
    CHECK(S->Tiles[0] == 0xdeadc0de && S->Tiles[1] == Pixels[1]);
    S->Slot->Texture.Buffer.Span.GpuVa -= 4096;
    S->Driver.CopyValue = UINT64_MAX - 1;
    CHECK(Lg110PrepareDraw(&S->Driver, S->Slot, NULL, &Region, &Target, NULL) == DXGI_DDI_ERR_UNSUPPORTED);
    CHECK(!Target && !S->Driver.Transfer.Busy && S->Completions == Completions + 2);
    Region.ReadDestination = FALSE;
    CHECK(Lg110PrepareDraw(&S->Driver, S->Slot, NULL, &Region, &Target, NULL) == S_OK);
    S->Driver.CopyValue = S->Completions;
    Region.Bounds.right = 6;
    CHECK(Lg110PrepareDraw(&S->Driver, S->Slot, NULL, &Region, &Target, NULL) == E_INVALIDARG && !Target);
    CHECK(Pixels[1] == 0xff778899 && Pixels[5] == 0xabababab);
    return 0;
}

static void
CheckCompletion(SESSION *S, HRESULT Expected)
{
    D3DWDDM2_0DDIARG_CREATEQUERY Desc = {D3D10DDI_QUERY_EVENT, 0, 1};
    D3D10DDI_HRTQUERY Runtime = {&Desc};
    D3D10DDI_HQUERY Query;
    DXGI_DDI_ARG_PRESENT Args = {0};
    BOOL Done = FALSE;
    UINT Calls = S->Presents;
    SIZE_T Size = S->Ddi.pfnCalcPrivateQuerySize(S->Handle, &Desc);

    CHECK(Size && (Query.pDrvPrivate = calloc(1, Size)));
    S->Error = S_OK;
    S->Ddi.pfnCreateQuery(S->Handle, &Desc, Query, Runtime);
    CHECK(S->Error == S_OK);
    S->Ddi.pfnQueryEnd(S->Handle, Query);
    CHECK(S->Error == Expected);
    S->Error = S_OK;
    S->Ddi.pfnQueryGetData(S->Handle, Query, &Done, sizeof(Done), D3D10_DDI_GET_DATA_DO_NOT_FLUSH);
    CHECK(S->Error == Expected && Done == (Expected == S_OK));
    S->Error = S_OK;
    S->Ddi.pfnDestroyQuery(S->Handle, Query);
    free(Query.pDrvPrivate);
    CHECK(S->Ddi.pfnFlush(S->Handle, 0, 0) == (Expected == S_OK) && S->Error == Expected);
    S->Error = S_OK;
    if (!(S->Slot->BindFlags & D3D10_DDI_BIND_PRESENT))
        return;
    Args.hDevice = (DXGI_DDI_HDEVICE)&S->Driver;
    Args.hSurfaceToPresent = (DXGI_DDI_HRESOURCE)&S->Slot;
    Args.pDXGIContext = &Args;
    Args.Flags.Blt = 1;
    CHECK(S->Dxgi.pfnPresent(&Args) == Expected && S->Presents == Calls + (Expected == S_OK));
}

static void
TestBlend(SESSION *S, SESSION *Peer)
{
    static const UINT Brush[] = {
        0x40, 16, 0x04000059, 0x00208e46, 0, 70, 0x03000065, 0x001020f2, 0,
        0x06000036, 0x001020f2, 0, 0x00208e46, 0, 5, 0x0100003e
    };
    D3DWDDM2_0DDI_DEVICEFUNCS *F = &S->Ddi;
    D3D10DDI_HDEVICE H = S->Handle;
    D3D11_1DDIARG_SIGNATURE_ENTRY2 Id = {D3D10_SB_NAME_VERTEX_ID, 0, 1, 0, 0, 0};
    D3D11_1DDIARG_SIGNATURE_ENTRY2 Varyings[] = {
        {D3D10_SB_NAME_POSITION, 0, 15, 0, 0, 0}, {0, 1, 3, 0, 0, 0}, {0, 1, 12, 0, 0, 0}
    };
    D3D11_1DDIARG_SIGNATURE_ENTRY2 Color = {0, 0, 15, 0, 0, 0};
    D3D11_1DDIARG_STAGE_IO_SIGNATURES VsIo = {{.pInputSignature = &Id}, 1, {.pOutputSignature = Varyings}, 3};
    D3D11_1DDIARG_STAGE_IO_SIGNATURES PsIo = {{.pInputSignature = Varyings}, 3, {.pOutputSignature = &Color}, 1};
    D3D10DDI_HRTSHADER Runtime = {&VsIo};
    D3D10DDI_HSHADER Vs, Ps;
    FLOAT State[70][4] = {{0, 0, 4, 2}, {4, 2}, [5] = {1, 0, 0, 0.5f}};
    D3D10DDI_MIPINFO Shape = {sizeof(State), 1, 1, sizeof(State), 1, 1};
    D3D10_DDIARG_SUBRESOURCE_UP Data = {State, 0, 0};
    D3D11DDIARG_CREATERESOURCE Buffer = {0};
    LG110_RESOURCE *Slot = NULL;
    D3D10DDI_HRESOURCE Constants = {&Slot};
    D3D10DDI_HRTRESOURCE Cookie = {&Buffer};
    D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW Desc = {0};
    LG110_RTV Output;
    D3D10DDI_HRENDERTARGETVIEW View = {&Output};
    D3D10DDI_HRTRENDERTARGETVIEW ViewRuntime = {&Desc};
    D3D10DDI_HDEPTHSTENCILVIEW Depth = {0};
    D3D11_1_DDI_BLEND_DESC BlendDesc = {0};
    D3D11_1_DDI_RENDER_TARGET_BLEND_DESC *Rt = BlendDesc.RenderTarget;
    LG110_BLEND Blend;
    D3D10DDI_HBLENDSTATE BlendState = {&Blend};
    D3D10DDI_HRTBLENDSTATE BlendRuntime = {&BlendDesc};
    D3DWDDM2_0DDI_RASTERIZER_DESC R = {0};
    LG110_RASTER_STATE Raster;
    D3D10DDI_HRASTERIZERSTATE Rs = {&Raster};
    D3D10DDI_HRTRASTERIZERSTATE RasterRuntime = {&R};
    D3D10_DDI_VIEWPORT Viewport = {0, 0, 4, 2, 0, 1};
    RECT Scissor = {1, 0, 2, 1};
    D3D10_DDI_BOX Box = {1, 0, 0, 2, 1, 1};
    UINT Pixel = 0xff012040, Outside = Pixels[0], Completions = S->Completions;

    Vs.pDrvPrivate = calloc(1, F->pfnCalcPrivateShaderSize(H, Quad, &VsIo));
    Ps.pDrvPrivate = calloc(1, F->pfnCalcPrivateShaderSize(H, Brush, &PsIo));
    CHECK(Vs.pDrvPrivate && Ps.pDrvPrivate);
    F->pfnCreateVertexShader(H, Quad, Vs, Runtime, &VsIo);
    F->pfnCreatePixelShader(H, Brush, Ps, Runtime, &PsIo);
    F->pfnVsSetShader(H, Vs);
    F->pfnPsSetShader(H, Ps);
    Buffer.pMipInfoList = &Shape;
    Buffer.pInitialDataUP = &Data;
    Buffer.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    Buffer.BindFlags = D3D10_DDI_BIND_CONSTANT_BUFFER;
    Buffer.MipLevels = Buffer.ArraySize = Buffer.SampleDesc.Count = 1;
    F->pfnCreateResource(H, &Buffer, Constants, Cookie);
    F->pfnVsSetConstantBuffers(H, 0, 1, &Constants, NULL, NULL);
    F->pfnPsSetConstantBuffers(H, 0, 1, &Constants, NULL, NULL);
    Desc.hDrvResource = S->Resource;
    Desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Desc.Tex2D.ArraySize = 1;
    F->pfnCreateRenderTargetView(H, &Desc, View, ViewRuntime);
    F->pfnSetRenderTargets(H, &View, 1, 0, Depth, NULL, NULL, 0, 0, 0, 0);
    Rt->RenderTargetWriteMask = 15;
    Rt->BlendEnable = TRUE;
    Rt->SrcBlend = D3D10_DDI_BLEND_SRC_ALPHA;
    Rt->SrcBlendAlpha = D3D10_DDI_BLEND_ONE;
    Rt->BlendOp = Rt->BlendOpAlpha = D3D10_DDI_BLEND_OP_ADD;
    Rt->DestBlend = Rt->DestBlendAlpha = D3D10_DDI_BLEND_INV_SRC_ALPHA;
    F->pfnCreateBlendState(H, &BlendDesc, BlendState, BlendRuntime);
    F->pfnSetBlendState(H, BlendState, NULL, MAXDWORD);
    R.FillMode = D3D10_DDI_FILL_SOLID;
    R.CullMode = D3D10_DDI_CULL_NONE;
    R.DepthClipEnable = R.ScissorEnable = TRUE;
    F->pfnCreateRasterizerState(H, &R, Rs, RasterRuntime);
    F->pfnSetRasterizerState(H, Rs);
    F->pfnSetViewports(H, 1, 0, &Viewport);
    F->pfnSetScissorRects(H, 1, 0, &Scissor);
    F->pfnIaSetTopology(H, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    CHECK(S->Error == S_OK);

    Peer->Ddi.pfnResourceUpdateSubresourceUP(Peer->Handle, Peer->Resource, 0, &Box, &Pixel, 0, 0, 0);
    CHECK(Peer->Error == S_OK && Pixels[1] == Pixel && S->Tiles[1] != Pixel);
    F->pfnDraw(H, 4, 0);
    CHECK(S->Error == S_OK && S->Completions == Completions + 2 && Pixels[1] == 0xff801020);
    CHECK(Pixels[0] == Outside && Pixels[2] == 3 && Pixels[5] == 0xabababab && Pixels[6] == 6);
    CheckCompletion(S, S_OK);

    LG110_RESOURCE Image = {0};
    LG110_SRV Input = {&S->Driver, &Image, {0}};
    LG110_SAMPLER Filter = {&S->Driver, {0}};
    Image.Owner = &S->Driver;
    Image.Texture = S->Slot->Texture;
    Image.Texture.Buffer.Allocation = 7;
    Image.Texture.Buffer.Span.GpuVa = S->Base + 0x200000;
    Image.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    S->Driver.Bindings.Resources[0] = &Input;
    S->Driver.Bindings.Samplers[0] = &Filter;
    F->pfnSetBlendState(H, (D3D10DDI_HBLENDSTATE){0}, NULL, MAXDWORD);
    F->pfnDestroyShader(H, Ps);
    F->pfnCreatePixelShader(H, WindowPlainPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(H, Ps);
    State[2][0] = State[2][1] = 32;
    State[2][2] = 1;
    State[2][3] = 8;
    State[4][0] = State[4][1] = 10;
    State[4][2] = State[4][3] = 32;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(H, Constants, 0, NULL, State, 0, 0, 0);
    Pixel = 0xff123456;
    Peer->Ddi.pfnResourceUpdateSubresourceUP(Peer->Handle, Peer->Resource, 0, &Box, &Pixel, 0, 0, 0);
    CHECK(S->Error == S_OK && Peer->Error == S_OK && S->Tiles[1] != Pixel);
    F->pfnDraw(H, 4, 0);
    CHECK(S->Error == S_OK && Pixels[1] == Pixel && S->Tiles[1] == Pixel && Pixels[0] == Outside);
    CHECK(S->Completions == Completions + 4);
    F->pfnDestroyShader(H, Ps);
    F->pfnCreatePixelShader(H, WindowPS, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(H, Ps);
    State[2][3] = 0;
    State[8][3] = 1;
    F->pfnDefaultConstantBufferUpdateSubresourceUP(H, Constants, 0, NULL, State, 0, 0, 0);
    Pixel = 0xff654321;
    Peer->Ddi.pfnResourceUpdateSubresourceUP(Peer->Handle, Peer->Resource, 0, &Box, &Pixel, 0, 0, 0);
    CHECK(S->Error == S_OK && Peer->Error == S_OK && S->Tiles[1] != Pixel);
    F->pfnDraw(H, 4, 0);
    CHECK(S->Error == S_OK && Pixels[1] == Pixel && S->Tiles[1] == Pixel && Pixels[0] == Outside);
    CHECK(S->Completions == Completions + 6);
    Completions += 4;
    S->Driver.Bindings.Resources[0] = NULL;
    S->Driver.Bindings.Samplers[0] = NULL;
    F->pfnDestroyShader(H, Ps);
    F->pfnCreatePixelShader(H, Brush, Ps, Runtime, &PsIo);
    F->pfnPsSetShader(H, Ps);
    F->pfnSetBlendState(H, BlendState, NULL, MAXDWORD);

    Pixel = 0xff034060;
    Peer->Ddi.pfnResourceUpdateSubresourceUP(Peer->Handle, Peer->Resource, 0, &Box, &Pixel, 0, 0, 0);
    CHECK(Peer->Error == S_OK && Pixels[1] == Pixel);
    S->LockError = E_OUTOFMEMORY;
    F->pfnDraw(H, 4, 0);
    S->LockError = S_OK;
    CHECK(S->Error == E_OUTOFMEMORY && S->Completions == Completions + 4 && S->Tiles[1] == 0xff812030);
    CHECK(!S->Driver.Transfer.Busy && !S->Locked && !S->Slot->Render->Locked);
    CHECK(S->Slot->Content == LinearNewer && Pixels[1] == Pixel);
    Pixel = 0xff102030;
    Peer->Ddi.pfnResourceUpdateSubresourceUP(Peer->Handle, Peer->Resource, 0, &Box, &Pixel, 0, 0, 0);
    CHECK(Peer->Error == S_OK && Pixels[1] == Pixel);
    CheckCompletion(S, E_OUTOFMEMORY);
    F->pfnDraw(H, 4, 0);
    CHECK(S->Error == E_OUTOFMEMORY && S->Completions == Completions + 4 && Pixels[1] == Pixel);
    S->Error = S_OK;
    F->pfnDestroyRasterizerState(H, Rs);
    F->pfnDestroyBlendState(H, BlendState);
    F->pfnDestroyRenderTargetView(H, View);
    F->pfnDestroyResource(H, Constants);
    F->pfnDestroyShader(H, Vs);
    F->pfnDestroyShader(H, Ps);
    free(Vs.pDrvPrivate);
    free(Ps.pDrvPrivate);
    CHECK(S->Error == S_OK && S->Driver.LiveResources == 1);
}

int main(void)
{
    D3D10DDI_MIPINFO Mip = {5, 3, 1, 5, 3, 1};
    UINT Initial[3][5] = {{1, 2, 3, 4, 5}, {6}, {7}};
    D3D10_DDIARG_SUBRESOURCE_UP Data = {Initial, sizeof(Initial[0]), 0};
    D3D11DDIARG_CREATERESOURCE Desc = {0};
    D3D10_DDI_BOX Box = {0, 0, 0, 1, 1, 1};
    UINT Pixel = 0xff010203;
    LG110_RESOURCE *Ref;
    const LG110_TEXTURE *Texture;
    SESSION *P = &Producer, *C = &Consumer;
    CHECK(!Start(&Producer, 17, 0x400000));
    CHECK(!Start(&Consumer, 27, 0x800000));
    Desc.pMipInfoList = &Mip;
    Desc.pInitialDataUP = &Data;
    Desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Desc.MipLevels = Desc.ArraySize = Desc.SampleDesc.Count = 1;
    Desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    Desc.MiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED;
    Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE | D3D10_DDI_BIND_PRESENT;
    Desc.Usage = D3D10_DDI_USAGE_STAGING;
    P->Ddi.pfnCreateResource(P->Handle, &Desc, P->Resource, P->Cookie);
    CHECK(FAILED(P->Error) && !P->Slot && P->Allocations == 1);
    P->Error = S_OK;
    Desc.Usage = D3D10_DDI_USAGE_DEFAULT;
    memset(Pixels, 0xab, sizeof(Pixels));
    P->Ddi.pfnCreateResource(P->Handle, &Desc, P->Resource, P->Cookie);
    CHECK(P->Error == S_OK && P->Slot && P->Allocations == 2 && P->Waits == 2);
    CHECK(P->Slot->Shared && P->Slot->BindFlags == Desc.BindFlags);
    CHECK(Exported.Kind == LG110_LAYOUT_BGRA8 && Exported.Pitch == 24 && Exported.Bytes == LG110_LAYOUT_PAGE);
    CHECK(Pixels[0] == 1 && Pixels[4] == 5 && Pixels[5] == 0xabababab && Pixels[6] == 6 && Pixels[12] == 7);
    CHECK(!TestReadOnly());
    CHECK(!TestOpen(C));
    CHECK(C->Slot->Shared && !(C->Slot->BindFlags & D3D10_DDI_BIND_PRESENT));
    CHECK(Lg110ResolveSurface(C->Slot, FALSE) == S_OK && !C->TileLive);
    CHECK(Lg110ReferenceView(&C->Driver, C->Resource, D3D10_DDI_BIND_SHADER_RESOURCE, &Ref, &Texture) == S_OK);
    CHECK(Texture->Buffer.Allocation == C->Local && Texture->Buffer.Span.GpuVa == C->Base && Texture->Pitch == 24);
    CHECK(!TestPublish(P) && P->Completions == 2);
    C->Ddi.pfnResourceUpdateSubresourceUP(C->Handle, C->Resource, 0, &Box, &Pixel, 0, 0, 0);
    CHECK(C->Error == S_OK && Pixels[0] == Pixel);
    CHECK(!TestPublish(P) && Pixels[0] == Pixel);
    TestBlend(P, C);
    P->Ddi.pfnDestroyResource(P->Handle, P->Resource);
    CHECK(!P->Slot && P->Releases == 1 && !P->TileLive && C->Resident && C->Mapped);
    CHECK(Lg110CloseResources(&P->Driver) == S_OK && Pixels[1] == 0xff102030);
    CHECK(!TestPublish(C));
    C->LockError = DXGI_DDI_ERR_WASSTILLDRAWING;
    C->Tiles[0] = 0;
    CHECK(Lg110ClearTarget(&C->Driver, C->Slot, 0) == E_FAIL);
    CHECK(C->Completions == 3 && !C->Driver.Transfer.Busy && !C->Locked && !C->Slot->Render->Locked);
    CHECK(C->Slot->Content == LinearNewer && Pixels[0] == Pixel);
    C->LockError = S_OK;
    CheckCompletion(C, E_FAIL);
    C->Ddi.pfnDestroyResource(C->Handle, C->Resource);
    CHECK(!C->Slot && C->Driver.LiveResources == 1 && C->Mapped);
    Lg110ReleaseTarget(Ref);
    CHECK(!C->Driver.LiveResources && C->Releases == 14 && !C->TileLive && !C->Mapped);
    CHECK(!Start(P, 17, 0x400000) && P->Driver.TransferError == S_OK);
    P->Driver.GraphicsReady = FALSE;
    Desc.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
    P->Ddi.pfnCreateResource(P->Handle, &Desc, P->Resource, P->Cookie);
    CHECK(P->Error == S_OK && P->Slot && P->Slot->Shared && P->Slot->BindFlags == Desc.BindFlags);
    CHECK(Lg110PrepareDraw(&P->Driver, P->Slot, NULL, NULL, &Texture, NULL) == DXGI_ERROR_UNSUPPORTED);
    CHECK(!Texture && !P->TileLive && Pixels[0] == 1 && P->Slot->Texture.Buffer.Allocation == P->Local);
    P->Ddi.pfnDestroyResource(P->Handle, P->Resource);
    CHECK(!P->Slot && P->Releases == 2 && !P->Driver.LiveResources);
    CHECK(Lg110CloseResources(&P->Driver) == S_OK && Lg110CloseResources(&C->Driver) == S_OK);
    puts("LG110 shared BGRA8: create, import, independent VA, clipped blend, peer update, publish errors, EVENT, Present and lifetime: PASS");
    return 0;
}
