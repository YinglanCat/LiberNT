/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Bind textures and submit private graphics and copy buffers through WDDM callbacks
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#include "gfxsubmit.h"
#include "diag.h"
#include <string.h>

static BOOL
ValidBuffer(const LG110_RESIDENT_BUFFER *Buffer, UINT Alignment)
{
    const UINT64 Start = 1ULL << 20, End = (1ULL << 40) - Start;
    return Buffer->Device && Buffer->Allocation && Buffer->Span.SizeBytes &&
           Buffer->Span.GpuVa >= Start && Buffer->Span.GpuVa < End &&
           !(Buffer->Span.GpuVa % Alignment) && Buffer->Span.SizeBytes <= End - Buffer->Span.GpuVa;
}

static BOOL
Separate(const LG110_RESIDENT_BUFFER *A, const LG110_RESIDENT_BUFFER *B)
{
    return A->Device == B->Device && A->Allocation != B->Allocation &&
           (A->Span.GpuVa + A->Span.SizeBytes <= B->Span.GpuVa ||
            B->Span.GpuVa + B->Span.SizeBytes <= A->Span.GpuVa);
}

static BOOL
ValidTexture(const LG110_TEXTURE *Texture)
{
    UINT Bytes;
    if (!Texture || !Texture->Width || !Texture->Height ||
        (Texture->Rg32Float && (Texture->Width > 4096 || Texture->Height > 4096 || Texture->Pitch / 8 > 0x3fff)))
        return FALSE;
    Bytes = Lg110TexelBytes(Texture->Rg32Float);
    return ValidBuffer(&Texture->Buffer, Bytes) && !(Texture->Pitch % Bytes) && Texture->Width <= Texture->Pitch / Bytes &&
           Texture->Height <= MAXDWORD / Texture->Pitch &&
           Texture->Pitch * Texture->Height <= Texture->Buffer.Span.SizeBytes;
}

HRESULT
Lg110CheckTexture(const D3D11DDIARG_CREATERESOURCE *Desc)
{
    const D3D10DDI_MIPINFO *Mip;
    BOOL Rg32Float, Bgrx8;

    if (!Desc || !Desc->pMipInfoList)
        return E_INVALIDARG;
    Rg32Float = Desc->Format == DXGI_FORMAT_R32G32_FLOAT;
    Bgrx8 = Desc->Format == DXGI_FORMAT_B8G8R8X8_UNORM;
    if (Desc->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D ||
        (!Rg32Float && !Bgrx8 && Desc->Format != DXGI_FORMAT_B8G8R8A8_UNORM) ||
        Desc->MipLevels != 1 || Desc->ArraySize != 1 ||
        Desc->SampleDesc.Count != 1 || Desc->SampleDesc.Quality || Desc->pPrimaryDesc || Desc->pInitialDataUP ||
        (Desc->BindFlags & ~(D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE)) || Desc->MiscFlags ||
        (Desc->TextureLayout != D3DWDDM2_0DDI_TL_ROW_MAJOR && Desc->TextureLayout != D3DWDDM2_0DDI_TL_UNDEFINED))
        return DXGI_ERROR_UNSUPPORTED;
    if (Desc->Usage == D3D10_DDI_USAGE_STAGING)
    {
        if (Desc->BindFlags || !Desc->MapFlags || (Desc->MapFlags & ~(LG110_CPU_ACCESS_READ | LG110_CPU_ACCESS_WRITE)))
            return DXGI_ERROR_UNSUPPORTED;
    }
    else if (Desc->Usage != D3D10_DDI_USAGE_DEFAULT || Desc->MapFlags ||
             ((Rg32Float || Bgrx8) && Desc->BindFlags != D3D10_DDI_BIND_SHADER_RESOURCE))
        return DXGI_ERROR_UNSUPPORTED;
    Mip = Desc->pMipInfoList;
    if (!Mip->TexelWidth || !Mip->TexelHeight || Mip->TexelWidth > MAXDWORD / Lg110TexelBytes(Rg32Float) / Mip->TexelHeight ||
        (Rg32Float && (Mip->TexelWidth > 4096 || Mip->TexelHeight > 4096)) ||
        Mip->TexelDepth != 1 || Mip->PhysicalDepth != 1 || Mip->PhysicalWidth != Mip->TexelWidth ||
        Mip->PhysicalHeight != Mip->TexelHeight)
        return E_INVALIDARG;
    return S_OK;
}

HRESULT
Lg110BindTexture(const D3D11DDIARG_CREATERESOURCE *Desc, const LG110_RESIDENT_BUFFER *Buffer,
                 UINT Pitch, LG110_TEXTURE *Texture)
{
    LG110_TEXTURE Result;
    HRESULT Status = Lg110CheckTexture(Desc);

    if (FAILED(Status))
        return Status;
    if (!Buffer || !Texture || (Desc->ByteStride && Desc->ByteStride != Pitch))
        return E_INVALIDARG;
    Result.Buffer = *Buffer;
    Result.Width = Desc->pMipInfoList->TexelWidth;
    Result.Height = Desc->pMipInfoList->TexelHeight;
    Result.Pitch = Pitch;
    Result.Rg32Float = Desc->Format == DXGI_FORMAT_R32G32_FLOAT;
    if (!ValidTexture(&Result))
        return E_INVALIDARG;
    *Texture = Result;
    return S_OK;
}

static LG110_GPU_SPAN
OffsetSpan(const LG110_TEXTURE *Texture, UINT X, UINT Y)
{
    LG110_GPU_SPAN Span = Texture->Buffer.Span;
    UINT Offset = Y * Texture->Pitch + X * Lg110TexelBytes(Texture->Rg32Float);
    Span.GpuVa += Offset;
    Span.SizeBytes -= Offset;
    return Span;
}

static BOOL
ValidTransfer(const LG110_TRANSFER *Transfer, const LG110_TEXTURE *Destination, const LG110_TEXTURE *Source)
{
    return Transfer && Transfer->Context && (ULONG_PTR)Transfer->Context <= MAXDWORD &&
           ValidBuffer(&Transfer->Ib, 256) && Transfer->Ib.Span.SizeBytes >= 16 * sizeof(uint32_t) &&
           Separate(&Transfer->Ib, &Destination->Buffer) && (!Source || Separate(&Transfer->Ib, &Source->Buffer));
}

static HRESULT
Submit(LG110_TRANSFER *Transfer, const LG110_TEXTURE *Destination, LG110_GPU_SPAN Dst,
       const LG110_TEXTURE *Source, LG110_GPU_SPAN Src, UINT RowBytes, UINT Rows, UINT Pattern,
       const LG110_DRAW *Draw, const LG110_TEXTURE_RECT *Texture)
{
    const D3DDDI_DEVICECALLBACKS *Callbacks;
    D3DDDICB_LOCK2 Lock = {0};
    D3DDDICB_UNLOCK2 Unlock = {0};
    D3DDDICB_SUBMITCOMMAND Command = {0};
    HANDLE Device;
    SIZE_T Count = 0, Capacity;
    LG110_GPU_SPAN Storage;
    BOOL ValidMapping;
    HRESULT Result;

    ULONGLONG SubmitStart = LG_DIAG_BEGIN();
    if (!ValidTransfer(Transfer, Destination, Source))
        return E_INVALIDARG;
    if (Transfer->Busy || Transfer->UnlockPending)
        return DXGI_ERROR_WAS_STILL_DRAWING;
    Callbacks = Transfer->Callbacks;
    if (!Callbacks || !Callbacks->pfnLock2Cb || !Callbacks->pfnUnlock2Cb || !Callbacks->pfnSubmitCommandCb)
        return DXGI_ERROR_UNSUPPORTED;
    Device = Transfer->Ib.Device;
    Lock.hAllocation = Unlock.hAllocation = Transfer->Ib.Allocation;
    Storage = Transfer->Ib.Span;
    Command.Commands = Storage.GpuVa;
    Command.BroadcastContextCount = 1;
    Command.BroadcastContext[0] = Transfer->Context;
    Capacity = (SIZE_T)min(Transfer->Ib.Span.SizeBytes / sizeof(uint32_t), 0xffffffu);
    Transfer->Busy = TRUE;
    {
        ULONGLONG LockStart = LG_DIAG_BEGIN();
        Result = Callbacks->pfnLock2Cb(Device, &Lock);
        LG_DIAG_END(LG_DIAG_SUBMIT_LOCK, LockStart);
    }
    if (Result != S_OK)
    {
        Transfer->Busy = FALSE;
        return FAILED(Result) ? Result : E_FAIL;
    }
    ValidMapping = Lock.pData && !((ULONG_PTR)Lock.pData & 3);
    if (ValidMapping)
    {
        if (Texture)
        {
            if (Lg110PackTextureRect(Lock.pData, Capacity * sizeof(uint32_t), Storage, Dst, Src, Texture))
                Count = LG110_DRAW_WORDS;
        }
        else if (Draw)
        {
            BYTE *Data = Lock.pData;
            memset(Data, 0, (SIZE_T)LG110_DRAW_STORAGE);
            memcpy(Data, Draw->Ib, sizeof(Draw->Ib));
            memcpy(Data + LG110_CODE_PAGE, Draw->Vertex, sizeof(Draw->Vertex));
            memcpy(Data + 2 * LG110_CODE_PAGE, Draw->Pixel, sizeof(Draw->Pixel));
            Count = LG110_DRAW_WORDS;
        }
        else if (!Source)
            Count = Lg110BuildXdmaFill(Lock.pData, Capacity, Dst, Pattern, RowBytes * Rows);
        else if (Rows == 1 || (Source->Pitch == RowBytes && Destination->Pitch == RowBytes))
            Count = Lg110BuildXdmaCopy(Lock.pData, Capacity, Dst, Src, RowBytes * Rows);
        else
            Count = Lg110BuildXdmaCopyRect(Lock.pData, Capacity, Dst, Destination->Pitch,
                                            Src, Source->Pitch, RowBytes, Rows);
    }
    {
        ULONGLONG UnlockStart = LG_DIAG_BEGIN();
        Result = Callbacks->pfnUnlock2Cb(Device, &Unlock);
        LG_DIAG_END(LG_DIAG_SUBMIT_UNLOCK, UnlockStart);
    }
    Transfer->UnlockPending = Result != S_OK;
    if (Result != S_OK)
        return FAILED(Result) ? Result : E_FAIL;
    if (!Count)
    {
        Transfer->Busy = FALSE;
        return Source && ValidMapping ? DXGI_ERROR_UNSUPPORTED : E_FAIL;
    }
    Command.CommandLength = (UINT)(Count * sizeof(uint32_t));
    {
        ULONGLONG CmdStart = LG_DIAG_BEGIN();
        Result = Callbacks->pfnSubmitCommandCb(Device, &Command);
        LG_DIAG_END(LG_DIAG_SUBMIT_CMD, CmdStart);
    }
    LG_DIAG_END(LG_DIAG_SUBMIT, SubmitStart);
    return Result == S_OK || FAILED(Result) ? Result : E_FAIL;
}

HRESULT
Lg110TrySubmitCopy(LG110_TRANSFER *Transfer, const LG110_TEXTURE *Destination, UINT X, UINT Y,
                   const LG110_TEXTURE *Source, const D3D10_DDI_BOX *Box, LG110_CPU_COPY *Fallback)
{
    UINT Left = 0, Top = 0, Width, Height, RowBytes;
    LG110_GPU_SPAN Dst, Src;
    HRESULT Status;

    if (!ValidTexture(Source) || !ValidTexture(Destination) || Source->Rg32Float != Destination->Rg32Float ||
        (Source == Destination ? !Fallback : !Separate(&Source->Buffer, &Destination->Buffer)) ||
        !ValidTransfer(Transfer, Destination, Source))
        return E_INVALIDARG;
    Width = Source->Width;
    Height = Source->Height;
    if (Box)
    {
        if (Box->front || Box->back != 1 || Box->left < 0 || Box->top < 0 ||
            Box->right <= Box->left || Box->bottom <= Box->top ||
            (UINT)Box->right > Width || (UINT)Box->bottom > Height)
            return E_INVALIDARG;
        Left = Box->left;
        Top = Box->top;
        Width = Box->right - Box->left;
        Height = Box->bottom - Box->top;
    }
    if (X >= Destination->Width || Y >= Destination->Height ||
        Width > Destination->Width - X || Height > Destination->Height - Y)
        return E_INVALIDARG;
    Dst = OffsetSpan(Destination, X, Y);
    Src = OffsetSpan(Source, Left, Top);
    RowBytes = Width * Lg110TexelBytes(Source->Rg32Float);
    if (Transfer->Busy || Transfer->UnlockPending)
        return DXGI_ERROR_WAS_STILL_DRAWING;
    if (!Transfer->Callbacks || !Transfer->Callbacks->pfnLock2Cb || !Transfer->Callbacks->pfnUnlock2Cb)
        return DXGI_ERROR_UNSUPPORTED;
    if (Source == Destination || ((Dst.GpuVa | Src.GpuVa | RowBytes | Destination->Pitch | Source->Pitch) & 7))
        Status = DXGI_ERROR_UNSUPPORTED;
    else
        Status = Submit(Transfer, Destination, Dst, Source, Src, RowBytes, Height, 0, NULL, NULL);
    if (!Fallback || (Status != E_OUTOFMEMORY && Status != DXGI_ERROR_UNSUPPORTED) ||
        Transfer->Busy || Transfer->UnlockPending)
        return Status;
    Fallback->SourceOffset = (UINT)(Src.GpuVa - Source->Buffer.Span.GpuVa);
    Fallback->DestinationOffset = (UINT)(Dst.GpuVa - Destination->Buffer.Span.GpuVa);
    Fallback->RowBytes = RowBytes;
    Fallback->Rows = Height;
    return S_FALSE;
}

HRESULT
Lg110SubmitCopy(LG110_TRANSFER *Transfer, const LG110_TEXTURE *Destination, UINT X, UINT Y,
                const LG110_TEXTURE *Source, const D3D10_DDI_BOX *Box)
{
    return Lg110TrySubmitCopy(Transfer, Destination, X, Y, Source, Box, NULL);
}

HRESULT
Lg110SubmitFill(LG110_TRANSFER *Transfer, const LG110_TEXTURE *Destination, UINT Pattern)
{
    LG110_GPU_SPAN Empty = {0};
    if (!ValidTexture(Destination))
        return E_INVALIDARG;
    if (Destination->Rg32Float || Destination->Pitch - Destination->Width * 4 > 4)
        return DXGI_ERROR_UNSUPPORTED;
    return Submit(Transfer, Destination, Destination->Buffer.Span, NULL, Empty,
                  Destination->Pitch, Destination->Height, Pattern, NULL, NULL);
}

static HRESULT
SubmitSolid(LG110_TRANSFER *Graphics, const LG110_RESIDENT_BUFFER *Target,
            LG110_TILED_LAYOUT Layout, const RECT *Bounds, UINT Bgra, const LG110_SOLID_BLEND *Blend,
            const uint32_t *Positions)
{
    LG110_DRAW Draw;
    LG110_TEXTURE Destination = {0};
    LG110_GPU_SPAN Empty = {0};

    if (!Graphics || !Target || !Bounds || Bounds->left < 0 || Bounds->top < 0 ||
        !ValidBuffer(Target, LG110_CODE_PAGE) || !ValidBuffer(&Graphics->Ib, LG110_CODE_PAGE) ||
        !Lg110BuildTiledRect(&Draw, Graphics->Ib.Span, Target->Span, Layout, Bounds->left, Bounds->top,
                             Bounds->right, Bounds->bottom, Bgra))
        return E_INVALIDARG;
    if (Positions && !Lg110ApplyTriangle(&Draw, Positions))
        return E_INVALIDARG;
    if (Blend && !Lg110ApplySolidBlend(&Draw, Blend))
        return DXGI_ERROR_UNSUPPORTED;
    Destination.Buffer = *Target;
    return Submit(Graphics, &Destination, Target->Span, NULL, Empty, 0, 0, Bgra, &Draw, NULL);
}

HRESULT
Lg110SubmitSolid(LG110_TRANSFER *Graphics, const LG110_RESIDENT_BUFFER *Target,
                 LG110_TILED_LAYOUT Layout, const RECT *Bounds, UINT Bgra, const LG110_SOLID_BLEND *Blend)
{
    return SubmitSolid(Graphics, Target, Layout, Bounds, Bgra, Blend, NULL);
}

HRESULT
Lg110SubmitTriangle(LG110_TRANSFER *Graphics, const LG110_RESIDENT_BUFFER *Target,
                    LG110_TILED_LAYOUT Layout, const RECT *Bounds, UINT Bgra,
                    const LG110_SOLID_BLEND *Blend, const uint32_t Positions[3])
{
    if (!Positions)
        return E_INVALIDARG;
    return SubmitSolid(Graphics, Target, Layout, Bounds, Bgra, Blend, Positions);
}

HRESULT
Lg110SubmitTiledRect(LG110_TRANSFER *Graphics, const LG110_RESIDENT_BUFFER *Target,
                     LG110_TILED_LAYOUT Layout, const RECT *Bounds, UINT Bgra)
{
    return Lg110SubmitSolid(Graphics, Target, Layout, Bounds, Bgra, NULL);
}

HRESULT
Lg110SubmitRect(LG110_TRANSFER *Graphics, const LG110_RESIDENT_BUFFER *Target,
                const RECT *Bounds, UINT Bgra)
{
    const LG110_TILED_LAYOUT Layout = {256, 256, 1024};
    return Lg110SubmitTiledRect(Graphics, Target, Layout, Bounds, Bgra);
}

HRESULT
Lg110SubmitTextureRect(LG110_TRANSFER *Graphics, const LG110_RESIDENT_BUFFER *Target,
                       const LG110_TEXTURE *Source, const LG110_TEXTURE_RECT *Rect)
{
    LG110_TEXTURE_RECT Snapshot;
    LG110_TEXTURE Destination = {0};

    LG110_GPU_SPAN Input = {0};
    if (!Graphics || !Target || !Rect || !ValidBuffer(Target, LG110_CODE_PAGE) || !ValidBuffer(&Graphics->Ib, LG110_CODE_PAGE))
        return E_INVALIDARG;
    if ((Source && Source->Rg32Float) != (Rect->Style.Mode == LG110_WINDOW_SHADOW))
        return E_INVALIDARG;
    if (Source)
    {
        if (!ValidTexture(Source) || !Separate(Target, &Source->Buffer) || Rect->SourceWidth != Source->Width ||
            Rect->SourceHeight != Source->Height || Rect->SourcePitchBytes != Source->Pitch)
            return E_INVALIDARG;
        Input = Source->Buffer.Span;
    }
    if (!Lg110CheckTextureRect(Graphics->Ib.Span, Target->Span, Input, Rect))
        return E_INVALIDARG;
    Destination.Buffer = *Target;
    Snapshot = *Rect;
    return Submit(Graphics, &Destination, Target->Span, Source, Input, 0, 0, 0, NULL, &Snapshot);
}
