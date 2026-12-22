/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     D3D10/11 adapter entry points and internal WDDM 2.0 transfer bindings
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3dkmthk.h>
#include <d3d10umddi.h>
#include "lg110_packets.h"

#pragma push_macro("static_assert")
#if !defined(__cplusplus) && !defined(static_assert)
#define static_assert _Static_assert
#endif
#include "../wine/d3d11/native_wddm20.h"
#pragma pop_macro("static_assert")
#include "raster.h"

HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *Open);

/* WDK d3d10umddi.h: D3D10_DDI_CPU_ACCESS and D3DWDDM2_0DDI_CONTEXTTYPE_FLAG. */
#define LG110_CPU_ACCESS_WRITE 0x1u
#define LG110_CPU_ACCESS_READ  0x2u
#define LG110_CONTEXT_COPY     0x4u

typedef struct _LG110_RESIDENT_BUFFER
{
    HANDLE Device;
    D3DKMT_HANDLE Allocation;
    LG110_GPU_SPAN Span;
} LG110_RESIDENT_BUFFER;

typedef struct _LG110_TEXTURE
{
    LG110_RESIDENT_BUFFER Buffer;
    UINT Width;
    UINT Height;
    UINT Pitch;
    BOOL Rg32Float;
} LG110_TEXTURE;

static inline UINT
Lg110TexelBytes(BOOL Rg32Float)
{
    return Rg32Float ? 8u : 4u;
}

typedef struct _LG110_TRANSFER
{
    const D3DDDI_DEVICECALLBACKS *Callbacks;
    HANDLE Context;
    LG110_RESIDENT_BUFFER Ib;
    BOOL Busy;
    BOOL UnlockPending;
} LG110_TRANSFER;

typedef struct _LG110_CPU_COPY
{
    UINT SourceOffset;
    UINT DestinationOffset;
    UINT RowBytes;
    UINT Rows;
} LG110_CPU_COPY;

HRESULT Lg110BindTexture(const D3D11DDIARG_CREATERESOURCE *Desc, const LG110_RESIDENT_BUFFER *Buffer,
                         UINT Pitch, LG110_TEXTURE *Texture);
/* S_FALSE provides a validated CPU copy only before command submission. */
HRESULT Lg110TrySubmitCopy(LG110_TRANSFER *Transfer, const LG110_TEXTURE *Destination, UINT X, UINT Y,
                           const LG110_TEXTURE *Source, const D3D10_DDI_BOX *Box, LG110_CPU_COPY *Fallback);
HRESULT Lg110SubmitCopy(LG110_TRANSFER *Transfer, const LG110_TEXTURE *Destination, UINT X, UINT Y,
                        const LG110_TEXTURE *Source, const D3D10_DDI_BOX *Box);
HRESULT Lg110SubmitFill(LG110_TRANSFER *Transfer, const LG110_TEXTURE *Destination, UINT Pattern);

typedef struct _LG110_RESOURCE LG110_RESOURCE;

typedef struct _LG110_CONSTANT_RANGE
{
    const BYTE *Data;
    UINT Bytes;
} LG110_CONSTANT_RANGE;

typedef struct _LG110_BINDINGS
{
    struct _LG110_SRV *Resources[128];
    struct _LG110_SAMPLER *Samplers[16];
    struct _LG110_RTV *Output;
    struct _LG110_BLEND *Blend;
    struct _LG110_DEPTH *Depth;
    UINT StencilRef;
    UINT SampleMask;
    LG110_RASTER_BINDINGS Raster;
    struct _LG110_INPUT_LAYOUT *InputLayout;
    LG110_RESOURCE *VertexBuffers[32];
    UINT VertexStrides[32];
    UINT VertexOffsets[32];
    LG110_RESOURCE *IndexBuffer;
    UINT IndexOffset, IndexBytes;
    struct _LG110_PROGRAM *VertexShader;
    struct _LG110_PROGRAM *PixelShader;
    LG110_CONSTANT_RANGE VertexConstants[14];
    LG110_CONSTANT_RANGE PixelConstants[14];
} LG110_BINDINGS;

typedef struct _LG110_DEVICE
{
    LG110_TRANSFER Transfer;
    D3D10DDI_HRTCORELAYER Core;
    PFND3D10DDI_SETERROR_CB SetError;
    HRESULT (APIENTRY *PresentCb)(HANDLE, DXGIDDICB_PRESENT *);
    LG110_RESOURCE *Commands;
    D3DKMT_HANDLE PagingQueue;
    D3DKMT_HANDLE PagingFence;
    D3DKMT_HANDLE CopyFence;
    UINT64 CopyValue;
    BOOL Signaled;
    HRESULT TransferError;
    UINT LiveResources;
    LG110_RESOURCE *PendingUnlock;
    LG110_RESOURCE *Retired;
    D3D10DDI_HADAPTER Adapter;
    HANDLE RuntimeAdapter;
    PVOID ReadWindow;
    BOOL GraphicsReady;
    BOOL InverseBlendReady;
    BOOL Closing;
    LG110_BINDINGS Bindings;
} LG110_DEVICE;

HRESULT Lg110CheckTexture(const D3D11DDIARG_CREATERESOURCE *Desc);
HRESULT Lg110FindCopyNode(D3D10DDI_HADAPTER Adapter, UINT *Ordinal);
HRESULT Lg110OpenResources(const D3D10DDIARG_CREATEDEVICE *Args);
HRESULT Lg110CloseResources(LG110_DEVICE *Device);
HRESULT Lg110DrainResources(LG110_DEVICE *Device);
SIZE_T APIENTRY Lg110CalcPrivateResourceSize(D3D10DDI_HDEVICE Device, const D3D11DDIARG_CREATERESOURCE *Desc);
VOID APIENTRY Lg110CreateResource(D3D10DDI_HDEVICE Device, const D3D11DDIARG_CREATERESOURCE *Desc,
                                 D3D10DDI_HRESOURCE Resource, D3D10DDI_HRTRESOURCE Runtime);
VOID APIENTRY Lg110DestroyResource(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE Resource);
VOID APIENTRY Lg110StagingResourceMap(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE Resource, UINT Subresource,
                                     D3D10_DDI_MAP Type, UINT Flags, D3D10DDI_MAPPED_SUBRESOURCE *Data);
VOID APIENTRY Lg110StagingResourceUnmap(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE Resource, UINT Subresource);
BOOL APIENTRY Lg110Flush(D3D10DDI_HDEVICE Device, UINT ContextType, UINT Flags);
VOID APIENTRY Lg110ResourceUpdateSubresourceUP(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE Destination,
                                              UINT Subresource, const D3D10_DDI_BOX *Box, const VOID *Data,
                                              UINT RowPitch, UINT DepthPitch, UINT CopyFlags);
VOID APIENTRY Lg110ResourceCopy(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE Destination, D3D10DDI_HRESOURCE Source);
VOID APIENTRY Lg110ResourceCopyRegion(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE Destination, UINT DstSubresource,
                                     UINT X, UINT Y, UINT Z, D3D10DDI_HRESOURCE Source, UINT SrcSubresource,
                                     const D3D10_DDI_BOX *Box);
VOID APIENTRY Lg110ResourceCopyRegion1(D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE Destination, UINT DstSubresource,
                                      UINT X, UINT Y, UINT Z, D3D10DDI_HRESOURCE Source, UINT SrcSubresource,
                                      const D3D10_DDI_BOX *Box, UINT Flags);

VOID Lg110InstallPipeline(D3DWDDM2_0DDI_DEVICEFUNCS *Functions);
