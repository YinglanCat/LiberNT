/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     WDDM allocation lifetime and D3D11 linear and tiled texture DDIs
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#include "view.h"
#include "resource.h"
#include "gfxsubmit.h"
#include "layout.h"
#include "diag.h"
#include <stdlib.h>
#include <string.h>

static HRESULT AllocateCommands(LG110_DEVICE *Device);
static LG110_RESOURCE *Lookup(LG110_DEVICE *Device, D3D10DDI_HRESOURCE Handle);
static HRESULT Retire(LG110_RESOURCE *Resource);
static HRESULT Upload(LG110_RESOURCE *Destination, UINT X, UINT Y, UINT Width, UINT Height,
                      const VOID *Data, UINT RowPitch);

static HRESULT
Checked(HRESULT Status)
{
    return Status == S_OK || FAILED(Status) ? Status : E_FAIL;
}

static VOID
Report(LG110_DEVICE *Device, HRESULT Status)
{
    if (!Device || !Device->SetError || Status == S_OK)
        return;
    if (Status == DXGI_ERROR_DEVICE_REMOVED)
        Status = D3DDDIERR_DEVICEREMOVED;
    if (Status == DXGI_ERROR_WAS_STILL_DRAWING)
        Status = DXGI_DDI_ERR_WASSTILLDRAWING;
    if (Status == DXGI_ERROR_UNSUPPORTED)
        Status = DXGI_DDI_ERR_UNSUPPORTED;
    Device->SetError(Device->Core, Checked(Status));
}

static HRESULT
AllocateBuffer(LG110_DEVICE *Device, const D3D11DDIARG_CREATERESOURCE *Desc, LG110_RESOURCE **Slot)
{
    const UINT Input = D3D10_DDI_BIND_VERTEX_BUFFER | D3D10_DDI_BIND_INDEX_BUFFER;
    const D3D10DDI_MIPINFO *Mip = Desc->pMipInfoList;
    LG110_RESOURCE *Object;
    if (!Slot)
        return E_INVALIDARG;
    *Slot = NULL;
    if ((Desc->BindFlags != D3D10_DDI_BIND_CONSTANT_BUFFER && (!Desc->BindFlags || (Desc->BindFlags & ~Input))) ||
        Desc->Usage > D3D10_DDI_USAGE_IMMUTABLE ||
        Desc->MiscFlags || Desc->MapFlags || Desc->pPrimaryDesc || Desc->ByteStride)
        return DXGI_DDI_ERR_UNSUPPORTED;
    if (!Mip || !Mip->TexelWidth || (Desc->BindFlags == D3D10_DDI_BIND_CONSTANT_BUFFER && Mip->TexelWidth % 16) ||
        Mip->TexelHeight != 1 || Mip->TexelDepth != 1 ||
        Desc->ArraySize != 1 || Desc->MipLevels != 1 || Desc->SampleDesc.Count != 1 || Desc->SampleDesc.Quality ||
        Desc->Format != DXGI_FORMAT_UNKNOWN || (Desc->pInitialDataUP && !Desc->pInitialDataUP->pSysMem) ||
        (Desc->Usage == D3D10_DDI_USAGE_IMMUTABLE && !Desc->pInitialDataUP) || Device->Closing)
        return E_INVALIDARG;
    if ((SIZE_T)Mip->TexelWidth + sizeof(*Object) < sizeof(*Object))
        return E_OUTOFMEMORY;
    Object = calloc(1, sizeof(*Object) + Mip->TexelWidth);
    if (!Object)
        return E_OUTOFMEMORY;
    Object->Owner = Device;
    Object->BindFlags = Desc->BindFlags;
    Object->References = 1;
    Object->Immutable = Desc->Usage == D3D10_DDI_USAGE_IMMUTABLE;
    Object->BufferBytes = Mip->TexelWidth;
    if (Desc->pInitialDataUP)
        memcpy(Object + 1, Desc->pInitialDataUP->pSysMem, Object->BufferBytes);
    ++Device->LiveResources;
    *Slot = Object;
    return S_OK;
}

static VOID APIENTRY
SetVertexBuffers(D3D10DDI_HDEVICE Handle, UINT Start, UINT Count, const D3D10DDI_HRESOURCE *Buffers,
                 const UINT *Strides, const UINT *Offsets)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RESOURCE *Objects[ARRAYSIZE(Device->Bindings.VertexBuffers)];
    UINT Index;

    if (!Device || Device->Closing || Start > ARRAYSIZE(Objects) || Count > ARRAYSIZE(Objects) - Start ||
        (Count && (!Buffers || !Strides || !Offsets)))
        return;
    for (Index = 0; Index < Count; ++Index)
    {
        LG110_RESOURCE *Object = Lookup(Device, Buffers[Index]);
        if (Buffers[Index].pDrvPrivate && (!Object || !Object->BufferBytes ||
            !(Object->BindFlags & D3D10_DDI_BIND_VERTEX_BUFFER) || Strides[Index] > 2048))
            return;
        Objects[Index] = Object;
    }
    for (Index = 0; Index < Count; ++Index)
    {
        Device->Bindings.VertexBuffers[Start + Index] = Objects[Index];
        Device->Bindings.VertexStrides[Start + Index] = Objects[Index] ? Strides[Index] : 0;
        Device->Bindings.VertexOffsets[Start + Index] = Objects[Index] ? Offsets[Index] : 0;
    }
}

static VOID APIENTRY
SetIndexBuffer(D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Buffer, DXGI_FORMAT Format, UINT Offset)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RESOURCE *Object = Lookup(Device, Buffer);
    UINT Bytes = Format == DXGI_FORMAT_R16_UINT ? 2 : Format == DXGI_FORMAT_R32_UINT ? 4 : 0;
    if (!Device || Device->Closing || (Buffer.pDrvPrivate &&
        (!Object || !(Object->BindFlags & D3D10_DDI_BIND_INDEX_BUFFER) || !Bytes || Offset % Bytes)))
    {
        Report(Device, E_INVALIDARG);
        return;
    }
    Device->Bindings.IndexBuffer = Object;
    Device->Bindings.IndexBytes = Object ? Bytes : 0;
    Device->Bindings.IndexOffset = Object ? Offset : 0;
}

static VOID
SetConstants(LG110_DEVICE *Device, LG110_CONSTANT_RANGE *Slots, UINT Start, UINT Count,
             const D3D10DDI_HRESOURCE *Resources, const UINT *First, const UINT *Lengths)
{
    LG110_CONSTANT_RANGE Ranges[ARRAYSIZE(Device->Bindings.VertexConstants)] = {0};
    UINT Index;
    if (Start > ARRAYSIZE(Ranges) || Count > ARRAYSIZE(Ranges) - Start || (Count && !Resources) || Device->Closing)
        goto Invalid;
    for (Index = 0; Index < Count; ++Index)
    {
        LG110_RESOURCE *Object;
        UINT64 Offset = First ? (UINT64)First[Index] * 16 : 0;
        UINT Bytes = Lengths ? Lengths[Index] : 4096;
        if (Offset % 256 || Bytes > 4096 || Bytes % 16)
            goto Invalid;
        if (!Resources[Index].pDrvPrivate)
            continue;
        Object = Lookup(Device, Resources[Index]);
        if (!Object || Object->BindFlags != D3D10_DDI_BIND_CONSTANT_BUFFER || !Object->BufferBytes)
            goto Invalid;
        if (Offset < Object->BufferBytes && Bytes)
        {
            Ranges[Index].Data = (const BYTE *)(Object + 1) + (SIZE_T)Offset;
            Ranges[Index].Bytes = min(Bytes * 16, Object->BufferBytes - (UINT)Offset);
        }
    }
    memcpy(Slots + Start, Ranges, Count * sizeof(*Slots));
    return;
Invalid:
    Report(Device, E_INVALIDARG);
}

static VOID APIENTRY
VsConstants(D3D10DDI_HDEVICE Handle, UINT Start, UINT Count, const D3D10DDI_HRESOURCE *Resources,
            const UINT *First, const UINT *Lengths)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    if (Device)
        SetConstants(Device, Device->Bindings.VertexConstants, Start, Count, Resources, First, Lengths);
}

static VOID APIENTRY
PsConstants(D3D10DDI_HDEVICE Handle, UINT Start, UINT Count, const D3D10DDI_HRESOURCE *Resources,
            const UINT *First, const UINT *Lengths)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    if (Device)
        SetConstants(Device, Device->Bindings.PixelConstants, Start, Count, Resources, First, Lengths);
}

static VOID
ReleaseBuffer(LG110_DEVICE *Device, LG110_RESOURCE *Object)
{
    UINT Slot;
    UINT_PTR Base = (UINT_PTR)(Object + 1);
    if (Device->Bindings.IndexBuffer == Object)
    {
        Device->Bindings.IndexBuffer = NULL;
        Device->Bindings.IndexBytes = Device->Bindings.IndexOffset = 0;
    }
    for (Slot = 0; Slot < ARRAYSIZE(Device->Bindings.VertexBuffers); ++Slot)
    {
        if (Device->Bindings.VertexBuffers[Slot] != Object)
            continue;
        Device->Bindings.VertexBuffers[Slot] = NULL;
        Device->Bindings.VertexStrides[Slot] = Device->Bindings.VertexOffsets[Slot] = 0;
    }
    for (Slot = 0; Slot < ARRAYSIZE(Device->Bindings.VertexConstants); ++Slot)
    {
        LG110_CONSTANT_RANGE *Vs = &Device->Bindings.VertexConstants[Slot];
        LG110_CONSTANT_RANGE *Ps = &Device->Bindings.PixelConstants[Slot];
        if ((UINT_PTR)Vs->Data - Base < Object->BufferBytes)
            *Vs = (LG110_CONSTANT_RANGE){0};
        if ((UINT_PTR)Ps->Data - Base < Object->BufferBytes)
            *Ps = (LG110_CONSTANT_RANGE){0};
    }
    free(Object);
}

static BOOL
SurfaceLocked(const LG110_RESOURCE *Resource)
{
    return Resource->Locked || (Resource->Render && Resource->Render->Locked);
}

static HRESULT
PrepareRead(LG110_DEVICE *Device, LG110_RESOURCE *Resource)
{
    HRESULT Status;
    if (!Device || Device->Closing || !Resource)
        return E_INVALIDARG;
    /* The read-after-write hazard is reported when a resource is bound,
     * including its own render-target binding. Only drain the prior
     * execution here; the draw path resolves a sampled Dual texture to its
     * linear image when it is really used as a source. Resolving here copied
     * the whole 1920x1080 surface on every bind (~190 ms each). */
    Status = Lg110DrainResources(Device);
    if (FAILED(Status))
        return Status;
    if (SurfaceLocked(Resource))
        return E_INVALIDARG;
    return FAILED(Device->TransferError) ? Device->TransferError : S_OK;
}

static VOID APIENTRY
ResourceReadHazard(D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Resource)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    Report(Device, PrepareRead(Device, Lookup(Device, Resource)));
}

static VOID APIENTRY
ShaderReadHazard(D3D10DDI_HDEVICE Handle, D3D10DDI_HSHADERRESOURCEVIEW View, D3D10DDI_HRESOURCE Resource)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_SRV *Object = View.pDrvPrivate;
    LG110_RESOURCE *Source = Lookup(Device, Resource);
    Report(Device, Object && Object->Owner == Device && Object->Source == Source ?
                   PrepareRead(Device, Source) : E_INVALIDARG);
}

static VOID APIENTRY
DestroyDevice(D3D10DDI_HDEVICE Handle)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    Report(Device, Lg110CloseResources(Device));
}

static HRESULT
CreateCopyEngine(LG110_DEVICE *Device, const D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS *Layer, UINT Ordinal)
{
    D3DWDDM2_0DDICB_CREATECONTEXTVIRTUAL Context = {0};
    D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 Fence = {0};
    HRESULT Status;

    Context.NodeOrdinal = Ordinal;
    Context.EngineAffinity = 1;
    Context.ContextTypeFlags = LG110_CONTEXT_COPY;
    Status = Checked(Layer->pfnCreateContextVirtualCb(Device->Core, &Context));
    if (FAILED(Status))
        return Status;
    Device->Transfer.Context = Context.hContext;
    if (!Context.hContext || (ULONG_PTR)Context.hContext > MAXDWORD)
        return E_FAIL;

    Fence.Info.Type = D3DDDI_MONITORED_FENCE;
    Fence.Info.MonitoredFence.EngineAffinity = 1;
    Status = Checked(Device->Transfer.Callbacks->pfnCreateSynchronizationObject2Cb(Device->Transfer.Ib.Device, &Fence));
    if (FAILED(Status))
        return Status;
    if (!Fence.hSyncObject || Fence.hSyncObject == Device->PagingFence)
        return E_FAIL;
    Device->CopyFence = Fence.hSyncObject;
    if (Fence.Info.Type != D3DDDI_MONITORED_FENCE || !Fence.Info.MonitoredFence.FenceValueCPUVirtualAddress ||
        !Fence.Info.MonitoredFence.FenceValueGPUVirtualAddress)
        return E_FAIL;
    Device->CopyValue = 0;
    Device->Signaled = FALSE;
    Device->TransferError = S_OK;
    return S_OK;
}

HRESULT
Lg110OpenResources(const D3D10DDIARG_CREATEDEVICE *Args)
{
    LG110_DEVICE *Device;
    const D3DDDI_DEVICECALLBACKS *Callbacks;
    D3DWDDM2_0DDI_DEVICEFUNCS *Functions;
    const D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS *Layer;
    D3DDDICB_CREATEPAGINGQUEUE Queue = {0};
    UINT Ordinal;
    HRESULT Status;

    if (!Args || !Args->hDrvDevice.pDrvPrivate || !Args->hRTDevice.handle)
        return E_INVALIDARG;
    if (Args->Interface != NATIVE_WDDM20_INTERFACE || Args->Version != (NATIVE_WDDM20_BUILD << 16))
        return DXGI_DDI_ERR_UNSUPPORTED;
    Functions = (D3DWDDM2_0DDI_DEVICEFUNCS *)Args->p11DeviceFuncs;
    Layer = (const D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS *)Args->p11UMCallbacks;
    Device = Args->hDrvDevice.pDrvPrivate;
    if (Device->PagingQueue || Device->CopyFence || Device->Transfer.Context || Device->Transfer.Busy ||
        !Functions || !Layer || !Layer->pfnSetErrorCb || !Args->hRTCoreLayer.handle)
        return E_INVALIDARG;
    Callbacks = Args->pKTCallbacks;
    if (!Callbacks || !Callbacks->pfnCreatePagingQueueCb || !Callbacks->pfnDestroyPagingQueueCb ||
        !Callbacks->pfnAllocateCb || !Callbacks->pfnDeallocateCb || !Callbacks->pfnMakeResidentCb ||
        !Callbacks->pfnEvictCb || !Callbacks->pfnMapGpuVirtualAddressCb || !Callbacks->pfnFreeGpuVirtualAddressCb ||
        !Callbacks->pfnWaitForSynchronizationObjectFromCpuCb || !Callbacks->pfnSignalSynchronizationObjectFromGpuCb ||
        !Callbacks->pfnCreateSynchronizationObject2Cb || !Callbacks->pfnDestroySynchronizationObjectCb ||
        !Layer->pfnCreateContextVirtualCb || !Callbacks->pfnDestroyContextCb || !Callbacks->pfnLock2Cb ||
        !Callbacks->pfnUnlock2Cb || !Callbacks->pfnSubmitCommandCb)
        return DXGI_DDI_ERR_UNSUPPORTED;
    Status = Lg110FindCopyNode(Device->Adapter, &Ordinal);
    if (FAILED(Status))
        return Status;
    Queue.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    Status = Checked(Callbacks->pfnCreatePagingQueueCb(Args->hRTDevice.handle, &Queue));
    if (FAILED(Status))
        return Status;
    if (!Queue.hPagingQueue)
        return E_FAIL;
    Device->Transfer.Callbacks = Callbacks;
    Device->Transfer.Ib.Device = Args->hRTDevice.handle;
    Device->Core = Args->hRTCoreLayer;
    Device->SetError = Layer->pfnSetErrorCb;
    Device->PagingQueue = Queue.hPagingQueue;
    Device->PagingFence = Queue.hSyncObject;
    Status = Device->PagingFence ? CreateCopyEngine(Device, Layer, Ordinal) : E_FAIL;
    if (SUCCEEDED(Status))
        Status = AllocateCommands(Device);
    if (FAILED(Status))
    {
        HRESULT Cleanup = Lg110CloseResources(Device);
        return FAILED(Cleanup) ? Cleanup : Status;
    }
    Device->Closing = FALSE;
    ZeroMemory(&Device->Bindings, sizeof(Device->Bindings));
    Device->Bindings.SampleMask = MAXDWORD;
    Lg110InstallViews(Functions);
    Functions->pfnResourceReadAfterWriteHazard = ResourceReadHazard;
    Functions->pfnShaderResourceViewReadAfterWriteHazard = ShaderReadHazard;
    Functions->pfnDestroyDevice = DestroyDevice;
    Functions->pfnCalcPrivateResourceSize = Lg110CalcPrivateResourceSize;
    Functions->pfnCreateResource = Lg110CreateResource;
    Functions->pfnCalcPrivateOpenedResourceSize = Lg110CalcPrivateOpenedResourceSize;
    Functions->pfnOpenResource = Lg110OpenResource;
    Functions->pfnDestroyResource = Lg110DestroyResource;
    Functions->pfnStagingResourceMap = Lg110StagingResourceMap;
    Functions->pfnStagingResourceUnmap = Lg110StagingResourceUnmap;
    Functions->pfnFlush = Lg110Flush;
    if (Device->GraphicsReady)
    {
        Functions->pfnIaSetVertexBuffers = SetVertexBuffers;
        Functions->pfnIaSetIndexBuffer = SetIndexBuffer;
    }
    Functions->pfnVsSetConstantBuffers = VsConstants;
    Functions->pfnPsSetConstantBuffers = PsConstants;
    Functions->pfnDefaultConstantBufferUpdateSubresourceUP = Lg110ResourceUpdateSubresourceUP;
    Functions->pfnResourceUpdateSubresourceUP = Lg110ResourceUpdateSubresourceUP;
    Functions->pfnResourceCopy = Lg110ResourceCopy;
    Functions->pfnResourceCopyRegion = Lg110ResourceCopyRegion1;
    return S_OK;
}

HRESULT
Lg110CloseResources(LG110_DEVICE *Device)
{
    const D3DDDI_DEVICECALLBACKS *Callbacks;
    D3DDDI_DESTROYPAGINGQUEUE Queue = {0};
    HANDLE Runtime;
    HRESULT Status;

    if (!Device || !Device->PagingQueue)
        return E_INVALIDARG;
    if (Device->LiveResources)
        return DXGI_ERROR_WAS_STILL_DRAWING;
    Device->Closing = TRUE;
    Status = Lg110DrainResources(Device);
    if (FAILED(Status))
        return Status;
    Callbacks = Device->Transfer.Callbacks;
    Runtime = Device->Transfer.Ib.Device;
    if (Device->Commands)
    {
        LG110_RESOURCE *Commands = Device->Commands;
        Device->Commands = NULL;
        Device->Transfer.Ib.Allocation = 0;
        ZeroMemory(&Device->Transfer.Ib.Span, sizeof(Device->Transfer.Ib.Span));
        Status = Retire(Commands);
        if (FAILED(Status))
            return Status;
    }
    if (Device->CopyFence)
    {
        D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT Fence = {0};
        Fence.hSyncObject = Device->CopyFence;
        Status = Checked(Callbacks->pfnDestroySynchronizationObjectCb(Runtime, &Fence));
        if (FAILED(Status))
            return Status;
        Device->CopyFence = 0;
    }
    if (Device->Transfer.Context)
    {
        D3DDDICB_DESTROYCONTEXT Context = {0};
        Context.hContext = Device->Transfer.Context;
        Status = Checked(Callbacks->pfnDestroyContextCb(Runtime, &Context));
        if (FAILED(Status))
            return Status;
        Device->Transfer.Context = NULL;
    }
    Queue.hPagingQueue = Device->PagingQueue;
    Status = Checked(Callbacks->pfnDestroyPagingQueueCb(Runtime, &Queue));
    if (SUCCEEDED(Status))
    {
        free(Device->ReadWindow);
        Device->ReadWindow = NULL;
        Device->PagingQueue = 0;
        Device->PagingFence = 0;
        Device->GraphicsReady = FALSE;
        Device->InverseBlendReady = FALSE;
        Device->Closing = FALSE;
        ZeroMemory(&Device->Transfer, sizeof(Device->Transfer));
    }
    return Status;
}

static HRESULT
Wait(LG110_DEVICE *Device, D3DKMT_HANDLE Fence, UINT64 Value)
{
    D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU Args = {0};

    if (!Value)
        return E_FAIL;
    Args.ObjectCount = 1;
    Args.ObjectHandleArray = &Fence;
    Args.FenceValueArray = &Value;
    return Checked(Device->Transfer.Callbacks->pfnWaitForSynchronizationObjectFromCpuCb(
        Device->Transfer.Ib.Device, &Args));
}

static HRESULT
FinishCopy(LG110_DEVICE *Device)
{
    LG110_TRANSFER *Transfer = &Device->Transfer;
    D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU Signal = {0};
    HRESULT Status;
    ULONGLONG DiagStart = LG_DIAG_BEGIN();

    if (Transfer->UnlockPending)
    {
        D3DDDICB_UNLOCK2 Unlock = {0};
        Unlock.hAllocation = Transfer->Ib.Allocation;
        Status = Checked(Transfer->Callbacks->pfnUnlock2Cb(Transfer->Ib.Device, &Unlock));
        if (FAILED(Status))
            return Status;
        Transfer->UnlockPending = FALSE;
        Transfer->Busy = FALSE;
    }
    if (!Transfer->Busy)
        return S_OK;
    if (!Device->CopyFence || Device->CopyFence == Device->PagingFence || !Transfer->Callbacks ||
        !Transfer->Callbacks->pfnWaitForSynchronizationObjectFromCpuCb ||
        !Transfer->Callbacks->pfnSignalSynchronizationObjectFromGpuCb)
        return DXGI_DDI_ERR_UNSUPPORTED;
    if (!Device->Signaled)
    {
        if (Device->CopyValue == UINT64_MAX)
            return E_FAIL;
        ++Device->CopyValue;
        Signal.hContext = Transfer->Context;
        Signal.ObjectCount = 1;
        Signal.ObjectHandleArray = &Device->CopyFence;
        Signal.MonitoredFenceValueArray = &Device->CopyValue;
        {
            ULONGLONG SignalStart = LG_DIAG_BEGIN();
            Status = Checked(Transfer->Callbacks->pfnSignalSynchronizationObjectFromGpuCb(Transfer->Ib.Device, &Signal));
            LG_DIAG_END(LG_DIAG_FINISHCOPY_SIGNAL, SignalStart);
        }
        if (FAILED(Status))
        {
            LG_DIAG_END(LG_DIAG_FINISHCOPY, DiagStart);
            return Status;
        }
        Device->Signaled = TRUE;
    }
    {
        ULONGLONG WaitStart = LG_DIAG_BEGIN();
        Status = Wait(Device, Device->CopyFence, Device->CopyValue);
        LG_DIAG_END(LG_DIAG_FINISHCOPY_WAIT, WaitStart);
    }
    if (SUCCEEDED(Status))
    {
        Device->Signaled = FALSE;
        Transfer->Busy = FALSE;
    }
    LG_DIAG_END(LG_DIAG_FINISHCOPY, DiagStart);
    return Status;
}

static HRESULT
UnlockTexture(LG110_RESOURCE *Resource)
{
    LG110_DEVICE *Device = Resource->Owner;
    LG110_RESOURCE **Link = &Device->PendingUnlock;
    D3DDDICB_UNLOCK2 Unlock = {0};
    HRESULT Status;

    if (Resource->ReadPixels)
    {
        Resource->Locked = FALSE;
        return S_OK;
    }
    while (*Link && *Link != Resource)
        Link = &(*Link)->NextUnlock;
    Unlock.hAllocation = Resource->Texture.Buffer.Allocation;
    Status = Checked(Device->Transfer.Callbacks->pfnUnlock2Cb(Resource->Texture.Buffer.Device, &Unlock));
    if (FAILED(Status))
    {
        if (!*Link)
            *Link = Resource;
        return Status;
    }
    if (*Link)
        *Link = Resource->NextUnlock;
    Resource->NextUnlock = NULL;
    Resource->Locked = FALSE;
    return S_OK;
}

HRESULT
Lg110DrainResources(LG110_DEVICE *Device)
{
    const D3DDDI_DEVICECALLBACKS *Callbacks;
    HANDLE Runtime;
    HRESULT Status;

    if (!Device || !Device->PagingQueue)
        return E_INVALIDARG;
    if (Device->Transfer.Busy && !Device->Signaled && SUCCEEDED(Device->TransferError))
        return DXGI_ERROR_WAS_STILL_DRAWING;
    Status = FinishCopy(Device);
    if (FAILED(Status))
        return Status;
    while (Device->PendingUnlock)
    {
        Status = UnlockTexture(Device->PendingUnlock);
        if (FAILED(Status))
            return Status;
    }
    Callbacks = Device->Transfer.Callbacks;
    Runtime = Device->Transfer.Ib.Device;
    while (Device->Retired)
    {
        LG110_RESOURCE *Resource = Device->Retired;
        LG110_RESIDENT_BUFFER *Buffer = &Resource->Texture.Buffer;
        D3DDDICB_DEALLOCATE Release = {0};

        if (Resource->Locked)
        {
            Status = UnlockTexture(Resource);
            if (FAILED(Status))
                return Status;
        }
        if (Buffer->Span.GpuVa && !Resource->ReleaseVaWithAllocation)
        {
            D3DDDICB_FREEGPUVIRTUALADDRESS Range = {0};
            Range.BaseAddress = Buffer->Span.GpuVa;
            Range.Size = Buffer->Span.SizeBytes;
            Status = Checked(Callbacks->pfnFreeGpuVirtualAddressCb(Runtime, &Range));
            if (FAILED(Status))
            {
                /* A page-table flush can fail after VA removal. Retry by resource, never by a recycled VA. */
                Resource->ReleaseVaWithAllocation = TRUE;
                return Status;
            }
            Buffer->Span.GpuVa = 0;
        }
        if (Resource->Resident)
        {
            D3DDDICB_EVICT Evict = {0};
            Evict.NumAllocations = 1;
            Evict.AllocationList = &Buffer->Allocation;
            Status = Checked(Callbacks->pfnEvictCb(Runtime, &Evict));
            if (FAILED(Status))
                return Status;
            Resource->Resident = FALSE;
        }
        Release.hResource = Resource->Runtime;
        if (!Resource->Runtime)
        {
            Release.NumAllocations = 1;
            Release.HandleList = &Buffer->Allocation;
        }
        Status = Checked(Callbacks->pfnDeallocateCb(Runtime, &Release));
        if (FAILED(Status))
            return Status;
        Device->Retired = Resource->Next;
        free(Resource->ReadPixels);
        free(Resource);
    }
    return S_OK;
}

BOOL APIENTRY
Lg110Flush(D3D10DDI_HDEVICE Handle, UINT ContextType, UINT Flags)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    HRESULT Status;

    if ((ContextType && ContextType != LG110_CONTEXT_COPY) ||
        (Flags & ~(D3D11_1DDI_FLUSH_UNLESS_NO_COMMANDS | D3DWDDM1_3DDI_TRIM_MEMORY)))
        Status = DXGI_DDI_ERR_UNSUPPORTED;
    else
    {
        Status = Lg110DrainResources(Device);
        if (SUCCEEDED(Status))
            Status = Device->TransferError;
    }
    Report(Device, Status);
    return Status == S_OK;
}

static VOID
QueueRetirement(LG110_RESOURCE *Resource)
{
    LG110_DEVICE *Device = Resource->Owner;
    Resource->Next = Device->Retired;
    Device->Retired = Resource;
}

static HRESULT
Retire(LG110_RESOURCE *Resource)
{
    QueueRetirement(Resource);
    if (Resource->Render)
    {
        QueueRetirement(Resource->Render);
        Resource->Render = NULL;
    }
    return Lg110DrainResources(Resource->Owner);
}

static HRESULT
FinishUploadResource(LG110_RESOURCE *Resource, HRESULT Status)
{
    LG110_DEVICE *Device = Resource->Owner;
    HRESULT Cleanup;

    QueueRetirement(Resource);
    if (FAILED(Status) && (Device->Transfer.Busy || Device->PendingUnlock || Resource->Next))
        return Status;
    Cleanup = Lg110DrainResources(Device);
    return FAILED(Cleanup) ? Cleanup : Status;
}

static HRESULT
MapAllocation(LG110_RESOURCE *Resource, const LG110_LAYOUT *Layout, BOOL AllowReadOnly)
{
    LG110_DEVICE *Device = Resource->Owner;
    const D3DDDI_DEVICECALLBACKS *Callbacks = Device->Transfer.Callbacks;
    LG110_RESIDENT_BUFFER *Buffer = &Resource->Texture.Buffer;
    D3DDDI_MAKERESIDENT Resident = {0};
    D3DDDI_MAPGPUVIRTUALADDRESS Request = {0}, Map;
    HRESULT Status;

    Resident.hPagingQueue = Device->PagingQueue;
    Resident.NumAllocations = 1;
    Resident.AllocationList = &Buffer->Allocation;
    Status = Checked(Callbacks->pfnMakeResidentCb(Buffer->Device, &Resident));
    if (Status != S_OK && Status != E_PENDING)
        return Status;
    if (Resident.NumAllocations != 1)
        return E_FAIL;
    Resource->Resident = TRUE;
    if (Status == E_PENDING)
    {
        Status = Wait(Device, Device->PagingFence, Resident.PagingFenceValue);
        if (FAILED(Status))
            return Status;
    }

    Request.hPagingQueue = Device->PagingQueue;
    Request.hAllocation = Buffer->Allocation;
    Request.MinimumAddress = 1ULL << 20;
    Request.MaximumAddress = (1ULL << 40) - Request.MinimumAddress;
    Request.SizeInPages = Layout->Bytes / 4096;
    Request.Protection.Write = Layout->Kind == LG110_LAYOUT_BGRA8 || Layout->Kind == LG110_LAYOUT_TILED_BGRA8 ||
                               Layout->Kind == LG110_LAYOUT_RG32_FLOAT || Layout->Kind == LG110_LAYOUT_BGRX8;
    Map = Request;
    Status = Checked(Callbacks->pfnMapGpuVirtualAddressCb(Buffer->Device, &Map));
    /* D3DUmdRt maps STATUS_ACCESS_DENIED to D3DDDIERR_NOTAVAILABLE. */
    if (AllowReadOnly && (Status == E_ACCESSDENIED || Status == D3DDDIERR_NOTAVAILABLE) &&
        !Map.VirtualAddress && !Map.PagingFenceValue)
    {
        Map = Request;
        Map.Protection.Write = 0;
        Status = Checked(Callbacks->pfnMapGpuVirtualAddressCb(Buffer->Device, &Map));
        Resource->ReadOnly = TRUE;
    }
    if (Status != S_OK && Status != E_PENDING)
        return Status;
    if (Map.VirtualAddress < (1ULL << 20) || Map.VirtualAddress % 4096 ||
        Map.VirtualAddress > (1ULL << 40) - (1ULL << 20) - Layout->Bytes)
        return E_FAIL;
    Buffer->Span.GpuVa = Map.VirtualAddress;
    Buffer->Span.SizeBytes = Layout->Bytes;
    if (Status == E_PENDING)
    {
        Status = Wait(Device, Device->PagingFence, Map.PagingFenceValue);
        if (FAILED(Status))
            return Status;
    }
    if (Layout->Kind == LG110_LAYOUT_TILED_BGRA8 && Buffer->Span.GpuVa % LG110_CODE_PAGE)
        return E_FAIL;
    return S_OK;
}

static HRESULT
Allocate(LG110_DEVICE *Device, LG110_LAYOUT Layout, HANDLE Runtime, LG110_RESOURCE **Slot)
{
    const D3DDDI_DEVICECALLBACKS *Callbacks = Device->Transfer.Callbacks;
    D3DDDI_ALLOCATIONINFO Info = {0};
    D3DDDICB_ALLOCATE Allocate = {0};
    LG110_RESOURCE *Resource;
    LG110_LAYOUT Private = Layout;
    HRESULT Status, Cleanup;

    if (!Lg110ValidLayout(&Layout))
        return E_INVALIDARG;
    Resource = calloc(1, sizeof(*Resource));
    if (!Resource)
        return E_OUTOFMEMORY;
    Info.pPrivateDriverData = &Private;
    Info.PrivateDriverDataSize = sizeof(Private);
    Allocate.hResource = Runtime;
    Allocate.NumAllocations = 1;
    Allocate.pAllocationInfo = &Info;
    Status = Checked(Callbacks->pfnAllocateCb(Device->Transfer.Ib.Device, &Allocate));
    if (FAILED(Status))
    {
        free(Resource);
        return Status;
    }
    Resource->Owner = Device;
    Resource->Runtime = Runtime;
    Resource->References = 1;
    Resource->Texture.Buffer.Device = Device->Transfer.Ib.Device;
    Resource->Texture.Buffer.Allocation = Info.hAllocation;
    if (!Runtime && !Info.hAllocation)
    {
        free(Resource);
        return E_FAIL;
    }
    Status = Info.hAllocation && (!Runtime || Allocate.hKMResource) ? MapAllocation(Resource, &Layout, FALSE) : E_FAIL;
    if (FAILED(Status))
    {
        Cleanup = Retire(Resource);
        return FAILED(Cleanup) ? Cleanup : Status;
    }
    *Slot = Resource;
    return S_OK;
}

static HRESULT
AllocateCommands(LG110_DEVICE *Device)
{
    LG110_LAYOUT Layout = {LG110_LAYOUT_COPY_IB, 0, 0, 0, LG110_COPY_IB_BYTES};
    HRESULT Status = Allocate(Device, Layout, NULL, &Device->Commands);
    if (SUCCEEDED(Status))
        Device->Transfer.Ib = Device->Commands->Texture.Buffer;
    return Status;
}

static HRESULT
AllocateSurface(LG110_DEVICE *Device, UINT Width, UINT Height, UINT CpuAccess, UINT Stride, UINT Kind,
                HANDLE Runtime, LG110_RESOURCE **Slot)
{
    LG110_LAYOUT Layout = {Kind, Width, Height, 0, 0};
    BOOL Tiled = Kind == LG110_LAYOUT_TILED_BGRA8, Rg32Float = Kind == LG110_LAYOUT_RG32_FLOAT;
    UINT64 Pitch = ((UINT64)Width * Lg110TexelBytes(Rg32Float) + 7) & ~7ULL;
    UINT64 Used;
    HRESULT Status;

    if (Rg32Float && Stride)
        Pitch = Stride;
    else if (CpuAccess || Tiled)
        Pitch = (Pitch + 255) & ~255ULL;
    if (Tiled)
    {
        LG110_TILED_LAYOUT Target = {Width, Height, (UINT)Pitch};
        Used = Lg110TiledTargetBytes(Target);
        if (!Used)
            return E_INVALIDARG;
    }
    else
        Used = Pitch * Height;
    if (Used > MAXDWORD - (LG110_LAYOUT_PAGE - 1) || (Stride && Stride != Pitch))
        return E_INVALIDARG;
    Layout.Pitch = (UINT)Pitch;
    Layout.Bytes = ((UINT)Used + LG110_LAYOUT_PAGE - 1) & ~(LG110_LAYOUT_PAGE - 1);
    Status = Allocate(Device, Layout, Runtime, Slot);
    if (FAILED(Status))
        return Status;
    (*Slot)->CpuAccess = CpuAccess;
    (*Slot)->Tiled = Tiled;
    (*Slot)->Bgrx8 = Kind == LG110_LAYOUT_BGRX8;
    (*Slot)->Texture.Rg32Float = Rg32Float;
    (*Slot)->Texture.Width = Width;
    (*Slot)->Texture.Height = Height;
    (*Slot)->Texture.Pitch = Layout.Pitch;
    return S_OK;
}

static BOOL
ValidSource(const VOID *Data, UINT RowPitch, UINT Width, UINT Height, BOOL Rg32Float)
{
    UINT64 RowBytes = (UINT64)Width * Lg110TexelBytes(Rg32Float);
    UINT64 Extent = (Height - 1ULL) * RowPitch + RowBytes;
    return Data && (RowPitch >= RowBytes || (Height == 1 && !RowPitch)) &&
           Extent - 1 <= UINTPTR_MAX - (UINT_PTR)Data;
}

static BOOL
SeparateBuffers(const LG110_RESIDENT_BUFFER *A, const LG110_RESIDENT_BUFFER *B)
{
    return A->Allocation != B->Allocation &&
           (A->Span.GpuVa + A->Span.SizeBytes <= B->Span.GpuVa || B->Span.GpuVa + B->Span.SizeBytes <= A->Span.GpuVa);
}

static HRESULT
AllocateRender(LG110_RESOURCE *Object)
{
    LG110_DEVICE *Device = Object->Owner;
    const LG110_TEXTURE *Texture = &Object->Texture;
    LG110_RESOURCE *Render;
    HRESULT Status = AllocateSurface(Device, Texture->Width, Texture->Height, 0, 0, LG110_LAYOUT_TILED_BGRA8, NULL, &Render);
    if (FAILED(Status))
        return Status;
    if (!SeparateBuffers(&Texture->Buffer, &Render->Texture.Buffer) ||
        !SeparateBuffers(&Device->Transfer.Ib, &Render->Texture.Buffer))
        return FinishUploadResource(Render, E_FAIL);
    Object->Render = Render;
    Object->Content = LinearNewer;
    return S_OK;
}

static HRESULT
AllocateTexture(LG110_DEVICE *Device, const D3D11DDIARG_CREATERESOURCE *Desc,
                LG110_RESOURCE **Slot, HANDLE Runtime)
{
    D3D11DDIARG_CREATERESOURCE Storage;
    const D3D10_DDIARG_SUBRESOURCE_UP *Initial;
    LG110_RESOURCE *Object;
    UINT Width, Height;
    BOOL Tiled, Dual, Shared, Rg32Float;
    HRESULT Status;

    if (!Slot)
        return E_INVALIDARG;
    *Slot = NULL;
    if (!Runtime || !Desc)
        return E_INVALIDARG;
    if (FAILED(Device->TransferError))
        return Device->TransferError;
    Initial = Desc->pInitialDataUP;
    Storage = *Desc;
    Storage.pInitialDataUP = NULL;
    Rg32Float = Storage.Format == DXGI_FORMAT_R32G32_FLOAT;
    Shared = Storage.MiscFlags == D3D10_DDI_RESOURCE_MISC_SHARED;
    if (Shared)
    {
        if (Storage.Format != DXGI_FORMAT_B8G8R8A8_UNORM || Storage.Usage != D3D10_DDI_USAGE_DEFAULT || Storage.pPrimaryDesc)
            return DXGI_ERROR_UNSUPPORTED;
        Storage.MiscFlags = 0;
        Storage.BindFlags &= ~D3D10_DDI_BIND_PRESENT;
    }
    Status = Lg110CheckTexture(&Storage);
    if (FAILED(Status))
        return Status;
    if (Device->Closing || !Device->Commands || !Device->PagingQueue || !Device->PagingFence)
        return DXGI_DDI_ERR_UNSUPPORTED;
    Width = Desc->pMipInfoList->TexelWidth;
    Height = Desc->pMipInfoList->TexelHeight;
    if (Initial && !ValidSource(Initial->pSysMem, Initial->SysMemPitch, Width, Height, Rg32Float))
        return E_INVALIDARG;
    Tiled = !Shared && Device->GraphicsReady && (Desc->BindFlags & D3D10_DDI_BIND_RENDER_TARGET) &&
            Desc->TextureLayout == D3DWDDM2_0DDI_TL_UNDEFINED && !Desc->ByteStride &&
            Width <= 4096 && Height <= 4096 && !(Device->Transfer.Ib.Span.GpuVa % LG110_CODE_PAGE);
    Dual = Tiled && (Desc->BindFlags & D3D10_DDI_BIND_SHADER_RESOURCE);
    Status = AllocateSurface(Device, Width, Height, Desc->MapFlags, Desc->ByteStride,
                             Rg32Float ? LG110_LAYOUT_RG32_FLOAT : Desc->Format == DXGI_FORMAT_B8G8R8X8_UNORM ? LG110_LAYOUT_BGRX8 :
                             Tiled && !Dual ? LG110_LAYOUT_TILED_BGRA8 : LG110_LAYOUT_BGRA8,
                             Runtime, &Object);
    if (FAILED(Status))
        return Status;
    Object->BindFlags = Desc->BindFlags;
    Object->Shared = Shared;
    if (Object->CpuAccess == LG110_CPU_ACCESS_READ && Device->RuntimeAdapter && Device->Transfer.Callbacks->pfnEscapeCb)
    {
        Object->ReadPixels = calloc(Height, Object->Texture.Pitch);
        if (!Object->ReadPixels)
            return FinishUploadResource(Object, E_OUTOFMEMORY);
    }
    if ((Dual && Object->Texture.Buffer.Span.GpuVa % LG110_CODE_PAGE) ||
        ((Dual || Shared) && !SeparateBuffers(&Device->Transfer.Ib, &Object->Texture.Buffer)))
        return FinishUploadResource(Object, E_FAIL);
    if (Initial)
    {
        Status = Upload(Object, 0, 0, Width, Height, Initial->pSysMem, Initial->SysMemPitch);
        if (FAILED(Status))
            return FinishUploadResource(Object, Status);
    }
    if (Dual)
    {
        Status = AllocateRender(Object);
        if (FAILED(Status))
            return FinishUploadResource(Object, Status);
    }
    ++Device->LiveResources;
    *Slot = Object;
    return S_OK;
}

SIZE_T APIENTRY
Lg110CalcPrivateResourceSize(D3D10DDI_HDEVICE Handle, const D3D11DDIARG_CREATERESOURCE *Desc)
{
    return Handle.pDrvPrivate && Desc ? sizeof(LG110_RESOURCE *) : 0;
}

VOID APIENTRY
Lg110CreateResource(D3D10DDI_HDEVICE Handle, const D3D11DDIARG_CREATERESOURCE *Desc,
                    D3D10DDI_HRESOURCE Resource, D3D10DDI_HRTRESOURCE Runtime)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    if (Device && Device->SetError)
        Report(Device, Desc && Desc->ResourceDimension == D3D10DDIRESOURCE_BUFFER ?
                       AllocateBuffer(Device, Desc, Resource.pDrvPrivate) :
                       AllocateTexture(Device, Desc, Resource.pDrvPrivate, Runtime.handle));
}

SIZE_T APIENTRY
Lg110CalcPrivateOpenedResourceSize(D3D10DDI_HDEVICE Handle, const D3D10DDIARG_OPENRESOURCE *Args)
{
    return Handle.pDrvPrivate && Args ? sizeof(LG110_RESOURCE *) : 0;
}

static HRESULT
ImportTexture(LG110_DEVICE *Device, const D3D10DDIARG_OPENRESOURCE *Args, LG110_RESOURCE **Slot, HANDLE Runtime)
{
    const D3DDDI_OPENALLOCATIONINFO *Info;
    LG110_RESOURCE *Object;
    LG110_LAYOUT Layout;
    HRESULT Status;

    if (Slot)
        *Slot = NULL;
    if (!Runtime || !Args || !Args->hKMResource.handle || !Device->PagingQueue || !Device->Transfer.Callbacks)
        return E_INVALIDARG;

    /* NativeDevice has already adopted the KMT resource before calling OpenResource. */
    Object = calloc(1, sizeof(*Object));
    if (!Object)
    {
        D3DDDICB_DEALLOCATE Release = {0};
        Release.hResource = Runtime;
        Status = Checked(Device->Transfer.Callbacks->pfnDeallocateCb(Device->Transfer.Ib.Device, &Release));
        return FAILED(Status) ? Status : E_OUTOFMEMORY;
    }
    Object->Owner = Device;
    Object->Runtime = Runtime;
    Object->References = 1;
    Object->Shared = TRUE;
    Object->Texture.Buffer.Device = Device->Transfer.Ib.Device;
    if (!Slot || Device->Closing || !Device->Commands || !Device->PagingFence || Args->NumAllocations != 1 ||
        !Args->pOpenAllocationInfo || Args->PrivateDriverDataSize)
        return FinishUploadResource(Object, E_INVALIDARG);
    if (FAILED(Device->TransferError))
        return FinishUploadResource(Object, Device->TransferError);
    Info = Args->pOpenAllocationInfo;
    if (!Info->hAllocation || Info->hAllocation == Device->Transfer.Ib.Allocation ||
        !Info->pPrivateDriverData || Info->PrivateDriverDataSize != sizeof(Layout))
        return FinishUploadResource(Object, E_INVALIDARG);
    memcpy(&Layout, Info->pPrivateDriverData, sizeof(Layout));
    if (!Lg110ValidLayout(&Layout))
        return FinishUploadResource(Object, E_INVALIDARG);
    if (Layout.Kind != LG110_LAYOUT_BGRA8 && Layout.Kind != LG110_LAYOUT_BGRX8)
        return FinishUploadResource(Object, DXGI_ERROR_UNSUPPORTED);
    Object->Bgrx8 = Layout.Kind == LG110_LAYOUT_BGRX8;
    Object->Texture.Buffer.Allocation = Info->hAllocation;
    Status = MapAllocation(Object, &Layout, TRUE);
    if (FAILED(Status))
        return FinishUploadResource(Object, Status);
    if (!SeparateBuffers(&Device->Transfer.Ib, &Object->Texture.Buffer))
        return FinishUploadResource(Object, E_FAIL);
    Object->Texture.Width = Layout.Width;
    Object->Texture.Height = Layout.Height;
    Object->Texture.Pitch = Layout.Pitch;
    Object->BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    if (!Object->ReadOnly && !Object->Bgrx8)
        Object->BindFlags |= D3D10_DDI_BIND_RENDER_TARGET;
    ++Device->LiveResources;
    *Slot = Object;
    return S_OK;
}

VOID APIENTRY
Lg110OpenResource(D3D10DDI_HDEVICE Handle, const D3D10DDIARG_OPENRESOURCE *Args,
                  D3D10DDI_HRESOURCE Resource, D3D10DDI_HRTRESOURCE Runtime)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    if (Device && Device->SetError)
        Report(Device, ImportTexture(Device, Args, (LG110_RESOURCE **)Resource.pDrvPrivate, Runtime.handle));
}

static LG110_RESOURCE *
Lookup(LG110_DEVICE *Device, D3D10DDI_HRESOURCE Handle)
{
    LG110_RESOURCE **Slot = Handle.pDrvPrivate;
    return Slot && *Slot && (*Slot)->Owner == Device ? *Slot : NULL;
}

HRESULT
Lg110ReferenceView(LG110_DEVICE *Device, D3D10DDI_HRESOURCE Handle, UINT Bind,
                   LG110_RESOURCE **Target, const LG110_TEXTURE **Texture)
{
    LG110_RESOURCE *Object = Lookup(Device, Handle);
    if (!Target || !Device || Device->Closing || !Object || !Bind || (Object->BindFlags & Bind) != Bind ||
        Object->References == MAXDWORD)
        return E_INVALIDARG;
    ++Object->References;
    if (Texture)
        *Texture = &Object->Texture;
    *Target = Object;
    return S_OK;
}

VOID
Lg110ReleaseTarget(LG110_RESOURCE *Target)
{
    LG110_DEVICE *Device = Target->Owner;
    if (--Target->References)
        return;
    --Device->LiveResources;
    if (Target->BufferBytes)
        ReleaseBuffer(Device, Target);
    else
        Report(Device, Retire(Target));
}

VOID APIENTRY
Lg110DestroyResource(D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Resource)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RESOURCE *Object = Lookup(Device, Resource);
    if (!Object)
    {
        Report(Device, E_INVALIDARG);
        return;
    }
    *(LG110_RESOURCE **)Resource.pDrvPrivate = NULL;
    Lg110ReleaseTarget(Object);
}

static HRESULT
LockTexture(LG110_RESOURCE *Resource, D3D10DDI_MAPPED_SUBRESOURCE *Data)
{
    LG110_DEVICE *Device = Resource->Owner;
    D3DDDICB_LOCK2 Lock = {0};
    HRESULT Status;

    if (Resource->ReadPixels)
    {
        Data->pData = Resource->ReadPixels;
        Data->RowPitch = Resource->Texture.Pitch;
        Data->DepthPitch = Data->RowPitch * Resource->Texture.Height;
        Resource->Locked = TRUE;
        return S_OK;
    }
    Lock.hAllocation = Resource->Texture.Buffer.Allocation;
    Status = Checked(Device->Transfer.Callbacks->pfnLock2Cb(Resource->Texture.Buffer.Device, &Lock));
    if (FAILED(Status))
        return Status;
    Resource->Locked = TRUE;
    if (!Lock.pData || ((ULONG_PTR)Lock.pData & 15))
    {
        Status = UnlockTexture(Resource);
        return FAILED(Status) ? Status : E_FAIL;
    }
    Data->pData = Lock.pData;
    Data->RowPitch = Resource->Texture.Pitch;
    Data->DepthPitch = Resource->Texture.Pitch * Resource->Texture.Height;
    return S_OK;
}

static HRESULT
MapStaging(LG110_DEVICE *Device, LG110_RESOURCE *Resource, UINT Subresource, D3D10_DDI_MAP Type,
           UINT Flags, D3D10DDI_MAPPED_SUBRESOURCE *Data)
{
    UINT Access;
    HRESULT Status;

    if (!Data)
        return E_INVALIDARG;
    ZeroMemory(Data, sizeof(*Data));
    if (!Device || !Resource || Resource->Locked || Subresource || (Flags & ~D3D10_DDI_MAP_FLAG_MASK))
        return E_INVALIDARG;
    switch (Type)
    {
        case D3D10_DDI_MAP_READ: Access = LG110_CPU_ACCESS_READ; break;
        case D3D10_DDI_MAP_WRITE: Access = LG110_CPU_ACCESS_WRITE; break;
        case D3D10_DDI_MAP_READWRITE: Access = LG110_CPU_ACCESS_READ | LG110_CPU_ACCESS_WRITE; break;
        default: return E_INVALIDARG;
    }
    if ((Resource->CpuAccess & Access) != Access)
        return E_INVALIDARG;
    if (FAILED(Device->TransferError))
        return Device->TransferError;
    if ((Access & LG110_CPU_ACCESS_READ) && FAILED(Resource->ReadbackError))
        return Resource->ReadbackError;
    if (Device->Transfer.Busy)
    {
        if (Flags & D3D10_DDI_MAP_FLAG_DONOTWAIT)
            return DXGI_ERROR_WAS_STILL_DRAWING;
        if (!Device->Signaled)
            return E_FAIL;
        Status = FinishCopy(Device);
        if (FAILED(Status))
            return Device->TransferError = Status;
    }
    Status = LockTexture(Resource, Data);
    if (SUCCEEDED(Status) && Type == D3D10_DDI_MAP_WRITE)
        Resource->ReadbackError = S_OK;
    return Status;
}

VOID APIENTRY
Lg110StagingResourceMap(D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Resource, UINT Subresource,
                        D3D10_DDI_MAP Type, UINT Flags, D3D10DDI_MAPPED_SUBRESOURCE *Data)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    Report(Device, MapStaging(Device, Lookup(Device, Resource), Subresource, Type, Flags, Data));
}

VOID APIENTRY
Lg110StagingResourceUnmap(D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Resource, UINT Subresource)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RESOURCE *Object = Lookup(Device, Resource);
    Report(Device, Object && Object->CpuAccess && Object->Locked && !Subresource ? UnlockTexture(Object) : E_INVALIDARG);
}

static HRESULT
CanSubmit(LG110_DEVICE *Device)
{
    const D3DDDI_DEVICECALLBACKS *Callbacks;
    if (FAILED(Device->TransferError))
        return Device->TransferError;
    if (Device->Transfer.Busy)
        return DXGI_ERROR_WAS_STILL_DRAWING;
    Callbacks = Device->Transfer.Callbacks;
    if (!Device->CopyFence || Device->CopyFence == Device->PagingFence || Device->CopyValue == UINT64_MAX ||
        !Callbacks || !Callbacks->pfnSignalSynchronizationObjectFromGpuCb ||
        !Callbacks->pfnWaitForSynchronizationObjectFromCpuCb)
        return DXGI_DDI_ERR_UNSUPPORTED;
    return S_OK;
}

static HRESULT
CompleteTransfer(LG110_DEVICE *Device, HRESULT Status)
{
    if (SUCCEEDED(Status))
        Status = FinishCopy(Device);
    if (FAILED(Status) && Device->Transfer.Busy)
        Device->TransferError = Status;
    return Status;
}

static UINT
PixelOffset(const LG110_RESOURCE *Resource, UINT X, UINT Y)
{
    UINT Pitch = Resource->Texture.Pitch;
    if (!Resource->Tiled)
        return Y * Pitch + X * Lg110TexelBytes(Resource->Texture.Rg32Float);
    /* LG110 TILED4 stores four 2x2 groups in each 64-byte tile. */
    return (Y & ~3u) * Pitch + (X / 4) * 64 + (Y & 2) * 16 + (X & 2) * 8 + (Y & 1) * 8 + (X & 1) * 4;
}

static LG110_RESOURCE *
CurrentSurface(LG110_RESOURCE *Resource)
{
    return Resource->Content == TiledNewer ? Resource->Render : Resource;
}

static VOID
MarkLinearWrite(LG110_RESOURCE *Surface)
{
    if (Surface->Content == InSync)
        Surface->Content = LinearNewer;
}

static HRESULT
FinishLinearCopy(LG110_RESOURCE *Destination, HRESULT Status)
{
    Status = CompleteTransfer(Destination->Owner, Status);
    if (Status == S_OK)
        MarkLinearWrite(Destination);
    return Status;
}

static HRESULT
WriteRows(LG110_RESOURCE *Resource, UINT X, UINT Y, UINT Width, UINT Height, const VOID *Data, UINT RowPitch)
{
    D3D10DDI_MAPPED_SUBRESOURCE Mapping;
    UINT Row;
    HRESULT Status = LockTexture(Resource, &Mapping);

    if (FAILED(Status))
        return Status;
    for (Row = 0; Row < Height; ++Row)
    {
        const BYTE *Source = (const BYTE *)Data + (SIZE_T)Row * RowPitch;
        UINT Column;
        if (Resource->Tiled)
        {
            for (Column = 0; Column < Width; ++Column)
                memcpy((BYTE *)Mapping.pData + PixelOffset(Resource, X + Column, Y + Row),
                       Source + (SIZE_T)Column * 4, 4);
        }
        else
            memcpy((BYTE *)Mapping.pData + PixelOffset(Resource, X, Y + Row), Source,
                   (SIZE_T)Width * Lg110TexelBytes(Resource->Texture.Rg32Float));
    }
    MarkLinearWrite(Resource);
    return UnlockTexture(Resource);
}

static HRESULT
Upload(LG110_RESOURCE *Destination, UINT X, UINT Y, UINT Width, UINT Height, const VOID *Data, UINT RowPitch)
{
    LG110_DEVICE *Device = Destination->Owner;
    LG110_RESOURCE *Staging;
    HRESULT Status = CanSubmit(Device);

    if (FAILED(Status))
        return Status;
    Destination = CurrentSurface(Destination);
    if (!Destination->Shared || Destination->CpuAccess || (!Destination->Texture.Rg32Float && ((X | Width) & 1)))
        return WriteRows(Destination, X, Y, Width, Height, Data, RowPitch);
    Status = AllocateSurface(Device, Width, Height, LG110_CPU_ACCESS_WRITE, 0,
                             Destination->Texture.Rg32Float ? LG110_LAYOUT_RG32_FLOAT :
                             Destination->Bgrx8 ? LG110_LAYOUT_BGRX8 : LG110_LAYOUT_BGRA8, NULL, &Staging);
    if (FAILED(Status))
        return Status;
    Status = WriteRows(Staging, 0, 0, Width, Height, Data, RowPitch);
    if (SUCCEEDED(Status))
    {
        Status = Lg110SubmitCopy(&Device->Transfer, &Destination->Texture, X, Y, &Staging->Texture, NULL);
        Status = FinishLinearCopy(Destination, Status);
    }
    return FinishUploadResource(Staging, Status);
}

static BOOL
SurfaceBox(const LG110_TEXTURE *Texture, const D3D10_DDI_BOX *Box, UINT *X, UINT *Y, UINT *Width, UINT *Height)
{
    if (!Box)
    {
        *X = *Y = 0;
        *Width = Texture->Width;
        *Height = Texture->Height;
        return TRUE;
    }
    if (Box->front || Box->back != 1 || Box->left < 0 || Box->top < 0 ||
        Box->right <= Box->left || Box->bottom <= Box->top ||
        (UINT)Box->right > Texture->Width || (UINT)Box->bottom > Texture->Height)
        return FALSE;
    *X = Box->left;
    *Y = Box->top;
    *Width = Box->right - Box->left;
    *Height = Box->bottom - Box->top;
    return TRUE;
}

VOID APIENTRY
Lg110ResourceUpdateSubresourceUP(D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Destination, UINT Subresource,
                                 const D3D10_DDI_BOX *Box, const VOID *Data, UINT RowPitch,
                                 UINT DepthPitch, UINT CopyFlags)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_RESOURCE *Object = Lookup(Device, Destination);
    UINT X = 0, Y = 0, Width, Height;

    (void)DepthPitch;
    if (!Object || Object->CpuAccess || SurfaceLocked(Object) || Subresource || Device->Closing)
    {
        Report(Device, E_INVALIDARG);
        return;
    }
    if (Object->ReadOnly)
    {
        Report(Device, E_ACCESSDENIED);
        return;
    }
    if (CopyFlags)
    {
        Report(Device, DXGI_DDI_ERR_UNSUPPORTED);
        return;
    }
    if (Object->BufferBytes)
    {
        UINT Start = Box ? (UINT)Box->left : 0;
        UINT End = Box ? (UINT)Box->right : Object->BufferBytes;
        if (Object->Immutable || !Data || Start >= End || End > Object->BufferBytes ||
            (Object->BindFlags == D3D10_DDI_BIND_CONSTANT_BUFFER && (Start | End) % 16) ||
            (Box && (Box->top || Box->front || Box->bottom != 1 || Box->back != 1)))
            Report(Device, E_INVALIDARG);
        else
            memmove((BYTE *)(Object + 1) + Start, Data, End - Start);
        return;
    }
    Report(Device, SurfaceBox(&Object->Texture, Box, &X, &Y, &Width, &Height) &&
                   ValidSource(Data, RowPitch, Width, Height, Object->Texture.Rg32Float) ?
                   Upload(Object, X, Y, Width, Height, Data, RowPitch) : E_INVALIDARG);
}

static HRESULT ResolveRegion(LG110_RESOURCE *Resource, BOOL ToRender, const LG110_DRAW_REGION *Region);

static BOOL
ValidRegion(const LG110_RESOURCE *Target, const LG110_DRAW_REGION *Region)
{
    const RECT *Box = &Region->Bounds;
    return Box->left >= 0 && Box->top >= 0 && Box->right > Box->left && Box->bottom > Box->top &&
           (UINT)Box->right <= Target->Texture.Width && (UINT)Box->bottom <= Target->Texture.Height;
}

HRESULT
Lg110PrepareDraw(LG110_DEVICE *Device, LG110_RESOURCE *Target, LG110_RESOURCE *Source,
                 const LG110_DRAW_REGION *Region, const LG110_TEXTURE **Output, const LG110_TEXTURE **Input)
{
    LG110_RESOURCE *Render;
    HRESULT Status;
    ULONGLONG DiagStart = LG_DIAG_BEGIN();

    if (Output)
        *Output = NULL;
    if (Input)
        *Input = NULL;
    if (!Device || Device->Closing || !Output || Output == Input || !Target || Target->Owner != Device)
        return E_INVALIDARG;
    if (Target->ReadOnly)
        return E_ACCESSDENIED;
    if ((Region && !ValidRegion(Target, Region)) || !(Target->BindFlags & D3D10_DDI_BIND_RENDER_TARGET) || Target == Source ||
        (Source && (!Input || Source->Owner != Device || !(Source->BindFlags & D3D10_DDI_BIND_SHADER_RESOURCE))))
        return E_INVALIDARG;
    if (!Device->GraphicsReady || (!Target->Tiled && !Target->Render && !Target->Shared) ||
        Target->Texture.Width > 4096 || Target->Texture.Height > 4096 ||
        Device->Transfer.Ib.Span.GpuVa % LG110_CODE_PAGE || (Source && (Source->Tiled ||
        Source->Texture.Width > 4096 || Source->Texture.Height > 4096 ||
        Source->Texture.Buffer.Span.GpuVa % LG110_CODE_PAGE)))
        return DXGI_ERROR_UNSUPPORTED;
    {
        ULONGLONG DrainStart = LG_DIAG_BEGIN();
        Status = Lg110DrainResources(Device);
        LG_DIAG_END(LG_DIAG_PREPARE_DRAIN, DrainStart);
    }
    if (FAILED(Status))
    {
        LG_DIAG_END(LG_DIAG_PREPARE, DiagStart);
        return Status;
    }
    Status = CanSubmit(Device);
    if (FAILED(Status))
    {
        LG_DIAG_END(LG_DIAG_PREPARE, DiagStart);
        return Status;
    }
    if (SurfaceLocked(Target) || (Source && SurfaceLocked(Source)))
        return E_INVALIDARG;
    if (Target->Shared && !Target->Render)
    {
        Status = AllocateRender(Target);
        if (FAILED(Status))
            return Status;
    }
    Render = Target->Render ? Target->Render : Target;
    if (Source)
    {
        const LG110_TEXTURE *Linear = &Source->Texture;
        if (!SeparateBuffers(&Render->Texture.Buffer, &Linear->Buffer) ||
            !SeparateBuffers(&Device->Transfer.Ib, &Linear->Buffer))
            return E_INVALIDARG;
        if (Source->Render && Source->Content == TiledNewer)
        {
            /* Sample the tiled render backing directly (SRD tiled bit) instead
             * of resolving the whole surface through a CPU/unaccelerated copy. */
            const LG110_TEXTURE *Tiled = &Source->Render->Texture;
            if (Tiled->Width > 4096 || Tiled->Height > 4096 ||
                Tiled->Buffer.Span.GpuVa % LG110_CODE_PAGE ||
                !SeparateBuffers(&Render->Texture.Buffer, &Tiled->Buffer) ||
                !SeparateBuffers(&Device->Transfer.Ib, &Tiled->Buffer))
                return DXGI_ERROR_UNSUPPORTED;
            *Input = Tiled;
        }
        else
        {
            {
                ULONGLONG SourceStart = LG_DIAG_BEGIN();
                Status = Lg110ResolveSurface(Source, FALSE);
                LG_DIAG_END(LG_DIAG_PREPARE_SOURCE, SourceStart);
            }
            if (FAILED(Status))
            {
                LG_DIAG_END(LG_DIAG_PREPARE, DiagStart);
                return Status;
            }
            *Input = Linear;
        }
    }
    {
        ULONGLONG TargetStart = LG_DIAG_BEGIN();
        Status = ResolveRegion(Target, TRUE, Region);
        LG_DIAG_END(LG_DIAG_PREPARE_TARGET, TargetStart);
    }
    if (FAILED(Status))
    {
        LG_DIAG_END(LG_DIAG_PREPARE, DiagStart);
        return Status;
    }
    *Output = &Render->Texture;
    LG_DIAG_END(LG_DIAG_PREPARE, DiagStart);
    return S_OK;
}

HRESULT
Lg110FinishDraw(LG110_RESOURCE *Target, const LG110_DRAW_REGION *Region, HRESULT Status)
{
    LG110_DEVICE *Device;
    ULONGLONG DiagStart = LG_DIAG_BEGIN();
    if (!Target || !Target->Owner || !(Target->BindFlags & D3D10_DDI_BIND_RENDER_TARGET) ||
        (!Target->Render && !Target->Tiled))
        return E_INVALIDARG;
    Device = Target->Owner;
    Status = Checked(Status);
    if (Status == S_OK && (!Device->Transfer.Busy || Device->Transfer.UnlockPending))
        return E_FAIL;
    {
        ULONGLONG CompleteStart = LG_DIAG_BEGIN();
        Status = CompleteTransfer(Device, Status);
        LG_DIAG_END(LG_DIAG_FINISH_COMPLETE, CompleteStart);
    }
    if (Status == S_OK && Target->Render)
    {
        Target->Content = TiledNewer;
        if (Target->Shared)
        {
            ULONGLONG PublishStart = LG_DIAG_BEGIN();
            Status = ResolveRegion(Target, FALSE, Region);
            LG_DIAG_END(LG_DIAG_FINISH_PUBLISH, PublishStart);
            /* A peer may have replaced the pixels, so a failed publish is terminal, never pending replay. */
            Target->Content = LinearNewer;
            if (Status == DXGI_DDI_ERR_WASSTILLDRAWING || Status == DXGI_ERROR_WAS_STILL_DRAWING)
                Status = E_FAIL;
            if (FAILED(Status))
                Device->TransferError = Status;
        }
    }
    LG_DIAG_END(LG_DIAG_FINISH, DiagStart);
    return Status;
}

HRESULT
Lg110ClearTarget(LG110_DEVICE *Device, LG110_RESOURCE *Target, UINT Pattern)
{
    HRESULT Status;
    if (!Device || Device->Closing || !Target || Target->Owner != Device)
        return E_INVALIDARG;
    if (Target->ReadOnly)
        return E_ACCESSDENIED;
    if (!(Target->BindFlags & D3D10_DDI_BIND_RENDER_TARGET) || SurfaceLocked(Target))
        return E_INVALIDARG;
    Status = CanSubmit(Device);
    if (FAILED(Status))
        return Status;
    if (Target->Tiled || Target->Render)
    {
        const LG110_TEXTURE *Texture = Target->Render ? &Target->Render->Texture : &Target->Texture;
        LG110_TILED_LAYOUT Layout = {Texture->Width, Texture->Height, Texture->Pitch};
        RECT Bounds = {0, 0, (LONG)Texture->Width, (LONG)Texture->Height};
        if (!Device->GraphicsReady)
            return DXGI_ERROR_UNSUPPORTED;
        Status = Lg110SubmitTiledRect(&Device->Transfer, &Texture->Buffer, Layout, &Bounds, Pattern);
        return Lg110FinishDraw(Target, NULL, Status);
    }
    Status = Lg110SubmitFill(&Device->Transfer, &Target->Texture, Pattern);
    return CompleteTransfer(Device, Status);
}

static VOID
ReadTiles(UINT *Output, UINT Stride, const UINT *Source, const LG110_RESOURCE *Src,
          UINT Left, UINT Top, UINT Width, UINT Height)
{
    UINT Start = min(Width, (4u - (Left & 3u)) & 3u);
    UINT End = Start + ((Width - Start) & ~3u);
    for (UINT Row = 0; Row < Height;)
    {
        UINT Rows = !((Top + Row) & 3) && Height - Row >= 4 ? 4 : 1;
        UINT *Dst = Output + Row * Stride;
        for (UINT i = 0; i < Rows; ++i)
        {
            UINT *Line = Dst + i * Stride;
            for (UINT x = 0; x < (Rows == 4 ? Start : Width); ++x)
                Line[x] = Source[PixelOffset(Src, Left + x, Top + Row + i) / 4];
            if (Rows == 4)
                for (UINT x = End; x < Width; ++x)
                    Line[x] = Source[PixelOffset(Src, Left + x, Top + Row + i) / 4];
        }
        if (Rows == 4 && Start < End)
        {
            const UINT *Tile = Source + PixelOffset(Src, Left + Start, Top + Row) / 4;
            for (UINT x = Start; x < End; x += 4, Tile += 16)
            {
                for (UINT i = 0; i < 4; ++i)
                {
                    const UINT *Pair = Tile + (i & 2) * 4 + (i & 1) * 2;
                    UINT *Line = Dst + x + i * Stride;
                    Line[0] = Pair[0];
                    Line[1] = Pair[1];
                    Line[2] = Pair[4];
                    Line[3] = Pair[5];
                }
            }
        }
        Row += Rows;
    }
}

static HRESULT
ReadRows(LG110_RESOURCE *Dst, UINT X, UINT Y, LG110_RESOURCE *Src, UINT Left, UINT Top, UINT Width, UINT Height)
{
    LG110_DEVICE *Device = Src->Owner;
    D3D10DDI_MAPPED_SUBRESOURCE Destination;
    D3DDDICB_ESCAPE Escape = {0};
    const UINT Pitch = Src->Texture.Pitch;
    const UINT Mask = Src->Tiled ? 3 : 0;
    const UINT Rows = (LG110_READBACK_CAPACITY / Pitch) & ~Mask;
    LG110_READBACK *Window;
    HRESULT Status, Cleanup;
    if (!Rows)
        return S_FALSE;
    if (!Device->ReadWindow)
    {
        Device->ReadWindow = calloc(1, sizeof(*Window) + LG110_READBACK_CAPACITY);
        if (!Device->ReadWindow)
            return E_OUTOFMEMORY;
    }
    Window = Device->ReadWindow;
    Escape.hDevice = Device->Transfer.Ib.Device;
    Escape.Flags.HardwareAccess = TRUE;
    Escape.pPrivateDriverData = Window;
    Status = LockTexture(Dst, &Destination);
    if (FAILED(Status))
        return Status;
    for (UINT Row = 0; Row < Height;)
    {
        UINT Start = (Top + Row) & ~Mask;
        UINT Skip = Top + Row - Start;
        UINT Count = min(Height - Row, Rows - Skip);
        BYTE *Output = (BYTE *)Destination.pData + PixelOffset(Dst, X, Y + Row);
        const BYTE *Input = (const BYTE *)(Window + 1);
        Window->Signature = LG110_READBACK_SIGNATURE;
        Window->Bytes = ((Count + Skip + Mask) & ~Mask) * Pitch;
        Window->GpuVa = Src->Texture.Buffer.Span.GpuVa + (UINT64)Start * Pitch;
        Escape.PrivateDriverDataSize = sizeof(*Window) + Window->Bytes;
        Status = Checked(Device->Transfer.Callbacks->pfnEscapeCb(Device->RuntimeAdapter, &Escape));
        if (FAILED(Status))
            break;
        if (Src->Tiled)
            ReadTiles((UINT *)Output, Destination.RowPitch / 4, (const UINT *)Input, Src, Left, Skip, Width, Count);
        else
        {
            UINT PixelBytes = Lg110TexelBytes(Src->Texture.Rg32Float);
            for (UINT i = 0; i < Count; ++i)
                memcpy(Output + i * Destination.RowPitch, Input + i * Pitch + Left * PixelBytes, Width * PixelBytes);
        }
        Row += Count;
    }
    MarkLinearWrite(Dst);
    Cleanup = UnlockTexture(Dst);
    return FAILED(Cleanup) ? Cleanup : Status;
}

static HRESULT
CopyMapped(LG110_RESOURCE *Dst, UINT X, UINT Y, LG110_RESOURCE *Src, UINT Left, UINT Top, UINT Width, UINT Height)
{
    D3D10DDI_MAPPED_SUBRESOURCE Source, Destination;
    BOOL Reverse = Dst == Src && (Y > Top || (Y == Top && X > Left));
    HRESULT Status, Cleanup;
    UINT Index;

    if (Dst == Src && X == Left && Y == Top)
        return S_OK;
    /* The XDMA window is for CPU readback into a staging texture's system
     * buffer only. Resolving a dual tiled/linear texture (render target or
     * shared surface publish) is an internal VRAM copy and must stay on the
     * mapped path; XDMA there costs a synchronous kernel round trip per draw. */
    if (Dst != Src && Dst->ReadPixels && !Dst->Tiled && !Src->ReadPixels &&
        Src->Owner->RuntimeAdapter && Src->Owner->Transfer.Callbacks->pfnEscapeCb &&
        (UINT64)Width * Height >= 4096)
    {
        Status = ReadRows(Dst, X, Y, Src, Left, Top, Width, Height);
        if (Status != S_FALSE)
            return Status;
    }
    Status = LockTexture(Src, &Source);
    if (FAILED(Status))
        return Status;
    if (Dst == Src)
        Destination = Source;
    else
        Status = LockTexture(Dst, &Destination);
    if (SUCCEEDED(Status))
    {
        if (Src->Tiled && !Dst->Tiled)
        {
            ReadTiles((UINT *)Destination.pData + PixelOffset(Dst, X, Y) / 4, Dst->Texture.Pitch / 4,
                      Source.pData, Src, Left, Top, Width, Height);
        }
        else
        {
            for (Index = 0; Index < Height; ++Index)
            {
                UINT Row = Reverse ? Height - 1 - Index : Index;
                UINT Column;
                if (!Dst->Tiled && !Src->Tiled)
                {
                    memmove((BYTE *)Destination.pData + PixelOffset(Dst, X, Y + Row),
                            (const BYTE *)Source.pData + PixelOffset(Src, Left, Top + Row),
                            (SIZE_T)Width * Lg110TexelBytes(Src->Texture.Rg32Float));
                    continue;
                }
                for (Column = 0; Column < Width; ++Column)
                {
                    UINT Col = Reverse ? Width - 1 - Column : Column;
                    UINT SrcOffset = PixelOffset(Src, Left + Col, Top + Row);
                    UINT DstOffset = PixelOffset(Dst, X + Col, Y + Row);
                    ((UINT *)Destination.pData)[DstOffset / 4] = ((const UINT *)Source.pData)[SrcOffset / 4];
                }
            }
        }
        MarkLinearWrite(Dst);
        if (Dst != Src)
            Status = UnlockTexture(Dst);
    }
    Cleanup = UnlockTexture(Src);
    return FAILED(Cleanup) ? Cleanup : Status;
}

static HRESULT
ResolveRegion(LG110_RESOURCE *Resource, BOOL ToRender, const LG110_DRAW_REGION *Region)
{
    LG110_RESOURCE *Render;
    HRESULT Status;
    ULONGLONG DiagStart = LG_DIAG_BEGIN();
    if (!Resource || !Resource->Owner || Resource->Owner->Closing || SurfaceLocked(Resource))
        return E_INVALIDARG;
    if (FAILED(Resource->Owner->TransferError))
        return Resource->Owner->TransferError;
    if (Resource->Owner->Transfer.Busy)
        return DXGI_ERROR_WAS_STILL_DRAWING;
    if (Resource->ReadOnly && (ToRender || Resource->Content == TiledNewer))
        return E_ACCESSDENIED;
    Render = Resource->Render;
    if (!Render || Resource->Content != (ToRender ? LinearNewer : TiledNewer))
        return S_OK;
    if ((Resource->Shared && Region) || ToRender)
    {
        RECT Full = {0, 0, (LONG)Resource->Texture.Width, (LONG)Resource->Texture.Height};
        const RECT *Box = Resource->Shared && Region ? &Region->Bounds : &Full;
        if (Region && !ValidRegion(Resource, Region))
            return E_INVALIDARG;
        if (ToRender && Region && !Region->ReadDestination &&
            (Resource->Shared || (!Region->Bounds.left && !Region->Bounds.top &&
                                  Region->Bounds.right == Full.right && Region->Bounds.bottom == Full.bottom)))
            return S_OK;
        if (ToRender && !(Resource->Texture.Buffer.Span.GpuVa % LG110_CODE_PAGE) &&
            Resource->Texture.Pitch / 4 <= 0x3fff)
        {
            LG110_TEXTURE_RECT Rect = {0};
            if (Resource->Owner->CopyValue >= UINT64_MAX - 1)
                return DXGI_DDI_ERR_UNSUPPORTED;
            Rect.Target = (LG110_TILED_LAYOUT){Render->Texture.Width, Render->Texture.Height, Render->Texture.Pitch};
            Rect.SourceWidth = Resource->Texture.Width;
            Rect.SourceHeight = Resource->Texture.Height;
            Rect.SourcePitchBytes = Resource->Texture.Pitch;
            Rect.Destination = Rect.Source = (LG110_TEX_BOX){Box->left, Box->top, Box->right, Box->bottom};
            Rect.Filter = LG110_TEXTURE_POINT;
            Rect.Blend = LG110_TEXTURE_OPAQUE;
            Rect.AlphaSource = LG110_ALPHA_TEXTURE;
            Status = Lg110SubmitTextureRect(&Resource->Owner->Transfer, &Render->Texture.Buffer, &Resource->Texture, &Rect);
            Status = CompleteTransfer(Resource->Owner, Status);
        }
        else
            Status = CopyMapped(ToRender ? Render : Resource, Box->left, Box->top, ToRender ? Resource : Render,
                                Box->left, Box->top, Box->right - Box->left, Box->bottom - Box->top);
        if (SUCCEEDED(Status) && !Resource->Shared)
            Resource->Content = InSync;
        LG_DIAG_END(LG_DIAG_RESOLVE, DiagStart);
        return Status;
    }
    {
        ULONGLONG MappedStart = LG_DIAG_BEGIN();
        Status = CopyMapped(ToRender ? Render : Resource, 0, 0, ToRender ? Resource : Render,
                            0, 0, Resource->Texture.Width, Resource->Texture.Height);
        LG_DIAG_END(LG_DIAG_COPYMAPPED, MappedStart);
    }
    /* A peer can replace shared linear pixels between any two draws. */
    if (SUCCEEDED(Status) && !Resource->Shared)
        Resource->Content = InSync;
    LG_DIAG_END(LG_DIAG_RESOLVE, DiagStart);
    return Status;
}

HRESULT
Lg110ResolveSurface(LG110_RESOURCE *Resource, BOOL ToRender)
{
    return ResolveRegion(Resource, ToRender, NULL);
}

static HRESULT
Copy(LG110_DEVICE *Device, D3D10DDI_HRESOURCE Destination, UINT X, UINT Y,
     D3D10DDI_HRESOURCE Source, const D3D10_DDI_BOX *Box, BOOL Whole)
{
    LG110_RESOURCE *Dst = Lookup(Device, Destination), *Src = Lookup(Device, Source);
    LG110_CPU_COPY Fallback;
    UINT Left, Top, Width, Height;
    HRESULT Status;

    if (!Device || !Device->SetError || Device->Closing || !Dst || !Src || Dst->Texture.Rg32Float != Src->Texture.Rg32Float ||
        Dst->Bgrx8 != Src->Bgrx8 || SurfaceLocked(Dst) || SurfaceLocked(Src) ||
        (Whole && (Dst == Src || Dst->Texture.Width != Src->Texture.Width || Dst->Texture.Height != Src->Texture.Height)))
        return E_INVALIDARG;
    if (Dst->ReadOnly)
        return E_ACCESSDENIED;
    if (Dst->BufferBytes || Src->BufferBytes)
    {
        if (!Dst->BufferBytes || !Src->BufferBytes || Dst->Immutable || Y ||
            (Whole && Dst->BufferBytes != Src->BufferBytes))
            return E_INVALIDARG;
        Left = 0;
        Width = Src->BufferBytes;
        if (Box)
        {
            if (Box->left < 0 || Box->top < 0 || Box->front < 0 || Box->right < 0 || Box->bottom < 0 || Box->back < 0)
                return E_INVALIDARG;
            if (Box->left >= Box->right || Box->top >= Box->bottom || Box->front >= Box->back)
                return S_OK;
            if (Box->top || Box->front || Box->bottom != 1 || Box->back != 1 || (UINT)Box->right > Src->BufferBytes)
                return E_INVALIDARG;
            Left = (UINT)Box->left;
            Width = (UINT)Box->right - Left;
        }
        if (X > Dst->BufferBytes || Width > Dst->BufferBytes - X)
            return E_INVALIDARG;
        memmove((BYTE *)(Dst + 1) + X, (const BYTE *)(Src + 1) + Left, Width);
        return S_OK;
    }
    Src = CurrentSurface(Src);
    Dst = CurrentSurface(Dst);
    if (!SurfaceBox(&Src->Texture, Box, &Left, &Top, &Width, &Height) ||
        X >= Dst->Texture.Width || Y >= Dst->Texture.Height ||
        Width > Dst->Texture.Width - X || Height > Dst->Texture.Height - Y ||
        (Src != Dst && !SeparateBuffers(&Src->Texture.Buffer, &Dst->Texture.Buffer)))
        return E_INVALIDARG;
    Status = CanSubmit(Device);
    if (SUCCEEDED(Status))
        Status = Src->ReadbackError;
    if (SUCCEEDED(Status))
    {
        Status = Dst->Tiled || Src->Tiled || Dst->ReadPixels || Src->ReadPixels ? S_FALSE :
                 Lg110TrySubmitCopy(&Device->Transfer, &Dst->Texture, X, Y, &Src->Texture, Box, &Fallback);
        if (Status == S_FALSE)
            Status = CopyMapped(Dst, X, Y, Src, Left, Top, Width, Height);
        else
            Status = FinishLinearCopy(Dst, Status);
    }
    if ((Dst->CpuAccess & LG110_CPU_ACCESS_READ) &&
        (FAILED(Status) || (Width == Dst->Texture.Width && Height == Dst->Texture.Height)))
        Dst->ReadbackError = Status;
    return Status;
}

VOID APIENTRY
Lg110ResourceCopy(D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Destination, D3D10DDI_HRESOURCE Source)
{
    Report(Handle.pDrvPrivate, Copy(Handle.pDrvPrivate, Destination, 0, 0, Source, NULL, TRUE));
}

VOID APIENTRY
Lg110ResourceCopyRegion1(D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Destination, UINT DstSubresource,
                         UINT X, UINT Y, UINT Z, D3D10DDI_HRESOURCE Source, UINT SrcSubresource,
                         const D3D10_DDI_BOX *Box, UINT Flags)
{
    /* WDK d3d10umddi.h: D3D11_1_DDI_COPY_FLAGS are optional optimizations for a synchronous copy. */
    const UINT Exclusive = D3DDDI_COPY_NO_OVERWRITE | D3DDDI_COPY_DISCARD;
    const UINT Tileable = 0x4;
    HRESULT Status;
    if (DstSubresource || SrcSubresource || Z || (Flags & Exclusive) == Exclusive)
        Status = E_INVALIDARG;
    else if (Flags & ~(Exclusive | Tileable))
        Status = DXGI_DDI_ERR_UNSUPPORTED;
    else
        Status = Copy(Handle.pDrvPrivate, Destination, X, Y, Source, Box, FALSE);
    Report(Handle.pDrvPrivate, Status);
}

VOID APIENTRY
Lg110ResourceCopyRegion(D3D10DDI_HDEVICE Handle, D3D10DDI_HRESOURCE Destination, UINT DstSubresource,
                        UINT X, UINT Y, UINT Z, D3D10DDI_HRESOURCE Source, UINT SrcSubresource,
                        const D3D10_DDI_BOX *Box)
{
    Lg110ResourceCopyRegion1(Handle, Destination, DstSubresource, X, Y, Z, Source, SrcSubresource, Box, 0);
}
