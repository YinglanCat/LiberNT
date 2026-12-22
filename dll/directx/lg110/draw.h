/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Private LG110 BGRA8 rectangle draw and program bindings
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#pragma once

#include "lg110_packets.h"

#define LG110_DRAW_WORDS 144u
#define LG110_CODE_PAGE 16384u
#define LG110_DRAW_STORAGE (8u * LG110_CODE_PAGE)
#define LG110_DRAW_TARGET (256u * 256u * 4u)

typedef struct _LG110_TILED_LAYOUT
{
    uint32_t Width;
    uint32_t Height;
    uint32_t PitchBytes;
} LG110_TILED_LAYOUT;

#define LG110_BLEND_STRAIGHT 0x7cc22631u
#define LG110_BLEND_PREMULTIPLIED 0x7cc22611u
#define LG110_BLEND_INVERT (0x78000001u | (0x15u << 4) | (0x12u << 9) | (0x11u << 17) | (1u << 22))

typedef struct _LG110_SOLID_BLEND
{
    uint32_t Control;
    uint32_t Rgba[4];
} LG110_SOLID_BLEND;

typedef struct _LG110_DRAW
{
    uint32_t Ib[LG110_DRAW_WORDS];
    uint32_t Vertex[31];
    uint32_t Pixel[8];
} LG110_DRAW;

#define LG110_TRIANGLES 0x41010400u

int Lg110ApplyTriangle(LG110_DRAW *Draw, const uint32_t Positions[3]);
int Lg110ApplySolidBlend(LG110_DRAW *Draw, const LG110_SOLID_BLEND *Blend);
uint32_t Lg110TiledTargetBytes(LG110_TILED_LAYOUT Layout);
int Lg110BuildTiledRect(LG110_DRAW *Draw, LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                        LG110_TILED_LAYOUT Layout, unsigned Left, unsigned Top,
                        unsigned Right, unsigned Bottom, uint32_t Bgra);
int Lg110BuildRect(LG110_DRAW *Draw, LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                   unsigned Left, unsigned Top, unsigned Right, unsigned Bottom, uint32_t Bgra);
