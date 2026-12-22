/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise LiberNT GFX and XDMA packets in a private AOSC DRM address space
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <loonggpu_drm.h>
#include "../draw.h"
#ifdef LG110_AOSC_TEXTURE
#include <math.h>
#include "../texture.h"
#endif

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define CALL(op, arg) do { if (ioctl(Fd, DRM_IOCTL_LOONGGPU_##op, &(arg)) < 0) { perror(#op); exit(1); } } while (0)
#define BLOCK (8u << 20)
#define FRAME (1920u * 1080u * 4u)
#define CAPACITY 4096u
#define GUARD 256u
#define DRAW_GUARD 65536u
#define PATTERN 0x13579bdfu
#define SENTINEL 0x5a5a5a5au

static int Fd;
static uint32_t Context, List;
static struct drm_loonggpu_bo_list_entry Entries[3];
static volatile uint32_t *Cpu[3];
static LG110_GPU_SPAN Span[3];
static unsigned BoBytes[3] = {BLOCK, BLOCK, BLOCK};

static void Allocate(unsigned Index, uint64_t Va, int Gtt, unsigned MappedBytes, unsigned Guard, int ReadOnly)
{
    union drm_loonggpu_gem_create Create;
    union drm_loonggpu_gem_mmap Map = {0};
    struct drm_loonggpu_gem_va Bind = {0};
    memset(&Create, 0, sizeof(Create));
    CHECK(MappedBytes <= BoBytes[Index] && MappedBytes > 2 * Guard);
    Create.in.bo_size = BoBytes[Index];
    Create.in.alignment = 65536;
    Create.in.domains = Gtt ? LOONGGPU_GEM_DOMAIN_GTT : LOONGGPU_GEM_DOMAIN_VRAM;
    Create.in.domain_flags = LOONGGPU_GEM_CREATE_CPU_ACCESS_REQUIRED;
    CALL(GEM_CREATE, Create);
    Entries[Index].bo_handle = Bind.handle = Map.in.handle = Create.out.handle;
    CALL(GEM_MMAP, Map);
    Cpu[Index] = mmap(NULL, BoBytes[Index], PROT_READ | PROT_WRITE, MAP_SHARED, Fd, Map.out.addr_ptr);
    CHECK(Cpu[Index] != MAP_FAILED);
    Bind.operation = LOONGGPU_VA_OP_MAP;
    Bind.flags = LOONGGPU_VM_PAGE_READABLE;
    if (!ReadOnly)
        Bind.flags |= Index ? LOONGGPU_VM_PAGE_WRITEABLE : LOONGGPU_VM_PAGE_EXECUTABLE;
    Bind.va_address = Va;
    Bind.map_size = MappedBytes;
    CALL(GEM_VA, Bind);
    Span[Index].GpuVa = Va + Guard;
    Span[Index].SizeBytes = MappedBytes - 2 * Guard;
    for (unsigned i = 0; i < BoBytes[Index] / 4; ++i)
        Cpu[Index][i] = SENTINEL;
}

static void Submit(unsigned Engine, const uint32_t *Words, size_t Count)
{
    struct drm_loonggpu_cs_chunk_ib Ib = {0};
    struct drm_loonggpu_cs_chunk Chunk = {0};
    uint64_t Address = (uintptr_t)&Chunk;
    union drm_loonggpu_cs Cs = {0};
    union drm_loonggpu_wait_cs Wait = {0};
    struct timespec Now;

    CHECK(Count && Count <= CAPACITY && !(Count % 8));
    for (size_t i = 0; i < Count; ++i)
        Cpu[0][i] = Words[i];
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (size_t i = 0; i < Count; ++i)
        CHECK(Cpu[0][i] == Words[i]);
    Ib.va_start = Span[0].GpuVa;
    Ib.ib_bytes = Count * 4;
    Ib.ip_type = Engine;
    Chunk.chunk_id = LOONGGPU_CHUNK_ID_IB;
    Chunk.length_dw = sizeof(Ib) / 4;
    Chunk.chunk_data = (uintptr_t)&Ib;
    Cs.in.ctx_id = Context;
    Cs.in.bo_list_handle = List;
    Cs.in.num_chunks = 1;
    Cs.in.chunks = (uintptr_t)&Address;
    CALL(CS, Cs);
    CHECK(Cs.out.handle != 0);
    CHECK(!clock_gettime(CLOCK_MONOTONIC, &Now));
    Wait.in.handle = Cs.out.handle;
    Wait.in.timeout = (Now.tv_sec + 2ULL) * 1000000000 + Now.tv_nsec;
    Wait.in.ctx_id = Context;
    Wait.in.ip_type = Engine;
    CALL(WAIT_CS, Wait);
    CHECK(Wait.out.status == 0);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    printf("%s header=%08x dwords=%zu fence=%" PRIu64 " complete\n",
           Engine == LOONGGPU_HW_IP_GFX ? "GFX" : "XDMA", Words[0], Count, (uint64_t)Cs.out.handle);
}

static uint32_t Pixel(unsigned Offset)
{
    return PATTERN ^ ((Offset / 4) * 0x9e3779b9u);
}

static void CheckBuffers(unsigned Last, unsigned Bytes)
{
    for (unsigned Index = 1; Index <= 2; ++Index)
        for (unsigned i = 0; i < BoBytes[Index]; i += 4)
        {
            uint32_t Expected = Index <= Last && i >= GUARD && i < GUARD + Bytes ? PATTERN : SENTINEL;
            if (Last == 2 && i >= GUARD && i < GUARD + Bytes)
                Expected = Pixel(i - GUARD);
            uint32_t Actual = Cpu[Index][i / 4];
            if (Actual != Expected)
            {
                fprintf(stderr, "BO %u +%u: %08x expected %08x\n", Index, i, Actual, Expected);
                exit(1);
            }
        }
}

static void CheckRectangle(uint32_t *Words)
{
    const unsigned SrcPitch = 4096, DstPitch = 7680, Width = 640 * 4, Height = 359;
    const unsigned SrcStart = 21 * SrcPitch + 16 * 4, DstStart = 95 * DstPitch + 82 * 4;
    LG110_GPU_SPAN Src = Span[1], Dst = Span[2];
    Src.GpuVa += SrcStart;
    Src.SizeBytes -= SrcStart;
    Dst.GpuVa += DstStart;
    Dst.SizeBytes -= DstStart;
    Submit(LOONGGPU_HW_IP_DMA, Words, Lg110BuildXdmaCopyRect(Words, CAPACITY, Dst, DstPitch, Src, SrcPitch, Width, Height));
    for (unsigned i = 0; i < BLOCK; i += 4)
    {
        unsigned Offset = i - GUARD;
        unsigned Row = (Offset - DstStart) / DstPitch, Column = (Offset - DstStart) % DstPitch;
        uint32_t Expected = Offset < FRAME ? Pixel(Offset) : SENTINEL;
        CHECK(Cpu[1][i / 4] == Expected);
        if (Offset >= DstStart && Row < Height && Column < Width)
            Expected = Pixel(SrcStart + Row * SrcPitch + Column);
        CHECK(Cpu[2][i / 4] == Expected);
    }
    printf("PASS: %ux%u rectangle, pitches %u -> %u, both BOs and guards verified\n",
           Width / 4, Height, SrcPitch, DstPitch);
}

struct InvertCase
{
    const char *Name;
    uint32_t Slot40, Expected;
};

static void CheckDraw(unsigned Pass, LG110_TILED_LAYOUT Layout, const struct InvertCase *Invert)
{
    const uint32_t Background = Invert ? 0x5d645a23 : 0xff336699;
    const uint32_t Foreground = Invert ? Invert->Expected : Pass > 1 ? 0xff667788 : 0xffd47126;
    const uint32_t Source = Invert ? 0xac3355cc : Pass == 2 ? 0x55cc9966 : Pass == 3 ? 0x55443322 : Foreground;
    const unsigned RetryLimit = Invert ? 0 : 100;
    const unsigned TargetBytes = Lg110TiledTargetBytes(Layout);
    const unsigned Right = Layout.Width == 256 ? 198 : 1901;
    const unsigned Bottom = Layout.Height == 256 ? 116 : 1053;
    LG110_DRAW Draw;
    unsigned Bad, Initial = 0, Retry;

    CHECK(Lg110BuildTiledRect(&Draw, Span[0], Span[1], Layout, Pass ? 17 : 0, Pass ? 29 : 0,
                              Pass ? Right : Layout.Width, Pass ? Bottom : Layout.Height,
                              Pass ? Source : Background));
    if (Invert && Pass)
    {
        CHECK(Draw.Ib[4 + 40] == 0x78000000u);
        Draw.Ib[4 + 40] = Invert->Slot40;
        printf("GFX candidate %s: slot40=%08x src=%08x dst=%08x expected=%08x\n",
               Invert->Name, Invert->Slot40, Source, Background, Foreground);
    }
    else if (Pass > 1)
    {
        LG110_SOLID_BLEND Blend = {Pass == 2 ? LG110_BLEND_STRAIGHT : LG110_BLEND_PREMULTIPLIED, {0}};
        memcpy(Blend.Rgba, Draw.Ib + 87, sizeof(Blend.Rgba));
        CHECK(Lg110ApplySolidBlend(&Draw, &Blend));
    }
    for (unsigned i = 0; i < LG110_DRAW_STORAGE / 4; ++i)
        Cpu[0][i] = 0;
    for (unsigned i = 0; i < sizeof(Draw.Vertex) / 4; ++i)
        Cpu[0][LG110_CODE_PAGE / 4 + i] = Draw.Vertex[i];
    for (unsigned i = 0; i < sizeof(Draw.Pixel) / 4; ++i)
        Cpu[0][2 * LG110_CODE_PAGE / 4 + i] = Draw.Pixel[i];
    Submit(LOONGGPU_HW_IP_GFX, Draw.Ib, LG110_DRAW_WORDS);
    for (Retry = 0; ; ++Retry)
    {
        Bad = 0;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        for (unsigned y = 0; y < TargetBytes / Layout.PitchBytes; ++y)
            for (unsigned x = 0; x < Layout.PitchBytes / 4; ++x)
            {
                unsigned Sample = (y / 4 * (Layout.PitchBytes / 16) + x / 4) * 16 +
                                  ((y & 2) * 4 + (x & 2) * 2 + (y & 1) * 2 + (x & 1));
                uint32_t Expected = Pass && x >= 17 && x < Right && y >= 29 && y < Bottom ? Foreground : Background;
                uint32_t Actual = Cpu[1][DRAW_GUARD / 4 + Sample];
                if (x >= Layout.Width || y >= Layout.Height)
                    Expected = SENTINEL;
                if (Actual != Expected && ++Bad <= 4 && Retry == RetryLimit)
                    fprintf(stderr, "GFX (%u,%u) %08x expected %08x\n", x, y, Actual, Expected);
            }
        if (!Retry)
            Initial = Bad;
        if (!Bad || Retry == RetryLimit)
            break;
        usleep(1000);
    }
    if (Invert)
    {
        for (unsigned i = 0; i < LG110_DRAW_WORDS; ++i)
            CHECK(Cpu[0][i] == Draw.Ib[i]);
        for (unsigned i = LG110_DRAW_STORAGE / 4; i < BoBytes[0] / 4; ++i)
            CHECK(Cpu[0][i] == SENTINEL);
    }
    for (unsigned i = 0; i < BoBytes[1] / 4; ++i)
        if (i < DRAW_GUARD / 4 || i >= (DRAW_GUARD + TargetBytes) / 4)
            CHECK(Cpu[1][i] == SENTINEL);
    for (unsigned i = 0; i < BoBytes[2] / 4; ++i)
        CHECK(Cpu[2][i] == SENTINEL);
    const char *Name = !Pass ? "clear" : Invert ? Invert->Name :
                       Pass == 3 ? "premultiplied" : Pass == 2 ? "straight" : "rectangle";
    printf("GFX %s: %u initial mismatches, %u retries, %u/%u final mismatches, guards intact\n",
           Name, Initial, Retry, Bad, TargetBytes / 4);
    CHECK(!Bad);
}

static void CheckInvert(LG110_TILED_LAYOUT Layout)
{
    static const struct InvertCase Cases[] = {
        {"INV_DEST_COLOR", 0x78622351, 0x5d1f37b0},
        {"INV_SRC_COLOR", 0x78622511, 0x5d503c07},
        {"DWM Invert", 0x78622551, 0x5d6f73b7}
    };
    for (unsigned i = 0; i < sizeof(Cases) / sizeof(Cases[0]); ++i)
    {
        CheckDraw(0, Layout, &Cases[i]);
        CheckDraw(1, Layout, &Cases[i]);
    }
    puts("PASS: LG110 slot40 inverse color candidates and DWM Invert with destination alpha preserved");
}

#ifdef LG110_AOSC_TEXTURE
#define TEX_SIDE 128u
#define TEX_BYTES (TEX_SIDE * TEX_SIDE * 4)

static uint32_t Texel(unsigned X, unsigned Y)
{
    return ((8u + ((X ^ Y) & 7u)) << 28) | (((3 * X + 5 * Y) & 15u) << 20) |
           ((Y & 15u) << 12) | ((X & 15u) << 4);
}

static uint32_t ExpectedTexture(unsigned X, unsigned Y, unsigned Filter, unsigned Left, unsigned Top,
                                unsigned Width, unsigned Height, uint32_t (*Read)(unsigned, unsigned))
{
    unsigned U = Left + X / 2, V = Top + Y / 2;
    unsigned S = (X && X < 2 * Width - 1) ? Left + (X - 1) / 2 + (X & 1) : U;
    unsigned T = (Y && Y < 2 * Height - 1) ? Top + (Y - 1) / 2 + (Y & 1) : V;
    uint32_t Center = Read(U, V);
    if (Filter == LG110_TEXTURE_POINT)
        return Center;
    /* At 2x magnification each axis weights the nearer texel 3:1. Channels are multiples of 16. */
    return (Center >> 4) * 9 + ((Read(S, V) >> 4) + (Read(U, T) >> 4)) * 3 + (Read(S, T) >> 4);
}

enum TexturePass
{
    Standard, Horizontal5, Vertical3, MirrorX, MirrorY, PlainWindow, RoundedWindow,
    KeySrgb, KeyPremultiplied, FrameOpaque, FrameStraight, PanelGlass,
    BorderStrip, BorderEllipse, BorderSquare, BorderUnit, BorderThin,
    TopFirst, TopMiddle, TopLast, BottomFirst, BottomMiddle, BottomLast,
    ShadowTable, ShadowClip, ShadowCorners,
    KawaseReduce, KawaseDown, KawaseUp, KawaseFinal,
    MaterialMica, MaterialGlass, MaterialNormal,
    VisualPremul, VisualRounded, VisualDouble, VisualOpaque, VisualStraight, VisualBrush, VisualBlur,
    BgraControl, BgrxSource
};
enum { FilterX = 37, FilterY = 27, CropX = 13, CropY = 7, CropSide = 64 };
enum { MirrorWidth = 32, MirrorHeight = 16 };

static uint32_t FloatBits(float Value)
{
    uint32_t Bits;
    memcpy(&Bits, &Value, sizeof(Bits));
    return Bits;
}

static void SetCrop(LG110_TEXTURE_RECT *Rect, unsigned Width, unsigned Height)
{
    const float Crop[] = {
        (float)Width / TEX_SIDE, (float)Height / TEX_SIDE, (float)CropX / TEX_SIDE, (float)CropY / TEX_SIDE,
        (CropX + 0.5f) / TEX_SIDE, (CropY + 0.5f) / TEX_SIDE,
        (CropX + Width - 0.5f) / TEX_SIDE, (CropY + Height - 0.5f) / TEX_SIDE
    };
    memcpy(Rect->Crop, Crop, sizeof(Crop));
}

static void SetFilter(LG110_TEXTURE_RECT *Rect, enum TexturePass Pass)
{
    int Mirror = Pass == MirrorX || Pass == MirrorY;
    unsigned Width = Mirror ? MirrorWidth : CropSide, Height = Mirror ? MirrorHeight : CropSide;
    LG110_FILTER_KERNEL *Kernel = &Rect->Kernel;
    Rect->Destination = (LG110_TEX_BOX){FilterX, FilterY, FilterX + Width, FilterY + Height};
    SetCrop(Rect, Width, Height);
    Kernel->Pairs[0].Weight = FloatBits(0.25f);
    if (Mirror)
    {
        unsigned Axis = Pass == MirrorY;
        Kernel->Mirror = Axis ? LG110_MIRROR_Y : LG110_MIRROR_X;
        Kernel->Count = 3;
        Kernel->Center = FloatBits(0.25f);
        Kernel->Pairs[0].Step[Axis] = FloatBits(3.25f / TEX_SIDE);
        Kernel->Pairs[1].Step[Axis] = FloatBits((2 * (Axis ? Height : Width) + 5.5f) / TEX_SIDE);
        Kernel->Pairs[1].Weight = FloatBits(0.125f);
        return;
    }
    Kernel->Count = Pass == Horizontal5 ? 3 : 2;
    Kernel->Center = FloatBits(Pass == Horizontal5 ? 0.375f : 0.5f);
    if (Pass == Horizontal5)
    {
        Kernel->Pairs[0].Step[0] = FloatBits(1.f / TEX_SIDE);
        Kernel->Pairs[1].Step[0] = FloatBits(2.f / TEX_SIDE);
        Kernel->Pairs[1].Weight = FloatBits(0.0625f);
    }
    else
        Kernel->Pairs[0].Step[1] = FloatBits(1.25f / TEX_SIDE);
}

static uint32_t ExpectedMirror(unsigned X, unsigned Y, enum TexturePass Pass)
{
    int Vertical = Pass == MirrorY;
    int Size = Vertical ? MirrorHeight : MirrorWidth;
    int Offsets[] = {3, 4, 2 * Size + 5, 2 * Size + 6};
    uint32_t Result;
    if (X < FilterX || X >= FilterX + MirrorWidth || Y < FilterY || Y >= FilterY + MirrorHeight)
        return SENTINEL;
    X -= FilterX;
    Y -= FilterY;
    Result = (Texel(CropX + X, CropY + Y) >> 4) * 4;
    /* Linear taps at 3.25 and one period + 5.5 expand to weights (3,1) and (1,1) in sixteenths. */
    for (int Sign = -1; Sign <= 1; Sign += 2)
        for (unsigned i = 0; i < 4; ++i)
        {
            int Tap = (int)(Vertical ? Y : X) + Sign * Offsets[i];
            int Phase = abs(2 * Tap + 1) % (4 * Size);
            unsigned Edge = (Phase > 2 * Size ? 4 * Size - Phase : Phase) / 2;
            unsigned U = CropX + (Vertical ? X : Edge);
            unsigned V = CropY + (Vertical ? Edge : Y);
            Result += (Texel(U, V) >> 4) * (i ? 1 : 3);
        }
    return Result;
}

static uint32_t ExpectedFilter(unsigned X, unsigned Y, enum TexturePass Pass)
{
    /* Linear sampling at +/-1.25 folds the two outer texels on each side into one fetch. */
    static const unsigned Horizontal[] = {1, 4, 6, 4, 1}, Vertical[] = {1, 3, 8, 3, 1};
    const unsigned *Weights = Pass == Horizontal5 ? Horizontal : Vertical;
    uint32_t Result = 0;
    if (X < FilterX || X >= FilterX + CropSide || Y < FilterY || Y >= FilterY + CropSide)
        return SENTINEL;
    X -= FilterX;
    Y -= FilterY;
    for (int i = 0; i < 5; ++i)
    {
        int Tap = (int)(Pass == Horizontal5 ? X : Y) + i - 2;
        unsigned Edge = Tap < 0 ? 0 : Tap >= CropSide ? CropSide - 1 : Tap;
        unsigned U = CropX + (Pass == Horizontal5 ? Edge : X);
        unsigned V = CropY + (Pass == Horizontal5 ? Y : Edge);
        Result += (Texel(U, V) >> 4) * Weights[i];
    }
    return Result;
}

static const float WindowShape[8] = {256, 128, -128, -64, 128, 64, 72, 64};
static const float PlainAlpha = 0.6f, RoundedAlpha = 0.8f;

static float RoundedCoverage(float X, float Y, float HalfWidth, float HalfHeight, float Rx, float Ry)
{
    if (HalfWidth <= 0 || HalfHeight <= 0)
        return 0;
    Rx = Rx > HalfWidth ? HalfWidth : Rx;
    Ry = Ry > HalfHeight ? HalfHeight : Ry;
    float Dx = fabsf(X) - HalfWidth, Dy = fabsf(Y) - HalfHeight;
    float Qx = Dx + Rx, Qy = Dy + Ry;
    float D = Dx > Dy ? Dx : Dy;
    if (Qx > 0 && Qy > 0 && Rx > 1e-4f && Ry > 1e-4f)
    {
        float U = Qx / Rx, V = Qy / Ry;
        float K0 = sqrtf(U * U + V * V);
        U /= Rx;
        V /= Ry;
        float K1 = sqrtf(U * U + V * V);
        D = K0 * (K0 - 1) / (K1 > 1e-4f ? K1 : 1e-4f);
    }
    return D >= 0.5f ? 0 : D <= -0.5f ? 1 : 0.5f - D;
}

static float WindowCoverage(unsigned X, unsigned Y)
{
    const float *C = WindowShape;
    return RoundedCoverage((X + 0.5f) / 256 * C[0] + C[2], (Y + 0.5f) / 256 * C[1] + C[3],
                           C[4], C[5], C[6], C[7]);
}

static uint32_t WindowPixel(uint32_t Sample, float Alpha)
{
    uint32_t Result = (uint32_t)(255 * Alpha + 0.5f) << 24;
    for (unsigned Shift = 0; Shift < 24; Shift += 8)
        Result |= (uint32_t)(((Sample >> Shift) & 255) * Alpha + 0.5f) << Shift;
    return Result;
}

static uint32_t SrgbRgb(uint32_t Pixel)
{
    static const unsigned Srgb[] = {0, 71, 99, 120, 137, 152, 165, 177, 188, 198, 208, 216, 225, 233, 241, 248};
    return (Srgb[(Pixel >> 20) & 15] << 16) | (Srgb[(Pixel >> 12) & 15] << 8) | Srgb[(Pixel >> 4) & 15];
}

static uint32_t KawaseTexel(unsigned X, unsigned Y)
{
    /* Multiples of 64 between levels keep quarter-texel bilinear samples away from UNORM ties. */
    return (Texel(X, Y) & 0xffc00000u) | 0x00300020u | (Y & 16 ? 0xc000u : 0) | (X & 16 ? 0xc0u : 0);
}

static uint32_t PremulTexel(unsigned X, unsigned Y)
{
    unsigned Level = 16 * ((X + 5 * Y) % 6);
    return Level * (0x03000000u | (((3 * X + Y) & 3) << 16) | ((Y & 3) << 8) | (X & 3));
}

static uint32_t SourcePixel(enum TexturePass Pass, unsigned X, unsigned Y)
{
    static const uint32_t Colors[] = {
        0x00000000, 0x00010000, 0x000450a0, 0x000050a0, 0x000428a0, 0x000450d0, 0x008050a0, 0x01000000,
        0x00204060, 0xb0204060, 0xc0214060, 0xb0203f60, 0xb0204061, 0x66324456, 0x67285748, 0xff496da1
    };
    if (Pass >= KawaseReduce && Pass <= KawaseFinal)
        return KawaseTexel(X, Y);
    if (Pass >= VisualPremul && Pass <= VisualDouble)
        return PremulTexel(X, Y);
    if (Pass == BgraControl || Pass == BgrxSource)
        return (Texel(X, Y) & 0x00ffffffu) | (((Y * TEX_SIDE + X) & 255u) << 24);
    if (Pass == KeyPremultiplied || Pass == FrameOpaque || Pass == FrameStraight || Pass == PanelGlass)
    {
        uint32_t Pixel = Colors[(X + 3 * Y) & 15];
        return Pass == KeyPremultiplied ? Pixel | 0xe0000000u : Pixel;
    }
    return Texel(X, Y);
}

static const uint32_t FrameBrush = 0xb42d5a78, GlassBrush = 0x0450a0, GlassTint = 0x3864c8;
static const uint32_t SourceKey = 0x204060, EncodedKey = 0xe19847;

static void SetRgb(uint32_t *Rgb, uint32_t Color)
{
    for (unsigned i = 0; i < 3; ++i)
        Rgb[i] = FloatBits(((Color >> (16 - 8 * i)) & 255) / 255.f);
}

struct BorderCase
{
    unsigned Width, Height, Radius, SkipLeft, Rows, Discarded, Partial;
};

static const struct BorderCase Borders[] = {
    [BorderStrip - BorderStrip] = {128, 96, 14, 32, 16, 1411, 41},
    [BorderEllipse - BorderStrip] = {64, 16, 16, 0, 16, 808, 152},
    [BorderSquare - BorderStrip] = {32, 24, 0, 0, 24, 660, 0},
    [BorderUnit - BorderStrip] = {24, 6, 1, 0, 6, 88, 4},
    [BorderThin - BorderStrip] = {32, 2, 8, 0, 2, 0, 32}
};

static void SetBorder(LG110_TEXTURE_RECT *Rect, const struct BorderCase *B)
{
    const float Left = -47, Top = 23;
    const float Screen[] = {Left + B->SkipLeft, Top, Left + B->Width, Top + B->Rows};
    Rect->Destination = (LG110_TEX_BOX){FilterX, FilterY, FilterX + B->Width - B->SkipLeft, FilterY + B->Rows};
    Rect->SourceWidth = Rect->SourceHeight = Rect->SourcePitchBytes = 0;
    Rect->NormalizedSource = 1;
    memcpy(&Rect->Source, Screen, sizeof(Screen));
    Rect->AlphaBits = FloatBits(0.8f);
    Rect->Style.Mode = LG110_WINDOW_BORDER;
    SetRgb(Rect->Style.Brush, 0xcd5528);
    Rect->Style.Brush[3] = FloatBits(B->Radius ? 0.78f : 1.f);
    Rect->Blend = B->Radius ? LG110_TEXTURE_OPAQUE : LG110_TEXTURE_PREMULTIPLIED;
    for (unsigned i = 0; i < 2; ++i)
    {
        float Half = (i ? B->Height : B->Width) * 0.5f;
        float Radius = B->Radius < Half ? B->Radius : Half;
        Rect->Coverage[i] = FloatBits(1);
        Rect->Coverage[2 + i] = FloatBits(-(i ? Top : Left));
        Rect->Coverage[4 + i] = FloatBits(Half);
        Rect->Coverage[6 + i] = FloatBits(Radius);
        if (B->Width > 2 && B->Height > 2)
        {
            Rect->Style.Inner[i] = FloatBits(Half - 1);
            Rect->Style.Inner[2 + i] = FloatBits(Radius > 1 ? Radius - 1 : 0);
        }
    }
}

static uint32_t ExpectedBorder(unsigned X, unsigned Y, const struct BorderCase *B,
                               unsigned *Discarded, unsigned *Partial)
{
    X -= FilterX;
    Y -= FilterY;
    if (X >= B->Width - B->SkipLeft || Y >= B->Rows)
        return SENTINEL;
    float W = B->Width * 0.5f, H = B->Height * 0.5f;
    float Px = X + B->SkipLeft + 0.5f - W, Py = Y + 0.5f - H;
    float R = B->Radius, InnerR = R > 1 ? R - 1 : 0;
    float Ring = RoundedCoverage(Px, Py, W, H, R, R) - RoundedCoverage(Px, Py, W - 1, H - 1, InnerR, InnerR);
    if (Ring <= 0)
    {
        ++*Discarded;
        return SENTINEL;
    }
    *Partial += Ring < 1;
    /* The square pass blends at 4/5 opacity; each sentinel channel is divisible by five. */
    if (!B->Radius)
        return WindowPixel(0xcd5528, 0.8f) + SENTINEL / 5;
    return WindowPixel(0xcd5528, 0.78f * 0.8f * Ring);
}

static void SetComposite(LG110_TEXTURE_RECT *Rect, enum TexturePass Pass)
{
    LG110_WINDOW_STYLE *Style = &Rect->Style;
    Rect->Destination = (LG110_TEX_BOX){FilterX, FilterY, FilterX + TEX_SIDE, FilterY + TEX_SIDE};
    Rect->AlphaBits = FloatBits(Pass == KeySrgb ? 1.f : 0.8f);
    Style->Mode = Pass == KeyPremultiplied ? LG110_WINDOW_PREMULTIPLIED : Pass == PanelGlass ? LG110_WINDOW_GLASS :
                  Pass == FrameStraight ? LG110_WINDOW_STRAIGHT : LG110_WINDOW_OPAQUE;
    Style->Srgb = Pass == KeySrgb;
    Style->Keyed = Pass == KeySrgb || Pass == KeyPremultiplied || Pass == FrameStraight;
    if (Style->Keyed)
        SetRgb(Style->Key, Style->Srgb ? EncodedKey : SourceKey);
    if (Pass == FrameOpaque || Pass == FrameStraight)
    {
        const float Interior[] = {49, 20.5f, 193, 100.5f};
        const float Client[] = {17, Pass == FrameOpaque ? 0.5f : 6.5f, 229, 110.5f};
        Style->Frame = 1;
        Style->Size[0] = FloatBits(256);
        Style->Size[1] = FloatBits(128);
        memcpy(Style->Interior, Interior, sizeof(Interior));
        memcpy(Style->Client, Client, sizeof(Client));
        SetRgb(Style->Brush, FrameBrush);
        Style->Brush[3] = FloatBits((FrameBrush >> 24) / 255.f);
    }
    if (Pass == PanelGlass)
    {
        SetRgb(Style->Brush, GlassBrush);
        SetRgb(Style->Tint, GlassTint);
        Style->Opacity = FloatBits(0.4f);
    }
}

static double GlassWeight(uint32_t Pixel)
{
    unsigned A = Pixel >> 24;
    double Weight = 1;
    if (A)
        return A <= 102 ? 1 : (255 - A) / 153.0;
    for (unsigned Shift = 0; Shift < 24; Shift += 8)
    {
        int S = (Pixel >> Shift) & 255, B = (GlassBrush >> Shift) & 255;
        int Edge = S >= B ? 255 - B : B;
        if (Edge > 7)
        {
            double W = 1 - (double)abs(S - B) / Edge;
            if (W < Weight)
                Weight = W;
        }
    }
    return Weight;
}

static uint32_t ExpectedComposite(unsigned X, unsigned Y, enum TexturePass Pass, unsigned *Discarded)
{
    X -= FilterX;
    Y -= FilterY;
    if (X >= TEX_SIDE || Y >= TEX_SIDE)
        return SENTINEL;
    uint32_t Pixel = SourcePixel(Pass, X, Y), Rgb = Pixel & 0xffffffu;
    if (Pass == KeySrgb)
        Rgb = SrgbRgb(Pixel);
    if ((Pass == KeySrgb && Rgb == EncodedKey) ||
        ((Pass == KeyPremultiplied || Pass == FrameStraight) && Rgb == SourceKey))
    {
        ++*Discarded;
        return SENTINEL;
    }
    if (Pass == KeySrgb)
        return 0xff000000u | Rgb;
    int Interior = X >= 24 && X < 96 && Y >= 20 && Y < 100;
    int Client = X >= 8 && X < 114 && Y >= 6 && Y < 110;
    int Frame = !Interior && (Pass == FrameOpaque || (Pass == FrameStraight && Client));
    unsigned A = Pixel >> 24;
    if (Frame && !A && Rgb)
        A = 255;
    double Weight = Pass == PanelGlass ? GlassWeight(Pixel) : 0;
    uint32_t Result = 0;
    for (unsigned Shift = 0; Shift <= 24; Shift += 8)
    {
        double Value = Shift == 24 ? A : (Pixel >> Shift) & 255;
        if (Frame)
            Value += ((FrameBrush >> Shift) & 255) * (1 - A / 255.0);
        else if (Pass == PanelGlass)
            Value = Shift == 24 ? 255 - 153 * Weight :
                    Value + (0.4 * ((GlassTint >> Shift) & 255) - ((GlassBrush >> Shift) & 255)) * Weight;
        else if (Pass == FrameStraight && Shift != 24)
            Value *= A / 255.0;
        else if (Pass == FrameOpaque && Shift == 24)
            Value = 255;
        Value *= 0.8;
        Result |= (uint32_t)(Value < 0 ? 0 : Value > 255 ? 255 : Value + 0.5) << Shift;
    }
    return Result;
}

enum { ProgressiveHeight = 125, Fifth = ProgressiveHeight / 5 };

struct ProgressiveCase
{
    unsigned Bottom, Layer;
    LG110_TEX_BOX Clip;
};

static const struct ProgressiveCase ProgressiveCases[] = {
    [TopFirst - TopFirst] = {0, 0, {0, 0, 128, 128}},
    [TopMiddle - TopFirst] = {0, 2, {5, 13, 119, 116}},
    [TopLast - TopFirst] = {0, 4, {0, 0, 128, 39}},
    [BottomFirst - TopFirst] = {1, 0, {0, 0, 128, 128}},
    [BottomMiddle - TopFirst] = {1, 2, {5, 13, 119, 116}},
    [BottomLast - TopFirst] = {1, 4, {0, 89, 128, 128}}
};

static void SetProgressive(LG110_TEXTURE_RECT *Rect, const struct ProgressiveCase *P)
{
    const LG110_TEX_BOX *C = &P->Clip;
    const float Span = 2 * CropSide;
    Rect->Destination = (LG110_TEX_BOX){FilterX + C->Left, FilterY + C->Top, FilterX + C->Right, FilterY + C->Bottom};
    Rect->NormalizedSource = 1;
    Rect->Source = (LG110_TEX_BOX){FloatBits(C->Left / Span), FloatBits(C->Top / Span),
                                   FloatBits(C->Right / Span), FloatBits(C->Bottom / Span)};
    SetCrop(Rect, CropSide, CropSide);
    Rect->Style.Mode = LG110_WINDOW_PROGRESSIVE;
    Rect->Style.Progressive = (LG110_PROGRESSIVE){FloatBits(FilterY), FloatBits(Span), FloatBits(-FilterY - 1.5f),
                                                  FloatBits(ProgressiveHeight), P->Bottom, P->Layer};
}

static uint32_t ExpectedProgressive(unsigned X, unsigned Y, const struct ProgressiveCase *P)
{
    const LG110_TEX_BOX *C = &P->Clip;
    X -= FilterX;
    Y -= FilterY;
    if (X < C->Left || X >= C->Right || Y < C->Top || Y >= C->Bottom)
        return SENTINEL;
    /* Pixel centers plus capture offset give integral rows and exact fifths of 25 rows, avoiding UNORM ties. */
    int Row = (int)Y - 1;
    int Directed = P->Bottom ? Row : ProgressiveHeight - Row;
    int Rise = Directed - Fifth * (int)P->Layer, Fall = 3 * Fifth - Rise;
    int Weight = P->Layer < 3 && Fall < Rise ? Fall : Rise;
    float Alpha = Weight <= 0 ? 0 : Weight >= Fifth ? 1 : (float)Weight / Fifth;
    return WindowPixel(ExpectedTexture(X, Y, LG110_TEXTURE_LINEAR, CropX, CropY, CropSide, CropSide, Texel), Alpha);
}

enum { ShadowWidth = 64, ShadowLeft = 12, ShadowTop = 14, ShadowHalfX = 20, ShadowHalfY = 15 };

struct ShadowCase
{
    LG110_TEX_BOX Clip;
    unsigned PitchBytes, Radius;
};

static const struct ShadowCase Shadows[] = {
    [ShadowTable - ShadowTable] = {{0, 0, 64, 64}, 512, 0},
    [ShadowClip - ShadowTable] = {{7, 5, 64, 61}, 1024, 0},
    [ShadowCorners - ShadowTable] = {{7, 5, 64, 61}, 1024, 9}
};

static void SetShadow(LG110_TEXTURE_RECT *Rect, const struct ShadowCase *S)
{
    const LG110_TEX_BOX *C = &S->Clip;
    const float Left = -17, Top = 33;
    LG110_SHADOW *Shadow = &Rect->Style.Shadow;
    CHECK(C->Left < C->Right && C->Right <= ShadowWidth && C->Top < C->Bottom && C->Bottom <= ShadowWidth);
    Rect->SourceWidth = ShadowWidth;
    Rect->SourceHeight = 2;
    Rect->SourcePitchBytes = S->PitchBytes;
    Rect->Destination = (LG110_TEX_BOX){FilterX, FilterY, FilterX + C->Right - C->Left, FilterY + C->Bottom - C->Top};
    Rect->NormalizedSource = 1;
    Rect->Source = (LG110_TEX_BOX){FloatBits(Left + C->Left), FloatBits(Top + C->Top),
                                   FloatBits(Left + C->Right), FloatBits(Top + C->Bottom)};
    Rect->Style.Mode = LG110_WINDOW_SHADOW;
    Shadow->Client[0] = FloatBits(Left);
    Shadow->Client[1] = FloatBits(Top);
    if (S->Radius)
    {
        Shadow->Capture[0] = FloatBits(Left + ShadowLeft);
        Shadow->Capture[1] = FloatBits(Top + ShadowTop);
        Shadow->Half[0] = FloatBits(ShadowHalfX);
        Shadow->Half[1] = FloatBits(ShadowHalfY);
        Shadow->Radius = FloatBits(S->Radius);
    }
}

static unsigned ShadowWeight(unsigned Row, unsigned Index, unsigned Layer)
{
    /* Isolate each channel before mixing both; the two ramps avoid an alpha of 128/256 (UNORM tie). */
    static const unsigned Columns[][2] = {
        {256, 0}, {0, 256}, {0, 0}, {256, 256}, {217, 93}, {33, 197}, {91, 253}, {255, 27}
    };
    if (Row)
        return (255 + Index * (Layer ? 163 : 41)) & 255;
    return Columns[(Index ^ (Index >> 3)) & 7][Layer];
}

static uint32_t SourceWord(enum TexturePass Pass, const struct ShadowCase *Shadow, unsigned Index)
{
    if (!Shadow)
        return SourcePixel(Pass, Index % TEX_SIDE, Index / TEX_SIDE);
    unsigned Pitch = Shadow->PitchBytes / 4, Row = Index / Pitch, Column = Index % Pitch / 2;
    if (Row >= 2 || Column >= ShadowWidth)
        return SENTINEL;
    return FloatBits(ShadowWeight(Row, Column, Index & 1));
}

static uint32_t ExpectedShadow(unsigned X, unsigned Y, const struct ShadowCase *S, unsigned *Discarded)
{
    const LG110_TEX_BOX *C = &S->Clip;
    X -= FilterX;
    Y -= FilterY;
    if (X >= C->Right - C->Left || Y >= C->Bottom - C->Top)
        return SENTINEL;
    X += C->Left;
    Y += C->Top;
    if (S->Radius)
    {
        int Radius = S->Radius;
        int Dx = abs(2 * ((int)X - ShadowLeft - ShadowHalfX) + 1) - 2 * (ShadowHalfX - Radius);
        int Dy = abs(2 * ((int)Y - ShadowTop - ShadowHalfY) + 1) - 2 * (ShadowHalfY - Radius);
        int Distance2 = (Dx > 0 ? Dx * Dx : 0) + (Dy > 0 ? Dy * Dy : 0);
        if (Distance2 <= (2 * Radius - 1) * (2 * Radius - 1))
        {
            ++*Discarded;
            return SENTINEL;
        }
    }
    unsigned Wide = ShadowWeight(0, X, 0) * ShadowWeight(1, Y, 0) / 256;
    unsigned Tight = ShadowWeight(0, X, 1) * ShadowWeight(1, Y, 1) / 256;
    unsigned Alpha = Wide + Tight - Wide * Tight / 256;
    if (Alpha > 255)
        Alpha = 255;
    return ((Alpha * 255 + 128) / 256) << 24;
}

enum { KawaseWidth = 32, KawaseHeight = 16, NoiseX = 501, NoiseY = 509, NoiseScale = 2 };

struct KawaseTap
{
    int X, Y, Weight;
};

struct KawaseCase
{
    unsigned Width, Height;
    LG110_TEX_BOX Clip;
    const struct KawaseTap *Taps;
    unsigned Count, Divisor;
};

static const struct KawaseTap ReduceTaps[] = {{-1, -1, 1}, {1, -1, 1}, {-1, 1, 1}, {1, 1, 1}};
static const struct KawaseTap DownTaps[] = {{0, 0, 4}, {-4, -4, 1}, {4, 4, 1}, {4, -4, 1}, {-4, 4, 1}};
static const struct KawaseTap UpTaps[] = {
    {-8, 0, 1}, {-4, 4, 2}, {0, 8, 1}, {4, 4, 2}, {8, 0, 1}, {4, -4, 2}, {0, -8, 1}, {-4, -4, 2}
};
static const struct KawaseCase KawaseCases[] = {
    [KawaseReduce - KawaseReduce] = {8, 4, {0, 0, 8, 4}, ReduceTaps, 4, 4},
    [KawaseDown - KawaseReduce] = {16, 8, {0, 0, 16, 8}, DownTaps, 5, 8},
    [KawaseUp - KawaseReduce] = {64, 32, {0, 0, 64, 32}, UpTaps, 8, 12},
    [KawaseFinal - KawaseReduce] = {64, 32, {3, 5, 62, 31}, UpTaps, 8, 12}
};

static void SetKawase(LG110_TEXTURE_RECT *Rect, const struct KawaseCase *K, int Final)
{
    const LG110_TEX_BOX *C = &K->Clip;
    Rect->Destination = (LG110_TEX_BOX){FilterX + C->Left, FilterY + C->Top, FilterX + C->Right, FilterY + C->Bottom};
    Rect->NormalizedSource = 1;
    Rect->Source = (LG110_TEX_BOX){FloatBits((float)C->Left / K->Width), FloatBits((float)C->Top / K->Height),
                                   FloatBits((float)C->Right / K->Width), FloatBits((float)C->Bottom / K->Height)};
    SetCrop(Rect, KawaseWidth, KawaseHeight);
    Rect->Style.Mode = LG110_WINDOW_KAWASE;
    Rect->Kernel.Count = K->Count;
    for (unsigned i = 0; i < K->Count; ++i)
    {
        Rect->Kernel.Pairs[i].Step[0] = FloatBits((float)K->Taps[i].X / TEX_SIDE);
        Rect->Kernel.Pairs[i].Step[1] = FloatBits((float)K->Taps[i].Y / TEX_SIDE);
        Rect->Kernel.Pairs[i].Weight = FloatBits((float)K->Taps[i].Weight / K->Divisor);
    }
    if (Final)
        Rect->Style.Kawase = (LG110_KAWASE){{FloatBits(NoiseX), FloatBits(NoiseY)},
                                           {FloatBits(K->Width), FloatBits(K->Height)},
                                           FloatBits(NoiseScale), FloatBits(1.5f), 5};
}

static unsigned KawaseNoise(unsigned X, unsigned Y)
{
    uint32_t Hash = (((X + NoiseX) / NoiseScale) & 255) | ((((Y + NoiseY) / NoiseScale) & 255) << 8);
    Hash = (Hash ^ (Hash >> 7)) * 0x9e3779b1u;
    Hash = (Hash ^ (Hash >> 15)) * 0x85ebca77u;
    return (Hash ^ (Hash >> 13)) % 5;
}

static uint32_t ExpectedKawase(unsigned X, unsigned Y, const struct KawaseCase *K, int Final)
{
    const LG110_TEX_BOX *C = &K->Clip;
    int Sum[3] = {0};
    X -= FilterX;
    Y -= FilterY;
    if (X < C->Left || X >= C->Right || Y < C->Top || Y >= C->Bottom)
        return SENTINEL;
    int U = (int)((4 * X + 2) * KawaseWidth / K->Width) - 2;
    int V = (int)((4 * Y + 2) * KawaseHeight / K->Height) - 2;
    for (unsigned i = 0; i < K->Count; ++i)
    {
        int S = U + 4 * K->Taps[i].X, T = V + 4 * K->Taps[i].Y;
        S = S < 0 ? 0 : S > 4 * (KawaseWidth - 1) ? 4 * (KawaseWidth - 1) : S;
        T = T < 0 ? 0 : T > 4 * (KawaseHeight - 1) ? 4 * (KawaseHeight - 1) : T;
        for (int j = 0; j < 2; ++j)
            for (int k = 0; k < 2; ++k)
            {
                uint32_t Pixel = KawaseTexel(CropX + S / 4 + k, CropY + T / 4 + j);
                int Weight = K->Taps[i].Weight * (k ? S % 4 : 4 - S % 4) * (j ? T % 4 : 4 - T % 4);
                for (unsigned c = 0; c < 3; ++c)
                    Sum[c] += (int)((Pixel >> (8 * c)) & 255) * Weight;
            }
    }
    int Luma = 722 * Sum[0] + 7152 * Sum[1] + 2126 * Sum[2];
    int Divisor = 16 * K->Divisor * (Final ? 20000 : 1);
    unsigned Noise = Final ? KawaseNoise(X, Y) : 0;
    uint32_t Result = 0xff000000u;
    for (unsigned c = 0; c < 3; ++c)
    {
        int Value = Final ? 30000 * Sum[c] - Luma : Sum[c];
        unsigned Byte = (Value > 0 ? (Value + Divisor / 2) / Divisor : 0) + Noise;
        Result |= (Byte > 255 ? 255 : Byte) << (8 * c);
    }
    return Result;
}

static const float MaterialBrush[] = {0.875f, 0.1875f, 0.5625f, 0.375f};

static void SetMaterial(LG110_TEXTURE_RECT *Rect, enum TexturePass Pass)
{
    const float Client[] = {88, 143, 87, 79};
    const float Extra[] = {Pass == MaterialMica ? 0.75f : 0, 1.5f, 0.25f, 0.8f};
    Rect->AlphaBits = FloatBits(0.75f);
    Rect->Blend = LG110_TEXTURE_PREMULTIPLIED;
    Rect->Style.Mode = LG110_WINDOW_BACKDROP;
    memcpy(Rect->Style.Client, Client, sizeof(Client));
    memcpy(Rect->Style.Brush, MaterialBrush, sizeof(MaterialBrush));
    Rect->Style.Backdrop.Radius = FloatBits(18);
    Rect->Style.Backdrop.Glass = Pass == MaterialGlass;
    memcpy(Rect->Style.Backdrop.Extra, Extra, sizeof(Extra));
}

static double MaterialLum(const double *Rgb)
{
    return 0.3 * Rgb[0] + 0.59 * Rgb[1] + 0.11 * Rgb[2];
}

static void MaterialSetLum(double *Rgb, double Lum)
{
    double Center = MaterialLum(Rgb), Scale = 1;
    for (unsigned i = 0; i < 3; ++i)
    {
        double Delta = Rgb[i] - Center;
        if (Lum + Delta * Scale < 0)
            Scale = -Lum / Delta;
        else if (Lum + Delta * Scale > 1)
            Scale = (1 - Lum) / Delta;
    }
    for (unsigned i = 0; i < 3; ++i)
        Rgb[i] = Lum + (Rgb[i] - Center) * Scale;
}

static uint32_t ExpectedMaterial(unsigned X, unsigned Y, enum TexturePass Pass, unsigned *Partial)
{
    float Coverage = RoundedCoverage(X - 127.5f, Y - 122.5f, 105, 97, 18, 18);
    if (Coverage <= 0)
        return SENTINEL;
    *Partial += Coverage < 1;
    unsigned U = X < 32 ? 0 : X >= 160 ? 127 : X - 32;
    unsigned V = Y < 64 ? 0 : Y >= 160 ? 95 : Y - 64;
    uint32_t Sample = ExpectedTexture(U, V, LG110_TEXTURE_LINEAR, 0, 0, 64, 48, Texel);
    double Bg[3], Tint[3], Color[3];
    for (unsigned i = 0; i < 3; ++i)
    {
        Bg[i] = ((Sample >> (16 - 8 * i)) & 255) / 255.0;
        Tint[i] = MaterialBrush[i];
    }
    if (Pass == MaterialMica)
    {
        memcpy(Color, Bg, sizeof(Color));
        MaterialSetLum(Color, MaterialLum(Tint));
        for (unsigned i = 0; i < 3; ++i)
            Color[i] = 0.25 * Bg[i] + 0.75 * Color[i];
        MaterialSetLum(Tint, MaterialLum(Color));
    }
    else
    {
        double Luma = Pass == MaterialGlass ? 0.213 * Bg[0] + 0.715 * Bg[1] + 0.072 * Bg[2] :
                                             0.299 * Bg[0] + 0.587 * Bg[1] + 0.114 * Bg[2];
        for (unsigned i = 0; i < 3; ++i)
        {
            double Saturated = 1.5 * Bg[i] - 0.5 * Luma;
            Color[i] = 0.75 * (Saturated < 0 ? 0 : Saturated > 1 ? 1 : Saturated) + 0.25 * Luma;
        }
    }
    double Opacity = 0.75 * 0.8 * Coverage;
    uint32_t Result = 0;
    for (unsigned i = 0; i < 4; ++i)
    {
        unsigned Shift = i == 3 ? 24 : 16 - 8 * i;
        double Source = i == 3 ? 1 : Color[i] + (Tint[i] - Color[i]) * MaterialBrush[3];
        double Dest = (SENTINEL >> Shift) & 255;
        Result |= (uint32_t)(255 * Source * Opacity + Dest * (1 - Opacity) + 0.5) << Shift;
    }
    return Result;
}

struct VisualCase
{
    unsigned Mode, Planes, Host, Filter, Srgb, Discarded, Partial;
};

static const struct VisualCase Visuals[] = {
    [VisualPremul - VisualPremul] = {LG110_WINDOW_PREMULTIPLIED, 0, 0, LG110_TEXTURE_LINEAR, 0, 0, 0},
    [VisualRounded - VisualPremul] = {LG110_WINDOW_PREMULTIPLIED, 1, 0, LG110_TEXTURE_LINEAR, 0, 4435, 116},
    [VisualDouble - VisualPremul] = {LG110_WINDOW_PREMULTIPLIED, 2, 0, LG110_TEXTURE_LINEAR, 0, 6185, 283},
    [VisualOpaque - VisualPremul] = {LG110_WINDOW_OPAQUE, 0, 1, LG110_TEXTURE_POINT, 0, 4240, 108},
    [VisualStraight - VisualPremul] = {LG110_WINDOW_STRAIGHT, 1, 0, LG110_TEXTURE_POINT, 1, 4435, 116},
    [VisualBrush - VisualPremul] = {LG110_VISUAL_BRUSH, 2, 0, LG110_TEXTURE_LINEAR, 0, 6185, 283},
    [VisualBlur - VisualPremul] = {LG110_VISUAL_BLUR, 1, 1, LG110_TEXTURE_LINEAR, 0, 4762, 117}
};

static const float VisualRadii[2][2][4] = {
    {{9, 23, 14, 30}, {19, 8, 27, 17}},
    {{21, 12, 8, 17}, {13, 22, 16, 10}}
};

static void SetVisual(LG110_TEXTURE_RECT *Rect, const struct VisualCase *Case)
{
    const float Matrix[][3][3] = {
        {{1, 0, 0}, {0, 1, 0}, {-69, -41, 1}},
        {{2, -0.25f, 1.f / 256}, {0.5f, 2, 0}, {-318.5f, -176.75f, 2 - 133.f / 256}}
    };
    LG110_VISUAL *V = &Rect->Style.Visual;
    Rect->Destination = (LG110_TEX_BOX){FilterX + 5, FilterY + 7, FilterX + 123, FilterY + 119};
    Rect->Source = (LG110_TEX_BOX){FloatBits(5.f / 128), FloatBits(7.f / 128),
                                   FloatBits(123.f / 128), FloatBits(119.f / 128)};
    Rect->NormalizedSource = 1;
    Rect->AlphaBits = FloatBits(0.75f);
    Rect->Blend = Case->Mode == LG110_VISUAL_BRUSH ? LG110_TEXTURE_OPAQUE : LG110_TEXTURE_PREMULTIPLIED;
    Rect->Style.Mode = LG110_WINDOW_VISUAL;
    Rect->Style.Srgb = Case->Srgb;
    V->Mode = Case->Mode;
    V->Origin[0] = FloatBits(69);
    V->Origin[1] = FloatBits(41);
    V->Span[0] = V->Span[1] = FloatBits(128);
    if (Case->Host)
    {
        const float Host[] = {131, 103, 31, 29};
        V->Radius = FloatBits(18);
        memcpy(V->Host, Host, sizeof(Host));
    }
    V->Count = Case->Planes;
    for (unsigned i = 0; i < V->Count; ++i)
    {
        LG110_CLIP_PLANE *C = &V->Clip[i];
        memcpy(C->Matrix, Matrix[i], sizeof(C->Matrix));
        C->Center[0] = FloatBits(i ? 0 : 65);
        C->Center[1] = FloatBits(i ? 0 : 64);
        C->Half[0] = FloatBits(i ? 43 : 50);
        C->Half[1] = FloatBits(i ? 42 : 45);
        memcpy(C->Radii, VisualRadii[i], sizeof(C->Radii));
    }
    if (Case->Mode == LG110_VISUAL_BRUSH || Case->Mode == LG110_VISUAL_BLUR)
        memcpy(Rect->Style.Brush, MaterialBrush, sizeof(MaterialBrush));
    else
        SetCrop(Rect, CropSide, CropSide);
    if (Case->Mode == LG110_VISUAL_BLUR)
    {
        const float Client[] = {85, 65, 1.f / 128, 1.f / 128};
        const float Extent[] = {0.5f, 0.5f, 39.5f / TEX_SIDE, 31.5f / TEX_SIDE};
        memcpy(Rect->Style.Client, Client, sizeof(Client));
        memcpy(Rect->Extent, Extent, sizeof(Extent));
        V->Saturation = FloatBits(1.5f);
    }
}

static float VisualCoverage(unsigned X, unsigned Y, const struct VisualCase *Case)
{
    float Dx = X - 63.5f, Dy = Y - 63.5f;
    float Coverage = Case->Host ? RoundedCoverage(Dx + 2, Dy + 2, 49, 47, 18, 18) : 1;
    for (unsigned i = 0; i < Case->Planes; ++i)
    {
        float W = 1 + Dx / 512;
        float Px = i ? (Dx + Dy / 4) / W : Dx - 1;
        float Py = i ? (Dy - Dx / 8) / W : Dy;
        unsigned Corner = (Py < 0 ? 0 : 2) + (Px < 0 ? 0 : 1);
        Coverage *= RoundedCoverage(Px, Py, i ? 43 : 50, i ? 42 : 45,
                                    VisualRadii[i][0][Corner], VisualRadii[i][1][Corner]);
    }
    return Coverage;
}

static uint32_t ExpectedVisual(unsigned X, unsigned Y, const struct VisualCase *Case,
                               unsigned *Discarded, unsigned *Partial)
{
    X -= FilterX;
    Y -= FilterY;
    if (X < 5 || X >= 123 || Y < 7 || Y >= 119)
        return SENTINEL;
    float Coverage = VisualCoverage(X, Y, Case);
    if (Coverage <= 0)
    {
        ++*Discarded;
        return SENTINEL;
    }
    *Partial += Coverage < 1;
    unsigned Mode = Case->Mode;
    double Opacity = 0.75 * Coverage, Alpha = Opacity, Rgb[3];
    if (Mode == LG110_VISUAL_BRUSH)
    {
        Alpha *= MaterialBrush[3];
        for (unsigned i = 0; i < 3; ++i)
            Rgb[i] = MaterialBrush[i] * Alpha;
    }
    else if (Mode == LG110_VISUAL_BLUR)
    {
        unsigned U = X < 16 ? 0 : X >= 96 ? 79 : X - 16;
        unsigned V = Y < 24 ? 0 : Y >= 88 ? 63 : Y - 24;
        uint32_t Sample = ExpectedTexture(U, V, LG110_TEXTURE_LINEAR, 0, 0, 40, 32, Texel);
        for (unsigned i = 0; i < 3; ++i)
            Rgb[i] = ((Sample >> (16 - 8 * i)) & 255) / 255.0;
        double Luma = 0.299 * Rgb[0] + 0.587 * Rgb[1] + 0.114 * Rgb[2];
        for (unsigned i = 0; i < 3; ++i)
        {
            double Value = 1.5 * Rgb[i] - 0.5 * Luma;
            Value = Value < 0 ? 0 : Value > 1 ? 1 : Value;
            Rgb[i] = (Value + (MaterialBrush[i] - Value) * MaterialBrush[3]) * Opacity;
        }
    }
    else
    {
        uint32_t Sample = ExpectedTexture(X, Y, Case->Filter, CropX, CropY, CropSide, CropSide,
                                          Mode == LG110_WINDOW_PREMULTIPLIED ? PremulTexel : Texel);
        if (Mode != LG110_WINDOW_OPAQUE)
            Alpha *= (Sample >> 24) / 255.0;
        if (Case->Srgb)
            Sample = SrgbRgb(Sample);
        for (unsigned i = 0; i < 3; ++i)
            Rgb[i] = ((Sample >> (16 - 8 * i)) & 255) / 255.0 * (Mode == LG110_WINDOW_STRAIGHT ? Alpha : Opacity);
    }
    uint32_t Result = 0;
    for (unsigned i = 0; i < 4; ++i)
    {
        unsigned Shift = i == 3 ? 24 : 16 - 8 * i;
        double Value = 255 * (i == 3 ? Alpha : Rgb[i]);
        if (Mode != LG110_VISUAL_BRUSH)
            Value += ((SENTINEL >> Shift) & 255) * (1 - Alpha);
        Result |= (uint32_t)(Value + 0.5) << Shift;
    }
    return Result;
}

static void CheckTexture(unsigned Filter, LG110_TILED_LAYOUT Layout, unsigned Alpha, int Extent, int Resolve,
                         enum TexturePass Pass)
{
    static uint32_t Packed[LG110_DRAW_STORAGE / 4];
    LG110_TEXTURE_RECT Rect = {
        .Target = Layout, .SourceWidth = TEX_SIDE, .SourceHeight = TEX_SIDE, .SourcePitchBytes = TEX_SIDE * 4,
        .Destination = {0, 0, 256, 256}, .Source = {0, 0, TEX_SIDE, TEX_SIDE},
        .Filter = Filter, .Blend = LG110_TEXTURE_OPAQUE, .AlphaSource = Alpha,
        .AlphaBits = Alpha == LG110_ALPHA_LITERAL ? 0x3ec00000u : 0, .Coverage = {0}, .Style = {0},
        .Bgrx8 = Pass == BgrxSource
    };
    unsigned Retry, Bad, Initial = 0, Discarded, Partial, WithinOne, Peak;
    int Material = Pass >= MaterialMica && Pass <= MaterialNormal;
    const struct VisualCase *Visual = Pass >= VisualPremul && Pass <= VisualBlur ? &Visuals[Pass - VisualPremul] : NULL;
    const struct BorderCase *Border = Pass >= BorderStrip && Pass <= BorderThin ? &Borders[Pass - BorderStrip] : NULL;
    const struct ProgressiveCase *Progressive = Pass >= TopFirst && Pass <= BottomLast ?
                                                &ProgressiveCases[Pass - TopFirst] : NULL;
    const struct ShadowCase *Shadow = Pass >= ShadowTable && Pass <= ShadowCorners ? &Shadows[Pass - ShadowTable] : NULL;
    const struct KawaseCase *Kawase = Pass >= KawaseReduce && Pass <= KawaseFinal ? &KawaseCases[Pass - KawaseReduce] : NULL;
    if (Pass == Horizontal5 || Pass == Vertical3 || Pass == MirrorX || Pass == MirrorY)
        SetFilter(&Rect, Pass);
    if (Pass == PlainWindow || Pass == RoundedWindow)
    {
        Rect.AlphaBits = FloatBits(Pass == RoundedWindow ? RoundedAlpha : PlainAlpha);
        if (Pass == RoundedWindow)
            memcpy(Rect.Coverage, WindowShape, sizeof(WindowShape));
    }
    else if (Border)
        SetBorder(&Rect, Border);
    else if (Progressive)
        SetProgressive(&Rect, Progressive);
    else if (Shadow)
        SetShadow(&Rect, Shadow);
    else if (Kawase)
        SetKawase(&Rect, Kawase, Pass == KawaseFinal);
    else if (Material)
        SetMaterial(&Rect, Pass);
    else if (Visual)
        SetVisual(&Rect, Visual);
    else if (Alpha == LG110_ALPHA_WINDOW)
        SetComposite(&Rect, Pass);
    if (Resolve)
        Rect.Destination = Rect.Source = (LG110_TEX_BOX){13, 7, 111, 106};
    if (Alpha == LG110_ALPHA_MODULATE)
    {
        const float Window[] = {64, 64, 13, 7, 1.f / TEX_SIDE, 1.f / TEX_SIDE};
        memcpy(Rect.Window, Window, sizeof(Window));
        Rect.AlphaBits = 0x3ec00000;
    }
    if (Alpha == LG110_ALPHA_SRGB)
    {
        const float Crop[] = {0.5f, 0.5f, 0.125f, 0.25f, 24.5f / TEX_SIDE, 40.5f / TEX_SIDE,
                              72.5f / TEX_SIDE, 88.5f / TEX_SIDE};
        memcpy(Rect.Crop, Crop, sizeof(Crop));
        Rect.AlphaBits = 0x3ec00000;
    }
    if (Alpha == LG110_ALPHA_BACKDROP || Material)
    {
        const float Screen[] = {-40, 20, 216, 276};
        const float Capture[] = {-8, 84, 1.f / 128, 1.f / 128};
        const float Limits[] = {0.5f, 0.5f, 63.5f / TEX_SIDE, 47.5f / TEX_SIDE};
        Rect.NormalizedSource = 1;
        memcpy(&Rect.Source, Screen, sizeof(Screen));
        memcpy(Rect.Capture, Capture, sizeof(Capture));
        memcpy(Rect.Extent, Limits, sizeof(Limits));
        if (!Material)
            Rect.AlphaBits = 0x3ec00000;
    }
    if (Extent)
    {
        const float Limits[] = {0.5f, 0.5f, 63.5f / TEX_SIDE, 47.5f / TEX_SIDE};
        memcpy(Rect.Extent, Limits, sizeof(Limits));
    }
    CHECK(Layout.Width == 2 * TEX_SIDE && Layout.Height == 2 * TEX_SIDE && Layout.PitchBytes == 1024);
    LG110_GPU_SPAN Source = Border ? (LG110_GPU_SPAN){0} : Span[2];
    CHECK(Lg110PackTextureRect(Packed, sizeof(Packed), Span[0], Span[1], Source, &Rect));
    if (Pass == BgraControl || Pass == BgrxSource)
    {
        uint32_t Swizzle = Packed[LG110_TEXTURE_IMAGE_OFFSET / 4 + 3];
        printf("%s: X=0..255, Image[3]=%08x\n", Rect.Bgrx8 ? "BGRX8" : "BGRA8 control", Swizzle);
        CHECK(Rect.AlphaSource == LG110_ALPHA_TEXTURE);
        CHECK(Swizzle == (Pass == BgrxSource ? 0x9000032eu : 0x90000f2eu));
    }
    else if (Kawase)
    {
        CHECK(!memcmp(Packed + LG110_KAWASE_DATA_OFFSET / 4, &Rect.Kernel, sizeof(Rect.Kernel)));
        printf("KawasePS: %u taps, %ux%u clip=(%u,%u)-(%u,%u) noise=%u\n", Rect.Kernel.Count,
               Kawase->Width, Kawase->Height, Kawase->Clip.Left, Kawase->Clip.Top,
               Kawase->Clip.Right, Kawase->Clip.Bottom, Rect.Style.Kawase.Noise);
    }
    else if (Rect.Kernel.Count)
    {
        printf("texture filter: %s, %u samples, crop (%u,%u) %ux%u, BGRA %s\n",
               Pass == Horizontal5 || Pass == MirrorX ? "horizontal" : "vertical", 2 * Rect.Kernel.Count - 1,
               CropX, CropY, Rect.Destination.Right - FilterX, Rect.Destination.Bottom - FilterY,
               Rect.Kernel.Mirror ? "mirror" : "clamp");
    }
    if (Border)
        printf("BorderPS: %ux%u radius=%u skip=%u rows=%u blend=%u\n", Border->Width, Border->Height,
               Border->Radius, Border->SkipLeft, Border->Rows, Rect.Blend);
    else if (Progressive)
        printf("ProgressivePS: bottom=%u layer=%u clip=(%u,%u)-(%u,%u)\n", Progressive->Bottom, Progressive->Layer,
               Progressive->Clip.Left, Progressive->Clip.Top, Progressive->Clip.Right, Progressive->Clip.Bottom);
    else if (Shadow)
    {
        const uint32_t *Image = Packed + LG110_TEXTURE_IMAGE_OFFSET / 4;
        unsigned Dfmt = (Image[1] >> 20) & 63, Nfmt = (Image[1] >> 26) & 15, Pitch = (Image[4] >> 13) & 0x3fff;
        printf("ShadowPS: R32G32_FLOAT DFMT=%u NFMT=%u pitch=%u texels clip=(%u,%u)-(%u,%u) radius=%u\n",
               Dfmt, Nfmt, Pitch, Shadow->Clip.Left, Shadow->Clip.Top, Shadow->Clip.Right, Shadow->Clip.Bottom,
               Shadow->Radius);
        CHECK(Dfmt == 11 && Nfmt == 7 && Pitch * 8 == Shadow->PitchBytes);
        CHECK((Image[2] & 0x3fff) == ShadowWidth && ((Image[2] >> 14) & 0x3fff) == 2);
        CHECK((Image[3] & 63) == ((5u << 3) | 4u));
        CHECK(Packed[LG110_TEXTURE_SAMPLER_OFFSET / 4 + 2] == 0x20000000u);
    }
    else if (Material)
        printf("BackdropPS: %s, linear capture, rounded coverage and premultiplied blend\n",
               Pass == MaterialMica ? "mica" : Pass == MaterialGlass ? "glass" : "normal");
    else if (Visual)
        printf("VisualPS: mode=%u planes=%u host=%u sRGB=%u blend=%u\n",
               Visual->Mode, Visual->Planes, Visual->Host, Visual->Srgb, Rect.Blend);
    else if (Rect.Style.Mode && !Kawase)
        printf("WindowPS: mode=%u keyed=%u frame=%u sRGB=%u\n",
               Rect.Style.Mode, Rect.Style.Keyed, Rect.Style.Frame, Rect.Style.Srgb);
    if (Rect.Kernel.Count || Rect.Style.Mode || Rect.Bgrx8)
        for (unsigned i = 0; i < LG110_DRAW_TARGET / 4; ++i)
            Cpu[1][DRAW_GUARD / 4 + i] = SENTINEL;
    if (!Border)
    {
        for (unsigned i = 0; i < TEX_BYTES / 4; ++i)
            Cpu[2][DRAW_GUARD / 4 + i] = SourceWord(Pass, Shadow, i);
        printf("texture %s: linear source=%" PRIx64 " tiled target=%" PRIx64 " table=%" PRIx64 "\n",
               Filter ? "linear" : "point", Span[2].GpuVa, Span[1].GpuVa, Span[0].GpuVa + LG110_TEXTURE_IMAGE_OFFSET);
    }
    for (unsigned i = LG110_DRAW_WORDS; i < LG110_DRAW_STORAGE / 4; ++i)
        Cpu[0][i] = Packed[i];
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    Submit(LOONGGPU_HW_IP_GFX, Packed, LG110_DRAW_WORDS);
    for (Retry = 0; ; ++Retry)
    {
        Bad = Discarded = Partial = WithinOne = Peak = 0;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        for (unsigned y = 0; y < Layout.Height; ++y)
            for (unsigned x = 0; x < Layout.Width; ++x)
            {
                unsigned Offset = (y / 4 * (Layout.PitchBytes / 16) + x / 4) * 16 +
                                  ((y & 2) * 4 + (x & 2) * 2 + (y & 1) * 2 + (x & 1));
                uint32_t Actual = Cpu[1][DRAW_GUARD / 4 + Offset];
                uint32_t Expected = Border ? ExpectedBorder(x, y, Border, &Discarded, &Partial) :
                                    Progressive ? ExpectedProgressive(x, y, Progressive) :
                                    Shadow ? ExpectedShadow(x, y, Shadow, &Discarded) :
                                    Kawase ? ExpectedKawase(x, y, Kawase, Pass == KawaseFinal) :
                                    Material ? ExpectedMaterial(x, y, Pass, &Partial) :
                                    Visual ? ExpectedVisual(x, y, Visual, &Discarded, &Partial) :
                                    Rect.Style.Mode ? ExpectedComposite(x, y, Pass, &Discarded) :
                                    Pass == MirrorX || Pass == MirrorY ? ExpectedMirror(x, y, Pass) :
                                    Rect.Kernel.Count ? ExpectedFilter(x, y, Pass) :
                                    Extent ? Texel(x / 4, y / 4 > 47 ? 47 : y / 4) :
                                    ExpectedTexture(x, y, Filter, 0, 0, TEX_SIDE, TEX_SIDE, Texel);
                if (Pass == PlainWindow || Pass == RoundedWindow)
                {
                    float Opacity = PlainAlpha;
                    if (Pass == RoundedWindow)
                    {
                        float Coverage = WindowCoverage(x, y);
                        if (Coverage <= 0)
                            ++Discarded;
                        else
                        {
                            Partial += Coverage < 1;
                            Opacity = RoundedAlpha * Coverage;
                        }
                    }
                    Expected = WindowPixel(Expected, Opacity);
                }
                if (Resolve)
                    Expected = x >= 13 && x < 111 && y >= 7 && y < 106 ? Texel(x, y) : SENTINEL;
                if (Alpha == LG110_ALPHA_MODULATE)
                    Expected = (Texel(13 + x / 4, 7 + y / 4) >> 3) * 3;
                if (Alpha == LG110_ALPHA_BACKDROP)
                {
                    unsigned U = x < 32 ? 0 : x >= 160 ? 63 : (x - 32) / 2;
                    unsigned V = y < 64 ? 0 : y >= 160 ? 47 : (y - 64) / 2;
                    Expected = (((Texel(U, V) & 0xffffffu) >> 3) * 3) | 0x60000000u;
                }
                if (Alpha == LG110_ALPHA_SRGB)
                {
                    unsigned I = x < 32 ? 8 : x >= 224 ? 56 : x / 4;
                    unsigned J = y < 32 ? 8 : y >= 224 ? 56 : y / 4;
                    Expected = 0x60000000u | SrgbRgb(Texel(16 + I, 32 + J));
                }
                if (Pass == BgraControl)
                    Expected = SourcePixel(Pass, x / 2, y / 2);
                if (Alpha == LG110_ALPHA_ONE || Pass == BgrxSource)
                    Expected |= 0xff000000u;
                if (Alpha == LG110_ALPHA_LITERAL)
                    Expected = (Expected & 0xffffffu) | 0x60000000u;
                if ((Material || Visual) && Expected != Actual && Expected != SENTINEL)
                {
                    unsigned Error = 0;
                    for (unsigned Shift = 0; Shift < 32; Shift += 8)
                    {
                        unsigned Delta = abs((int)((Actual >> Shift) & 255) - (int)((Expected >> Shift) & 255));
                        if (Delta > Error)
                            Error = Delta;
                    }
                    if (Error > Peak)
                        Peak = Error;
                    if (Error == 1)
                    {
                        ++WithinOne;
                        continue;
                    }
                }
                if (Expected != Actual && ++Bad <= 4 && Retry == 100)
                    fprintf(stderr, "texture (%u,%u) %08x expected %08x\n", x, y, Actual, Expected);
            }
        if (!Retry)
            Initial = Bad;
        if (!Bad || Retry == 100)
            break;
        usleep(1000);
    }
    for (unsigned i = 0; i < BoBytes[0] / 4; ++i)
        CHECK(Cpu[0][i] == (i < LG110_DRAW_STORAGE / 4 ? Packed[i] : SENTINEL));
    for (unsigned i = 0; i < BoBytes[1] / 4; ++i)
        if (i < DRAW_GUARD / 4 || i >= (DRAW_GUARD + LG110_DRAW_TARGET) / 4)
            CHECK(Cpu[1][i] == SENTINEL);
    for (unsigned i = 0; i < BoBytes[2] / 4; ++i)
    {
        unsigned Index = i - DRAW_GUARD / 4;
        CHECK(Cpu[2][i] == (Index < TEX_BYTES / 4 ? SourceWord(Pass, Shadow, Index) : SENTINEL));
    }
    if (Visual)
    {
        printf("VisualPS: %u discarded, %u partial, %u pixels off by one, peak covered channel error %u\n",
               Discarded, Partial, WithinOne, Peak);
        CHECK(Discarded == Visual->Discarded && Partial == Visual->Partial);
    }
    if (Material)
    {
        printf("BackdropPS: %u partial, %u pixels off by one, peak covered channel error %u\n",
               Partial, WithinOne, Peak);
        CHECK(Partial > 0);
    }
    if (Shadow)
    {
        printf("ShadowPS: %u expected interior discards\n", Discarded);
        CHECK(Discarded == (Shadow->Radius ? 1092u : 0u));
    }
    if (Border)
    {
        printf("BorderPS: %u discarded, %u partial, %u full\n", Discarded, Partial,
               (Border->Width - Border->SkipLeft) * Border->Rows - Discarded - Partial);
        CHECK(Discarded == Border->Discarded && Partial == Border->Partial);
    }
    if (Rect.Style.Keyed)
    {
        printf("WindowPS: %u expected color key discards\n", Discarded);
        CHECK(Discarded == (Pass == KeySrgb ? 64u : 2048u));
    }
    if (Pass == RoundedWindow)
    {
        printf("WindowPlainPS: %u discarded over the plain window, %u partial, %u full\n",
               Discarded, Partial, Layout.Width * Layout.Height - Discarded - Partial);
        CHECK(Discarded == 7540 && Partial == 1044);
    }
    printf("GFX texture: %u initial mismatches, %u retries, %u/65536 final mismatches, %sguards intact\n",
           Initial, Retry, Bad, Border ? "" : "source and ");
    CHECK(!Bad);
    puts("PASS: LG110 textured rectangle");
}
#endif

int main(int argc, char **argv)
{
    struct drm_loonggpu_info_device Device = {0};
    struct drm_loonggpu_info_hw_ip Dma = {0};
    struct drm_loonggpu_info Info = {0};
    union drm_loonggpu_ctx Ctx = {0};
    union drm_loonggpu_bo_list Bos = {0};
    uint32_t Words[CAPACITY] = {0};
    const unsigned Bytes = FRAME;
    int Blend = argc == 2 && !strcmp(argv[1], "--draw-blend");
    int Invert = argc == 2 && !strcmp(argv[1], "--draw-invert");
    int WideGtt = argc == 2 && !strcmp(argv[1], "--draw-1080p-gtt");
    int Wide = WideGtt || (argc == 2 && !strcmp(argv[1], "--draw-1080p"));
    int Gtt = WideGtt || (argc == 2 && !strcmp(argv[1], "--draw-gtt"));
    int Texture = 0;
#ifdef LG110_AOSC_TEXTURE
    int Gaussian = argc == 2 && !strcmp(argv[1], "--texture-filter");
    int Mirror = argc == 2 && !strcmp(argv[1], "--texture-mirror");
    int Window = argc == 2 && !strcmp(argv[1], "--texture-window");
    int Composite = argc == 2 && !strcmp(argv[1], "--texture-composite");
    int Border = argc == 2 && !strcmp(argv[1], "--texture-border");
    int Progressive = argc == 2 && !strcmp(argv[1], "--texture-progressive");
    int Shadow = argc == 2 && !strcmp(argv[1], "--texture-shadow");
    int Kawase = argc == 2 && !strcmp(argv[1], "--texture-kawase");
    int Material = argc == 2 && !strcmp(argv[1], "--texture-material");
    int Visual = argc == 2 && !strcmp(argv[1], "--texture-visual");
    int Resolve = argc == 2 && !strcmp(argv[1], "--texture-resolve");
    int Srgb = argc == 2 && !strcmp(argv[1], "--texture-srgb");
    int Backdrop = argc == 2 && !strcmp(argv[1], "--texture-backdrop");
    int Picture = argc == 2 && !strcmp(argv[1], "--texture-picture");
    int Extent = argc == 2 && !strcmp(argv[1], "--texture-extent");
    int Opaque = argc == 2 && !strcmp(argv[1], "--texture-opaque");
    int Bgrx = argc == 2 && !strcmp(argv[1], "--texture-bgrx");
    int Fractional = argc == 2 && !strcmp(argv[1], "--texture-alpha");
    int Linear = Gaussian || Mirror || Window || Composite || Progressive || Kawase || Material || Fractional || Opaque ||
                 (argc == 2 && !strcmp(argv[1], "--texture-linear"));
    Texture = Border || Shadow || Visual || Resolve || Srgb || Backdrop || Picture || Extent || Linear || Bgrx ||
              (argc == 2 && !strcmp(argv[1], "--texture"));
#endif
    int Graphics = Texture || Blend || Invert || Wide || Gtt || (argc == 2 && !strcmp(argv[1], "--draw"));
    LG110_TILED_LAYOUT Layout = {256, 256, 1024};
    const uint64_t Base = Graphics ? 0x100100000ULL : 0x10000000;
    setvbuf(stdout, NULL, _IONBF, 0);
    CHECK(argc == 1 || Graphics || (argc == 2 && !strcmp(argv[1], "--submit")));
    Fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    CHECK(Fd >= 0);
    Info.query = LOONGGPU_INFO_DEV_INFO;
    Info.return_size = sizeof(Device);
    Info.return_pointer = (uintptr_t)&Device;
    CALL(INFO, Info);
    Info.query = LOONGGPU_INFO_HW_IP_INFO;
    Info.query_hw_ip.type = LOONGGPU_HW_IP_DMA;
    Info.return_size = sizeof(Dma);
    Info.return_pointer = (uintptr_t)&Dma;
    CALL(INFO, Info);
    printf("GPU=%04x rev=%02x VA=[%llx,%llx) align=%u DMA rings=%x IB align=%u/%u\n",
           Device.device_id, Device.pci_rev, (unsigned long long)Device.virtual_address_offset,
           (unsigned long long)Device.virtual_address_max, Device.virtual_address_alignment,
           Dma.available_rings, Dma.ib_start_alignment, Dma.ib_size_alignment);
    CHECK(Device.device_id == 0x7a25 && Device.pci_rev == 1 && (Dma.available_rings & 1));
    CHECK(Dma.ib_start_alignment == 256 && Dma.ib_size_alignment == 8);
    CHECK(Device.virtual_address_offset <= Base && Device.virtual_address_max >= Base + 6 * BLOCK);
    CHECK(Device.virtual_address_alignment && BLOCK % Device.virtual_address_alignment == 0);
    Ctx.in.op = LOONGGPU_CTX_OP_ALLOC_CTX;
    Ctx.in.priority = LOONGGPU_CTX_PRIORITY_NORMAL;
    CALL(CTX, Ctx);
    Context = Ctx.out.alloc.ctx_id;
    if (Wide)
    {
        Layout = (LG110_TILED_LAYOUT){1920, 1080, 8192};
        BoBytes[1] = Lg110TiledTargetBytes(Layout) + 2 * DRAW_GUARD;
    }
#ifdef LG110_AOSC_TEXTURE
    if (Texture)
    {
        BoBytes[1] = LG110_DRAW_TARGET + 2 * DRAW_GUARD;
        BoBytes[2] = Border ? 0 : TEX_BYTES + 2 * DRAW_GUARD;
    }
#endif
    Allocate(0, Base, 1, Graphics ? LG110_DRAW_STORAGE : BLOCK, 0, 0);
    Allocate(1, Graphics ? 0x1001f0000ULL : Base + 2 * BLOCK, Gtt, BoBytes[1], Graphics ? DRAW_GUARD : GUARD, 0);
    if (BoBytes[2])
        Allocate(2, Base + 4 * BLOCK, 0, BoBytes[2], Texture ? DRAW_GUARD : GUARD, Texture);
    Bos.in.operation = LOONGGPU_BO_LIST_OP_CREATE;
    Bos.in.bo_number = BoBytes[2] ? 3 : 2;
    Bos.in.bo_info_size = sizeof(Entries[0]);
    Bos.in.bo_info_ptr = (uintptr_t)Entries;
    CALL(BO_LIST, Bos);
    List = Bos.out.list_handle;
    CheckBuffers(0, Bytes);
    puts("private BO maps and residency list ready");
    if (Graphics)
    {
        struct drm_loonggpu_info_hw_ip Gfx = {0};
        Info.query_hw_ip.type = LOONGGPU_HW_IP_GFX;
        Info.return_pointer = (uintptr_t)&Gfx;
        Info.return_size = sizeof(Gfx);
        CALL(INFO, Info);
        CHECK((Gfx.available_rings & 1) && Gfx.ib_start_alignment == 32 && Gfx.ib_size_alignment == 8);
        printf("GFX target: %s, IB VA=%" PRIx64 ", DEV_INFO high_va=[%llx,%llx)\n",
               Gtt ? "GTT" : "VRAM", Base, (unsigned long long)Device.high_va_offset,
               (unsigned long long)Device.high_va_max);
        printf("GFX tiled BGRA8: %ux%u pitch=%u bytes\n", Layout.Width, Layout.Height, Layout.PitchBytes);
#ifdef LG110_AOSC_TEXTURE
        if (Visual)
        {
            for (enum TexturePass Pass = VisualPremul; Pass <= VisualBlur; ++Pass)
                CheckTexture(Visuals[Pass - VisualPremul].Filter, Layout, LG110_ALPHA_WINDOW, 0, 0, Pass);
            puts("PASS: LG110 VisualPS premultiplied surfaces, clip stack, opaque, straight sRGB, brush and blur");
        }
        else if (Material)
        {
            for (enum TexturePass Pass = MaterialMica; Pass <= MaterialNormal; ++Pass)
                CheckTexture(LG110_TEXTURE_LINEAR, Layout, LG110_ALPHA_WINDOW, 0, 0, Pass);
            puts("PASS: LG110 BackdropPS mica, glass and normal within one UNORM step");
        }
        else if (Kawase)
        {
            for (enum TexturePass Pass = KawaseReduce; Pass <= KawaseFinal; ++Pass)
                CheckTexture(LG110_TEXTURE_LINEAR, Layout, LG110_ALPHA_WINDOW, 0, 0, Pass);
            puts("PASS: LG110 KawasePS reduce, down, up, clipped saturation and noise");
        }
        else if (Shadow)
        {
            for (enum TexturePass Pass = ShadowTable; Pass <= ShadowCorners; ++Pass)
                CheckTexture(LG110_TEXTURE_POINT, Layout, LG110_ALPHA_WINDOW, 0, 0, Pass);
            puts("PASS: LG110 ShadowPS R32G32_FLOAT point loads, padded pitch, two layers and rounded discard");
        }
        else if (Progressive)
        {
            for (enum TexturePass Pass = TopFirst; Pass <= BottomLast; ++Pass)
                CheckTexture(LG110_TEXTURE_LINEAR, Layout, LG110_ALPHA_WINDOW, 0, 0, Pass);
            puts("PASS: LG110 ProgressivePS top and bottom, first, middle and last layers with clipping");
        }
        else if (Border)
        {
            for (enum TexturePass Pass = BorderStrip; Pass <= BorderThin; ++Pass)
                CheckTexture(0, Layout, LG110_ALPHA_WINDOW, 0, 0, Pass);
            puts("PASS: LG110 source-free BorderPS ring, clipping, premultiplied blend and empty interior");
        }
        else if (Composite)
        {
            const enum TexturePass Passes[] = {KeySrgb, KeyPremultiplied, FrameOpaque, FrameStraight, PanelGlass};
            for (unsigned i = 0; i < sizeof(Passes) / sizeof(Passes[0]); ++i)
                CheckTexture(LG110_TEXTURE_LINEAR, Layout, LG110_ALPHA_WINDOW, 0, 0, Passes[i]);
            puts("PASS: LG110 WindowPS color key, frame and shellPanelGlass");
        }
        else if (Window)
        {
            CheckTexture(LG110_TEXTURE_LINEAR, Layout, LG110_ALPHA_WINDOW, 0, 0, PlainWindow);
            CheckTexture(LG110_TEXTURE_LINEAR, Layout, LG110_ALPHA_WINDOW, 0, 0, RoundedWindow);
            puts("PASS: LG110 WindowPlainPS alpha, rounded coverage and in-place discard");
        }
        else if (Mirror)
        {
            CheckTexture(LG110_TEXTURE_LINEAR, Layout, LG110_ALPHA_TEXTURE, 0, 0, MirrorX);
            CheckTexture(LG110_TEXTURE_LINEAR, Layout, LG110_ALPHA_TEXTURE, 0, 0, MirrorY);
            puts("PASS: LG110 FilterPS horizontal and vertical mirror");
        }
        else if (Gaussian)
        {
            CheckTexture(LG110_TEXTURE_LINEAR, Layout, LG110_ALPHA_TEXTURE, 0, 0, Horizontal5);
            CheckTexture(LG110_TEXTURE_LINEAR, Layout, LG110_ALPHA_TEXTURE, 0, 0, Vertical3);
            puts("PASS: LG110 symmetric texture filter");
        }
        else if (Bgrx)
        {
            CheckTexture(LG110_TEXTURE_POINT, Layout, LG110_ALPHA_TEXTURE, 0, 0, BgraControl);
            CheckTexture(LG110_TEXTURE_POINT, Layout, LG110_ALPHA_TEXTURE, 0, 0, BgrxSource);
            CheckTexture(LG110_TEXTURE_LINEAR, Layout, LG110_ALPHA_TEXTURE, 0, 0, BgrxSource);
            puts("PASS: LG110 BGRA8 control and BGRX8 point/linear RGB with alpha forced to one");
        }
        else if (Texture)
            CheckTexture(Linear ? LG110_TEXTURE_LINEAR : LG110_TEXTURE_POINT, Layout,
                         Srgb ? LG110_ALPHA_SRGB : Backdrop ? LG110_ALPHA_BACKDROP : Picture ? LG110_ALPHA_MODULATE :
                         Fractional || Extent ? LG110_ALPHA_LITERAL :
                         Opaque ? LG110_ALPHA_ONE : LG110_ALPHA_TEXTURE, Extent, Resolve, Standard);
        else
#endif
        if (Invert)
            CheckInvert(Layout);
        else
        {
            CheckDraw(0, Layout, NULL);
            CheckDraw(Blend ? 2 : 1, Layout, NULL);
            if (Blend)
            {
                CheckDraw(0, Layout, NULL);
                CheckDraw(3, Layout, NULL);
            }
        }
    }
    else if (argc == 2)
    {
        Submit(LOONGGPU_HW_IP_DMA, Words, Lg110BuildXdmaFill(Words, CAPACITY, Span[1], PATTERN, Bytes));
        CheckBuffers(1, Bytes);
        for (unsigned i = 0; i < Bytes; i += 4)
            Cpu[1][(i + GUARD) / 4] = Pixel(i);
        Submit(LOONGGPU_HW_IP_DMA, Words, Lg110BuildXdmaCopy(Words, CAPACITY, Span[2], Span[1], Bytes));
        CheckBuffers(2, Bytes);
        printf("PASS: %u bytes filled and copied, all guards intact\n", Bytes);
        CheckRectangle(Words);
    }
    for (unsigned i = 0; i < 3; ++i)
        if (BoBytes[i])
            CHECK(!munmap((void *)Cpu[i], BoBytes[i]));
    return close(Fd) != 0;
}
