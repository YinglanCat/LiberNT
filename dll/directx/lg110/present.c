/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Present LG110 allocations to DXGI and rotate swap-chain backing stores
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "present.h"
#include <dxgi.h>

static HRESULT
Drain(LG110_DEVICE *Device)
{
    HRESULT Status;

    if (!Device || Device->Closing || !Device->Transfer.Ib.Device || !Device->Transfer.Context)
        return E_INVALIDARG;
    Status = Lg110DrainResources(Device);
    return Status == S_OK ? Device->TransferError : Status;
}

static LG110_RESOURCE *
Surface(LG110_DEVICE *Device, DXGI_DDI_HRESOURCE Handle)
{
    LG110_RESOURCE *const *Slot = (LG110_RESOURCE *const *)Handle;
    LG110_RESOURCE *Object = Slot ? *Slot : NULL;

    if (!Object || Object->Owner != Device || !Object->Runtime || !Object->References ||
        !(Object->BindFlags & D3D10_DDI_BIND_PRESENT) || Object->CpuAccess || Object->Tiled ||
        Object->Locked || !Object->Resident || Object->ReleaseVaWithAllocation ||
        Object->Texture.Buffer.Device != Device->Transfer.Ib.Device || !Object->Texture.Buffer.Allocation ||
        (Object->Render && (Object->Render->Locked || Object->Render->Owner != Device ||
                            !Object->Render->Resident || Object->Render->ReleaseVaWithAllocation)))
        return NULL;
    return Object;
}

static HRESULT APIENTRY
Present(DXGI_DDI_ARG_PRESENT *Args)
{
    LG110_DEVICE *Device;
    LG110_RESOURCE *Source, *Destination = NULL;
    DXGIDDICB_PRESENT Call = {0};
    HRESULT Status;

    if (!Args || !Args->hDevice || !Args->hSurfaceToPresent || !Args->pDXGIContext ||
        Args->SrcSubResourceIndex || Args->DstSubResourceIndex || Args->Flags.Blt == Args->Flags.Flip ||
        Args->Flags.Reserved || (Args->Flags.Flip && Args->hDstResource))
        return E_INVALIDARG;
    if (Args->Flags.PreferRight || Args->Flags.TemporaryMono || Args->Flags.AllowTearing ||
        Args->Flags.AllowFlexibleRefresh || (UINT)Args->FlipInterval > DXGI_DDI_FLIP_INTERVAL_FOUR)
        return DXGI_ERROR_UNSUPPORTED;

    Device = (LG110_DEVICE *)Args->hDevice;
    if (!Device->PresentCb)
        return E_INVALIDARG;
    Status = Drain(Device);
    if (Status != S_OK)
        return Status;
    Source = Surface(Device, Args->hSurfaceToPresent);
    if (!Source)
        return E_INVALIDARG;
    if (Args->hDstResource)
    {
        Destination = Surface(Device, Args->hDstResource);
        if (!Destination || Destination->Texture.Buffer.Allocation == Source->Texture.Buffer.Allocation)
            return E_INVALIDARG;
        Status = Lg110ResolveSurface(Destination, FALSE);
        if (Status != S_OK)
            return Status;
        Call.hDstAllocation = Destination->Texture.Buffer.Allocation;
    }
    Status = Lg110ResolveSurface(Source, FALSE);
    if (Status != S_OK)
        return Status;
    Call.hSrcAllocation = Source->Texture.Buffer.Allocation;
    Call.pDXGIContext = Args->pDXGIContext;
    Call.hContext = Device->Transfer.Context;
    Status = Device->PresentCb(Device->Transfer.Ib.Device, &Call);
    if (Status == S_OK && Destination && Destination->Render)
        Destination->Content = LinearNewer;
    return Status;
}

static VOID
CopyIdentity(LG110_RESOURCE *Destination, const LG110_RESOURCE *Source)
{
    Destination->Texture.Buffer = Source->Texture.Buffer;
    Destination->Render = Source->Render;
    Destination->Content = Source->Content;
}

static HRESULT APIENTRY
RotateResourceIdentities(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *Args)
{
    LG110_RESOURCE *Objects[DXGI_MAX_SWAP_CHAIN_BUFFERS], First;
    LG110_DEVICE *Device;
    UINT Index, Previous;
    HRESULT Status;

    if (!Args || !Args->pResources || Args->Resources < 2 || Args->Resources > ARRAYSIZE(Objects))
        return E_INVALIDARG;
    Device = (LG110_DEVICE *)Args->hDevice;
    Status = Drain(Device);
    if (Status != S_OK)
        return Status;
    for (Index = 0; Index < Args->Resources; ++Index)
    {
        LG110_RESOURCE *Object = Surface(Device, Args->pResources[Index]);
        if (!Object)
            return E_INVALIDARG;
        if (Index && (Object->BindFlags != Objects[0]->BindFlags || Object->Shared != Objects[0]->Shared ||
                      Object->Texture.Width != Objects[0]->Texture.Width ||
                      Object->Texture.Height != Objects[0]->Texture.Height ||
                      Object->Texture.Pitch != Objects[0]->Texture.Pitch))
            return E_INVALIDARG;
        for (Previous = 0; Previous < Index; ++Previous)
        {
            if (Objects[Previous]->Runtime == Object->Runtime ||
                Objects[Previous]->Texture.Buffer.Allocation == Object->Texture.Buffer.Allocation ||
                (Object->Render && Objects[Previous]->Render == Object->Render))
                return E_INVALIDARG;
        }
        Objects[Index] = Object;
    }

    CopyIdentity(&First, Objects[0]);
    for (Index = 1; Index < Args->Resources; ++Index)
        CopyIdentity(Objects[Index - 1], Objects[Index]);
    CopyIdentity(Objects[Index - 1], &First);

    for (Index = 0; Index < ARRAYSIZE(Device->Bindings.Resources); ++Index)
    {
        LG110_SRV *View = Device->Bindings.Resources[Index];
        if (!View)
            continue;
        for (Previous = 0; Previous < Args->Resources; ++Previous)
        {
            if (View->Source != Objects[Previous])
                continue;
            Lg110RefreshShaderView(View);
            break;
        }
    }
    return S_OK;
}

VOID
Lg110InstallPresent(const D3D10DDIARG_CREATEDEVICE *Args)
{
    LG110_DEVICE *Device = Args->hDrvDevice.pDrvPrivate;
    DXGI1_1_DDI_BASE_FUNCTIONS *Functions = Args->DXGIBaseDDI.pDXGIDDIBaseFunctions2;
    const DXGI_DDI_BASE_CALLBACKS *Callbacks = Args->DXGIBaseDDI.pDXGIBaseCallbacks;

    if (!Functions || !Callbacks || !Callbacks->pfnPresentCb)
        return;
    Device->PresentCb = Callbacks->pfnPresentCb;
    Functions->pfnPresent = Present;
    Functions->pfnRotateResourceIdentities = RotateResourceIdentities;
}
