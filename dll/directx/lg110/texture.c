/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Assemble textured rectangle programs and rebuild their private GFX storage
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "texture.h"
#include <string.h>

static uint32_t Coordinate(uint32_t Edge, uint32_t Extent)
{
    uint32_t Exponent = 127, Fraction = 0;
    unsigned Bit;
    if (!Edge)
        return 0;
    while (Edge < Extent)
    {
        --Exponent;
        Edge <<= 1;
    }
    Edge -= Extent;
    for (Bit = 0; Bit < 23; ++Bit)
    {
        Fraction <<= 1;
        Edge <<= 1;
        if (Edge >= Extent)
        {
            ++Fraction;
            Edge -= Extent;
        }
    }
    return (Exponent << 23) + Fraction + (2 * Edge > Extent || (2 * Edge == Extent && (Fraction & 1)));
}

static void VertexProgram(uint32_t *Code, const LG110_DRAW *Base)
{
    unsigned Axis, i;
    /* Share the position export through its wait: RECTLIST vertex 2 selects right, 1 selects bottom. */
    memcpy(Code, Base->Vertex, 23 * sizeof(*Code));
    for (i = 0; i < 4; ++i)
        Code[23 + i] = 0xd8010000u | ((7 + i) << 8) | (1 + i);
    for (Axis = 0; Axis < 2; ++Axis)
    {
        uint32_t *Op = Code + 27 + Axis * 4;
        unsigned Low = Axis + 1, High = Axis + 3;
        Op[0] = 0xe80ca001u;
        Op[1] = (0x82u - Axis) << 8;
        Op[2] = 0xe8100009u;
        Op[3] = (Low << 24) | (High << 8) | Low;
    }
    Code[35] = 0xd8018003u;
    Code[36] = 0xd801f204u;
    Code[37] = 0xf000000fu | (32u << 4);
    Code[38] = 0x04030201u;
    Code[39] = 0xe0000001u;
}

static uint32_t Scalar(unsigned Op, unsigned Dst, unsigned Src)
{
    return 0xd4000000u | (Op << 16) | (Src << 8) | Dst;
}

static void TransformPair(uint32_t *Ops, const uint32_t *Params, uint32_t Op)
{
    Ops[0] = 0xd801ff00u;
    Ops[1] = Params[0];
    Ops[2] = 0xd801ff01u;
    Ops[3] = Params[1];
    Ops[4] = Ops[6] = Op;
    Ops[5] = 0x02000002u;
    Ops[7] = 0x03000103u;
}

static unsigned TextureTransform(uint32_t *Ops, const LG110_TEXTURE_RECT *Rect)
{
    const uint32_t Mul = 0xe8105009u, Add = 0xe8101009u;
    unsigned Prefix = 0;
    if (Rect->Window[0])
    {
        TransformPair(Ops, Rect->Window, Mul);
        TransformPair(Ops + 8, Rect->Window + 2, Add);
        TransformPair(Ops + 16, Rect->Window + 4, Mul);
        Ops += LG110_WINDOW_WORDS;
        Prefix = LG110_WINDOW_WORDS;
    }
    if (Rect->Crop[0])
    {
        TransformPair(Ops, Rect->Crop, Mul);
        TransformPair(Ops + 8, Rect->Crop + 2, Add);
        for (unsigned i = 0; i < 4; ++i)
        {
            Ops[16 + 2 * i] = 0xd801ff00u + (i < 2 ? i : i + 2);
            Ops[17 + 2 * i] = Rect->Crop[4 + i];
        }
        Ops[24] = Ops[26] = 0xe81d6049u;
        Ops[25] = 0x02040002u;
        Ops[27] = 0x03050103u;
        return Prefix + LG110_CROP_WORDS;
    }
    if (!Rect->Extent[0] && Rect->Style.Mode != LG110_WINDOW_BACKDROP)
        return Prefix;
    if (Rect->AlphaSource == LG110_ALPHA_BACKDROP || Rect->Style.Mode == LG110_WINDOW_BACKDROP ||
        Rect->Style.Visual.Mode == LG110_VISUAL_BLUR)
    {
        const uint32_t *Capture = Rect->Style.Visual.Mode == LG110_VISUAL_BLUR ? Rect->Style.Client : Rect->Capture;
        TransformPair(Ops, Capture, 0xe8102009u);
        TransformPair(Ops + 8, Capture + 2, Mul);
        Ops[16] = Ops[18] = 0xe810b849u;
        Ops[17] = 0x02020202u;
        Ops[19] = 0x03030303u;
        Prefix = LG110_CAPTURE_WORDS;
    }
    TransformPair(Ops + Prefix, Rect->Extent, Mul);
    Ops += Prefix;
    Ops[8] = 0xd801ff00u;
    Ops[9] = Rect->Extent[2];
    Ops[10] = 0xd801ff01u;
    Ops[11] = Rect->Extent[3];
    Ops[12] = 0xd8018004u;
    Ops[13] = Ops[15] = 0xe81d6049u;
    Ops[14] = 0x02040002u;
    Ops[16] = 0x03040103u;
    return Prefix + LG110_EXTENT_WORDS;
}

static void EncodeSrgb(uint32_t *Ops)
{
    static const uint32_t Constants[] = {0x3ed55555, 0x3f870a3d, 0x3d6147ae, 0x414eb852, 0x3b4d2e1c};
    for (unsigned i = 0; i < 5; ++i)
    {
        *Ops++ = 0xd801ff04u + i;
        *Ops++ = Constants[i];
    }
    *Ops++ = 0xd801800bu;
    *Ops++ = 0xd801ff0cu;
    *Ops++ = 0x00800000u;
    for (unsigned i = 0; i < 3; ++i)
    {
        *Ops++ = 0xe810b049u;
        *Ops++ = 0x090c0c00u | i;
        *Ops++ = 0xe8161001u;
        *Ops++ = 0x09000009u;
        *Ops++ = 0xe8105009u;
        *Ops++ = 0x09000409u;
        *Ops++ = 0xe8160001u;
        *Ops++ = 0x09000009u;
        *Ops++ = 0xe8105009u;
        *Ops++ = 0x09000509u;
        *Ops++ = 0xe8102009u;
        *Ops++ = 0x09000609u;
        *Ops++ = 0xe8105009u;
        *Ops++ = 0x0a000700u | i;
        *Ops++ = 0xe8043009u;
        *Ops++ = 0x00000800u | i;
        *Ops++ = 0xe8102009u;
        *Ops++ = 0x0a00090au;
        *Ops++ = 0xe8100009u;
        *Ops++ = 0x0a000a0bu;
        *Ops++ = 0xe8101009u;
        *Ops++ = (i << 24) | 0x00000a09u;
    }
}

static uint32_t *SampleQuads(uint32_t *Code, unsigned Dst)
{
    const unsigned Exec = 0x7e;
    for (unsigned Quad = 0; Quad < 4; ++Quad)
    {
        *Code++ = Scalar(0, Exec, 0xff);
        *Code++ = 0x000f000fu << (12 - 4 * Quad);
        *Code++ = 0xf4000000u | (0x20u << 18) | (15u << 8);
        *Code++ = ((8u / 4) << 18) | (Dst << 8) | 2u;
    }
    *Code++ = Scalar(0, Exec, 16);
    *Code++ = 0xe000000cu;
    return Code;
}

static uint32_t *VectorOp(uint32_t *Code, uint32_t Op, unsigned Dst, unsigned X, unsigned Y, unsigned Z)
{
    *Code++ = Op;
    *Code++ = (Dst << 24) | (Z << 16) | (Y << 8) | X;
    return Code;
}

static uint32_t *FilterSample(uint32_t *Code, unsigned Dst, unsigned Coord, unsigned Mirror)
{
    for (unsigned i = 0; i < 2; ++i)
    {
        unsigned Input = Coord + i;
        if (Mirror == LG110_MIRROR_X + i)
        {
            /* Mirror a period of two extents with min(frac(t), 1 - frac(t)) before clamping to texel centers. */
            Code = VectorOp(Code, 0xe8102009u, 0, Input, 21, 0);
            Code = VectorOp(Code, 0xe8105009u, 0, 0, 22, 0);
            Code = VectorOp(Code, 0xe815b001u, 0, 0, 0, 0);
            *Code++ = 0xd801f201u;
            Code = VectorOp(Code, 0xe8102009u, 2 + i, 1, 0, 0);
            *Code++ = 0xd8018001u;
            Code = VectorOp(Code, 0xe81d6049u, 0, 0, 1, 2 + i);
            Code = VectorOp(Code, 0xe8105009u, 0, 0, 23, 0);
            Code = VectorOp(Code, 0xe8101009u, 0, 0, 21, 0);
            Input = 0;
        }
        Code = VectorOp(Code, 0xe81d6049u, 2 + i, Input, 14 + i, 16 + i);
    }
    return SampleQuads(Code, Dst);
}

static uint32_t *WindowLiteral(uint32_t *Code, unsigned Dst, uint32_t Value)
{
    *Code++ = 0xd801ff00u | Dst;
    *Code++ = Value;
    return Code;
}

static uint32_t *KawaseFinish(uint32_t *Op, const LG110_KAWASE *K)
{
    const uint32_t Add = 0xe8101009u, Sub = 0xe8102009u, Mul = 0xe8105009u;
    const uint32_t Shift = 0xe8110009u, Product = 0xe8285009u, Clamp = 0xe810b849u;
    static const uint32_t Luma[] = {0x3e59b3d0u, 0x3f371759u, 0x3d93dd98u};
    static const uint32_t Shifts[] = {7, 15, 13}, Factors[] = {0x9e3779b1u, 0x85ebca77u};
    Op = WindowLiteral(Op, 2, K->Scale);
    Op = VectorOp(Op, 0xe8162001u, 2, 2, 0, 0);
    Op = WindowLiteral(Op, 3, 255);
    for (unsigned i = 0; i < 2; ++i)
    {
        Op = WindowLiteral(Op, 4, K->Span[i]);
        Op = VectorOp(Op, Mul, i, 21 + i, 4, 0);
        Op = WindowLiteral(Op, 4, K->Origin[i]);
        Op = VectorOp(Op, Add, i, i, 4, 0);
        Op = VectorOp(Op, Mul, i, i, 2, 0);
        Op = VectorOp(Op, 0xe815b001u, 4, i, 0, 0);
        Op = VectorOp(Op, Sub, i, i, 4, 0);
        Op = VectorOp(Op, 0xe8147001u, i, i, 0, 0);
        Op = VectorOp(Op, 0xe8113009u, i, i, 3, 0);
    }
    Op = WindowLiteral(Op, 2, 8);
    Op = VectorOp(Op, 0xe8112009u, 1, 2, 1, 0);
    Op = VectorOp(Op, 0xe8114009u, 0, 0, 1, 0);
    for (unsigned i = 0; i < 3; ++i)
    {
        Op = WindowLiteral(Op, 2, Shifts[i]);
        Op = VectorOp(Op, Shift, 1, 2, 0, 0);
        Op = VectorOp(Op, 0xe8115009u, 0, 0, 1, 0);
        if (i < 2)
        {
            Op = WindowLiteral(Op, 2, Factors[i]);
            Op = VectorOp(Op, Product, 0, 0, 2, 0);
        }
    }
    /* For all uint32_t h, floor(h / 5) = (h * 0xcccccccdULL) >> 34. */
    Op = WindowLiteral(Op, 2, 0xcccccccdu);
    Op = VectorOp(Op, 0xe8286009u, 1, 0, 2, 0);
    Op = WindowLiteral(Op, 2, 2);
    Op = VectorOp(Op, Shift, 1, 2, 1, 0);
    Op = WindowLiteral(Op, 2, K->Noise);
    Op = VectorOp(Op, Product, 1, 1, 2, 0);
    Op = VectorOp(Op, 0xe811a009u, 0, 0, 1, 0);
    Op = VectorOp(Op, 0xe8146001u, 0, 0, 0, 0);
    Op = WindowLiteral(Op, 1, 0x3b808081u);
    Op = VectorOp(Op, Mul, 0, 0, 1, 0);
    for (unsigned i = 0; i < 3; ++i)
    {
        Op = WindowLiteral(Op, 2, Luma[i]);
        Op = VectorOp(Op, Mul, i ? 2 : 1, 8 + i, 2, 0);
        if (i)
            Op = VectorOp(Op, Add, 1, 1, 2, 0);
    }
    Op = WindowLiteral(Op, 2, K->Saturation);
    for (unsigned i = 8; i < 11; ++i)
    {
        Op = VectorOp(Op, Sub, i, i, 1, 0);
        Op = VectorOp(Op, Mul, i, i, 2, 0);
        Op = VectorOp(Op, Add, i, i, 1, 0);
        Op = VectorOp(Op, Clamp, i, i, i, i);
        Op = VectorOp(Op, Add, i, i, 0, 0);
        Op = VectorOp(Op, Clamp, i, i, i, i);
    }
    return Op;
}

static unsigned KawaseProgram(uint32_t *Code, uint32_t *Op, const LG110_TEXTURE_RECT *Rect)
{
    const LG110_FILTER_KERNEL *Kernel = &Rect->Kernel;
    const uint32_t Add = 0xe8101009u, Mul = 0xe8105009u;
    for (unsigned i = 8; i < 11; ++i)
        *Op++ = 0xd8018000u | i;
    for (unsigned Tap = 0; Tap < Kernel->Count; ++Tap)
    {
        for (unsigned i = 0; i < 2; ++i)
        {
            Op = WindowLiteral(Op, 18 + i, Kernel->Pairs[Tap].Step[i]);
            Op = VectorOp(Op, Add, 2 + i, 12 + i, 18 + i, 0);
        }
        Op = FilterSample(Op, 0, 2, 0);
        Op = WindowLiteral(Op, 20, Kernel->Pairs[Tap].Weight);
        for (unsigned i = 0; i < 3; ++i)
        {
            Op = VectorOp(Op, Mul, i, i, 20, 0);
            Op = VectorOp(Op, Add, 8 + i, 8 + i, i, 0);
        }
    }
    *Op++ = 0xa6047efeu;
    if (Rect->Style.Kawase.Noise)
        Op = KawaseFinish(Op, &Rect->Style.Kawase);
    *Op++ = 0xd801f20bu;
    *Op++ = 0xf000180fu;
    *Op++ = 0x0b0a0908u;
    *Op++ = 0xe0000001u;
    return (unsigned)(Op - Code);
}

static unsigned FilterProgram(uint32_t *Code, const LG110_TEXTURE_RECT *Rect)
{
    const LG110_FILTER_KERNEL *Kernel = &Rect->Kernel;
    const unsigned Exec = 0x7e;
    uint32_t *Op = Code + LG110_EXTENT_WORD;
    if (Rect->Style.Kawase.Noise)
    {
        *Op++ = 0xd9010215u;
        *Op++ = 0xd9010316u;
    }
    TransformPair(Op, Rect->Crop, 0xe8105009u);
    TransformPair(Op + 8, Rect->Crop + 2, 0xe8101009u);
    Op[13] = 0x0c000002u;
    Op[15] = 0x0d000103u;
    Op += 16;
    for (unsigned i = 0; i < 4; ++i)
    {
        *Op++ = 0xd801ff0eu + i;
        *Op++ = Rect->Crop[4 + i];
    }
    *Op++ = 0xe000000cu;
    *Op++ = Scalar(0, 16, 0x80);
    *Op++ = Scalar(0, 16, Exec);
    if (Rect->Style.Mode == LG110_WINDOW_KAWASE)
        return KawaseProgram(Code, Op, Rect);
    if (Kernel->Mirror)
    {
        unsigned Axis = Kernel->Mirror - LG110_MIRROR_X;
        *Op++ = 0xd801ff15u;
        *Op++ = Rect->Crop[2 + Axis];
        *Op++ = 0xd801ff17u;
        *Op++ = Rect->Crop[Axis];
        Op = VectorOp(Op, 0xe8101009u, 23, 23, 23, 0);
        Op = VectorOp(Op, 0xe8162001u, 22, 23, 0, 0);
    }
    Op = FilterSample(Op, 0, 12, Kernel->Mirror);
    *Op++ = 0xd801ff14u;
    *Op++ = Kernel->Center;
    for (unsigned i = 0; i < 4; ++i)
    {
        *Op++ = 0xe8105009u;
        *Op++ = ((8 + i) << 24) | (20u << 8) | i;
    }
    for (unsigned Pair = 0; Pair + 1 < Kernel->Count; ++Pair)
    {
        for (unsigned i = 0; i < 2; ++i)
        {
            *Op++ = 0xd801ff12u + i;
            *Op++ = Kernel->Pairs[Pair].Step[i];
        }
        *Op++ = 0xd801ff14u;
        *Op++ = Kernel->Pairs[Pair].Weight;
        for (unsigned Side = 0; Side < 2; ++Side)
        {
            for (unsigned i = 0; i < 2; ++i)
            {
                *Op++ = Side ? 0xe8102009u : 0xe8101009u;
                *Op++ = ((2 + i) << 24) | ((18 + i) << 8) | (12 + i);
            }
            Op = FilterSample(Op, Side ? 0 : 4, 2, Kernel->Mirror);
        }
        for (unsigned i = 0; i < 4; ++i)
        {
            *Op++ = 0xe8101009u;
            *Op++ = (i << 24) | (i << 8) | (4 + i);
            *Op++ = 0xe8105009u;
            *Op++ = (i << 24) | (20u << 8) | i;
            *Op++ = 0xe8101009u;
            *Op++ = ((8 + i) << 24) | (i << 8) | (8 + i);
        }
    }
    *Op++ = 0xa6000080u | (4u << 16) | (Exec << 8) | Exec;
    *Op++ = 0xf000180fu;
    *Op++ = 0x0b0a0908u;
    *Op++ = 0xe0000001u;
    return (unsigned)(Op - Code);
}

static uint32_t *WindowSelect(uint32_t *Code, unsigned Dst, unsigned X, unsigned Y, unsigned Yes, unsigned No)
{
    Code = VectorOp(Code, 0xe8041009u, 0, X, Y, 0);
    return VectorOp(Code, 0xe8100009u, Dst, No, Yes, 0);
}

static uint32_t *WindowKey(uint32_t *Code, const LG110_WINDOW_STYLE *Style)
{
    *Code++ = 0xd8018004u;
    for (unsigned i = 0; i < 3; ++i)
    {
        Code = WindowLiteral(Code, 5, Style->Key[i]);
        Code = VectorOp(Code, 0xe8102009u, 6, i, 5, 0);
        Code = VectorOp(Code, 0xe8102009u, 7, 5, i, 0);
        Code = VectorOp(Code, 0xe810b049u, 4, 4, 6, 6);
        Code = VectorOp(Code, 0xe810b049u, 4, 4, 7, 7);
    }
    Code = WindowLiteral(Code, 5, 0x3b008081u);
    Code = VectorOp(Code, 0xe8043009u, 0, 5, 4, 0);
    *Code++ = 0xa6007efeu;
    return Code;
}

static uint32_t *WindowFrameMask(uint32_t *Code, const LG110_WINDOW_STYLE *Style)
{
    *Code++ = 0xd8018004u;
    *Code++ = 0xd801f205u;
    for (unsigned i = 0; i < 2; ++i)
    {
        Code = WindowLiteral(Code, 6, Style->Size[i]);
        Code = VectorOp(Code, 0xe8105009u, 8 + i, 16 + i, 6, 0);
    }
    for (unsigned k = 0; k < 2; ++k)
    {
        const uint32_t *Box = k ? Style->Client : Style->Interior;
        unsigned In = 10 + k;
        *Code++ = 0xd801f200u | In;
        for (unsigned i = 0; i < 2; ++i)
        {
            Code = WindowLiteral(Code, 6, Box[i]);
            Code = WindowSelect(Code, In, 8 + i, 6, 4, In);
            Code = WindowLiteral(Code, 6, Box[i + 2]);
            Code = WindowSelect(Code, In, 8 + i, 6, In, 4);
        }
    }
    *Code++ = 0xd801f006u;
    Code = WindowLiteral(Code, 7, Style->Client[1]);
    Code = WindowSelect(Code, 11, 6, 7, 11, 5);
    return WindowSelect(Code, 23, 4, 10, 4, 11);
}

static uint32_t *WindowFrameColor(uint32_t *Code, const LG110_WINDOW_STYLE *Style)
{
    const uint32_t Max = 0xe810b049u, Mul = 0xe8105009u;
    *Code++ = 0xd8018004u;
    *Code++ = 0xd801f205u;
    Code = WindowLiteral(Code, 6, 0x3b008081u);
    Code = VectorOp(Code, Max, 7, 0, 1, 1);
    Code = VectorOp(Code, Max, 7, 7, 2, 2);
    Code = WindowSelect(Code, 7, 7, 6, 22, 5);
    Code = WindowSelect(Code, 7, 22, 6, 7, 22);
    Code = VectorOp(Code, 0xe8102009u, 8, 5, 7, 0);
    if (Style->Mode == LG110_WINDOW_STRAIGHT)
        Code = VectorOp(Code, Mul, 9, 22, 3, 0);
    else
        *Code++ = 0xd9010309u;
    for (unsigned i = 0; i < 4; ++i)
    {
        Code = WindowLiteral(Code, 10, Style->Brush[i]);
        Code = VectorOp(Code, Mul, 10, 10, 8, 0);
        Code = VectorOp(Code, 0xe8101009u, 10, i == 3 ? 7 : i, 10, 0);
        Code = VectorOp(Code, Mul, 10, 10, 3, 0);
        if (i < 3)
            Code = VectorOp(Code, Mul, i, i, 9, 0);
        Code = WindowSelect(Code, i, 4, 23, 10, i == 3 ? 9 : i);
    }
    return Code;
}

static uint32_t *WindowGlass(uint32_t *Code, const LG110_WINDOW_STYLE *Style)
{
    const uint32_t Sub = 0xe8102009u, Mul = 0xe8105009u, Max = 0xe810b049u;
    *Code++ = 0xd801f204u;
    *Code++ = 0xd801f205u;
    Code = WindowLiteral(Code, 6, 0x3b008081u);
    Code = WindowLiteral(Code, 7, 0x3b808081u);
    Code = WindowLiteral(Code, 8, 0x3cf0f0f1u);
    for (unsigned i = 0; i < 3; ++i)
    {
        Code = WindowLiteral(Code, 9 + i, Style->Brush[i]);
        Code = VectorOp(Code, Sub, 12, i, 9 + i, 0);
        Code = VectorOp(Code, Sub, 13, 9 + i, i, 0);
        Code = VectorOp(Code, Max, 12, 12, 13, 13);
        Code = VectorOp(Code, Sub, 13, 4, 9 + i, 0);
        Code = WindowSelect(Code, 13, i, 9 + i, 9 + i, 13);
        Code = VectorOp(Code, Max, 14, 13, 7, 7);
        Code = VectorOp(Code, 0xe8162001u, 14, 14, 0, 0);
        Code = VectorOp(Code, Sub, 15, 13, 12, 0);
        Code = VectorOp(Code, Mul, 15, 15, 14, 0);
        Code = VectorOp(Code, 0xe810b849u, 15, 15, 15, 15);
        Code = WindowSelect(Code, 15, 6, 12, 15, 4);
        Code = WindowSelect(Code, 15, 8, 13, 15, 4);
        Code = WindowSelect(Code, 5, 15, 5, 15, 5);
    }
    Code = WindowLiteral(Code, 7, Style->Opacity);
    Code = VectorOp(Code, Sub, 8, 4, 7, 0);
    if (Style->Opacity < 0x3f800000u)
    {
        Code = VectorOp(Code, 0xe8162001u, 12, 8, 0, 0);
        Code = VectorOp(Code, Sub, 13, 4, 22, 0);
        Code = VectorOp(Code, Mul, 12, 13, 12, 0);
        Code = VectorOp(Code, 0xe8101009u, 13, 7, 6, 0);
        Code = WindowSelect(Code, 12, 13, 22, 12, 4);
        Code = WindowSelect(Code, 5, 22, 6, 5, 12);
    }
    Code = VectorOp(Code, Mul, 8, 8, 5, 0);
    for (unsigned i = 0; i < 3; ++i)
    {
        Code = WindowLiteral(Code, 12, Style->Tint[i]);
        Code = VectorOp(Code, Sub, 12, 12, 9 + i, 0);
        Code = VectorOp(Code, Mul, 12, 12, 7, 0);
        Code = VectorOp(Code, Mul, 12, 12, 5, 0);
        Code = VectorOp(Code, Mul, 13, 9 + i, 8, 0);
        Code = VectorOp(Code, Sub, i, i, 13, 0);
        Code = VectorOp(Code, 0xe8101009u, i, i, 12, 0);
    }
    return VectorOp(Code, Sub, 22, 4, 8, 0);
}

static uint32_t *RoundedCoverage(uint32_t *Code, const uint32_t *Transform, const uint32_t *Shape)
{
    const uint32_t Add = 0xe8101009u, Sub = 0xe8102009u, Mul = 0xe8105009u;
    const uint32_t Max = 0xe810b049u, Rcp = 0xe8162001u, Sqrt = 0xe8167001u;
    const uint32_t Less = 0xe8041009u, Select = 0xe8100009u;
    if (Shape && (Shape[2] <= 0x38d1b717u || Shape[3] <= 0x38d1b717u))
    {
        *Code++ = 0xd8018004u;
        *Code++ = 0xd801f005u;
        for (unsigned i = 0; i < 2; ++i)
        {
            Code = WindowLiteral(Code, 8, Transform[i + 2]);
            Code = VectorOp(Code, Add, 16 + i, 16 + i, 8, 0);
            Code = VectorOp(Code, Sub, 8, 4, 16 + i, 0);
            Code = VectorOp(Code, Max, 16 + i, 16 + i, 8, 8);
            Code = WindowLiteral(Code, 8, Shape[i]);
            Code = VectorOp(Code, Sub, 16 + i, 16 + i, 8, 0);
        }
        Code = VectorOp(Code, Max, 9, 16, 17, 17);
        Code = VectorOp(Code, Sub, 9, 5, 9, 0);
        return VectorOp(Code, 0xe810b849u, 9, 9, 9, 9);
    }
    for (unsigned i = 0; Shape && i < 8; ++i)
    {
        *Code++ = 0xd801ff08u + i;
        *Code++ = i < 4 ? Transform[i] : Shape[i - 4];
    }
    *Code++ = 0xd8018004u;
    *Code++ = 0xd801f205u;
    *Code++ = 0xd801ff07u;
    *Code++ = 0x38d1b717u;
    for (unsigned i = 0; i < 2; ++i)
    {
        unsigned P = 16 + i, Q = 18 + i, U = 20 + i, Radius = 14 + i;
        if (Transform)
        {
            Code = VectorOp(Code, Mul, P, P, 8 + i, 0);
            Code = VectorOp(Code, Add, P, P, 10 + i, 0);
        }
        Code = VectorOp(Code, Sub, Q, 4, P, 0);
        Code = VectorOp(Code, Max, P, P, Q, Q);
        Code = VectorOp(Code, Sub, Q, 12 + i, Radius, 0);
        Code = VectorOp(Code, Sub, Q, P, Q, 0);
        Code = VectorOp(Code, Sub, P, P, 12 + i, 0);
        if (!Shape)
        {
            Code = WindowSelect(Code, Q, 7, Radius, Q, 4);
            Code = VectorOp(Code, Max, Radius, Radius, 7, 7);
        }
        Code = VectorOp(Code, Rcp, Radius, Radius, 0, 0);
        Code = VectorOp(Code, Max, U, Q, 4, 4);
        Code = VectorOp(Code, Mul, U, U, Radius, 0);
    }
    Code = VectorOp(Code, Max, 8, 16, 17, 17);
    for (unsigned k = 0; k < 2; ++k)
    {
        if (k)
        {
            Code = VectorOp(Code, Mul, 20, 20, 14, 0);
            Code = VectorOp(Code, Mul, 21, 21, 15, 0);
        }
        Code = VectorOp(Code, Mul, 10, 20, 20, 0);
        Code = VectorOp(Code, Mul, 11, 21, 21, 0);
        Code = VectorOp(Code, Add, 10, 10, 11, 0);
        Code = VectorOp(Code, Sqrt, 12 + k, 10, 0, 0);
    }
    Code = VectorOp(Code, Max, 13, 13, 7, 7);
    Code = VectorOp(Code, Rcp, 13, 13, 0, 0);
    Code = VectorOp(Code, Sub, 9, 12, 5, 0);
    Code = VectorOp(Code, Mul, 9, 12, 9, 0);
    Code = VectorOp(Code, Mul, 9, 9, 13, 0);
    Code = VectorOp(Code, Sub, 9, 9, 8, 0);
    for (unsigned i = 0; i < 2; ++i)
    {
        Code = VectorOp(Code, Less, 0, 4, 18 + i, 0);
        Code = VectorOp(Code, Select, 9, 4, 9, 0);
    }
    Code = VectorOp(Code, Add, 9, 8, 9, 0);
    *Code++ = 0xd801f005u;
    Code = VectorOp(Code, Sub, 9, 5, 9, 0);
    Code = VectorOp(Code, 0xe810b849u, 9, 9, 9, 9);
    return Code;
}

static unsigned BorderProgram(uint32_t *Code, const LG110_TEXTURE_RECT *Rect)
{
    const uint32_t Mul = 0xe8105009u;
    uint32_t *Op = Code;
    uint32_t Center[] = {Rect->Coverage[0], Rect->Coverage[1],
                         Rect->Coverage[4] ^ 0x80000000u, Rect->Coverage[5] ^ 0x80000000u};
    *Op++ = Scalar(1, 4, 0x7e);
    *Op++ = Scalar(7, 0x7e, 0x7e);
    *Op++ = Scalar(0, 0x7c, 9);
    for (unsigned Phase = 0; Phase < 2; ++Phase)
        for (unsigned Channel = 0; Channel < 2; ++Channel)
            *Op++ = 0xdc000000u | (Phase << 24) | (Channel << 16) | (Phase << 8) | (2 + Channel);
    *Op++ = 0xa6047efeu;
    TransformPair(Op, Rect->Coverage + 2, 0xe8101009u);
    Op += 8;
    for (unsigned i = 0; i < 2; ++i)
    {
        if (i && !Rect->Style.Inner[0])
            break;
        *Op++ = 0xd9010210u;
        *Op++ = 0xd9010311u;
        Op = RoundedCoverage(Op, Center, i ? Rect->Style.Inner : Rect->Coverage + 4);
        if (!i && Rect->Style.Inner[0])
            *Op++ = 0xd9010916u;
        if (i)
        {
            Op = VectorOp(Op, 0xe8102009u, 9, 22, 9, 0);
            Op = VectorOp(Op, 0xe810b849u, 9, 9, 9, 9);
        }
    }
    Op = VectorOp(Op, 0xe8041009u, 0, 4, 9, 0);
    *Op++ = 0xa6007efeu;
    Op = WindowLiteral(Op, 3, Rect->Style.Brush[3]);
    Op = WindowLiteral(Op, 6, Rect->AlphaBits);
    Op = VectorOp(Op, Mul, 3, 3, 6, 0);
    Op = VectorOp(Op, Mul, 3, 3, 9, 0);
    for (unsigned i = 0; i < 3; ++i)
    {
        Op = WindowLiteral(Op, i, Rect->Style.Brush[i]);
        Op = VectorOp(Op, Mul, i, i, 3, 0);
    }
    *Op++ = 0xf000180fu;
    *Op++ = 0x03020100u;
    *Op++ = 0xe0000001u;
    return (unsigned)(Op - Code);
}

static uint32_t *WindowProgram(uint32_t *Code, const LG110_TEXTURE_RECT *Rect)
{
    const uint32_t Less = 0xe8041009u, Mul = 0xe8105009u;
    const LG110_WINDOW_STYLE *Style = &Rect->Style;
    if (Style->Srgb)
    {
        EncodeSrgb(Code);
        Code += LG110_SRGB_WORDS;
    }
    if (Style->Keyed)
        Code = WindowKey(Code, Style);
    if (Style->Frame)
        Code = WindowFrameMask(Code, Style);
    if (Style->Mode)
        *Code++ = 0xd9010316u;
    *Code++ = 0xd801ff06u;
    *Code++ = Rect->AlphaBits;
    if (!Rect->Coverage[0])
    {
        *Code++ = 0xd9010603u;
    }
    else
    {
        Code = RoundedCoverage(Code, Rect->Coverage, Rect->Coverage + 4);
        Code = VectorOp(Code, Less, 0, 4, 9, 0);
        *Code++ = 0xa6007efeu;
        Code = VectorOp(Code, Mul, 3, 6, 9, 0);
    }
    if (Style->Frame)
        return WindowFrameColor(Code, Style);
    if (Style->Mode == LG110_WINDOW_GLASS)
        Code = WindowGlass(Code, Style);
    if (Style->Mode == LG110_WINDOW_STRAIGHT)
        Code = VectorOp(Code, Mul, 3, 22, 3, 0);
    for (unsigned i = 0; i < 3; ++i)
        Code = VectorOp(Code, Mul, i, i, 3, 0);
    if (Style->Mode == LG110_WINDOW_PREMULTIPLIED || Style->Mode == LG110_WINDOW_GLASS)
        Code = VectorOp(Code, Mul, 3, 22, 3, 0);
    return Code;
}

static uint32_t *ProgressiveProgram(uint32_t *Code, const LG110_PROGRESSIVE *P)
{
    const uint32_t Add = 0xe8101009u, Sub = 0xe8102009u, Mul = 0xe8105009u;
    const uint32_t Saturate = 0xe810b849u;
    static const uint32_t Layers[] = {0, 0x3f800000u, 0x40000000u, 0x40400000u, 0x40800000u};
    Code = WindowLiteral(Code, 4, P->Span);
    Code = VectorOp(Code, Mul, 4, 16, 4, 0);
    Code = WindowLiteral(Code, 5, P->Top);
    Code = VectorOp(Code, Add, 4, 4, 5, 0);
    Code = VectorOp(Code, 0xe815b001u, 5, 4, 0, 0);
    Code = VectorOp(Code, Sub, 4, 4, 5, 0);
    *Code++ = 0xd801f005u;
    Code = VectorOp(Code, Add, 4, 4, 5, 0);
    Code = WindowLiteral(Code, 5, P->Offset);
    Code = VectorOp(Code, Add, 4, 4, 5, 0);
    Code = WindowLiteral(Code, 5, P->Height);
    if (!P->Bottom)
        Code = VectorOp(Code, Sub, 4, 5, 4, 0);
    Code = VectorOp(Code, 0xe8162001u, 5, 5, 0, 0);
    Code = VectorOp(Code, Mul, 4, 4, 5, 0);
    Code = WindowLiteral(Code, 5, 0x3e4ccccdu);
    Code = WindowLiteral(Code, 6, 0x40a00000u);
    Code = WindowLiteral(Code, 7, Layers[P->Layer]);
    Code = VectorOp(Code, Mul, 7, 7, 5, 0);
    Code = VectorOp(Code, Sub, 3, 4, 7, 0);
    Code = VectorOp(Code, Mul, 3, 3, 6, 0);
    Code = VectorOp(Code, Saturate, 3, 3, 3, 3);
    if (P->Layer < 3)
    {
        Code = WindowLiteral(Code, 7, Layers[P->Layer + 2]);
        Code = VectorOp(Code, Mul, 7, 7, 5, 0);
        Code = VectorOp(Code, Sub, 4, 4, 7, 0);
        Code = VectorOp(Code, Mul, 4, 4, 6, 0);
        *Code++ = 0xd801f205u;
        Code = VectorOp(Code, Sub, 4, 5, 4, 0);
        Code = VectorOp(Code, Saturate, 4, 4, 4, 4);
        Code = WindowSelect(Code, 3, 3, 4, 3, 4);
    }
    for (unsigned i = 0; i < 3; ++i)
        Code = VectorOp(Code, Mul, i, i, 3, 0);
    return Code;
}

static uint32_t *BoxCoverage(uint32_t *Op, const LG110_SHADOW *S, const uint32_t *Client, uint32_t Radius)
{
    const uint32_t Add = 0xe8101009u, Sub = 0xe8102009u, Mul = 0xe8105009u, Max = 0xe810b049u;
    *Op++ = 0xd8018000u;
    *Op++ = 0xd801f001u;
    Op = WindowLiteral(Op, 2, Radius);
    for (unsigned i = 0; i < 2; ++i)
    {
        unsigned Q = 12 + i;
        Op = WindowLiteral(Op, 3, S ? S->Capture[i] : Client[i]);
        if (S)
        {
            Op = VectorOp(Op, Sub, Q, 16 + i, 1, 0);
            Op = VectorOp(Op, Sub, Q, Q, 3, 0);
            Op = VectorOp(Op, Add, Q, Q, 1, 0);
            Op = WindowLiteral(Op, 3, S->Half[i]);
            Op = VectorOp(Op, Sub, Q, Q, 3, 0);
        }
        else
        {
            Op = VectorOp(Op, Sub, Q, 16 + i, 3, 0);
            Op = WindowLiteral(Op, 3, Client[i + 2]);
        }
        Op = VectorOp(Op, Sub, 14, 0, Q, 0);
        Op = VectorOp(Op, Max, Q, Q, 14, 14);
        if (S)
            Op = VectorOp(Op, Sub, 3, 3, 2, 0);
        Op = VectorOp(Op, Sub, Q, Q, 3, 0);
        Op = VectorOp(Op, Max, 18 + i, Q, 0, 0);
        Op = VectorOp(Op, Mul, 18 + i, 18 + i, 18 + i, 0);
    }
    Op = VectorOp(Op, Max, 12, 12, 13, 13);
    Op = WindowSelect(Op, 12, 12, 0, 12, 0);
    Op = VectorOp(Op, Add, 18, 18, 19, 0);
    Op = VectorOp(Op, 0xe8167001u, 18, 18, 0, 0);
    Op = VectorOp(Op, Add, 18, 18, 12, 0);
    Op = VectorOp(Op, Sub, 18, 18, 2, 0);
    return VectorOp(Op, Sub, 18, 1, 18, 0);
}

static uint32_t *ShadowClip(uint32_t *Op, const LG110_SHADOW *S)
{
    Op = BoxCoverage(Op, S, NULL, S->Radius);
    *Op++ = 0xd801f203u;
    Op = VectorOp(Op, 0xe8041009u, 0, 18, 3, 0);
    *Op++ = 0xa6007efeu;
    return Op;
}

static uint32_t *ShadowWeight(uint32_t *Op, unsigned Dst, unsigned X, unsigned Y)
{
    Op = VectorOp(Op, 0xe8105009u, Dst, X, Y, 0);
    Op = VectorOp(Op, 0xe8105009u, Dst, Dst, 6, 0);
    Op = VectorOp(Op, 0xe815b001u, 7, Dst, 0, 0);
    return VectorOp(Op, 0xe8102009u, Dst, Dst, 7, 0);
}

static unsigned ShadowProgram(uint32_t *Code, const LG110_TEXTURE_RECT *Rect)
{
    const LG110_SHADOW *S = &Rect->Style.Shadow;
    uint32_t *Op = Code + LG110_EXTENT_WORD;
    *Op++ = 0xd9010210u;
    *Op++ = 0xd9010311u;
    *Op++ = 0xa6047efeu;
    *Op++ = 0xe000000cu;
    *Op++ = Scalar(0, 16, 0x80);
    *Op++ = Scalar(0, 16, 0x7e);
    Op = WindowLiteral(Op, 12, Coordinate(1, Rect->SourceWidth));
    for (unsigned i = 0; i < 2; ++i)
    {
        Op = WindowLiteral(Op, 2, S->Client[i]);
        Op = VectorOp(Op, 0xe8102009u, 2, 16 + i, 2, 0);
        Op = VectorOp(Op, 0xe8105009u, 2, 2, 12, 0);
        Op = WindowLiteral(Op, 3, i ? 0x3f400000u : 0x3e800000u);
        Op = SampleQuads(Op, 4 + 4 * i);
    }
    if (S->Radius)
        Op = ShadowClip(Op, S);
    Op = WindowLiteral(Op, 6, 0x3b800000u);
    Op = ShadowWeight(Op, 0, 4, 8);
    Op = ShadowWeight(Op, 1, 5, 9);
    Op = ShadowWeight(Op, 2, 0, 1);
    Op = VectorOp(Op, 0xe8101009u, 3, 0, 1, 0);
    Op = VectorOp(Op, 0xe8102009u, 3, 3, 2, 0);
    Op = WindowLiteral(Op, 4, 0x437f0000u);
    Op = WindowSelect(Op, 3, 3, 4, 3, 4);
    Op = VectorOp(Op, 0xe8105009u, 3, 3, 6, 0);
    *Op++ = 0xd8018000u;
    *Op++ = 0xd8018001u;
    *Op++ = 0xd8018002u;
    *Op++ = 0xf000180fu;
    *Op++ = 0x03020100u;
    *Op++ = 0xe0000001u;
    return (unsigned)(Op - Code);
}

static uint32_t *RgbLuma(uint32_t *Op, unsigned Rgb, unsigned Dst, const uint32_t *Weights)
{
    for (unsigned i = 0; i < 3; ++i)
    {
        Op = WindowLiteral(Op, 14, Weights[i]);
        Op = VectorOp(Op, 0xe8105009u, i ? 14 : Dst, Rgb + i, 14, 0);
        if (i)
            Op = VectorOp(Op, 0xe8101009u, Dst, Dst, 14, 0);
    }
    return Op;
}

static uint32_t *BlendLuminosity(uint32_t *Op, unsigned Base, unsigned Weight)
{
    const uint32_t Add = 0xe8101009u, Sub = 0xe8102009u, Mul = 0xe8105009u, Max = 0xe810b049u;
    static const uint32_t Weights[] = {0x3e99999au, 0x3f170a3du, 0x3de147aeu};
    Op = RgbLuma(Op, 0, 6, Weights);
    Op = RgbLuma(Op, 8, 13, Weights);
    Op = VectorOp(Op, Sub, 6, 6, 13, 0);
    for (unsigned i = 0; i < 3; ++i)
        Op = VectorOp(Op, Add, 16 + i, 8 + i, 6, 0);
    Op = WindowSelect(Op, 11, 16, 17, 16, 17);
    Op = WindowSelect(Op, 11, 11, 18, 11, 18);
    Op = VectorOp(Op, Max, 12, 16, 17, 17);
    Op = VectorOp(Op, Max, 12, 12, 18, 18);
    Op = RgbLuma(Op, 16, 13, Weights);
    Op = WindowLiteral(Op, 7, 0x3727c5acu);
    for (unsigned High = 0; High < 2; ++High)
    {
        Op = VectorOp(Op, Sub, 14, High ? 12 : 13, High ? 13 : 11, 0);
        Op = VectorOp(Op, Max, 14, 14, 7, 7);
        Op = VectorOp(Op, 0xe8162001u, 14, 14, 0, 0);
        if (High)
            Op = VectorOp(Op, Sub, 6, 5, 13, 0);
        Op = VectorOp(Op, 0xe8041009u, 0, High ? 5 : 11, High ? 12 : 4, 0);
        for (unsigned i = 16; i < 19; ++i)
        {
            Op = VectorOp(Op, Sub, 15, i, 13, 0);
            Op = VectorOp(Op, Mul, 15, 15, High ? 6 : 13, 0);
            Op = VectorOp(Op, Mul, 15, 15, 14, 0);
            Op = VectorOp(Op, Add, 15, 13, 15, 0);
            Op = VectorOp(Op, 0xe8100009u, i, i, 15, 0);
        }
    }
    Op = WindowLiteral(Op, 6, Weight);
    for (unsigned i = 0; i < 3; ++i)
    {
        Op = VectorOp(Op, Sub, 15, 16 + i, Base + i, 0);
        Op = VectorOp(Op, Mul, 15, 15, 6, 0);
        Op = VectorOp(Op, Add, i, Base + i, 15, 0);
    }
    return Op;
}

static uint32_t *BackdropProgram(uint32_t *Op, const LG110_TEXTURE_RECT *Rect)
{
    const LG110_WINDOW_STYLE *Style = &Rect->Style;
    const LG110_BACKDROP *K = &Style->Backdrop;
    const uint32_t Add = 0xe8101009u, Sub = 0xe8102009u, Mul = 0xe8105009u, Clamp = 0xe810b849u;
    static const uint32_t Weights[2][3] = {{0x3e991687u, 0x3f1645a2u, 0x3de978d5u},
                                          {0x3e5a1cacu, 0x3f370a3du, 0x3d9374bcu}};
    for (unsigned i = 0; i < 3; ++i)
        *Op++ = 0xd9010008u | (i << 8) | i;
    Op = BoxCoverage(Op, NULL, Style->Client, K->Radius);
    Op = VectorOp(Op, Clamp, 18, 18, 18, 18);
    Op = WindowLiteral(Op, 3, Rect->AlphaBits);
    Op = WindowLiteral(Op, 4, K->Extra[3]);
    Op = VectorOp(Op, Mul, 3, 3, 4, 0);
    Op = VectorOp(Op, Mul, 3, 3, 18, 0);
    if (K->Extra[0])
    {
        *Op++ = 0xd8018004u;
        *Op++ = 0xd801f205u;
        for (unsigned i = 0; i < 3; ++i)
            Op = WindowLiteral(Op, i, Style->Brush[i]);
        Op = BlendLuminosity(Op, 8, K->Extra[0]);
        for (unsigned i = 0; i < 3; ++i)
            Op = WindowLiteral(Op, 8 + i, Style->Brush[i]);
        Op = BlendLuminosity(Op, 0, Style->Brush[3]);
    }
    else
    {
        Op = RgbLuma(Op, 8, 6, Weights[K->Glass]);
        Op = WindowLiteral(Op, 4, K->Extra[1]);
        Op = WindowLiteral(Op, 5, K->Extra[2]);
        Op = WindowLiteral(Op, 7, Style->Brush[3]);
        for (unsigned i = 0; i < 3; ++i)
        {
            Op = VectorOp(Op, Sub, i, 8 + i, 6, 0);
            Op = VectorOp(Op, Mul, i, i, 4, 0);
            Op = VectorOp(Op, Add, i, 6, i, 0);
            Op = VectorOp(Op, Clamp, i, i, i, i);
            Op = VectorOp(Op, Sub, 14, 6, i, 0);
            Op = VectorOp(Op, Mul, 14, 14, 5, 0);
            Op = VectorOp(Op, Add, i, i, 14, 0);
            Op = WindowLiteral(Op, 14, Style->Brush[i]);
            Op = VectorOp(Op, Sub, 14, 14, i, 0);
            Op = VectorOp(Op, Mul, 14, 14, 7, 0);
            Op = VectorOp(Op, Add, i, i, 14, 0);
        }
    }
    for (unsigned i = 0; i < 3; ++i)
        Op = VectorOp(Op, Mul, i, i, 3, 0);
    return Op;
}

static uint32_t *VisualClip(uint32_t *Op, const LG110_CLIP_PLANE *Clip)
{
    const uint32_t Add = 0xe8101009u, Sub = 0xe8102009u, Mul = 0xe8105009u;
    for (unsigned i = 0; i < 3; ++i)
    {
        Op = WindowLiteral(Op, 8, Clip->Matrix[0][i]);
        Op = VectorOp(Op, Mul, 16 + i, 22, 8, 0);
        Op = WindowLiteral(Op, 8, Clip->Matrix[1][i]);
        Op = VectorOp(Op, Mul, 8, 23, 8, 0);
        Op = VectorOp(Op, Add, 16 + i, 16 + i, 8, 0);
        Op = WindowLiteral(Op, 8, Clip->Matrix[2][i]);
        Op = VectorOp(Op, Add, 16 + i, 16 + i, 8, 0);
    }
    *Op++ = 0xd8018004u;
    Op = WindowLiteral(Op, 8, 0x3727c5acu);
    Op = WindowSelect(Op, 6, 8, 18, 6, 4);
    Op = VectorOp(Op, 0xe810b049u, 18, 18, 8, 8);
    Op = VectorOp(Op, 0xe8162001u, 18, 18, 0, 0);
    for (unsigned i = 0; i < 2; ++i)
    {
        Op = VectorOp(Op, Mul, 16 + i, 16 + i, 18, 0);
        Op = WindowLiteral(Op, 8, Clip->Center[i]);
        Op = VectorOp(Op, Sub, 16 + i, 16 + i, 8, 0);
        Op = WindowLiteral(Op, 12 + i, Clip->Half[i]);
    }
    for (unsigned i = 0; i < 2; ++i)
    {
        for (unsigned j = 0; j < 4; ++j)
            Op = WindowLiteral(Op, 8 + j, Clip->Radii[i][j]);
        Op = WindowSelect(Op, 8, 17, 4, 8, 10);
        Op = WindowSelect(Op, 9, 17, 4, 9, 11);
        Op = WindowSelect(Op, 14 + i, 16, 4, 8, 9);
    }
    Op = RoundedCoverage(Op, NULL, NULL);
    return VectorOp(Op, Mul, 6, 6, 9, 0);
}

static unsigned VisualCoordinates(uint32_t *Code, const LG110_TEXTURE_RECT *Rect)
{
    const LG110_VISUAL *V = &Rect->Style.Visual;
    uint32_t *Op = Code;
    for (unsigned i = 0; i < 2; ++i)
    {
        Op = WindowLiteral(Op, 4, V->Span[i]);
        Op = VectorOp(Op, 0xe8105009u, 22 + i, 2 + i, 4, 0);
        Op = VectorOp(Op, 0xe815b001u, 4, 22 + i, 0, 0);
        Op = VectorOp(Op, 0xe8102009u, 22 + i, 22 + i, 4, 0);
        *Op++ = 0xd801f004u;
        Op = VectorOp(Op, 0xe8101009u, 22 + i, 22 + i, 4, 0);
        Op = WindowLiteral(Op, 4, V->Origin[i]);
        Op = VectorOp(Op, 0xe8101009u, 22 + i, 22 + i, 4, 0);
    }
    if (V->Mode == LG110_VISUAL_BLUR)
    {
        *Op++ = 0xd9011602u;
        *Op++ = 0xd9011703u;
    }
    return (unsigned)(Op - Code);
}

static uint32_t *VisualProgram(uint32_t *Op, const LG110_TEXTURE_RECT *Rect)
{
    const LG110_WINDOW_STYLE *Style = &Rect->Style;
    const LG110_VISUAL *V = &Style->Visual;
    const uint32_t Add = 0xe8101009u, Sub = 0xe8102009u, Mul = 0xe8105009u;
    if (Style->Srgb)
    {
        EncodeSrgb(Op);
        Op += LG110_SRGB_WORDS;
    }
    if (V->Radius)
    {
        for (unsigned i = 0; i < 4; ++i)
            *Op++ = 0xd9010008u | (i << 8) | i;
        *Op++ = 0xd9011610u;
        *Op++ = 0xd9011711u;
        Op = BoxCoverage(Op, NULL, V->Host, V->Radius);
        Op = VectorOp(Op, 0xe810b849u, 6, 18, 18, 18);
        for (unsigned i = 0; i < 4; ++i)
            *Op++ = 0xd9010800u | (i << 8) | i;
    }
    else
        *Op++ = 0xd801f206u;
    for (unsigned i = 0; i < V->Count; ++i)
        Op = VisualClip(Op, &V->Clip[i]);
    *Op++ = 0xd8018004u;
    Op = VectorOp(Op, 0xe8041009u, 0, 4, 6, 0);
    *Op++ = 0xa6007efeu;
    Op = WindowLiteral(Op, 7, Rect->AlphaBits);
    Op = VectorOp(Op, Mul, 6, 6, 7, 0);
    if (V->Mode == LG110_VISUAL_BLUR)
    {
        static const uint32_t Weights[] = {0x3e991687u, 0x3f1645a2u, 0x3de978d5u};
        Op = RgbLuma(Op, 0, 8, Weights);
        Op = WindowLiteral(Op, 9, V->Saturation);
        Op = WindowLiteral(Op, 10, Style->Brush[3]);
        for (unsigned i = 0; i < 3; ++i)
        {
            Op = VectorOp(Op, Sub, i, i, 8, 0);
            Op = VectorOp(Op, Mul, i, i, 9, 0);
            Op = VectorOp(Op, Add, i, 8, i, 0);
            Op = VectorOp(Op, 0xe810b849u, i, i, i, i);
            Op = WindowLiteral(Op, 11, Style->Brush[i]);
            Op = VectorOp(Op, Sub, 11, 11, i, 0);
            Op = VectorOp(Op, Mul, 11, 11, 10, 0);
            Op = VectorOp(Op, Add, i, i, 11, 0);
        }
    }
    if (V->Mode == LG110_VISUAL_BRUSH)
    {
        Op = WindowLiteral(Op, 3, Style->Brush[3]);
        for (unsigned i = 0; i < 3; ++i)
        {
            Op = WindowLiteral(Op, i, Style->Brush[i]);
            Op = VectorOp(Op, Mul, i, i, 3, 0);
        }
    }
    if (V->Mode == LG110_WINDOW_STRAIGHT)
        Op = VectorOp(Op, Mul, 6, 3, 6, 0);
    for (unsigned i = 0; i < 3; ++i)
        Op = VectorOp(Op, Mul, i, i, 6, 0);
    if (V->Mode == LG110_WINDOW_PREMULTIPLIED || V->Mode == LG110_VISUAL_BRUSH)
        Op = VectorOp(Op, Mul, 3, 3, 6, 0);
    else
        *Op++ = 0xd9010603u;
    return Op;
}

static unsigned PixelProgram(uint32_t *Code, const LG110_TEXTURE_RECT *Rect)
{
    const unsigned Exec = 0x7e, M0 = 0x7c;
    unsigned Phase, Channel;
    unsigned Transform;
    Code[0] = Scalar(1, 4, Exec);
    Code[1] = Scalar(7, Exec, Exec);
    Code[2] = Scalar(0, M0, 9);
    Code[3] = 0xc9000003u | (8u << 16) | (6u << 8);
    Code[4] = 0;
    Code[5] = 0xc9000002u | (6u << 8);
    Code[6] = LG110_TEXTURE_SAMPLER_OFFSET - LG110_TEXTURE_IMAGE_OFFSET;
    for (Phase = 0; Phase < 2; ++Phase)
        for (Channel = 0; Channel < 2; ++Channel)
            Code[7 + 2 * Phase + Channel] = 0xdc000000u | (Phase << 24) | (Channel << 16) |
                                            (Phase << 8) | (2 + Channel);
    if (Rect->Style.Mode == LG110_WINDOW_SHADOW)
        return ShadowProgram(Code, Rect);
    if (Rect->Kernel.Count || Rect->Style.Mode == LG110_WINDOW_KAWASE)
        return FilterProgram(Code, Rect);
    Transform = 0;
    if (Rect->Style.Mode == LG110_WINDOW_VISUAL)
        Transform = VisualCoordinates(Code + LG110_EXTENT_WORD, Rect);
    else if (Rect->Style.Mode == LG110_WINDOW_PROGRESSIVE)
    {
        Code[11] = 0xd9010310u;
        Transform = 1;
    }
    else if (Rect->Coverage[0] || Rect->Style.Frame || Rect->Style.Mode == LG110_WINDOW_BACKDROP)
    {
        Code[11] = 0xd9010210u;
        Code[12] = 0xd9010311u;
        Transform = 2;
    }
    Transform += TextureTransform(Code + LG110_EXTENT_WORD + Transform, Rect);
    Code += Transform;
    Code[11] = 0xa6000080u | (4u << 16) | (Exec << 8) | Exec;
    Code[12] = 0xe000000cu;
    Code[13] = Scalar(0, 16, 0x80);
    Code[14] = Scalar(0, 16, Exec);
    /* LG1xx ACO MIMG grouping: one quad per half-wave; restore coverage before exporting. */
    SampleQuads(Code + 15, 0);
    unsigned End = LG110_ALPHA_MOV_WORD;
    if (Rect->Style.Mode == LG110_WINDOW_VISUAL)
        End = (unsigned)(VisualProgram(Code + End, Rect) - Code);
    else if (Rect->Style.Mode == LG110_WINDOW_BACKDROP)
        End = (unsigned)(BackdropProgram(Code + End, Rect) - Code);
    else if (Rect->Style.Mode == LG110_WINDOW_PROGRESSIVE)
        End = (unsigned)(ProgressiveProgram(Code + End, &Rect->Style.Progressive) - Code);
    else if (Rect->AlphaSource == LG110_ALPHA_WINDOW)
        End = (unsigned)(WindowProgram(Code + End, Rect) - Code);
    else if (Rect->AlphaSource == LG110_ALPHA_MODULATE || Rect->AlphaSource == LG110_ALPHA_BACKDROP)
    {
        unsigned Factor = Rect->AlphaSource == LG110_ALPHA_MODULATE ? 4 : 3;
        Code[End++] = 0xd801ff00u | Factor;
        Code[End++] = Rect->AlphaBits;
        for (Channel = 0; Channel < Factor; ++Channel)
        {
            Code[End++] = 0xe8105009u;
            Code[End++] = (Channel << 24) | (Factor << 8) | Channel;
        }
    }
    else if (Rect->AlphaBits || Rect->AlphaSource == LG110_ALPHA_SRGB)
    {
        if (Rect->AlphaSource == LG110_ALPHA_SRGB)
        {
            EncodeSrgb(Code + End);
            End += LG110_SRGB_WORDS;
        }
        Code[End++] = 0xd801ff03u;
        Code[End++] = Rect->AlphaBits;
    }
    Code[End++] = 0xf000180fu;
    Code[End++] = 0x03020100u;
    Code[End++] = 0xe0000001u;
    return End + Transform;
}

static int Overlap(uint64_t A, uint32_t SizeA, uint64_t B, uint32_t SizeB)
{
    return A < B + SizeB && B < A + SizeA;
}

static int ValidUv(uint32_t Bits)
{
    return !Bits || (Bits >= 0x00800000u && Bits <= 0x3f800000u);
}

static int ScreenValue(uint32_t Bits)
{
    uint32_t Magnitude = Bits & 0x7fffffffu;
    return !Magnitude || (Magnitude >= 0x00800000u && Magnitude <= 0x47000000u);
}

static int ScreenAxis(uint32_t Low, uint32_t High)
{
    if (!ScreenValue(Low) || !ScreenValue(High) || !((Low | High) & 0x7fffffffu))
        return 0;
    return (Low ^ ((Low >> 31) ? UINT32_MAX : 0x80000000u)) <
           (High ^ ((High >> 31) ? UINT32_MAX : 0x80000000u));
}

static int ValidSource(const LG110_TEXTURE_RECT *Rect)
{
    const LG110_TEX_BOX *Src = &Rect->Source;
    if (Rect->Style.Mode == LG110_WINDOW_BORDER || Rect->Style.Mode == LG110_WINDOW_SHADOW ||
        Rect->Style.Mode == LG110_WINDOW_BACKDROP)
        return Rect->NormalizedSource == 1 && ScreenAxis(Src->Left, Src->Right) && ScreenAxis(Src->Top, Src->Bottom);
    if (Rect->AlphaSource == LG110_ALPHA_BACKDROP)
    {
        for (unsigned i = 0; i < 2; ++i)
            if (!ScreenValue(Rect->Capture[i]) || Rect->Capture[i + 2] < 0x39800000u ||
                Rect->Capture[i + 2] > 0x3f800000u)
                return 0;
        return Rect->NormalizedSource == 1 && Rect->Extent[0] &&
               ScreenAxis(Src->Left, Src->Right) && ScreenAxis(Src->Top, Src->Bottom);
    }
    if (Rect->Capture[0] || Rect->Capture[1] || Rect->Capture[2] || Rect->Capture[3] ||
        Src->Left >= Src->Right || Src->Top >= Src->Bottom)
        return 0;
    if (Rect->NormalizedSource)
        return Rect->NormalizedSource == 1 && ValidUv(Src->Left) && ValidUv(Src->Top) &&
               ValidUv(Src->Right) && ValidUv(Src->Bottom);
    return Src->Right <= Rect->SourceWidth && Src->Bottom <= Rect->SourceHeight;
}

static int WholePixel(uint32_t Bits)
{
    if (!Bits)
        return 1;
    if (Bits < 0x3f800000u || Bits > 0x47000000u)
        return 0;
    return !(Bits & ((1u << (150 - (Bits >> 23))) - 1));
}

static int ValidKawase(const LG110_TEXTURE_RECT *Rect)
{
    const LG110_FILTER_KERNEL *Kernel = &Rect->Kernel;
    const LG110_KAWASE *K = &Rect->Style.Kawase;
    if (Kernel->Count > LG110_FILTER_TAPS || Kernel->Center || Kernel->Mirror ||
        !Rect->Crop[0] || Rect->AlphaSource != LG110_ALPHA_WINDOW || Rect->AlphaBits ||
        Rect->Filter != LG110_TEXTURE_LINEAR || Rect->NormalizedSource != 1 || Rect->Coverage[0] || Rect->Window[0])
        return 0;
    for (unsigned i = 0; i < LG110_FILTER_TAPS; ++i)
    {
        if (i < Kernel->Count)
        {
            if (!ScreenValue(Kernel->Pairs[i].Step[0]) || !ScreenValue(Kernel->Pairs[i].Step[1]) ||
                !ValidUv(Kernel->Pairs[i].Weight))
                return 0;
        }
        else if (Kernel->Pairs[i].Step[0] || Kernel->Pairs[i].Step[1] || Kernel->Pairs[i].Weight)
            return 0;
    }
    if (!K->Noise)
        return !K->Span[0] && !K->Span[1] && !K->Origin[0] && !K->Origin[1] && !K->Scale && !K->Saturation;
    for (unsigned i = 0; i < 2; ++i)
        if (!WholePixel(K->Origin[i]) || !WholePixel(K->Span[i]) || !K->Span[i])
            return 0;
    return K->Noise == 5 && K->Scale && WholePixel(K->Scale) &&
           ScreenValue(K->Saturation) && K->Saturation <= 0x47000000u;
}

static int ValidKernel(const LG110_TEXTURE_RECT *Rect)
{
    const LG110_FILTER_KERNEL *Kernel = &Rect->Kernel;
    if (Rect->Style.Mode == LG110_WINDOW_KAWASE)
        return ValidKawase(Rect);
    if (!Kernel->Count)
        return !Kernel->Center && !Kernel->Mirror;
    unsigned Axis = Kernel->Mirror - LG110_MIRROR_X;
    if (Kernel->Mirror > LG110_MIRROR_Y ||
        (Kernel->Mirror && (Rect->Crop[Axis] < 0x39800000u || Rect->Crop[Axis] > 0x3f800000u)))
        return 0;
    if (!Rect->Crop[0] || Rect->AlphaSource != LG110_ALPHA_TEXTURE ||
        Kernel->Count > LG110_FILTER_TAPS || !ValidUv(Kernel->Center))
        return 0;
    for (unsigned i = 0; i + 1 < Kernel->Count; ++i)
        if (!ValidUv(Kernel->Pairs[i].Weight) || !ScreenValue(Kernel->Pairs[i].Step[0]) ||
            !ScreenValue(Kernel->Pairs[i].Step[1]) ||
            (Kernel->Mirror && ((Kernel->Pairs[i].Step[1 - Axis] & 0x7fffffffu) ||
             /* BuildWeights and BuildGaussian span at most 64 extents; scale normal FP32 by 2^6. */
             (Kernel->Pairs[i].Step[Axis] & 0x7fffffffu) > Rect->Crop[Axis] + (6u << 23))))
            return 0;
    return 1;
}

static int ValidBorder(const LG110_TEXTURE_RECT *Rect)
{
    const LG110_WINDOW_STYLE *Style = &Rect->Style;
    const uint32_t *Outer = Rect->Coverage, *Inner = Style->Inner;
    if (Rect->AlphaSource != LG110_ALPHA_WINDOW || Rect->SourceWidth || Rect->SourceHeight ||
        Rect->SourcePitchBytes || Rect->Filter || Rect->Window[0] || Rect->Crop[0] || Rect->Extent[0] ||
        Style->Keyed || Style->Srgb || Style->Frame || Style->Opacity || Style->Size[0] || Style->Size[1])
        return 0;
    for (unsigned i = 0; i < 4; ++i)
        if (!ValidUv(Style->Brush[i]) || Style->Interior[i] || Style->Client[i] || Rect->Capture[i] ||
            (i < 3 && (Style->Tint[i] || Style->Key[i])))
            return 0;
    for (unsigned i = 0; i < 2; ++i)
    {
        if (Outer[i] != 0x3f800000u || !ScreenValue(Outer[2 + i]) ||
            Outer[4 + i] < 0x00800000u || Outer[4 + i] > 0x47000000u ||
            !ScreenValue(Outer[6 + i]) || Outer[6 + i] > Outer[4 + i] ||
            !ScreenValue(Inner[i]) || !ScreenValue(Inner[2 + i]) ||
            Inner[i] > Outer[4 + i] || Inner[2 + i] > Inner[i])
            return 0;
    }
    return !Inner[0] == !Inner[1];
}

static int ValidShadow(const LG110_TEXTURE_RECT *Rect)
{
    const LG110_SHADOW *S = &Rect->Style.Shadow;
    LG110_WINDOW_STYLE Expected = {0};
    Expected.Mode = LG110_WINDOW_SHADOW;
    Expected.Shadow = *S;
    if (memcmp(&Rect->Style, &Expected, sizeof(Expected)) || Rect->AlphaSource != LG110_ALPHA_WINDOW ||
        Rect->AlphaBits || Rect->Filter != LG110_TEXTURE_POINT || Rect->SourceHeight != 2 || Rect->Window[0] ||
        Rect->Crop[0] || Rect->Coverage[0] || Rect->Capture[0] || Rect->Capture[1] || Rect->Capture[2] || Rect->Capture[3] ||
        !ScreenValue(S->Radius) || S->Radius > 0x47000000u)
        return 0;
    for (unsigned i = 0; i < 2; ++i)
        if (!ScreenValue(S->Client[i]) || (S->Radius ? (!ScreenValue(S->Capture[i]) ||
            S->Half[i] < 0x3f000000u || S->Half[i] > 0x47000000u) : S->Capture[i] || S->Half[i]))
            return 0;
    return 1;
}

static int ValidVisual(const LG110_TEXTURE_RECT *Rect)
{
    const LG110_WINDOW_STYLE *Style = &Rect->Style;
    const LG110_VISUAL *V = &Style->Visual;
    LG110_WINDOW_STYLE Expected = {0};
    Expected.Mode = LG110_WINDOW_VISUAL;
    Expected.Visual = *V;
    if (Rect->AlphaSource != LG110_ALPHA_WINDOW || Rect->NormalizedSource != 1 || Rect->Window[0] ||
        Rect->Coverage[0] || V->Count > 2 || !V->Mode || V->Mode > LG110_VISUAL_BLUR ||
        !ScreenValue(V->Radius) || V->Radius > 0x47000000u)
        return 0;
    for (unsigned i = 0; i < 2; ++i)
        if (!ScreenValue(V->Origin[i]) || V->Span[i] < 0x3f800000u || V->Span[i] > 0x47800000u)
            return 0;
    for (unsigned i = 0; i < 4; ++i)
        if (V->Radius ? !ScreenValue(V->Host[i]) : V->Host[i] != 0)
            return 0;
    for (unsigned n = 0; n < 2; ++n)
    {
        const LG110_CLIP_PLANE *C = &V->Clip[n];
        if (n >= V->Count)
        {
            static const LG110_CLIP_PLANE Empty = {0};
            if (memcmp(C, &Empty, sizeof(Empty)))
                return 0;
            continue;
        }
        for (unsigned i = 0; i < 3; ++i)
            for (unsigned j = 0; j < 3; ++j)
                if (!ScreenValue(C->Matrix[i][j]))
                    return 0;
        for (unsigned i = 0; i < 2; ++i)
        {
            if (!ScreenValue(C->Center[i]) || C->Half[i] < 0x00800000u || C->Half[i] > 0x47000000u)
                return 0;
            for (unsigned j = 0; j < 4; ++j)
                if (!ScreenValue(C->Radii[i][j]) || C->Radii[i][j] > C->Half[i])
                    return 0;
        }
    }
    if (V->Mode >= LG110_VISUAL_BRUSH)
    {
        if (Rect->Crop[0])
            return 0;
        for (unsigned i = 0; i < 4; ++i)
            if (!ValidUv(Style->Brush[i]))
                return 0;
        memcpy(Expected.Brush, Style->Brush, sizeof(Expected.Brush));
    }
    else if (Style->Srgb <= 1)
        Expected.Srgb = Style->Srgb;
    if (V->Mode == LG110_VISUAL_BLUR)
    {
        if (!Rect->Extent[0] || !ScreenValue(V->Saturation))
            return 0;
        for (unsigned i = 0; i < 2; ++i)
            if (!ScreenValue(Style->Client[i]) || !ValidUv(Style->Client[i + 2]) || !Style->Client[i + 2])
                return 0;
        memcpy(Expected.Client, Style->Client, sizeof(Expected.Client));
    }
    else if (Rect->Extent[0] || V->Saturation)
        return 0;
    return !memcmp(Style, &Expected, sizeof(Expected));
}

static int ValidWindowStyle(const LG110_TEXTURE_RECT *Rect)
{
    const LG110_WINDOW_STYLE *Style = &Rect->Style;
    int Glass = Style->Mode == LG110_WINDOW_GLASS;
    static const LG110_PROGRESSIVE EmptyProgressive = {0};
    static const LG110_SHADOW EmptyShadow = {0};
    static const LG110_KAWASE EmptyKawase = {0};
    static const LG110_BACKDROP EmptyBackdrop = {0};
    static const LG110_VISUAL EmptyVisual = {0};
    if (Style->Mode == LG110_WINDOW_VISUAL)
        return ValidVisual(Rect);
    if (memcmp(&Style->Visual, &EmptyVisual, sizeof(EmptyVisual)))
        return 0;
    if (Style->Mode == LG110_WINDOW_BACKDROP)
    {
        const LG110_BACKDROP *K = &Style->Backdrop;
        LG110_WINDOW_STYLE Expected = {0};
        Expected.Mode = LG110_WINDOW_BACKDROP;
        Expected.Backdrop = *K;
        memcpy(Expected.Brush, Style->Brush, sizeof(Expected.Brush));
        memcpy(Expected.Client, Style->Client, sizeof(Expected.Client));
        if (memcmp(Style, &Expected, sizeof(Expected)) || Rect->AlphaSource != LG110_ALPHA_WINDOW ||
            Rect->Window[0] || Rect->Crop[0] || K->Glass > 1 || !ScreenValue(K->Radius) || K->Radius > 0x47000000u)
            return 0;
        for (unsigned i = 0; i < 4; ++i)
            if (!ValidUv(Style->Brush[i]) || !ScreenValue(Style->Client[i]) || (i >= 2 && Style->Client[i] > 0x47000000u) ||
                (i < 2 ? !ScreenValue(Rect->Capture[i]) : !ValidUv(Rect->Capture[i])) ||
                (i == 1 ? !ScreenValue(K->Extra[i]) : !ValidUv(K->Extra[i])))
                return 0;
        return 1;
    }
    if (memcmp(&Style->Backdrop, &EmptyBackdrop, sizeof(EmptyBackdrop)))
        return 0;
    if (Style->Mode == LG110_WINDOW_KAWASE)
    {
        LG110_WINDOW_STYLE Expected = {0};
        Expected.Mode = LG110_WINDOW_KAWASE;
        Expected.Kawase = Style->Kawase;
        return !memcmp(Style, &Expected, sizeof(Expected));
    }
    if (memcmp(&Style->Kawase, &EmptyKawase, sizeof(EmptyKawase)))
        return 0;
    if (Style->Mode == LG110_WINDOW_SHADOW)
        return ValidShadow(Rect);
    if (memcmp(&Style->Shadow, &EmptyShadow, sizeof(EmptyShadow)))
        return 0;
    if (Style->Mode == LG110_WINDOW_PROGRESSIVE)
    {
        const LG110_PROGRESSIVE *P = &Style->Progressive;
        LG110_WINDOW_STYLE Expected = {0};
        Expected.Mode = LG110_WINDOW_PROGRESSIVE;
        Expected.Progressive = *P;
        return !memcmp(Style, &Expected, sizeof(Expected)) && Rect->AlphaSource == LG110_ALPHA_WINDOW &&
               !Rect->AlphaBits && Rect->Crop[0] && !Rect->Window[0] && !Rect->Coverage[0] &&
               Rect->Filter == LG110_TEXTURE_LINEAR && Rect->NormalizedSource == 1 &&
               ScreenValue(P->Top) && ScreenValue(P->Offset) && P->Span >= 0x3f800000u &&
               P->Span <= 0x47800000u && P->Height >= 0x3f800000u && P->Height <= 0x47000000u &&
               P->Bottom <= 1 && P->Layer <= 4;
    }
    if (memcmp(&Style->Progressive, &EmptyProgressive, sizeof(EmptyProgressive)))
        return 0;
    if (Style->Mode == LG110_WINDOW_BORDER)
        return ValidBorder(Rect);
    if (Style->Inner[0] || Style->Inner[1] || Style->Inner[2] || Style->Inner[3])
        return 0;
    if (!Style->Mode)
    {
        static const LG110_WINDOW_STYLE Empty = {0};
        return !memcmp(Style, &Empty, sizeof(Empty));
    }
    if (Rect->AlphaSource != LG110_ALPHA_WINDOW || Style->Mode > LG110_WINDOW_GLASS ||
        Style->Keyed > 1 || Style->Srgb > 1 || Style->Frame > 1 ||
        (Style->Frame && Style->Mode > LG110_WINDOW_STRAIGHT) ||
        (Glass ? !ValidUv(Style->Opacity) : Style->Opacity != 0))
        return 0;
    for (unsigned i = 0; i < 3; ++i)
        if ((Style->Keyed ? !ValidUv(Style->Key[i]) : Style->Key[i] != 0) ||
            (Glass ? !ValidUv(Style->Tint[i]) : Style->Tint[i] != 0))
            return 0;
    for (unsigned i = 0; i < 4; ++i)
    {
        if ((Style->Frame || (Glass && i < 3)) ? !ValidUv(Style->Brush[i]) : Style->Brush[i] != 0)
            return 0;
        if (Style->Frame ? (!ScreenValue(Style->Interior[i]) || !ScreenValue(Style->Client[i])) :
                           (Style->Interior[i] || Style->Client[i]))
            return 0;
    }
    for (unsigned i = 0; i < 2; ++i)
        if (Style->Frame ? (Style->Size[i] < 0x00800000u || Style->Size[i] > 0x47000000u) : Style->Size[i] != 0)
            return 0;
    return 1;
}

static int ValidCoverage(const LG110_TEXTURE_RECT *Rect)
{
    const uint32_t *C = Rect->Coverage;
    if (Rect->Style.Mode == LG110_WINDOW_BORDER)
        return 1;
    if (Rect->Style.Mode == LG110_WINDOW_BACKDROP || Rect->Style.Mode == LG110_WINDOW_VISUAL)
        return !memcmp(C, (const uint32_t[8]){0}, sizeof(Rect->Coverage));
    if (Rect->AlphaSource == LG110_ALPHA_WINDOW && ((Rect->Crop[0] && !Rect->Style.Mode) || Rect->Extent[0]))
        return 0;
    if (!C[0])
    {
        for (unsigned i = 1; i < 8; ++i)
            if (C[i])
                return 0;
        return 1;
    }
    if (Rect->AlphaSource != LG110_ALPHA_WINDOW)
        return 0;
    for (unsigned i = 0; i < 2; ++i)
        if (C[i] < 0x00800000u || C[i] > 0x47000000u || !ScreenValue(C[2 + i]) ||
            C[4 + i] > 0x47000000u || C[6 + i] <= 0x38d1b717u || C[6 + i] > C[4 + i])
            return 0;
    return 1;
}

static int BuildTexture(LG110_TEXTURE_DRAW *Draw, uint32_t *Packed, LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                        LG110_GPU_SPAN Source, const LG110_TEXTURE_RECT *Rect)
{
    uint32_t *Ib, *Vertex, *Pixel, *Image, *Sampler;
    LG110_DRAW Base;
    uint32_t *State, Bytes, Alpha, PixelWords;
    uint64_t Table;
    const LG110_TEX_BOX *Src, *Dst;

    int Border = Rect && Rect->Style.Mode == LG110_WINDOW_BORDER;
    int Shadow = Rect && Rect->Style.Mode == LG110_WINDOW_SHADOW;
    unsigned TexelBytes = Shadow ? 8 : 4;
    if (!Rect || !ValidKernel(Rect) || !ValidWindowStyle(Rect) || !ValidCoverage(Rect) ||
        Rect->Bgrx8 > 1 || Rect->SourceTiled > 1 || (Rect->Bgrx8 && (Shadow || Border)) ||
        (Rect->SourceTiled && (Shadow || Border)) || Rect->AlphaSource > LG110_ALPHA_WINDOW ||
        (Rect->AlphaSource >= LG110_ALPHA_MODULATE ? !ValidUv(Rect->AlphaBits) :
        (Rect->AlphaSource == LG110_ALPHA_LITERAL ?
         (Rect->AlphaBits < 0x00800000u || Rect->AlphaBits >= 0x3f800000u) : Rect->AlphaBits != 0)) ||
        Rect->Filter > LG110_TEXTURE_LINEAR || Rect->Blend > LG110_TEXTURE_INVERT ||
        (!Border && (!Rect->SourceWidth || !Rect->SourceHeight)) || Rect->SourceWidth > 4096 || Rect->SourceHeight > 4096 ||
        Rect->SourcePitchBytes < Rect->SourceWidth * TexelBytes || (Rect->SourcePitchBytes & 7) ||
        Rect->SourcePitchBytes / TexelBytes > 0x3fff)
        return 0;
    for (unsigned i = 0; i < 4; ++i)
        if (!ValidUv(Rect->Extent[i]) || (!Rect->Extent[i] != !Rect->Extent[0]))
            return 0;
    for (unsigned i = 0; i < 6; ++i)
    {
        uint32_t Value = Rect->Window[i];
        if (!Rect->Window[0] ? Value != 0 :
            ((Rect->AlphaSource != LG110_ALPHA_MODULATE && Rect->AlphaSource != LG110_ALPHA_WINDOW) || Rect->Extent[0] ||
             (i < 4 ? (Value > 0x45800000u || (Value && Value < 0x00800000u) || (i < 2 && !Value)) :
                      (Value < 0x39800000u || Value > 0x3f800000u))))
            return 0;
    }
    if (Rect->AlphaSource == LG110_ALPHA_SRGB && Rect->Extent[0])
        return 0;
    if (Rect->Crop[0])
    {
        if (Rect->Extent[0] || (Rect->Window[0] && !Rect->Style.Mode))
            return 0;
        for (unsigned i = 0; i < 2; ++i)
            if (Rect->Crop[i] < 0x00800000u || Rect->Crop[i] > 0x45800000u || !ScreenValue(Rect->Crop[2 + i]) ||
                !ValidUv(Rect->Crop[4 + i]) || !ValidUv(Rect->Crop[6 + i]) || Rect->Crop[4 + i] > Rect->Crop[6 + i])
                return 0;
    }
    else
    {
        for (unsigned i = 1; i < 8; ++i)
            if (Rect->Crop[i])
                return 0;
    }
    Src = &Rect->Source;
    Dst = &Rect->Destination;
    Bytes = Rect->SourcePitchBytes * Rect->SourceHeight;
    if (Rect->SourceTiled)
        Bytes = (uint64_t)Rect->SourcePitchBytes * ((Rect->SourceHeight + 3u) & ~3u);
    if (!ValidSource(Rect) ||
        !Lg110BuildTiledRect(&Base, Storage, Target, Rect->Target, Dst->Left, Dst->Top, Dst->Right, Dst->Bottom, 0))
        return 0;
    if (Border ? (Source.GpuVa || Source.SizeBytes) :
        (Source.SizeBytes < Bytes || Source.GpuVa % LG110_CODE_PAGE ||
        Source.GpuVa < (1u << 20) || Source.GpuVa > (1ULL << 40) - (1u << 20) - Bytes ||
        Overlap(Source.GpuVa, Bytes, Storage.GpuVa, LG110_DRAW_STORAGE) ||
        Overlap(Source.GpuVa, Bytes, Target.GpuVa, Lg110TiledTargetBytes(Rect->Target))))
        return 0;

    if (!Draw && !Packed)
        return 1;
    if (Packed)
    {
        memset(Packed, 0, LG110_DRAW_STORAGE);
        if (Rect->Style.Mode)
        {
            LG110_WINDOW_DATA Data;
            Data.Style = Rect->Style;
            Data.AlphaBits = Rect->AlphaBits;
            memcpy(Data.Window, Rect->Window, sizeof(Data.Window));
            memcpy(Data.Crop, Rect->Crop, sizeof(Data.Crop));
            memcpy(Data.Coverage, Rect->Coverage, sizeof(Data.Coverage));
            memcpy(Data.Capture, Rect->Capture, sizeof(Data.Capture));
            memcpy(Data.Extent, Rect->Extent, sizeof(Data.Extent));
            memcpy(Packed + LG110_WINDOW_DATA_OFFSET / 4, &Data, sizeof(Data));
            if (Rect->Style.Mode == LG110_WINDOW_KAWASE)
                memcpy(Packed + LG110_KAWASE_DATA_OFFSET / 4, &Rect->Kernel, sizeof(Rect->Kernel));
        }
        Ib = Packed;
        Vertex = Packed + LG110_CODE_PAGE / 4;
        Pixel = Packed + 2 * LG110_CODE_PAGE / 4;
        Image = Packed + LG110_TEXTURE_IMAGE_OFFSET / 4;
        Sampler = Packed + LG110_TEXTURE_SAMPLER_OFFSET / 4;
    }
    else
    {
        memset(Draw, 0, sizeof(*Draw));
        Ib = Draw->Ib;
        Vertex = Draw->Vertex;
        Pixel = Draw->Pixel;
        Image = Draw->Image;
        Sampler = Draw->Sampler;
    }
    memcpy(Ib, Base.Ib, sizeof(Base.Ib));
    VertexProgram(Vertex, &Base);
    PixelWords = Border ? BorderProgram(Pixel, Rect) : PixelProgram(Pixel, Rect);
    State = Ib + 4;
    if (Rect->Blend != LG110_TEXTURE_OPAQUE)
        State[40] = Rect->Blend == LG110_TEXTURE_ALPHA ? LG110_BLEND_STRAIGHT :
                    Rect->Blend == LG110_TEXTURE_INVERT ? LG110_BLEND_INVERT : LG110_BLEND_PREMULTIPLIED;
    State[69] = ((sizeof(Draw->Vertex) + 20u) << 16) | 0x0401u;
    State[83] = Rect->NormalizedSource ? Src->Left : Coordinate(Src->Left, Rect->SourceWidth);
    State[84] = Rect->NormalizedSource ? Src->Top : Coordinate(Src->Top, Rect->SourceHeight);
    State[85] = Rect->NormalizedSource ? Src->Right : Coordinate(Src->Right, Rect->SourceWidth);
    State[86] = Rect->NormalizedSource ? Src->Bottom : Coordinate(Src->Bottom, Rect->SourceHeight);
    State[92] = 0x1820u;
    State[93] = ((PixelWords * 4u + 20u) << 16) | 0x0202u;
    State[96] = 0x00020002u;
    if (Border)
        return 1;
    Table = Storage.GpuVa + LG110_TEXTURE_IMAGE_OFFSET;
    State[106] = (uint32_t)Table;
    State[107] = (uint32_t)(Table >> 32);
    Image[0] = (uint32_t)Source.GpuVa;
    Image[1] = (Shadow ? (11u << 20) | (7u << 26) : (10u << 20)) | (uint32_t)(Source.GpuVa >> 32) |
               (Rect->SourceTiled ? 0x80000000u : 0u);
    Image[2] = 0x40000000u | (Rect->SourceHeight << 14) | Rect->SourceWidth;
    Alpha = Rect->AlphaSource == LG110_ALPHA_ZERO ? 0u :
            (Rect->Bgrx8 || Rect->AlphaSource == LG110_ALPHA_ONE) ? 1u : 7u;
    Image[3] = Shadow ? (9u << 28) | (1u << 9) | (5u << 3) | 4u :
                        (9u << 28) | (Alpha << 9) | (4u << 6) | (5u << 3) | 6u;
    Image[4] = ((Rect->SourcePitchBytes / TexelBytes) << 13) | 1u;
    Sampler[0] = 2u | (2u << 3) | (2u << 6);
    Sampler[1] = 0x00f00000u;
    Sampler[2] = Rect->Filter == LG110_TEXTURE_LINEAR ? 0x20500000u : 0x20000000u;
    return 1;
}

int Lg110CheckTextureRect(LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target, LG110_GPU_SPAN Source,
                          const LG110_TEXTURE_RECT *Rect)
{
    return BuildTexture(NULL, NULL, Storage, Target, Source, Rect);
}

int Lg110BuildTextureRect(LG110_TEXTURE_DRAW *Draw, LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                          LG110_GPU_SPAN Source, const LG110_TEXTURE_RECT *Rect)
{
    return Draw && BuildTexture(Draw, NULL, Storage, Target, Source, Rect);
}

int Lg110PackTextureRect(void *Output, size_t CapacityBytes, LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                         LG110_GPU_SPAN Source, const LG110_TEXTURE_RECT *Rect)
{
    return Output && !((uintptr_t)Output & 3) && CapacityBytes >= LG110_DRAW_STORAGE &&
           BuildTexture(NULL, Output, Storage, Target, Source, Rect);
}
