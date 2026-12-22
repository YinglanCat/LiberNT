/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Identify the LG110 render adapter and negotiate D3D device support
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#define WIN32_NO_STATUS
#include "umd.h"
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include "layout.h"
#include "present.h"
#include <stdlib.h>

typedef struct _LG110_ADAPTER
{
    D3D10DDI_HRTADAPTER Runtime;
    PFND3DDDI_QUERYADAPTERINFOCB Query;
} LG110_ADAPTER;

static HRESULT
QueryIdentity(const LG110_ADAPTER *Adapter, LG110_ADAPTER_INFO *Info)
{
    D3DDDICB_QUERYADAPTERINFO Query = {Info, sizeof(*Info)};
    HRESULT Result;

    ZeroMemory(Info, sizeof(*Info));
    Result = Adapter->Query(Adapter->Runtime.handle, &Query);
    if (FAILED(Result))
        return Result;
    if (Result != S_OK || Info->Signature != LG110_ADAPTER_SIGNATURE || Info->Version != LG110_ADAPTER_VERSION ||
        Info->Size != sizeof(*Info) || Info->VendorId != LG110_VENDOR_ID || Info->DeviceId != LG110_DEVICE_ID ||
        Info->RevisionId != LG110_REVISION_ID || Info->LayoutSize != sizeof(LG110_LAYOUT) ||
        Info->PageBytes != LG110_LAYOUT_PAGE || Info->CommandBytes != LG110_COPY_IB_BYTES || Info->CopyReady > 1)
        return DXGI_ERROR_UNSUPPORTED;
    return S_OK;
}

static BOOL
CopyAvailable(D3D10DDI_HADAPTER Adapter, LG110_ADAPTER_INFO *Capabilities)
{
    const LG110_ADAPTER *Object = Adapter.pDrvPrivate;
    LG110_ADAPTER_INFO Info;
    UINT Ordinal;
    if (!Object || QueryIdentity(Object, &Info) != S_OK || Info.CopyReady != 1 ||
        Lg110FindCopyNode(Adapter, &Ordinal) != S_OK)
        return FALSE;
    if (Capabilities)
        *Capabilities = Info;
    return TRUE;
}

BOOL APIENTRY
RosD3D11SupportsComposition(D3D10DDI_HADAPTER Adapter)
{
    LG110_ADAPTER_INFO Info;
    return CopyAvailable(Adapter, &Info) && Info.GraphicsReady == 1 && Info.InverseBlendReady == 1;
}

static SIZE_T APIENTRY
DeviceSize(D3D10DDI_HADAPTER Adapter, const D3D10DDIARG_CALCPRIVATEDEVICESIZE *Args)
{
    return Args && Args->Interface == NATIVE_WDDM20_INTERFACE && Args->Version == (NATIVE_WDDM20_BUILD << 16) &&
           !(Args->Flags & ~D3D11DDI_CREATEDEVICE_FLAG_SINGLETHREADED) && CopyAvailable(Adapter, NULL) ?
           sizeof(LG110_DEVICE) : 0;
}

static HRESULT APIENTRY
CreateDevice(D3D10DDI_HADAPTER Adapter, D3D10DDIARG_CREATEDEVICE *Args)
{
    LG110_DEVICE *Device;
    LG110_ADAPTER_INFO Info;
    HRESULT Status;
    if (!Adapter.pDrvPrivate || !Args)
        return E_INVALIDARG;
    if (Args->Interface != NATIVE_WDDM20_INTERFACE || Args->Version != (NATIVE_WDDM20_BUILD << 16) ||
        (Args->Flags & ~D3D11DDI_CREATEDEVICE_FLAG_SINGLETHREADED) || !CopyAvailable(Adapter, &Info))
        return DXGI_ERROR_UNSUPPORTED;
    Device = Args->hDrvDevice.pDrvPrivate;
    if (!Device || !Args->p11DeviceFuncs)
        return E_INVALIDARG;
    ZeroMemory(Device, sizeof(*Device));
    Device->Adapter = Adapter;
    Device->RuntimeAdapter = ((LG110_ADAPTER *)Adapter.pDrvPrivate)->Runtime.handle;
    Device->GraphicsReady = Info.GraphicsReady == 1;
    Device->InverseBlendReady = Device->GraphicsReady && Info.InverseBlendReady == 1;
    ZeroMemory(Args->p11DeviceFuncs, sizeof(D3DWDDM2_0DDI_DEVICEFUNCS));
    Status = Lg110OpenResources(Args);
    if (Status == S_OK && Device->GraphicsReady)
    {
        Lg110InstallPipeline((D3DWDDM2_0DDI_DEVICEFUNCS *)Args->p11DeviceFuncs);
        Lg110InstallPresent(Args);
    }
    return Status;
}

static HRESULT APIENTRY
CloseAdapter(D3D10DDI_HADAPTER Adapter)
{
    if (!Adapter.pDrvPrivate)
        return E_INVALIDARG;
    free(Adapter.pDrvPrivate);
    return S_OK;
}

static HRESULT APIENTRY
GetSupportedVersions(D3D10DDI_HADAPTER Adapter, UINT32 *Count, UINT64 *Versions)
{
    if (!Adapter.pDrvPrivate || !Count)
        return E_INVALIDARG;
    if (!CopyAvailable(Adapter, NULL))
    {
        *Count = 0;
        return S_OK;
    }
    if (Versions && !*Count)
        return E_INVALIDARG;
    *Count = 1;
    if (Versions)
        *Versions = ((UINT64)NATIVE_WDDM20_INTERFACE << 32) | ((UINT64)NATIVE_WDDM20_BUILD << 16);
    return S_OK;
}

static HRESULT APIENTRY
GetCaps(D3D10DDI_HADAPTER Adapter, const D3D10_2DDIARG_GETCAPS *Args)
{
    if (!Adapter.pDrvPrivate || !Args || !Args->pData)
        return E_INVALIDARG;
    switch (Args->Type)
    {
        case D3D11DDICAPS_3DPIPELINESUPPORT:
        case D3D11DDICAPS_THREADING:
        case D3D11DDICAPS_SHADER:
            if (Args->pInfo || Args->DataSize != sizeof(UINT))
                return E_INVALIDARG;
            ZeroMemory(Args->pData, Args->DataSize);
            return S_OK;
        case D3DWDDM2_0DDICAPS_MEMORY_ARCHITECTURE:
        {
            const D3DWDDM2_0DDI_MEMORY_ARCHITECTURE_CAPS Memory = {FALSE, FALSE};
            if (Args->pInfo || Args->DataSize != sizeof(Memory))
                return E_INVALIDARG;
            CopyMemory(Args->pData, &Memory, sizeof(Memory));
            return S_OK;
        }
        case D3DWDDM2_0DDICAPS_GPUVA_CAPS:
        {
            /* MapAllocation and the COPY/GFX packets use all 40 bits of the KMD's 4 KiB GPU VA. */
            const D3DWDDM2_0DDI_GPUVA_CAPS_DATA GpuVa = {40};
            if (Args->pInfo || Args->DataSize != sizeof(GpuVa))
                return E_INVALIDARG;
            if (!CopyAvailable(Adapter, NULL))
                return DXGI_ERROR_UNSUPPORTED;
            CopyMemory(Args->pData, &GpuVa, sizeof(GpuVa));
            return S_OK;
        }
        default:
            return E_NOTIMPL;
    }
}

static HRESULT
Identify(const LG110_ADAPTER *Adapter)
{
    HANDLE RuntimeAdapter = Adapter->Runtime.handle;
    D3DKMT_QUERYADAPTERINFO Query = {0};
    D3DKMT_QUERY_DEVICE_IDS Ids = {0};
    D3DKMT_ADAPTERTYPE Type = {0};
    LG110_ADAPTER_INFO Info;
    BOOL PrivateIdentity;
    NTSTATUS Status;

    /* LiberNT native.cpp passes the selected adapter's KMT handle in hRTAdapter. */
    Query.hAdapter = (D3DKMT_HANDLE)(ULONG_PTR)RuntimeAdapter;
    if (!Query.hAdapter || (HANDLE)(ULONG_PTR)Query.hAdapter != RuntimeAdapter)
        return E_INVALIDARG;
    Query.Type = KMTQAITYPE_PHYSICALADAPTERDEVICEIDS;
    Query.pPrivateDriverData = &Ids;
    Query.PrivateDriverDataSize = sizeof(Ids);
    Status = D3DKMTQueryAdapterInfo(&Query);
    /* dxgkrnl maps missing PCI location (STATUS_NOT_SUPPORTED) to STATUS_INVALID_PARAMETER at KMT exit. */
    PrivateIdentity = Status == STATUS_INVALID_PARAMETER || Status == STATUS_NOT_SUPPORTED;
    if (Status != 0 && !PrivateIdentity)
        return Status < 0 ? HRESULT_FROM_NT(Status) : E_FAIL;
    if (!PrivateIdentity && (Ids.PhysicalAdapterIndex || Ids.DeviceIds.VendorID != LG110_VENDOR_ID ||
        Ids.DeviceIds.DeviceID != LG110_DEVICE_ID || Ids.DeviceIds.RevisionID != LG110_REVISION_ID))
        return DXGI_ERROR_UNSUPPORTED;

    Query.Type = KMTQAITYPE_ADAPTERTYPE;
    Query.pPrivateDriverData = &Type;
    Query.PrivateDriverDataSize = sizeof(Type);
    Status = D3DKMTQueryAdapterInfo(&Query);
    if (Status != 0)
        return Status < 0 ? HRESULT_FROM_NT(Status) : E_FAIL;
    if (!Type.RenderSupported || Type.SoftwareDevice)
        return DXGI_ERROR_UNSUPPORTED;
    return PrivateIdentity ? QueryIdentity(Adapter, &Info) : S_OK;
}

HRESULT
Lg110FindCopyNode(D3D10DDI_HADAPTER Adapter, UINT *Ordinal)
{
    const LG110_ADAPTER *Object = Adapter.pDrvPrivate;
    D3DKMT_WDDM_2_0_CAPS Caps = {0};
    D3DKMT_QUERYADAPTERINFO Query = {0};
    UINT Index;
    NTSTATUS Status;

    if (!Object || !Ordinal)
        return E_INVALIDARG;
    Query.hAdapter = (D3DKMT_HANDLE)(ULONG_PTR)Object->Runtime.handle;
    Query.Type = KMTQAITYPE_WDDM_2_0_CAPS;
    Query.pPrivateDriverData = &Caps;
    Query.PrivateDriverDataSize = sizeof(Caps);
    Status = D3DKMTQueryAdapterInfo(&Query);
    if (Status != 0)
        return Status < 0 ? HRESULT_FROM_NT(Status) : E_FAIL;
    if (!Caps.GpuMmuSupported)
        return DXGI_DDI_ERR_UNSUPPORTED;

    Query.Type = KMTQAITYPE_NODEMETADATA;
    /* WDK d3dkmddi.h: DXGK_MAX_ASYMETRICAL_PROCESSING_NODES. */
    for (Index = 0; Index < 64; ++Index)
    {
        D3DKMT_NODEMETADATA Node = {0};
        Node.NodeOrdinalAndAdapterIndex = Index;
        Query.pPrivateDriverData = &Node;
        Query.PrivateDriverDataSize = sizeof(Node);
        Status = D3DKMTQueryAdapterInfo(&Query);
        if (Status != 0)
            return Status < 0 ? HRESULT_FROM_NT(Status) : E_FAIL;
        if (Node.NodeOrdinalAndAdapterIndex != Index)
            return E_FAIL;
        if (Node.NodeData.EngineType == DXGK_ENGINE_TYPE_COPY && Node.NodeData.GpuMmuSupported)
        {
            *Ordinal = Index;
            return S_OK;
        }
    }
    return DXGI_DDI_ERR_UNSUPPORTED;
}

HRESULT APIENTRY
OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *Open)
{
    static const D3D10_2DDI_ADAPTERFUNCS Functions = {
        DeviceSize, CreateDevice, CloseAdapter, GetSupportedVersions, GetCaps
    };
    LG110_ADAPTER Candidate, *Adapter;
    HRESULT Result;

    if (!Open || !Open->pAdapterFuncs_2 || !Open->pAdapterCallbacks ||
        !Open->pAdapterCallbacks->pfnQueryAdapterInfoCb)
        return E_INVALIDARG;
    Candidate.Runtime = Open->hRTAdapter;
    Candidate.Query = Open->pAdapterCallbacks->pfnQueryAdapterInfoCb;
    Result = Identify(&Candidate);
    if (FAILED(Result))
        return Result;
    Adapter = malloc(sizeof(*Adapter));
    if (!Adapter)
        return E_OUTOFMEMORY;
    *Adapter = Candidate;
    *Open->pAdapterFuncs_2 = Functions;
    Open->hAdapter.pDrvPrivate = Adapter;
    return S_OK;
}
