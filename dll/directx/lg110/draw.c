/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Assemble RECTLIST vertex and pixel programs and the LG100 draw state
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "draw.h"
#include <string.h>

static uint32_t MoveScalar(unsigned Vdst, unsigned Ssrc)
{
    return 0xd8010000u | (Ssrc << 8) | Vdst;
}

static void VectorOp(uint32_t *Code, unsigned Op, unsigned Flags, unsigned Dst,
                     unsigned A, unsigned B, unsigned C)
{
    Code[0] = 0xe8000000u | (Op << 8) | Flags;
    Code[1] = (Dst << 24) | (C << 16) | (B << 8) | A;
}

static void Export(uint32_t *Code, unsigned Target, unsigned End, unsigned First)
{
    Code[0] = 0xf000000fu | (Target << 4) | (End << 11);
    Code[1] = 0x03020100u + First * 0x01010101u;
}

static void SolidVertex(uint32_t *Vs, int Triangle)
{
    unsigned i;
    Vs[0] = MoveScalar(1, 4);
    Vs[1] = MoveScalar(2, 5);
    if (Triangle)
    {
        Vs[2] = MoveScalar(4, 6);
        VectorOp(Vs + 3, 0x0ca0, 1, 0, 0, 0x81, 0);
        VectorOp(Vs + 5, 0x1000, 9, 3, 1, 2, 0);
        VectorOp(Vs + 7, 0x0ca0, 1, 0, 0, 0x82, 0);
        VectorOp(Vs + 9, 0x1000, 9, 4, 3, 4, 0);
        ++Vs;
    }
    else
    {
        for (i = 0; i < 2; ++i)
        {
            VectorOp(Vs + 2 + 4 * i, 0x0ca0, 1, 0, 0, 0x82 - i, 0);
            VectorOp(Vs + 4 + 4 * i, 0x1000, 9, 3 + i, 1, 2, 0);
        }
    }
    VectorOp(Vs + 10, 0x1c90, 1, 3, Triangle ? 4 : 3, 0x80, 0x90);
    VectorOp(Vs + 12, 0x1110, 8, 4, 0x90, 4, 0);
    for (i = 3; i <= 4; ++i)
        VectorOp(Vs + 14 + (i - 3) * 2, 0x1450, 1, i, i, 0, 0);
    Vs[18] = MoveScalar(5, 0xf2);
    Vs[19] = MoveScalar(6, Triangle ? 0xf2 : 6);
    Export(Vs + 20, 12, 1, 3);
    Vs[22] = 0xe000000cu;
    for (i = 0; i < 4; ++i)
        Vs[23 + i] = MoveScalar(4 + i, 7 + i);
    Export(Vs + 27, 32, 0, 4);
    Vs[29] = 0xe0000001u;
}

static void RectPrograms(LG110_DRAW *Draw)
{
    uint32_t *Ps = Draw->Pixel;
    unsigned i;
    SolidVertex(Draw->Vertex, 0);
    Ps[0] = 0xd400097cu;
    for (i = 0; i < 4; ++i)
        Ps[1 + i] = 0xde000200u | (i << 16) | (4 + i);
    Export(Ps + 5, 0, 3, 4);
    Ps[7] = 0xe0000001u;
}

static uint32_t Unorm8Bits(uint32_t Value)
{
    uint32_t Exponent = 127;
    if (!Value)
        return 0;
    while (Value < 255)
    {
        Value <<= 1;
        --Exponent;
    }
    return (Exponent << 23) | ((((Value - 255) << 23) + 127) / 255);
}

static void Bind(uint32_t *Words, uint64_t Va)
{
    Words[0] = (uint32_t)Va;
    Words[1] = (uint32_t)(Va >> 32);
}

static int Mapped(LG110_GPU_SPAN Span, unsigned Bytes)
{
    return Span.SizeBytes >= Bytes && !(Span.GpuVa % LG110_CODE_PAGE) &&
           Span.GpuVa >= (1u << 20) && Span.GpuVa <= (1ULL << 40) - (1u << 20) - Bytes;
}

uint32_t Lg110TiledTargetBytes(LG110_TILED_LAYOUT Layout)
{
    if (!Layout.Width || Layout.Width > 4096 || !Layout.Height || Layout.Height > 4096 ||
        Layout.PitchBytes < 4 * Layout.Width || Layout.PitchBytes % 256 || Layout.PitchBytes / 4 > 0x3fff)
        return 0;
    return Layout.PitchBytes * ((Layout.Height + 3u) & ~3u);
}

int Lg110BuildTiledRect(LG110_DRAW *Draw, LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                        LG110_TILED_LAYOUT Layout, unsigned Left, unsigned Top,
                        unsigned Right, unsigned Bottom, uint32_t Bgra)
{
    uint32_t *State;
    uint32_t TargetBytes = Lg110TiledTargetBytes(Layout);
    uint64_t Arena = Storage.GpuVa + 4 * LG110_CODE_PAGE;
    unsigned i;

    if (!Draw || !TargetBytes || Left >= Right || Top >= Bottom || Right > Layout.Width || Bottom > Layout.Height ||
        !Mapped(Storage, LG110_DRAW_STORAGE) || !Mapped(Target, TargetBytes) ||
        (Storage.GpuVa < Target.GpuVa + TargetBytes && Target.GpuVa < Storage.GpuVa + LG110_DRAW_STORAGE))
        return 0;

    memset(Draw, 0, sizeof(*Draw));
    RectPrograms(Draw);
    Draw->Ib[0] = Draw->Ib[132] = 0x00010088;
    Draw->Ib[1] = Draw->Ib[133] = 3;
    Draw->Ib[2] = 0x00810089;
    Draw->Ib[3] = 15;
    for (i = 134; i < LG110_DRAW_WORDS; ++i)
        Draw->Ib[i] = 0x80;
    State = &Draw->Ib[4];
    State[0] = 0x41010f00;
    State[2] = 3;
    State[4] = State[39] = 1;
    State[20] = 0x00c01001;
    State[27] = State[30] = State[82] = 0x3f800000;
    State[31] = 0x80000000;
    State[38] = (Layout.PitchBytes / 4) << 16;
    State[40] = 0x78000000;
    State[49] = (Layout.Height << 16) | Layout.Width;
    Bind(State + 50, Target.GpuVa);
    State[51] |= 0x00c60000;
    State[68] = 0x810;
    State[69] = 0x008c0401;
    Bind(State + 70, Storage.GpuVa + LG110_CODE_PAGE);
    State[73] = State[97] = 0x5a5a5000;
    Bind(State + 76, Arena);
    State[80] = Left | (Top << 16);
    State[81] = Right | (Bottom << 16);
    for (i = 0; i < 4; ++i)
    {
        unsigned Shift = i == 3 ? 24 : 16 - 8 * i;
        State[83 + i] = Unorm8Bits((Bgra >> Shift) & 255u);
    }
    State[87] = 0x7f800000;
    State[92] = 0x1810;
    State[93] = 0x00340202;
    Bind(State + 94, Storage.GpuVa + 2 * LG110_CODE_PAGE);
    State[96] = 0x10001;
    Bind(State + 100, Arena + 0x80);
    Bind(State + 106, Arena + 0x2000);
    State[120] = State[121] = 0xffc00000;
    State[122] = State[123] = 0x7f800000;
    State[124] = State[125] = State[127] = 0x3f800000;
    return 1;
}

int Lg110ApplyTriangle(LG110_DRAW *Draw, const uint32_t Positions[3])
{
    uint32_t *State, Min, Max;
    if (!Draw || !Positions || Draw->Ib[4] != 0x41010f00u)
        return 0;
    State = Draw->Ib + 4;
    for (unsigned i = 0; i < 3; ++i)
        if ((Positions[i] & 0xffffu) > (State[49] & 0xffffu) || (Positions[i] >> 16) > (State[49] >> 16))
            return 0;
    Min = State[80];
    Max = State[81];
    State[0] = LG110_TRIANGLES;
    State[20] |= 1u << 10;
    State[21] = (Min & 0xffffu) | (Max << 16);
    State[22] = (Min >> 16) | (Max & 0xffff0000u);
    State[69] = ((sizeof(Draw->Vertex) + 20u) << 16) | 0x0401u;
    memcpy(State + 80, Positions, 3 * sizeof(uint32_t));
    SolidVertex(Draw->Vertex, 1);
    return 1;
}

int Lg110ApplySolidBlend(LG110_DRAW *Draw, const LG110_SOLID_BLEND *Blend)
{
    unsigned i;
    if (!Draw || !Blend || (Blend->Control != LG110_BLEND_STRAIGHT &&
                            Blend->Control != LG110_BLEND_PREMULTIPLIED && Blend->Control != LG110_BLEND_INVERT))
        return 0;
    for (i = 0; i < 4; ++i)
        if (Blend->Rgba[i] > 0x3f800000u || (Blend->Rgba[i] && Blend->Rgba[i] < 0x00800000u))
            return 0;
    Draw->Ib[44] = Blend->Control;
    memcpy(Draw->Ib + 87, Blend->Rgba, sizeof(Blend->Rgba));
    return 1;
}

int Lg110BuildRect(LG110_DRAW *Draw, LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                   unsigned Left, unsigned Top, unsigned Right, unsigned Bottom, uint32_t Bgra)
{
    const LG110_TILED_LAYOUT Layout = {256, 256, 1024};
    return Lg110BuildTiledRect(Draw, Storage, Target, Layout, Left, Top, Right, Bottom, Bgra);
}
