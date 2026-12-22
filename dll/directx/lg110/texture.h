/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Single-level linear texture to tiled BGRA8 RECTLIST
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#pragma once

#include "draw.h"

#define LG110_TEXTURE_IMAGE_OFFSET (4u * LG110_CODE_PAGE + 0x3400u)
#define LG110_TEXTURE_SAMPLER_OFFSET (LG110_TEXTURE_IMAGE_OFFSET + 0x30u)
#define LG110_TEXTURE_POINT 0u
#define LG110_TEXTURE_LINEAR 1u
#define LG110_TEXTURE_OPAQUE 0u
#define LG110_TEXTURE_ALPHA 1u
#define LG110_TEXTURE_PREMULTIPLIED 2u
#define LG110_TEXTURE_INVERT 3u
#define LG110_ALPHA_TEXTURE 0u
#define LG110_ALPHA_ZERO 1u
#define LG110_ALPHA_ONE 2u
#define LG110_ALPHA_LITERAL 3u
#define LG110_ALPHA_MODULATE 4u
#define LG110_ALPHA_BACKDROP 5u
#define LG110_ALPHA_SRGB 6u
#define LG110_ALPHA_WINDOW 7u
#define LG110_CROP_WORDS 28u
#define LG110_SRGB_WORDS 79u
#define LG110_CAPTURE_WORDS 20u
#define LG110_BACKDROP_WORDS (LG110_CAPTURE_WORDS + LG110_EXTENT_WORDS)
#define LG110_ALPHA_MOV_WORD 33u
#define LG110_EXTENT_WORD 11u
#define LG110_EXTENT_WORDS 17u
#define LG110_WINDOW_WORDS 24u
#define LG110_MODULATE_WORDS 10u

typedef struct _LG110_TEX_BOX
{
    uint32_t Left, Top, Right, Bottom;
} LG110_TEX_BOX;

#define LG110_FILTER_TAPS 33u
#define LG110_FILTER_BASE_WORDS 74u
#define LG110_FILTER_PAIR_WORDS 82u
#define LG110_MIRROR_X 1u
#define LG110_MIRROR_Y 2u
#define LG110_MIRROR_SAMPLE_WORDS 16u
#define LG110_MIRROR_BASE_WORDS (LG110_FILTER_BASE_WORDS + 8u + LG110_MIRROR_SAMPLE_WORDS)
#define LG110_MIRROR_PAIR_WORDS (LG110_FILTER_PAIR_WORDS + 2u * LG110_MIRROR_SAMPLE_WORDS)
#define LG110_FILTER_MAX_WORDS (LG110_MIRROR_BASE_WORDS + (LG110_FILTER_TAPS - 1) * LG110_MIRROR_PAIR_WORDS)

typedef struct _LG110_FILTER_KERNEL
{
    uint32_t Count, Center, Mirror;
    struct
    {
        uint32_t Step[2], Weight;
    } Pairs[LG110_FILTER_TAPS];
} LG110_FILTER_KERNEL;

#define LG110_WINDOW_OPAQUE 1u
#define LG110_WINDOW_STRAIGHT 2u
#define LG110_WINDOW_PREMULTIPLIED 3u
#define LG110_WINDOW_GLASS 4u
#define LG110_WINDOW_BORDER 5u
#define LG110_WINDOW_PROGRESSIVE 6u
#define LG110_WINDOW_SHADOW 7u
#define LG110_WINDOW_KAWASE 8u
#define LG110_WINDOW_BACKDROP 9u
#define LG110_WINDOW_VISUAL 10u
#define LG110_VISUAL_BRUSH 4u
#define LG110_VISUAL_BLUR 5u
#define LG110_WINDOW_DATA_OFFSET (LG110_TEXTURE_SAMPLER_OFFSET + 16u)

typedef struct _LG110_PROGRESSIVE
{
    uint32_t Top, Span, Offset, Height;
    uint32_t Bottom, Layer;
} LG110_PROGRESSIVE;

typedef struct _LG110_SHADOW
{
    uint32_t Client[2], Capture[2], Half[2], Radius;
} LG110_SHADOW;

typedef struct _LG110_KAWASE
{
    uint32_t Origin[2], Span[2], Scale, Saturation, Noise;
} LG110_KAWASE;

typedef struct _LG110_BACKDROP
{
    uint32_t Radius, Extra[4], Glass;
} LG110_BACKDROP;

typedef struct _LG110_CLIP_PLANE
{
    uint32_t Matrix[3][3], Center[2], Half[2], Radii[2][4];
} LG110_CLIP_PLANE;

typedef struct _LG110_VISUAL
{
    uint32_t Mode, Origin[2], Span[2], Radius, Host[4], Saturation, Count;
    LG110_CLIP_PLANE Clip[2];
} LG110_VISUAL;

typedef struct _LG110_WINDOW_STYLE
{
    uint32_t Mode, Keyed, Frame, Srgb;
    uint32_t Key[3], Brush[4], Tint[3], Opacity;
    uint32_t Size[2], Interior[4], Client[4], Inner[4];
    LG110_PROGRESSIVE Progressive;
    LG110_SHADOW Shadow;
    LG110_KAWASE Kawase;
    LG110_BACKDROP Backdrop;
    LG110_VISUAL Visual;
} LG110_WINDOW_STYLE;

typedef struct _LG110_WINDOW_DATA
{
    LG110_WINDOW_STYLE Style;
    uint32_t AlphaBits, Window[6], Crop[8], Coverage[8], Capture[4], Extent[4];
} LG110_WINDOW_DATA;

#define LG110_KAWASE_DATA_OFFSET (LG110_WINDOW_DATA_OFFSET + sizeof(LG110_WINDOW_DATA))

typedef struct _LG110_TEXTURE_RECT
{
    LG110_TILED_LAYOUT Target;
    uint32_t SourceWidth, SourceHeight, SourcePitchBytes;
    LG110_TEX_BOX Destination, Source;
    uint32_t Filter, Blend, AlphaSource, AlphaBits;
    uint32_t NormalizedSource;
    uint32_t Extent[4];
    uint32_t Window[6];
    uint32_t Capture[4];
    uint32_t Crop[8];
    LG110_FILTER_KERNEL Kernel;
    uint32_t Coverage[8];
    LG110_WINDOW_STYLE Style;
    uint32_t Bgrx8;
    /* Source is a tiled render surface sampled directly (SRD flag bit 31). */
    uint32_t SourceTiled;
} LG110_TEXTURE_RECT;

typedef struct _LG110_TEXTURE_DRAW
{
    uint32_t Ib[LG110_DRAW_WORDS];
    uint32_t Vertex[40];
    uint32_t Pixel[LG110_FILTER_MAX_WORDS];
    uint32_t Image[8];
    uint32_t Sampler[4];
} LG110_TEXTURE_DRAW;

#ifdef __cplusplus
extern "C" {
#endif

int Lg110CheckTextureRect(LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target, LG110_GPU_SPAN Source,
                          const LG110_TEXTURE_RECT *Rect);
int Lg110BuildTextureRect(LG110_TEXTURE_DRAW *Draw, LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                          LG110_GPU_SPAN Source, const LG110_TEXTURE_RECT *Rect);
int Lg110PackTextureRect(void *Output, size_t CapacityBytes, LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                         LG110_GPU_SPAN Source, const LG110_TEXTURE_RECT *Rect);

#ifdef __cplusplus
}
#endif
