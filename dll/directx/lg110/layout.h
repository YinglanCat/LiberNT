/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Private allocation data shared by the LG110 UMD and miniport
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#pragma once

#include <stdint.h>

#define LG110_LAYOUT_COPY_IB 1u
#define LG110_LAYOUT_BGRA8 2u
#define LG110_LAYOUT_TILED_BGRA8 3u
#define LG110_LAYOUT_RG32_FLOAT 4u
#define LG110_LAYOUT_BGRX8 5u
#define LG110_LAYOUT_PAGE 16384u
#define LG110_COPY_IB_BYTES (16u * LG110_LAYOUT_PAGE)

typedef struct _LG110_LAYOUT
{
    uint32_t Kind;
    uint32_t Width;
    uint32_t Height;
    uint32_t Pitch;
    uint32_t Bytes;
} LG110_LAYOUT;

static inline int
Lg110ValidLayout(const LG110_LAYOUT *Layout)
{
    uint64_t Used;
    if (!Layout)
        return 0;
    if (Layout->Kind == LG110_LAYOUT_COPY_IB)
        return !Layout->Width && !Layout->Height && !Layout->Pitch && Layout->Bytes == LG110_COPY_IB_BYTES;
    if (!Layout->Width || !Layout->Height || Layout->Width > Layout->Pitch / 4 ||
        (Layout->Bytes % LG110_LAYOUT_PAGE))
        return 0;
    if (Layout->Kind == LG110_LAYOUT_TILED_BGRA8)
    {
        if (Layout->Width > 4096 || Layout->Height > 4096 || (Layout->Pitch % 256) || Layout->Pitch / 4 > 0x3fff)
            return 0;
        Used = (uint64_t)Layout->Pitch * ((Layout->Height + 3u) & ~3u);
    }
    else if (Layout->Kind == LG110_LAYOUT_RG32_FLOAT && Layout->Width <= 4096 && Layout->Height <= 4096 &&
             !(Layout->Pitch & 7) && Layout->Width <= Layout->Pitch / 8 && Layout->Pitch / 8 <= 0x3fff)
        Used = (uint64_t)Layout->Pitch * Layout->Height;
    else if ((Layout->Kind == LG110_LAYOUT_BGRA8 || Layout->Kind == LG110_LAYOUT_BGRX8) && !(Layout->Pitch & 7))
        Used = (uint64_t)Layout->Pitch * Layout->Height;
    else
        return 0;
    return Used <= Layout->Bytes && Layout->Bytes - Used < LG110_LAYOUT_PAGE;
}

#define LG110_READBACK_SIGNATURE 0x5242474cu
#define LG110_READBACK_CAPACITY (1024u * 1024u - 16u)

typedef struct _LG110_READBACK
{
    uint32_t Signature;
    uint32_t Bytes;
    uint64_t GpuVa;
} LG110_READBACK;

#define LG110_ADAPTER_SIGNATURE 0x3031314cu
#define LG110_ADAPTER_VERSION 2u
#define LG110_VENDOR_ID 0x0014u
#define LG110_DEVICE_ID 0x7a25u
#define LG110_REVISION_ID 1u

typedef struct _LG110_ADAPTER_INFO
{
    uint32_t LayoutSize;
    uint32_t PageBytes;
    uint32_t CommandBytes;
    uint32_t CopyReady;
    uint32_t GraphicsReady;
    uint32_t Signature;
    uint32_t Version;
    uint32_t Size;
    uint32_t VendorId;
    uint32_t DeviceId;
    uint32_t RevisionId;
    uint32_t InverseBlendReady;
} LG110_ADAPTER_INFO;
