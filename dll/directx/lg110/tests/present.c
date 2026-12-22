/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise the DXGI runtime callback and swap-chain identity rotation
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "../present.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(Test) do { if (!(Test)) { fprintf(stderr, "present.c:%d: %s\n", __LINE__, #Test); exit(1); } } while (0)

static LG110_DEVICE Device, Other;
static DXGI1_4_DDI_BASE_FUNCTIONS Functions;
static LG110_RESOURCE Buffers[16], *Slots[16], Render;
static DXGI_DDI_HRESOURCE Handles[16];
static DXGI_DDI_ARG_PRESENT Args;
static DXGIDDICB_PRESENT Received;
static HRESULT DrainResult, ResolveResult, PresentResult;
static UINT Drains, Resolves, Calls;
static LG110_RESOURCE *LastResolved;

HRESULT
Lg110DrainResources(LG110_DEVICE *Owner)
{
    CHECK(Owner == &Device);
    ++Drains;
    LastResolved = NULL;
    return DrainResult;
}

HRESULT
Lg110ResolveSurface(LG110_RESOURCE *Resource, BOOL ToRender)
{
    CHECK(Drains && DrainResult == S_OK && Device.TransferError == S_OK && !ToRender);
    CHECK(Resource->Owner == &Device && !Resource->Locked);
    ++Resolves;
    LastResolved = Resource;
    if (ResolveResult == S_OK && Resource->Render && Resource->Content == TiledNewer)
        Resource->Content = InSync;
    return ResolveResult;
}

static HRESULT APIENTRY
PresentCb(HANDLE Runtime, DXGIDDICB_PRESENT *Call)
{
    UINT Index;
    CHECK(Runtime == Device.Transfer.Ib.Device && Call->hContext == Device.Transfer.Context);
    CHECK(Call->pDXGIContext == &Args && LastResolved && ResolveResult == S_OK);
    CHECK(Call->hSrcAllocation == LastResolved->Texture.Buffer.Allocation);
    CHECK(!Call->BroadcastContextCount && !Call->BroadcastSrcAllocation && !Call->BroadcastDstAllocation);
    for (Index = 0; Index < ARRAYSIZE(Call->BroadcastContext); ++Index)
        CHECK(!Call->BroadcastContext[Index]);
    CHECK(!Call->PrivateDriverDataSize && !Call->pPrivateDriverData && !Call->bOptimizeForComposition);
    CHECK(!Call->SyncIntervalOverrideValid && !Call->SyncIntervalOverride);
    Received = *Call;
    ++Calls;
    return PresentResult;
}

static HRESULT APIENTRY
OtherEntry(DXGI_DDI_ARG_PRESENT1 *Unused)
{
    UNREFERENCED_PARAMETER(Unused);
    return E_NOTIMPL;
}

static void
Install(void)
{
    DXGI_DDI_BASE_CALLBACKS Callbacks = {0};
    D3D10DDIARG_CREATEDEVICE Create = {0};

    Device.Transfer.Ib.Device = Create.hRTDevice.handle = &Functions;
    Device.Transfer.Context = (HANDLE)(UINT_PTR)0x5432;
    Create.hDrvDevice.pDrvPrivate = &Device;
    Functions.pfnPresent1 = OtherEntry;
    Lg110InstallPresent(&Create);
    Create.DXGIBaseDDI.pDXGIDDIBaseFunctions2 = (DXGI1_1_DDI_BASE_FUNCTIONS *)&Functions;
    Lg110InstallPresent(&Create);
    Create.DXGIBaseDDI.pDXGIBaseCallbacks = &Callbacks;
    Lg110InstallPresent(&Create);
    CHECK(!Functions.pfnPresent && !Functions.pfnRotateResourceIdentities && !Device.PresentCb);
    Callbacks.pfnPresentCb = PresentCb;
    Lg110InstallPresent(&Create);
    CHECK(Functions.pfnPresent && Functions.pfnRotateResourceIdentities && Device.PresentCb == PresentCb);
    CHECK(Functions.pfnPresent1 == OtherEntry && !Functions.pfnBlt && !Functions.pfnQueryResourceResidency);
}

static void
InitBuffers(void)
{
    UINT Index;
    memset(Buffers, 0, sizeof(Buffers));
    for (Index = 0; Index < ARRAYSIZE(Buffers); ++Index)
    {
        LG110_RESOURCE *Object = Slots[Index] = &Buffers[Index];
        Handles[Index] = (DXGI_DDI_HRESOURCE)&Slots[Index];
        Object->Owner = &Device;
        Object->Runtime = &Handles[Index];
        Object->References = 2 + Index;
        Object->BindFlags = D3D10_DDI_BIND_PRESENT | D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
        Object->Resident = Object->Shared = TRUE;
        Object->Texture.Width = Object->Texture.Height = 64;
        Object->Texture.Pitch = 256;
        Object->Texture.Buffer.Device = Device.Transfer.Ib.Device;
        Object->Texture.Buffer.Allocation = 40 + Index;
        Object->Texture.Buffer.Span.GpuVa = (Index + 1ULL) * 0x100010000ULL;
        Object->Texture.Buffer.Span.SizeBytes = 16384;
    }
    Render.Owner = &Device;
    Render.Resident = Render.Tiled = TRUE;
    Render.Texture.Buffer.Allocation = 90;
    Buffers[0].Render = &Render;
    Buffers[0].Content = TiledNewer;
    Args.hDevice = (DXGI_DDI_HDEVICE)&Device;
    Args.hSurfaceToPresent = Handles[0];
    Args.pDXGIContext = &Args;
    Args.Flags.Blt = 1;
}

static void
CheckPresent(void)
{
    DXGI_DDI_ARG_PRESENT Request = Args;
    CHECK(Functions.pfnPresent(&Request) == S_OK);
    CHECK(Drains == 1 && Resolves == 1 && Calls == 1 && Buffers[0].Content == InSync);
    CHECK(Received.hSrcAllocation == 40 && !Received.hDstAllocation);
    CHECK(Request.hSurfaceToPresent == Handles[0] && Request.pDXGIContext == &Args && Request.Flags.Blt);
    Request.Flags.Blt = 0;
    Request.Flags.Flip = 1;
    Request.FlipInterval = DXGI_DDI_FLIP_INTERVAL_FOUR;
    PresentResult = DXGI_STATUS_OCCLUDED;
    CHECK(Functions.pfnPresent(&Request) == DXGI_STATUS_OCCLUDED && Calls == 2);
    PresentResult = DXGI_ERROR_DEVICE_REMOVED;
    CHECK(Functions.pfnPresent(&Args) == DXGI_ERROR_DEVICE_REMOVED && Calls == 3);
    PresentResult = S_OK;
    Request = Args;
    Request.hSurfaceToPresent = Handles[1];
    Request.hDstResource = Handles[0];
    CHECK(Functions.pfnPresent(&Request) == S_OK && Calls == 4);
    CHECK(Received.hSrcAllocation == 41 && Received.hDstAllocation == 40 && Buffers[0].Content == LinearNewer);
}

static void
CheckFailures(void)
{
    DXGI_DDI_ARG_PRESENT Request = Args;
    UINT Before = Calls, Prior = Resolves;
    CHECK(Functions.pfnPresent(NULL) == E_INVALIDARG);
    Request.pDXGIContext = NULL;
    CHECK(Functions.pfnPresent(&Request) == E_INVALIDARG);
    Request = Args;
    Request.SrcSubResourceIndex = 1;
    CHECK(Functions.pfnPresent(&Request) == E_INVALIDARG);
    Request = Args;
    Request.hDstResource = Handles[0];
    CHECK(Functions.pfnPresent(&Request) == E_INVALIDARG);
    Request = Args;
    Request.Flags.Flip = 1;
    CHECK(Functions.pfnPresent(&Request) == E_INVALIDARG);
    Request = Args;
    Request.Flags.TemporaryMono = 1;
    CHECK(Functions.pfnPresent(&Request) == DXGI_ERROR_UNSUPPORTED);
    Device.Closing = TRUE;
    CHECK(Functions.pfnPresent(&Args) == E_INVALIDARG);
    Device.Closing = FALSE;
    Slots[0] = NULL;
    CHECK(Functions.pfnPresent(&Args) == E_INVALIDARG);
    Slots[0] = &Buffers[0];
    Buffers[0].Owner = &Other;
    CHECK(Functions.pfnPresent(&Args) == E_INVALIDARG);
    Buffers[0].Owner = &Device;
    Buffers[0].BindFlags &= ~D3D10_DDI_BIND_PRESENT;
    CHECK(Functions.pfnPresent(&Args) == E_INVALIDARG);
    Buffers[0].BindFlags |= D3D10_DDI_BIND_PRESENT;
    Render.Locked = TRUE;
    CHECK(Functions.pfnPresent(&Args) == E_INVALIDARG);
    Render.Locked = FALSE;
    DrainResult = DXGI_ERROR_WAS_STILL_DRAWING;
    CHECK(Functions.pfnPresent(&Args) == DrainResult);
    DrainResult = S_OK;
    Device.TransferError = DXGI_ERROR_DEVICE_REMOVED;
    CHECK(Functions.pfnPresent(&Args) == Device.TransferError && Resolves == Prior);
    Device.TransferError = S_OK;
    ResolveResult = E_OUTOFMEMORY;
    CHECK(Functions.pfnPresent(&Args) == ResolveResult && Resolves == Prior + 1);
    ResolveResult = S_OK;
    CHECK(Calls == Before);
}

static void
CheckRejectedRotation(void)
{
    DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES Rotate = {Args.hDevice, Handles, 1};
    UINT Index;
    CHECK(Functions.pfnRotateResourceIdentities(NULL) == E_INVALIDARG);
    CHECK(Functions.pfnRotateResourceIdentities(&Rotate) == E_INVALIDARG);
    Rotate.Resources = 17;
    CHECK(Functions.pfnRotateResourceIdentities(&Rotate) == E_INVALIDARG);
    Rotate.Resources = 3;
    Slots[2] = Slots[0];
    CHECK(Functions.pfnRotateResourceIdentities(&Rotate) == E_INVALIDARG);
    Slots[2] = &Buffers[2];
    Buffers[2].Texture.Pitch += 8;
    CHECK(Functions.pfnRotateResourceIdentities(&Rotate) == E_INVALIDARG);
    Buffers[2].Texture.Pitch -= 8;
    Buffers[2].Resident = FALSE;
    CHECK(Functions.pfnRotateResourceIdentities(&Rotate) == E_INVALIDARG);
    Buffers[2].Resident = TRUE;
    Buffers[2].ReleaseVaWithAllocation = TRUE;
    CHECK(Functions.pfnRotateResourceIdentities(&Rotate) == E_INVALIDARG);
    Buffers[2].ReleaseVaWithAllocation = FALSE;
    DrainResult = E_FAIL;
    CHECK(Functions.pfnRotateResourceIdentities(&Rotate) == E_FAIL);
    DrainResult = S_OK;
    for (Index = 0; Index < Rotate.Resources; ++Index)
    {
        CHECK(Slots[Index] == &Buffers[Index] && Buffers[Index].Runtime == &Handles[Index]);
        CHECK(Buffers[Index].Texture.Buffer.Allocation == 40 + Index);
        CHECK(Buffers[Index].Texture.Buffer.Span.GpuVa == (Index + 1ULL) * 0x100010000ULL);
        CHECK(Buffers[Index].Render == (Index ? NULL : &Render));
    }
}

static void
CheckRotation(UINT Count)
{
    DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES Rotate = {Args.hDevice, Handles, Count};
    LG110_RTV Output = {&Device, &Buffers[1]};
    LG110_SRV View = {&Device, &Buffers[0], {0x10000, 0xa00001, 0x40100040}};
    LG110_SRV Unbound = View, Unrelated = {&Device, &Buffers[15], {0x100000, 0xa00010}};
    UINT Index, Prior = Resolves;

    InitBuffers();
    Device.Bindings.Output = &Output;
    Device.Bindings.Resources[127] = &View;
    Device.Bindings.Resources[0] = &Unrelated;
    CHECK(Functions.pfnRotateResourceIdentities(&Rotate) == S_OK && Resolves == Prior);
    for (Index = 0; Index < Count; ++Index)
    {
        UINT Next = (Index + 1) % Count;
        LG110_RESOURCE *Object = Slots[Index];
        CHECK(Object == &Buffers[Index] && Handles[Index] == (DXGI_DDI_HRESOURCE)&Slots[Index]);
        CHECK(Object->Runtime == &Handles[Index] && Object->Owner == &Device && Object->References == 2 + Index);
        CHECK(Object->Texture.Buffer.Allocation == 40 + Next && Object->Resident && !Object->ReleaseVaWithAllocation);
        CHECK(Object->Texture.Buffer.Span.GpuVa == (Next + 1ULL) * 0x100010000ULL);
        CHECK(Object->Render == (Next ? NULL : &Render) && Object->Content == (Next ? LinearNewer : TiledNewer));
    }
    CHECK(Device.Bindings.Output == &Output && Output.Target == Slots[1]);
    CHECK(Device.Bindings.Resources[127] == &View && View.Source == Slots[0]);
    CHECK(View.Image[0] == 0x20000 && View.Image[1] == 0xa00002 && View.Image[2] == 0x40100040);
    CHECK(Unrelated.Image[0] == (Count == 16 ? 0x10000 : 0x100000));
    CHECK(Unrelated.Image[1] == (Count == 16 ? 0xa00001 : 0xa00010));
    Lg110RefreshShaderView(&Unbound);
    CHECK(!memcmp(View.Image, Unbound.Image, sizeof(View.Image)));
    CHECK(Functions.pfnPresent(&Args) == S_OK && Received.hSrcAllocation == 41);
    if (Count > 2)
    {
        DXGI_DDI_HRESOURCE Pair[] = {Handles[0], Handles[Count - 1]};
        Rotate.Resources = ARRAYSIZE(Pair);
        Rotate.pResources = Pair;
        CHECK(Functions.pfnRotateResourceIdentities(&Rotate) == S_OK);
        CHECK(View.Image[0] == 0x10000 && View.Image[1] == 0xa00001 && Buffers[0].Render == &Render);
        CHECK(Buffers[1].Texture.Buffer.Allocation == 42 && Buffers[Count - 1].Texture.Buffer.Allocation == 41);
        CHECK(Functions.pfnPresent(&Args) == S_OK && Received.hSrcAllocation == 40);
    }
    Device.Bindings.Output = NULL;
    Device.Bindings.Resources[127] = NULL;
    Device.Bindings.Resources[0] = NULL;
}

int main(void)
{
    Install();
    InitBuffers();
    CheckPresent();
    CheckFailures();
    CheckRejectedRotation();
    CheckRotation(2);
    CheckRotation(3);
    CheckRotation(16);
    puts("LG110 DXGI Present and RotateResourceIdentities: PASS");
    return 0;
}
