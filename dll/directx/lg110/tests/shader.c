/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Compiled SM4 pixel shaders, malformed DXBC and LG110 program equivalence
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "../shader.h"
#include "backdrop.h"
#include "blurcopy.h"
#include "border.h"
#include "chrome.h"
#include "copy.h"
#include "copyplain.h"
#include "filter.h"
#include "filterinner.h"
#include "kawase.h"
#include "material.h"
#include "picture.h"
#include "pointer.h"
#include "progressive.h"
#include "shadow.h"
#include "visualps.h"
#include "window.h"
#include "windowplain.h"
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("shader.c:%d: %s\n", __LINE__, #x); return 1; } } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* vkd3d-shader 2.0 ps_4_0: Texture2D t : register(t3); SamplerState s : register(s2); float4 main(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return t.Sample(s, uv); } */
static const uint32_t Sample[] =
{
    0x43425844, 0xbdfc9ad8, 0x5c2ea099, 0x778014ad, 0x0a284b5f, 0x00000001, 0x00000234, 0x00000005,
    0x00000034, 0x0000008c, 0x000000c0, 0x0000014c, 0x000001b8, 0x4e475349, 0x00000050, 0x00000002,
    0x00000008, 0x00000038, 0, 0x00000001, 0x00000003, 0, 0x0000000f, 0x00000044,
    0, 0, 0x00000003, 0x00000001, 0x00000303, 0x505f5653, 0x7469736f, 0x006e6f69,
    0x43584554, 0x44524f4f, 0xababab00, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020,
    0, 0, 0x00000003, 0, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074,
    0x46454452, 0x00000084, 0, 0x00000064, 0x00000002, 0x0000001c, 0xffff0400, 0,
    0x00000064, 0x0000005c, 0x00000003, 0, 0, 0, 0x00000002, 0x00000001,
    0x00000001, 0x00000060, 0x00000002, 0x00000005, 0x00000004, 0xffffffff, 0x00000003, 0x00000001,
    0x0000000d, 0xabab0073, 0xabab0074, 0x33646b76, 0x68732d64, 0x72656461, 0x302e3220, 0x69572820,
    0x6220656e, 0x6c646e75, 0x00296465, 0x52444853, 0x00000064, 0x00000040, 0x00000019, 0x0300005a,
    0x00106000, 0x00000002, 0x04001858, 0x00107000, 0x00000003, 0x00005555, 0x03000065, 0x001020f2,
    0, 0x03001062, 0x00101032, 0x00000001, 0x09000045, 0x001020f2, 0, 0x00101046,
    0x00000001, 0x00107e46, 0x00000003, 0x00106000, 0x00000002, 0x0100003e, 0x54415453, 0x00000074,
    0x00000006, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0x00000001, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0,
};

/* vkd3d-shader 2.0 ps_4_0: float4 main() : SV_Target { return float4(1,0.25,0.5,1); } */
static const uint32_t Solid[] =
{
    0x43425844, 0xd779a228, 0x351bff55, 0x29d444f7, 0x2be05c0e, 0x00000001, 0x00000178, 0x00000005,
    0x00000034, 0x00000044, 0x00000078, 0x000000bc, 0x000000fc, 0x4e475349, 0x00000008, 0,
    0x00000008, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0, 0,
    0x00000003, 0, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x46454452, 0x0000003c,
    0, 0x0000001c, 0, 0x0000001c, 0xffff0400, 0, 0x0000001c, 0x33646b76,
    0x68732d64, 0x72656461, 0x302e3220, 0x69572820, 0x6220656e, 0x6c646e75, 0x00296465, 0x52444853,
    0x00000038, 0x00000040, 0x0000000e, 0x03000065, 0x001020f2, 0, 0x08000036, 0x001020f2,
    0, 0x00004002, 0x3f800000, 0x3e800000, 0x3f000000, 0x3f800000, 0x0100003e, 0x54415453,
    0x00000074, 0x00000003, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0x00000001, 0, 0, 0,
    0, 0, 0, 0, 0, 0,
};

/* vkd3d-shader 2.0 ps_4_0 SHDR: Texture2D t; SamplerState s; float4 main(float2 uv : TEXCOORD0) : SV_Target { return t.Sample(s,uv)*0.5; } */
static const uint32_t Scaled[] =
{
    0x00000040, 0x00000025, 0x02000068, 0x00000001, 0x0300005a, 0x00106000, 0, 0x04001858,
    0x00107000, 0, 0x00005555, 0x03000065, 0x001020f2, 0, 0x03001062, 0x00101032,
    0, 0x09000045, 0x001000f2, 0, 0x00101046, 0, 0x00107e46, 0,
    0x00106000, 0, 0x0a000038, 0x001020f2, 0, 0x00100e46, 0, 0x00004002,
    0x3f000000, 0x3f000000, 0x3f000000, 0x3f000000, 0x0100003e,
};

/* vkd3d-shader 2.0: gpud3dshader.h DwmD3dShaderSource, SolidPS ps_4_0, ISGN/OSGN/SHDR retained. */
static const uint32_t DwmSolid[] =
{
    0x43425844, 0x7dca12cc, 0xa0e9827b, 0xac6894b1, 0x2918b342, 0x00000001, 0x00000124, 0x00000003,
    0x0000002c, 0x000000a8, 0x000000dc, 0x4e475349, 0x00000074, 0x00000003, 0x00000008, 0x00000050,
    0, 0x00000001, 0x00000003, 0, 0x0000000f, 0x0000005c, 0, 0,
    0x00000003, 0x00000001, 0x00000003, 0x00000068, 0x00000001, 0, 0x00000003, 0x00000001,
    0x0000000c, 0x505f5653, 0x7469736f, 0x006e6f69, 0x43584554, 0x44524f4f, 0xababab00, 0x43584554,
    0x44524f4f, 0xababab00, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0,
    0, 0x00000003, 0, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x52444853,
    0x00000040, 0x00000040, 0x00000010, 0x04000059, 0x00208e46, 0, 0x00000046, 0x03000065,
    0x001020f2, 0, 0x06000036, 0x001020f2, 0, 0x00208e46, 0, 0x00000005,
    0x0100003e,
};

static const LG110_PS_SIGNATURE_ENTRY Inputs[] = {{1, 0, 15, 0, 3, 0}, {0, 1, 3, 0, 3, 0}};
static const LG110_PS_SIGNATURE_ENTRY Vertex[] = {
    {1, 0, 15, 0, 3, 0}, {0, 1, 3, 0, 3, 0}, {0, 1, 12, 0, 3, 0},
};
static const LG110_PS_SIGNATURE_ENTRY Output = {0, 0, 15, 0, 3, 0};
static const LG110_PIXEL_SHADER Sentinel = {
    LG110_PS_SOLID, {7, 9, 4}, {1, 2, 3, 4}, 11, 13, 1, 5, 23, 3, 7, 9, 29, 6, 51, 4, 17, 7, 11, 3, 18, 33, 5, 8,
    1, 12, 2, 3, 3, 5, 4, 6, 5, 7, 6, 9, 7, 15,
    8, 17, {9, 10}, {56, 63}, {1, 2}, {60, 67}, {3, 4}, {61, 68}, {5, 6}, {62, 69}, 7, 8,
};

static int Compiled(void)
{
    const LG110_GPU_SPAN Storage = {0x100100000ULL, LG110_DRAW_STORAGE};
    const LG110_GPU_SPAN Target = {0x200200000ULL, 8192 * 1080};
    const LG110_GPU_SPAN Source = {0x300300000ULL, 7680 * 1080};
    const LG110_TEXTURE_RECT Rect = {{1920, 1080, 8192}, 1920, 1080, 7680,
        {17, 29, 1901, 1053}, {21, 7, 1801, 1079}, LG110_TEXTURE_LINEAR, LG110_TEXTURE_ALPHA, LG110_ALPHA_TEXTURE, 0, 0,
        {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0};
    const uint32_t Rgba[] = {0x3f800000, 0x3e800000, 0x3f000000, 0x3f800000};
    LG110_TEXTURE_DRAW Texture, Expected;
    LG110_DRAW Color, Base;
    LG110_PIXEL_SHADER Ps, Ddi;
    LG110_PS_SLOTS Bound = {1, 3, 2};
    unsigned char Unaligned[sizeof(Sample) + 1];
    uint32_t Changed[COUNT(Sample)], Bgra;

    memcpy(Unaligned + 1, Sample, sizeof(Sample));
    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Unaligned + 1, sizeof(Sample)));
    CHECK(Ps.Kind == LG110_PS_SAMPLE && Ps.Slots.Input == 1 && Ps.Slots.Resource == 3 && Ps.Slots.Sampler == 2);
    CHECK(Lg110TranslatePixelShader(&Ddi, Sample + 85, 25 * 4, Inputs, 2, &Output, 1));
    CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
    CHECK(Lg110BuildSampleShaderRect(&Texture, &Ps, &Bound, Storage, Target, Source, &Rect));
    CHECK(Lg110BuildTextureRect(&Expected, Storage, Target, Source, &Rect));
    CHECK(!memcmp(&Texture, &Expected, sizeof(Texture)));
    CHECK(!Lg110BuildSolidShaderRect(&Color, &Ps, Storage, Target, Rect.Target, Rect.Destination));
    CHECK(!Lg110BuildSampleShaderRect(&Texture, &Ps, &Bound, Storage, Target, Target, &Rect));
    Bound.Resource = 0;
    CHECK(!Lg110BuildSampleShaderRect(&Texture, &Ps, &Bound, Storage, Target, Source, &Rect));
    Bound.Resource = 3;
    Bound.Sampler = 0;
    CHECK(!Lg110BuildSampleShaderRect(&Texture, &Ps, &Bound, Storage, Target, Source, &Rect));
    Bound.Sampler = 2;
    Bound.Input = 0;
    CHECK(!Lg110BuildSampleShaderRect(&Texture, &Ps, &Bound, Storage, Target, Source, &Rect));
    CHECK(!memcmp(&Texture, &Expected, sizeof(Texture)));
    memcpy(Changed, Sample, sizeof(Sample));
    Changed[1] ^= 0x12345678;
    Changed[32] |= 0x20202020;
    CHECK(Lg110TranslateDxbcPixelShader(&Ddi, Changed, sizeof(Changed)) && !memcmp(&Ddi, &Ps, sizeof(Ps)));

    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Solid, sizeof(Solid)));
    CHECK(Ps.Kind == LG110_PS_SOLID && !memcmp(Ps.RgbaBits, Rgba, sizeof(Rgba)));
    CHECK(Lg110SolidShaderBgra(&Ps, &Bgra) && Bgra == 0xffff4080);
    CHECK(Lg110TranslatePixelShader(&Ddi, Solid + 49, 14 * 4, NULL, 0, &Output, 1));
    CHECK(!memcmp(&Ddi, &Ps, sizeof(Ps)));
    CHECK(!Lg110BuildSampleShaderRect(&Texture, &Ps, &Ps.Slots, Storage, Target, Source, &Rect));
    CHECK(Lg110BuildSolidShaderRect(&Color, &Ps, Storage, Target, Rect.Target, Rect.Destination));
    CHECK(Lg110BuildTiledRect(&Base, Storage, Target, Rect.Target, 17, 29, 1901, 1053, 0xffff4080));
    CHECK(!memcmp(&Base, &Color, sizeof(Color)));
    memcpy(Changed, Solid, sizeof(Solid));
    Changed[58] = Changed[60] = 0;
    Changed[59] = 0x3f800000;
    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Changed, sizeof(Solid)));
    CHECK(Lg110BuildSolidShaderRect(&Color, &Ps, Storage, Target, Rect.Target, Rect.Destination));
    CHECK(Lg110BuildTiledRect(&Base, Storage, Target, Rect.Target, 17, 29, 1901, 1053, 0xff00ff00));
    CHECK(!memcmp(&Base, &Color, sizeof(Color)));
    return 0;
}

static int SolidUnorm(void)
{
    const LG110_GPU_SPAN Storage = {0x100100000ULL, LG110_DRAW_STORAGE};
    const LG110_GPU_SPAN Target = {0x200200000ULL, LG110_DRAW_TARGET};
    const LG110_TILED_LAYOUT Layout = {256, 256, 1024};
    const LG110_TEX_BOX Box = {2, 3, 73, 99};
    const float Clamped[] = {-1.0f, 2.0f, 0.5f, 0.25f};
    const uint32_t Invalid[] = {0x7f800000, 0xff800000, 0x7fc00000, 0x7f800001};
    LG110_PIXEL_SHADER Ps = Sentinel;
    LG110_DRAW Draw, Expected;
    uint32_t Bgra, i, j;

    memcpy(Ps.RgbaBits, Clamped, sizeof(Clamped));
    CHECK(Lg110SolidShaderBgra(&Ps, &Bgra) && Bgra == 0x4000ff80);
    for (i = 0; i < 255; ++i)
    {
        float Tie = ((float)i + 0.5f) / 255.0f;
        uint32_t Even = i + (i & 1);
        uint32_t Pattern = Even * 0x01010101u;
        for (j = 0; j < 4; ++j)
            memcpy(&Ps.RgbaBits[j], &Tie, sizeof(Tie));
        CHECK(Lg110SolidShaderBgra(&Ps, &Bgra) && Bgra == Pattern);
        CHECK(Lg110BuildSolidShaderRect(&Draw, &Ps, Storage, Target, Layout, Box));
        CHECK(Lg110BuildTiledRect(&Expected, Storage, Target, Layout, 2, 3, 73, 99, Pattern));
        CHECK(!memcmp(&Draw, &Expected, sizeof(Draw)));
    }
    for (i = 0; i < 256; ++i)
    {
        uint32_t Pattern = i * 0x01010101u;
        CHECK(Lg110BuildTiledRect(&Expected, Storage, Target, Layout, 2, 3, 73, 99, Pattern));
        memcpy(Ps.RgbaBits, Expected.Ib + 4 + 83, sizeof(Ps.RgbaBits));
        CHECK(Lg110SolidShaderBgra(&Ps, &Bgra) && Bgra == Pattern);
    }
    Bgra = 0x12345678;
    CHECK(!Lg110SolidShaderBgra(NULL, &Bgra));
    CHECK(!Lg110SolidShaderBgra(&Ps, NULL));
    Ps.Kind = LG110_PS_SAMPLE;
    CHECK(!Lg110SolidShaderBgra(&Ps, &Bgra));
    Ps.Kind = LG110_PS_INVALID;
    CHECK(!Lg110SolidShaderBgra(&Ps, &Bgra));
    Ps.Kind = LG110_PS_SOLID;
    Draw = Expected;
    for (i = 0; i < COUNT(Invalid); ++i)
    {
        Ps.RgbaBits[i] = Invalid[i];
        CHECK(!Lg110SolidShaderBgra(&Ps, &Bgra));
        CHECK(!Lg110BuildSolidShaderRect(&Draw, &Ps, Storage, Target, Layout, Box));
        Ps.RgbaBits[i] = 0;
    }
    CHECK(Bgra == 0x12345678 && !memcmp(&Draw, &Expected, sizeof(Draw)));
    return 0;
}

static int ConstantBuffer(void)
{
    static const struct { unsigned Index; uint32_t Value; } Bad[] = {
        {20, 0x010f}, {22, 1}, {25, 0}, {26, 0x303}, {28, 0}, {29, 1}, {30, 2}, {31, 32},
        {32, 3}, {32, 0xc0c}, {32, 0x0e}, {39, 0},
        {59, 0x04000859}, {59, 0x0400005a}, {60, 0x00108e46}, {60, 0x00208e16}, {61, 1},
        {62, 0}, {62, 5}, {62, 4097}, {66, 0x06002036}, {67, 0x00102072}, {68, 1},
        {69, 0x00208e16}, {69, 0x80208e46}, {69, 0x04208e46}, {70, 1}, {71, 70}, {71, 0xffffffff},
    };
    const uint32_t *Code = DwmSolid + DwmSolid[10] / 4 + 2;
    const uint32_t State[6][4] = {[5] = {0x3f800000, 0x3e800000, 0x3f000000, 0x3f800000}};
    LG110_PS_SIGNATURE_ENTRY In[3];
    LG110_PIXEL_SHADER Ps, Ddi, Resolved;
    uint32_t Changed[COUNT(DwmSolid)], Bgra = 0x12345678;
    unsigned i;

    CHECK(Lg110TranslateDxbcPixelShader(&Ps, DwmSolid, sizeof(DwmSolid)));
    CHECK(Ps.Kind == LG110_PS_CONSTANT && Ps.ConstantSlot == 0 && Ps.ConstantIndex == 5);
    CHECK(!Lg110SolidShaderBgra(&Ps, &Bgra) && Bgra == 0x12345678);
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
    CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
    memcpy(In, Vertex, sizeof(In));
    for (i = 0; i < COUNT(In); ++i)
        In[i].RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, In, COUNT(In), &Output, 1));
    CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
    In[2].Mask = 3;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, In, COUNT(In), &Output, 1));
    In[2].Mask = 12;
    In[2].Register = 0;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, In, COUNT(In), &Output, 1));
    Resolved = Ps;
    Resolved.Kind = LG110_PS_SOLID;
    memcpy(Resolved.RgbaBits, State[Ps.ConstantIndex], sizeof(Resolved.RgbaBits));
    CHECK(Lg110SolidShaderBgra(&Resolved, &Bgra) && Bgra == 0xffff4080);
    for (i = 0; i < COUNT(Bad); ++i)
    {
        memcpy(Changed, DwmSolid, sizeof(Changed));
        Changed[Bad[i].Index] = Bad[i].Value;
        Ddi = Sentinel;
        CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Changed, sizeof(Changed)));
        CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
    }
    memcpy(Changed, Code, Code[1] * 4);
    Changed[4] = Changed[13] = 13;
    Changed[5] = 4096;
    Changed[14] = 4095;
    CHECK(Lg110TranslatePixelShader(&Ddi, Changed, 64, NULL, 0, &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_CONSTANT && Ddi.ConstantSlot == 13 && Ddi.ConstantIndex == 4095);
    Changed[4] = Changed[13] = 14;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Changed, 64, NULL, 0, &Output, 1));
    memcpy(Changed, Code, 8);
    memcpy(Changed + 2, Code + 6, 40);
    Changed[1] = 12;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Changed, 48, NULL, 0, &Output, 1));
    memcpy(Changed, Code, 24);
    memcpy(Changed + 6, Code + 2, 56);
    Changed[1] = 20;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Changed, 80, NULL, 0, &Output, 1));
    memcpy(Changed + 6, Solid + 51, 48);
    Changed[1] = 18;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Changed, 72, NULL, 0, &Output, 1));
    return 0;
}

static const uint32_t CopyPlainPrefix[] = {
    0x43425844, 0x1d1eaf61, 0xb52fb976, 0x7384151d, 0x054590d2, 0x00000001, 0x000001a0, 0x00000003,
    0x0000002c, 0x000000a8, 0x000000dc, 0x4e475349, 0x00000074, 0x00000003, 0x00000008, 0x00000050,
    0, 0x00000001, 0x00000003, 0, 0x0000000f, 0x0000005c, 0, 0,
    0x00000003, 0x00000001, 0x00000303, 0x00000068, 0x00000001, 0, 0x00000003, 0x00000001,
    0x0000000c, 0x505f5653, 0x7469736f, 0x006e6f69, 0x43584554, 0x44524f4f, 0xababab00, 0x43584554,
    0x44524f4f, 0xababab00, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0,
    0, 0x00000003, 0, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x52444853,
    0x000000bc,
};

static int SampleAlpha(void)
{
    static const struct { unsigned Index; uint32_t Value; } Bad[] = {
        {2, 0x04000859}, {4, 1}, {5, 2}, {18, 0}, {20, 0}, {21, 0x09002045}, {22, 0x001020f2},
        {23, 1}, {24, 0x001010e6}, {26, 0x00107e16}, {27, 1}, {29, 1}, {30, 0x05002036},
        {31, 0x001000f2}, {32, 1}, {33, 0x00100066}, {34, 1}, {35, 0x06000038}, {36, 0x00100042},
        {37, 1}, {38, 0x80208aa6}, {38, 0x04208aa6}, {38, 0x00208e46}, {39, 1}, {40, 70},
        {40, 0xffffffff}, {41, 0x05002036}, {42, 0x00102072}, {44, 0x00100246}, {45, 1}, {46, 0x01000030},
    };
    uint32_t Dxbc[COUNT(CopyPlainPrefix) + COUNT(CopyPlain)], Code[COUNT(CopyPlain)];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    uint32_t Bgra, i, Length;

    memcpy(Dxbc, CopyPlainPrefix, sizeof(CopyPlainPrefix));
    memcpy(Dxbc + COUNT(CopyPlainPrefix), CopyPlain, sizeof(CopyPlain));
    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Dxbc, sizeof(Dxbc)));
    CHECK(Ps.Kind == LG110_PS_SAMPLE_ALPHA && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(Ps.ConstantSlot == 0 && Ps.ConstantIndex == 2 && Ps.ConstantComponent == 2);
    CHECK(!Lg110SolidShaderBgra(&Ps, &Bgra));
    memcpy(In, Vertex, sizeof(In));
    for (i = 0; i < COUNT(In); ++i)
        In[i].RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, CopyPlain, sizeof(CopyPlain), In, COUNT(In), &Output, 1));
    CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
    In[2].Register = 2;
    CHECK(!Lg110TranslatePixelShader(&Ddi, CopyPlain, sizeof(CopyPlain), In, COUNT(In), &Output, 1));
    Dxbc[20] = 0x020f;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
    Dxbc[20] = CopyPlainPrefix[20];
    Dxbc[32] = 0x0c0c;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
    Dxbc[32] = 12;
    Dxbc[26] = 3;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
    for (i = 0; i < COUNT(Bad); ++i)
    {
        memcpy(Code, CopyPlain, sizeof(Code));
        Code[Bad[i].Index] = Bad[i].Value;
        Ddi = Sentinel;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
        CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
    }
    for (i = 2; i < COUNT(CopyPlain); i += Length)
    {
        Length = CopyPlain[i] >> 24;
        memcpy(Code, CopyPlain, i * 4);
        memcpy(Code + i, CopyPlain + i + Length, (COUNT(CopyPlain) - i - Length) * 4);
        Code[1] -= Length;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
    }
    memcpy(Code, CopyPlain, sizeof(Code));
    Code[4] = Code[39] = 13;
    Code[5] = 4096;
    Code[40] = 4095;
    Code[8] = Code[29] = 15;
    Code[11] = Code[27] = 127;
    Code[20] = 2;
    Code[32] = Code[37] = Code[45] = 1;
    for (i = 0; i < 4; ++i)
    {
        Code[38] = 0x00208006 | (i * 0x550);
        CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
        CHECK(Ddi.Kind == LG110_PS_SAMPLE_ALPHA && Ddi.Slots.Resource == 127 && Ddi.Slots.Sampler == 15);
        CHECK(Ddi.ConstantSlot == 13 && Ddi.ConstantIndex == 4095 && Ddi.ConstantComponent == i);
    }
    Code[37] = 0;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    return 0;
}

static int SampleExtentAlpha(void)
{
    static const uint32_t Checksum[] = {0x5ebadb21, 0x4c4f5963, 0x305899e6, 0x98eaab69};
    static const struct { unsigned Index; uint32_t Value; } Bad[] = {
        {5, 12}, {20, 0}, {21, 0x08002038}, {21, 0x08000000}, {22, 0x00100072}, {23, 1},
        {24, 0x00101016}, {25, 0}, {26, 0x00208ae6}, {26, 0x80208046}, {27, 1}, {28, 70},
        {29, 0x08000034}, {29, 0x08002033}, {30, 0x00100012}, {31, 1}, {32, 0x00101046},
        {33, 1}, {34, 0x00208046}, {34, 0x00208ba6}, {35, 1}, {36, 11}, {37, 0x0b002048},
        {40, 0x00101046}, {41, 1}, {43, 1}, {45, 1}, {46, 0x0010000a}, {47, 0x3f800000},
        {49, 0x001000f2}, {52, 1}, {55, 1}, {56, 0x00208e46}, {57, 1}, {58, 70}, {63, 1}, {64, 0x01000030},
    };
    uint32_t Dxbc[COUNT(CopyPlainPrefix) + COUNT(BlurCopyPS)], Code[COUNT(BlurCopyPS)];
    LG110_PIXEL_SHADER Ps, Ddi;
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    uint32_t i, Length, Bgra;

    memcpy(Dxbc, CopyPlainPrefix, sizeof(CopyPlainPrefix));
    memcpy(Dxbc + 1, Checksum, sizeof(Checksum));
    Dxbc[6] = sizeof(Dxbc);
    Dxbc[COUNT(CopyPlainPrefix) - 1] = sizeof(BlurCopyPS);
    memcpy(Dxbc + COUNT(CopyPlainPrefix), BlurCopyPS, sizeof(BlurCopyPS));
    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Dxbc, sizeof(Dxbc)));
    CHECK(Ps.Kind == LG110_PS_SAMPLE_EXTENT_ALPHA && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(Ps.ExtentSlot == 0 && Ps.ExtentIndex == 12);
    CHECK(Ps.ConstantSlot == 0 && Ps.ConstantIndex == 2 && Ps.ConstantComponent == 2);
    CHECK(!Lg110SolidShaderBgra(&Ps, &Bgra));
    memcpy(In, Vertex, sizeof(In));
    for (i = 0; i < COUNT(In); ++i)
        In[i].RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, BlurCopyPS, sizeof(BlurCopyPS), In, COUNT(In), &Output, 1));
    CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
    Dxbc[26] = 3;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
    for (i = 0; i < COUNT(Bad); ++i)
    {
        memcpy(Code, BlurCopyPS, sizeof(Code));
        Code[Bad[i].Index] = Bad[i].Value;
        Ddi = Sentinel;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
        CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
    }
    for (i = 2; i < COUNT(BlurCopyPS); i += Length)
    {
        Length = BlurCopyPS[i] >> 24;
        CHECK(Length && Length <= COUNT(BlurCopyPS) - i);
        memcpy(Code, BlurCopyPS, i * 4);
        memcpy(Code + i, BlurCopyPS + i + Length, (COUNT(BlurCopyPS) - i - Length) * 4);
        Code[1] -= Length;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
    }
    memcpy(Code, BlurCopyPS, sizeof(Code));
    Code[4] = Code[27] = Code[35] = Code[57] = 13;
    Code[5] = 4096;
    Code[28] = Code[36] = 4095;
    Code[58] = 0;
    Code[56] = 0x00208ff6;
    Code[20] = 4;
    Code[23] = Code[33] = 1;
    Code[31] = Code[41] = 2;
    Code[39] = Code[52] = 3;
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_SAMPLE_EXTENT_ALPHA && Ddi.ExtentSlot == 13 && Ddi.ExtentIndex == 4095);
    CHECK(Ddi.ConstantSlot == 13 && Ddi.ConstantIndex == 0 && Ddi.ConstantComponent == 3);
    Code[33] = 0;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[33] = 1;
    Code[41] = 1;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    return 0;
}

static int SampleModulate(void)
{
    static const uint32_t Checksum[] = {0xea64bb05, 0xae070d49, 0x934c1bf8, 0x725d9d1c};
    static const struct { unsigned Index; uint32_t Value; } Bad[] = {
        {3, 0}, {7, 17}, {21, 0x08002038}, {22, 0x001000f2}, {23, 1}, {24, 0x00101016},
        {25, 0}, {26, 0x00208ae6}, {27, 1}, {28, 70}, {29, 0x0800001d}, {30, 0x00100032},
        {31, 1}, {32, 0x00004002}, {33, 0x3f800000}, {34, 0x00208ff6}, {35, 1}, {36, 70},
        {37, 0x08000038}, {38, 0x00100072}, {39, 1}, {40, 0x80208046}, {41, 1}, {42, 16},
        {43, 0x00101046}, {44, 1}, {45, 0x0800200e}, {46, 0x00100072}, {47, 1}, {48, 0x00100016},
        {49, 1}, {50, 0x00208046}, {51, 1}, {52, 18}, {53, 0x09000036}, {54, 0x001000f2},
        {55, 1}, {56, 0x00100556}, {57, 1}, {58, 0x00101046}, {59, 1}, {60, 0x00100046}, {61, 0},
        {62, 0x0b00004a}, {63, 0x00100072}, {64, 1}, {65, 0x00101046}, {66, 1}, {67, 0x00107e16},
        {68, 1}, {70, 1}, {71, 0x0010000a}, {72, 0x3f800000}, {73, 0x08002038}, {74, 0x00102072},
        {75, 1}, {76, 0x00100246}, {77, 1}, {78, 0x00208e46}, {78, 0x80208aa6}, {79, 1},
        {80, 70}, {81, 0x01000030},
    };
    uint32_t Dxbc[COUNT(CopyPlainPrefix) + COUNT(PictureLayerPS)], Code[COUNT(PictureLayerPS) + 11];
    LG110_PIXEL_SHADER Ps, Ddi;
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    uint32_t i, Length, Bgra;

    memcpy(Dxbc, CopyPlainPrefix, sizeof(CopyPlainPrefix));
    memcpy(Dxbc + 1, Checksum, sizeof(Checksum));
    Dxbc[6] = sizeof(Dxbc);
    Dxbc[COUNT(CopyPlainPrefix) - 1] = sizeof(PictureLayerPS);
    memcpy(Dxbc + COUNT(CopyPlainPrefix), PictureLayerPS, sizeof(PictureLayerPS));
    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Dxbc, sizeof(Dxbc)));
    CHECK(Ps.Kind == LG110_PS_SAMPLE_MODULATE && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(Ps.SizeSlot == 0 && Ps.SizeIndex == 2 && Ps.ExtentSlot == 0 && Ps.ExtentIndex == 17);
    CHECK(Ps.ConstantSlot == 0 && Ps.ConstantIndex == 2 && Ps.ConstantComponent == 2);
    CHECK(!Lg110SolidShaderBgra(&Ps, &Bgra));
    memcpy(In, Vertex, sizeof(In));
    for (i = 0; i < COUNT(In); ++i)
        In[i].RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, PictureLayerPS, sizeof(PictureLayerPS), In, COUNT(In), &Output, 1));
    CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
    Dxbc[26] = 3;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
    for (i = 0; i < COUNT(Bad); ++i)
    {
        memcpy(Code, PictureLayerPS, sizeof(PictureLayerPS));
        Code[Bad[i].Index] = Bad[i].Value;
        Ddi = Sentinel;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(PictureLayerPS), Vertex, COUNT(Vertex), &Output, 1));
        CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
    }
    for (i = 2; i < COUNT(PictureLayerPS); i += Length)
    {
        Length = PictureLayerPS[i] >> 24;
        CHECK(Length && Length <= 11 && Length <= COUNT(PictureLayerPS) - i);
        memcpy(Code, PictureLayerPS, i * 4);
        memcpy(Code + i, PictureLayerPS + i + Length, (COUNT(PictureLayerPS) - i - Length) * 4);
        Code[1] -= Length;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
        memcpy(Code + i, PictureLayerPS + i, Length * 4);
        memcpy(Code + i + Length, PictureLayerPS + i, (COUNT(PictureLayerPS) - i) * 4);
        Code[1] = COUNT(PictureLayerPS) + Length;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
    }
    memcpy(Code, PictureLayerPS, sizeof(PictureLayerPS));
    Code[6] = Code[27] = Code[35] = Code[41] = Code[51] = Code[79] = 13;
    Code[7] = 4096;
    Code[28] = 4095;
    Code[36] = Code[42] = Code[52] = 4094;
    Code[78] = 0x00208ff6;
    Code[80] = 0;
    Code[3] = 6;
    Code[23] = Code[44] = 1;
    Code[31] = Code[57] = 2;
    Code[39] = Code[49] = 3;
    Code[47] = Code[59] = 4;
    Code[55] = Code[66] = 5;
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(PictureLayerPS), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_SAMPLE_MODULATE && Ddi.SizeSlot == 13 && Ddi.SizeIndex == 4095);
    CHECK(Ddi.ExtentSlot == 13 && Ddi.ExtentIndex == 4094);
    CHECK(Ddi.ConstantSlot == 13 && Ddi.ConstantIndex == 0 && Ddi.ConstantComponent == 3);
    Code[57] = 1;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(PictureLayerPS), Vertex, COUNT(Vertex), &Output, 1));
    Code[57] = 2;
    Code[59] = 3;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(PictureLayerPS), Vertex, COUNT(Vertex), &Output, 1));
    return 0;
}

static int BackdropPlain(void)
{
    static const uint32_t Checksum[] = {0x502d7996, 0xd70c7e2e, 0xcaf3aae8, 0xa1d52fd4};
    static const struct { unsigned Index; uint32_t Value; } Bad[] = {
        {5, 12}, {17, 0x00101032}, {18, 0}, {20, 0}, {21, 0x09002000}, {22, 0x00100072},
        {23, 1}, {24, 0x00101046}, {25, 0}, {26, 0x00208046}, {26, 0x80208ae6}, {27, 1},
        {27, 0x81}, {27, 0xc1}, {27, 0x80000041}, {28, 1}, {29, 70}, {30, 0x0800000e},
        {31, 0x00100012}, {32, 1}, {33, 0x00101046}, {34, 1}, {35, 0x00208046}, {36, 1}, {37, 5},
        {38, 0x05000036}, {38, 0x05006036}, {39, 0x001000f2}, {40, 1}, {41, 0x00100016}, {42, 1},
        {43, 0x08002038}, {46, 0x00101046}, {47, 1}, {50, 70}, {51, 0x08000034}, {58, 11},
        {59, 0x0b00004a}, {62, 0x00101046}, {63, 1}, {65, 1}, {67, 1}, {69, 0x3f800000},
        {70, 0x08000000}, {71, 0x001000f2}, {72, 1}, {73, 0x00100e46}, {74, 1}, {75, 0x00208ff6},
        {76, 1}, {77, 3}, {78, 0x05002036}, {82, 1}, {86, 0x00208006}, {87, 1}, {88, 3}, {93, 1},
    };
    uint32_t Dxbc[COUNT(CopyPlainPrefix) + COUNT(BackdropPlainPS)], Code[COUNT(BackdropPlainPS) + 11];
    LG110_PIXEL_SHADER Ps, Ddi;
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    uint32_t i, Length, Bgra;

    memcpy(Dxbc, CopyPlainPrefix, sizeof(CopyPlainPrefix));
    memcpy(Dxbc + 1, Checksum, sizeof(Checksum));
    Dxbc[6] = sizeof(Dxbc);
    Dxbc[26] = 3;
    Dxbc[32] = 0x0c0c;
    Dxbc[COUNT(CopyPlainPrefix) - 1] = sizeof(BackdropPlainPS);
    memcpy(Dxbc + COUNT(CopyPlainPrefix), BackdropPlainPS, sizeof(BackdropPlainPS));
    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Dxbc, sizeof(Dxbc)));
    CHECK(Ps.Kind == LG110_PS_BACKDROP_PLAIN && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(Ps.CaptureSlot == 0 && Ps.CaptureIndex == 4 && Ps.ExtentSlot == 0 && Ps.ExtentIndex == 12);
    CHECK(Ps.ConstantSlot == 0 && Ps.ConstantIndex == 2 && Ps.ConstantComponent == 2);
    CHECK(!Lg110SolidShaderBgra(&Ps, &Bgra));
    memcpy(In, Vertex, sizeof(In));
    for (i = 0; i < COUNT(In); ++i)
        In[i].RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, BackdropPlainPS, sizeof(BackdropPlainPS), In, COUNT(In), &Output, 1));
    CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
    CHECK(!Lg110TranslatePixelShader(&Ddi, BackdropPlainPS, sizeof(BackdropPlainPS), Inputs, COUNT(Inputs), &Output, 1));
    Dxbc[26] = 0x0303;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
    Dxbc[32] = 12;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
    Dxbc[26] = 3;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
    for (i = 0; i < COUNT(Bad); ++i)
    {
        memcpy(Code, BackdropPlainPS, sizeof(BackdropPlainPS));
        Code[Bad[i].Index] = Bad[i].Value;
        Ddi = Sentinel;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(BackdropPlainPS), Vertex, COUNT(Vertex), &Output, 1));
        CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
    }
    for (i = 2; i < COUNT(BackdropPlainPS); i += Length)
    {
        Length = BackdropPlainPS[i] >> 24;
        CHECK(Length && Length <= 11 && Length <= COUNT(BackdropPlainPS) - i);
        memcpy(Code, BackdropPlainPS, i * 4);
        memcpy(Code + i, BackdropPlainPS + i + Length, (COUNT(BackdropPlainPS) - i - Length) * 4);
        Code[1] -= Length;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
        memcpy(Code + i, BackdropPlainPS + i, Length * 4);
        memcpy(Code + i + Length, BackdropPlainPS + i, (COUNT(BackdropPlainPS) - i) * 4);
        Code[1] = COUNT(BackdropPlainPS) + Length;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
    }
    memcpy(Code, BackdropPlainPS, sizeof(BackdropPlainPS));
    Code[4] = Code[28] = Code[36] = Code[49] = Code[57] = Code[76] = Code[87] = 13;
    Code[5] = 4096;
    Code[29] = Code[37] = 4095;
    Code[50] = Code[58] = 4094;
    Code[75] = Code[86] = 0x00208ff6;
    Code[77] = Code[88] = 0;
    Code[20] = 9;
    Code[23] = Code[34] = 1;
    Code[32] = Code[42] = 2;
    Code[40] = Code[47] = 3;
    Code[45] = Code[55] = 4;
    Code[53] = Code[63] = 5;
    Code[61] = Code[74] = 6;
    Code[72] = Code[82] = 7;
    Code[80] = Code[85] = Code[93] = 8;
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(BackdropPlainPS), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_BACKDROP_PLAIN && Ddi.CaptureSlot == 13 && Ddi.CaptureIndex == 4095);
    CHECK(Ddi.ExtentSlot == 13 && Ddi.ExtentIndex == 4094);
    CHECK(Ddi.ConstantSlot == 13 && Ddi.ConstantIndex == 0 && Ddi.ConstantComponent == 3);
    Code[82] = 6;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(BackdropPlainPS), Vertex, COUNT(Vertex), &Output, 1));
    return 0;
}

static int RemapTemps(uint32_t *Code, const uint32_t *Map, unsigned Temps)
{
    unsigned i;
    for (i = 2; i < Code[1]; ++i)
    {
        if ((Code[i] & 0x7ffff000u) == 0x00100000u)
        {
            i += (Code[i] >> 31) + 1;
            CHECK(i < Code[1] && Code[i] < Temps);
            Code[i] = Map[Code[i]];
        }
    }
    return 0;
}

static int TempMutations(const uint32_t *Tokens, unsigned Words, unsigned Temps)
{
    uint32_t Code[COUNT(VisualPS) + 15];
    LG110_PIXEL_SHADER Ddi;
    unsigned i, Length;
    CHECK(Words <= COUNT(VisualPS) && Tokens[1] == Words && Temps <= 8);
    for (i = 2; i < Words; i += Length)
    {
        Length = Tokens[i] >> 24;
        CHECK(Length && Length <= COUNT(Code) - Words && Length <= Words - i);
        memcpy(Code, Tokens, i * 4);
        memcpy(Code + i, Tokens + i + Length, (Words - i - Length) * 4);
        Code[1] -= Length;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
        memcpy(Code + i, Tokens + i, Length * 4);
        memcpy(Code + i + Length, Tokens + i, (Words - i) * 4);
        Code[1] = Words + Length;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
    }
    for (i = 1; i < Temps; ++i)
    {
        for (unsigned j = 0; j < i; ++j)
        {
            uint32_t Alias[] = {0, 1, 2, 3, 4, 5, 6, 7};
            Alias[i] = j;
            memcpy(Code, Tokens, Words * 4);
            CHECK(!RemapTemps(Code, Alias, Temps));
            Ddi = Sentinel;
            CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Words * 4, Vertex, COUNT(Vertex), &Output, 1));
            CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
        }
    }
    return 0;
}

static int Copy(void)
{
    static const uint32_t Reverse[] = {3, 2, 1, 0};
    static const uint32_t Checksum[] = {0x17a3d110, 0x88028e23, 0x09984878, 0x50097454};
    uint32_t Dxbc[COUNT(CopyPlainPrefix) + COUNT(CopyPS)], Code[COUNT(CopyPS)];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    unsigned i, Bit;

    memcpy(Dxbc, CopyPlainPrefix, sizeof(CopyPlainPrefix));
    memcpy(Dxbc + 1, Checksum, sizeof(Checksum));
    Dxbc[6] = sizeof(Dxbc);
    Dxbc[COUNT(CopyPlainPrefix) - 1] = sizeof(CopyPS);
    memcpy(Dxbc + COUNT(CopyPlainPrefix), CopyPS, sizeof(CopyPS));
    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Dxbc, sizeof(Dxbc)));
    CHECK(Ps.Kind == LG110_PS_COPY && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(!Ps.ScaleSlot && Ps.ScaleIndex == 51 && !Ps.OriginSlot && Ps.OriginIndex == 13);
    CHECK(!Ps.ExtentSlot && Ps.ExtentIndex == 12 && !Ps.ConstantSlot && Ps.ConstantIndex == 2 &&
          Ps.ConstantComponent == 2);
    memcpy(In, Vertex, sizeof(In));
    for (i = 0; i < COUNT(In); ++i)
        In[i].RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, CopyPS, sizeof(CopyPS), In, COUNT(In), &Output, 1));
    CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
    Dxbc[26] = 3;
    Dxbc[32] = 0x0c0c;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
    memcpy(Code, CopyPS, sizeof(CopyPS));
    for (i = 21; i < COUNT(CopyPS); ++i)
    {
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = CopyPS[i] ^ (1u << Bit);
            Ddi = Sentinel;
            if ((i == 77 || i == 244) && Code[i] < Code[5])
            {
                CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(CopyPS), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(Ddi.Kind == LG110_PS_COPY && (i == 77 ? Ddi.ExtentIndex : Ddi.ConstantIndex) == Code[i]);
            }
            else if (i == 90 && Bit == 10)
            {
                CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(CopyPS), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
            }
            else
            {
                CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(CopyPS), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
            }
        }
        Code[i] = CopyPS[i];
    }
    CHECK(!TempMutations(CopyPS, COUNT(CopyPS), 4));
    memcpy(Code, CopyPS, sizeof(CopyPS));
    Code[4] = Code[27] = Code[35] = Code[41] = Code[58] = Code[68] = Code[76] = Code[102] = Code[243] = 13;
    Code[5] = 4096;
    Code[8] = Code[95] = 15;
    Code[11] = Code[93] = 127;
    Code[28] = Code[36] = Code[59] = Code[103] = 4095;
    Code[42] = Code[69] = 4094;
    Code[77] = 4093;
    Code[242] = 0x00208ff6;
    Code[244] = 4092;
    CHECK(!RemapTemps(Code, Reverse, COUNT(Reverse)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(CopyPS), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_COPY && Ddi.Slots.Sampler == 15 && Ddi.Slots.Resource == 127);
    CHECK(Ddi.ScaleSlot == 13 && Ddi.ScaleIndex == 4095 && Ddi.OriginSlot == 13 && Ddi.OriginIndex == 4094);
    CHECK(Ddi.ExtentSlot == 13 && Ddi.ExtentIndex == 4093 && Ddi.ConstantSlot == 13 &&
          Ddi.ConstantIndex == 4092 && Ddi.ConstantComponent == 3);
    return 0;
}

static int FilterInner(void)
{
    static const uint32_t Checksum[] = {0x8e2609bb, 0x68da9637, 0x18881e46, 0xb56f0274};
    static const uint32_t Registers[] = {4095, 4094, 17, 9};
    uint32_t Dxbc[COUNT(CopyPlainPrefix) + COUNT(FilterInnerPS)], Code[COUNT(FilterInnerPS)];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    unsigned i, Bit;

    memcpy(Dxbc, CopyPlainPrefix, sizeof(CopyPlainPrefix));
    memcpy(Dxbc + 1, Checksum, sizeof(Checksum));
    Dxbc[6] = sizeof(Dxbc);
    Dxbc[COUNT(CopyPlainPrefix) - 1] = sizeof(FilterInnerPS);
    memcpy(Dxbc + COUNT(CopyPlainPrefix), FilterInnerPS, sizeof(FilterInnerPS));
    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Dxbc, sizeof(Dxbc)));
    CHECK(Ps.Kind == LG110_PS_FILTER_INNER && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(!Ps.OriginSlot && Ps.OriginIndex == 13 && !Ps.ExtentSlot && Ps.ExtentIndex == 12);
    CHECK(!Ps.FilterSlot && Ps.FilterIndex == 11 && !Ps.TapsSlot && Ps.TapsIndex == 18 && Ps.TapCapacity == 33);
    memcpy(In, Vertex, sizeof(In));
    for (i = 0; i < COUNT(In); ++i)
        In[i].RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, FilterInnerPS, sizeof(FilterInnerPS), In, COUNT(In), &Output, 1));
    CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
    In[1].Register = 2;
    CHECK(!Lg110TranslatePixelShader(&Ddi, FilterInnerPS, sizeof(FilterInnerPS), In, COUNT(In), &Output, 1));
    Dxbc[26] = 3;
    Dxbc[32] = 0x0c0c;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
    CHECK(!TempMutations(FilterInnerPS, COUNT(FilterInnerPS), 4));
    memcpy(Code, FilterInnerPS, sizeof(Code));
    for (i = 21; i < COUNT(Code); ++i)
    {
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = FilterInnerPS[i] ^ (1u << Bit);
            Ddi = Sentinel;
            CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
            CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
        }
        Code[i] = FilterInnerPS[i];
    }
    for (i = 2; i < COUNT(Code); ++i)
    {
        Code[1] = i;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, i * 4, Vertex, COUNT(Vertex), &Output, 1));
    }
    Code[1] = COUNT(Code);
    Code[5] = 18;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[4] = Code[27] = Code[33] = Code[43] = Code[51] = Code[70] = Code[92] = Code[115] = Code[118] =
        Code[135] = Code[143] = Code[170] = Code[178] = Code[209] = 13;
    Code[5] = Code[20] = 4096;
    Code[8] = Code[61] = Code[153] = Code[188] = 15;
    Code[11] = Code[59] = Code[151] = Code[186] = 127;
    Code[28] = Code[52] = Code[144] = Code[179] = 23;
    Code[34] = Code[44] = Code[136] = Code[171] = 24;
    Code[93] = Code[116] = 25;
    Code[71] = Code[119] = Code[210] = 4063;
    CHECK(!RemapTemps(Code, Registers, COUNT(Registers)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_FILTER_INNER && Ddi.Slots.Sampler == 15 && Ddi.Slots.Resource == 127);
    CHECK(Ddi.ExtentSlot == 13 && Ddi.ExtentIndex == 23 && Ddi.OriginSlot == 13 && Ddi.OriginIndex == 24);
    CHECK(Ddi.FilterSlot == 13 && Ddi.FilterIndex == 25 && Ddi.TapsSlot == 13 && Ddi.TapsIndex == 4063);
    CHECK(Ddi.TapCapacity == 33);
    Code[5] = 4065;
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(Ddi.TapCapacity == 2);
    Code[20] = 4095;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[20] = 4096;
    Code[71] = Code[119] = Code[210] = 0xffffffffu;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    return 0;
}

static int Filter(void)
{
    static const uint32_t Checksum[] = {0xaf8311d3, 0x28b9e5ac, 0x4d4cf0cd, 0x4b09488b};
    static const uint32_t Registers[] = {4095, 15, 4094, 17, 0};
    static const unsigned Origin[] = {34, 61, 152, 173, 274, 365, 386, 430, 521, 542};
    static const unsigned Extent[] = {28, 69, 146, 181, 282, 359, 394, 438, 515, 550};
    static const unsigned MirrorBlocks[][2] = {{50, 161}, {263, 374}, {419, 530}};
    uint32_t Dxbc[COUNT(CopyPlainPrefix) + COUNT(FilterPS)], Code[COUNT(FilterPS)];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    unsigned i, Bit;

    memcpy(Dxbc, CopyPlainPrefix, sizeof(CopyPlainPrefix));
    memcpy(Dxbc + 1, Checksum, sizeof(Checksum));
    Dxbc[6] = sizeof(Dxbc);
    Dxbc[COUNT(CopyPlainPrefix) - 1] = sizeof(FilterPS);
    memcpy(Dxbc + COUNT(CopyPlainPrefix), FilterPS, sizeof(FilterPS));
    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Dxbc, sizeof(Dxbc)));
    CHECK(Ps.Kind == LG110_PS_FILTER && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(!Ps.FlagsSlot && Ps.FlagsIndex == 8 && !Ps.FilterSlot && Ps.FilterIndex == 11);
    CHECK(!Ps.OriginSlot && Ps.OriginIndex == 13 && !Ps.ExtentSlot && Ps.ExtentIndex == 12);
    CHECK(!Ps.TapsSlot && Ps.TapsIndex == 18 && Ps.TapCapacity == 33);
    memcpy(In, Vertex, sizeof(In));
    for (i = 0; i < COUNT(In); ++i)
        In[i].RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, FilterPS, sizeof(FilterPS), In, COUNT(In), &Output, 1));
    CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
    In[1].Register = 2;
    CHECK(!Lg110TranslatePixelShader(&Ddi, FilterPS, sizeof(FilterPS), In, COUNT(In), &Output, 1));
    Dxbc[26] = 3;
    Dxbc[32] = 0x0c0c;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
    CHECK(!TempMutations(FilterPS, COUNT(FilterPS), 5));
    for (i = 0; i < COUNT(MirrorBlocks); ++i)
    {
        unsigned Start = MirrorBlocks[i][0], End = MirrorBlocks[i][1];
        memcpy(Code, FilterPS, Start * 4);
        memcpy(Code + Start, FilterPS + End, (COUNT(FilterPS) - End) * 4);
        Code[1] -= End - Start;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
    }
    memcpy(Code, FilterPS, sizeof(Code));
    for (i = 0; i < COUNT(Code); ++i)
    {
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = FilterPS[i] ^ (1u << Bit);
            Ddi = Sentinel;
            if ((i == 5 && Code[i] >= 19 && Code[i] <= 4096) || (i == 20 && Code[i] >= 5 && Code[i] <= 4096) ||
                (i == 47 && Code[i] < Code[5]))
            {
                LG110_PIXEL_SHADER Expected = Ps;
                if (i == 47)
                    Expected.FlagsIndex = Code[i];
                CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Expected, sizeof(Ddi)));
            }
            else
            {
                CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
            }
        }
        Code[i] = FilterPS[i];
    }
    for (i = 2; i < COUNT(Code); ++i)
    {
        Code[1] = i;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, i * 4, Vertex, COUNT(Vertex), &Output, 1));
    }
    Code[1] = COUNT(Code);
    Code[5] = 19;
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(Ddi.TapCapacity == 1);
    Code[5] = 18;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[4] = Code[46] = Code[199] = Code[221] = Code[244] = Code[247] = Code[580] = 13;
    for (i = 0; i < COUNT(Origin); ++i)
    {
        Code[Origin[i] - 1] = 13;
        Code[Origin[i]] = 41;
    }
    for (i = 0; i < COUNT(Extent); ++i)
    {
        Code[Extent[i] - 1] = 13;
        Code[Extent[i]] = 42;
    }
    Code[5] = Code[20] = 4096;
    Code[8] = Code[190] = Code[403] = Code[559] = 15;
    Code[11] = Code[188] = Code[401] = Code[557] = 127;
    Code[47] = 4095;
    Code[222] = Code[245] = 43;
    Code[200] = Code[248] = Code[581] = 4062;
    CHECK(!RemapTemps(Code, Registers, COUNT(Registers)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_FILTER && Ddi.Slots.Sampler == 15 && Ddi.Slots.Resource == 127);
    CHECK(Ddi.FlagsSlot == 13 && Ddi.FlagsIndex == 4095 && Ddi.FilterSlot == 13 && Ddi.FilterIndex == 43);
    CHECK(Ddi.OriginSlot == 13 && Ddi.OriginIndex == 41 && Ddi.ExtentSlot == 13 && Ddi.ExtentIndex == 42);
    CHECK(Ddi.TapsSlot == 13 && Ddi.TapsIndex == 4062 && Ddi.TapCapacity == 33);
    Code[47] = 4096;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    return 0;
}

static int WindowPlain(void)
{
    static const uint32_t Checksum[] = {0x63302399, 0xb9e95460, 0xb6c97fb6, 0x55b18c58};
    static const uint32_t Registers[] = {15, 4095, 0, 18, 4094};
    static const struct { unsigned Index; uint32_t Value; } BadSignature[] = {
        {22, 1}, {25, 2}, {26, 3}, {26, 0x0103}, {28, 0}, {31, 2}, {32, 12}, {32, 0x040c},
    };
    uint32_t Dxbc[COUNT(CopyPlainPrefix) + COUNT(WindowPlainPS)], Code[COUNT(WindowPlainPS)];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    unsigned i, Bit;

    memcpy(Dxbc, CopyPlainPrefix, sizeof(CopyPlainPrefix));
    memcpy(Dxbc + 1, Checksum, sizeof(Checksum));
    Dxbc[6] = sizeof(Dxbc);
    Dxbc[32] = 0x0c0c;
    Dxbc[COUNT(CopyPlainPrefix) - 1] = sizeof(WindowPlainPS);
    memcpy(Dxbc + COUNT(CopyPlainPrefix), WindowPlainPS, sizeof(WindowPlainPS));
    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Dxbc, sizeof(Dxbc)));
    CHECK(Ps.Kind == LG110_PS_WINDOW_PLAIN && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(!Ps.SizeSlot && Ps.SizeIndex == 2 && !Ps.ExtentSlot && Ps.ExtentIndex == 17);
    CHECK(!Ps.CaptureSlot && Ps.CaptureIndex == 4 && !Ps.ConstantSlot && Ps.ConstantIndex == 2 &&
          Ps.ConstantComponent == 2);
    for (i = 0; i < COUNT(BadSignature); ++i)
    {
        unsigned Index = BadSignature[i].Index;
        uint32_t Saved = Dxbc[Index];
        Dxbc[Index] = BadSignature[i].Value;
        Ddi = Sentinel;
        CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
        CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
        Dxbc[Index] = Saved;
    }
    memcpy(In, Vertex, sizeof(In));
    for (i = 0; i < COUNT(In); ++i)
        In[i].RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, WindowPlainPS, sizeof(WindowPlainPS), In, COUNT(In), &Output, 1));
    CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
    CHECK(!Lg110TranslatePixelShader(&Ddi, WindowPlainPS, sizeof(WindowPlainPS), In, 2, &Output, 1));
    In[2].Register = 2;
    CHECK(!Lg110TranslatePixelShader(&Ddi, WindowPlainPS, sizeof(WindowPlainPS), In, COUNT(In), &Output, 1));
    In[2] = In[1];
    CHECK(!Lg110TranslatePixelShader(&Ddi, WindowPlainPS, sizeof(WindowPlainPS), In, COUNT(In), &Output, 1));
    CHECK(!TempMutations(WindowPlainPS, COUNT(WindowPlainPS), 5));
    memcpy(Code, CopyPlain, 19 * sizeof(*Code));
    memcpy(Code + 19, WindowPlainPS + 19, 3 * sizeof(*Code));
    memcpy(Code + 22, CopyPlain + 19, sizeof(CopyPlain) - 19 * sizeof(*Code));
    Code[1] = COUNT(CopyPlain) + 3;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
    memcpy(Code, WindowPlainPS, sizeof(Code));
    for (i = 0; i < COUNT(Code); ++i)
    {
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = WindowPlainPS[i] ^ (1u << Bit);
            Ddi = Sentinel;
            if ((i == 5 && Code[i] >= 18 && Code[i] <= 4096) || (i == 23 && Code[i] >= 5 && Code[i] <= 4096))
            {
                CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ps, &Ddi, sizeof(Ps)));
            }
            else
            {
                CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
            }
        }
        Code[i] = WindowPlainPS[i];
    }
    for (i = 2; i < COUNT(Code); ++i)
    {
        Code[1] = i;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, i * 4, Vertex, COUNT(Vertex), &Output, 1));
    }
    Code[1] = COUNT(Code);
    Code[5] = 17;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[5] = 4096;
    Code[4] = Code[30] = Code[38] = Code[44] = Code[54] = Code[87] = Code[98] = Code[107] = Code[124] =
        Code[127] = Code[191] = Code[466] = 13;
    Code[31] = Code[88] = Code[128] = Code[192] = Code[467] = 4095;
    Code[39] = Code[45] = Code[55] = 4094;
    Code[99] = Code[108] = Code[125] = 4093;
    Code[8] = Code[73] = 15;
    Code[11] = Code[71] = 127;
    Code[18] = Code[21] = Code[28] = Code[64] = Code[104] = 31;
    Code[23] = 4096;
    memcpy(In, Vertex, sizeof(In));
    In[1].Register = In[2].Register = 31;
    CHECK(!RemapTemps(Code, Registers, COUNT(Registers)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_WINDOW_PLAIN && Ddi.Slots.Input == 31 && Ddi.Slots.Sampler == 15 &&
          Ddi.Slots.Resource == 127);
    CHECK(Ddi.SizeSlot == 13 && Ddi.SizeIndex == 4095 && Ddi.ExtentSlot == 13 && Ddi.ExtentIndex == 4094);
    CHECK(Ddi.CaptureSlot == 13 && Ddi.CaptureIndex == 4093 && Ddi.ConstantSlot == 13 &&
          Ddi.ConstantIndex == 4095 && Ddi.ConstantComponent == 2);
    Code[23] = 4095;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    Code[23] = 4096;
    Code[99] = Code[108] = Code[125] = 4096;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    return 0;
}

static int WindowShaderCases(LG110_PIXEL_SHADER *Ps, const uint32_t *Tokens, unsigned Words,
                             const uint32_t Checksum[4], const unsigned Blocks[][2], unsigned BlockCount,
                             int ScreenOnly)
{
    uint32_t Dxbc[COUNT(CopyPlainPrefix) + COUNT(WindowPS)];
    uint32_t *Code = Dxbc + COUNT(CopyPlainPrefix);
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ddi;
    unsigned i, Bytes = Words * 4;

    CHECK(Words <= COUNT(WindowPS) && Words > 23);
    memcpy(Dxbc, CopyPlainPrefix, sizeof(CopyPlainPrefix));
    memcpy(Dxbc + 1, Checksum, 4 * sizeof(*Checksum));
    Dxbc[6] = sizeof(CopyPlainPrefix) + Bytes;
    Dxbc[26] = ScreenOnly ? 3 : 0x0303;
    Dxbc[32] = 0x0c0c;
    Dxbc[COUNT(CopyPlainPrefix) - 1] = Bytes;
    memcpy(Code, Tokens, Bytes);
    CHECK(Lg110TranslateDxbcPixelShader(Ps, Dxbc, Dxbc[6]));
    memcpy(In, Vertex, sizeof(In));
    for (i = 0; i < COUNT(In); ++i)
        In[i].RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, Tokens, Bytes, In, COUNT(In), &Output, 1));
    CHECK(!memcmp(Ps, &Ddi, sizeof(Ddi)));
    CHECK(!Lg110TranslatePixelShader(&Ddi, Tokens, Bytes, In, 2, &Output, 1));
    In[2].Register = 2;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Tokens, Bytes, In, COUNT(In), &Output, 1));
    Dxbc[32] = 12;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, Dxbc[6]));
    Dxbc[32] = 0x0c0c;
    Dxbc[26] = ScreenOnly ? 0x0303 : 3;
    CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, Dxbc[6]));
    CHECK(!TempMutations(Tokens, Words, Tokens[ScreenOnly ? 13 : 23]));
    for (i = 0; i < BlockCount; ++i)
    {
        unsigned Start = Blocks[i][0], End = Blocks[i][1];
        CHECK(Start >= 2 && Start < End && End <= Words);
        memcpy(Code, Tokens, Start * 4);
        memcpy(Code + Start, Tokens + End, (Words - End) * 4);
        Code[1] -= End - Start;
        Ddi = Sentinel;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
        CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
    }
    memcpy(Code, Tokens, Bytes);
    for (i = 2; i < Words; ++i)
    {
        Code[1] = i;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, i * 4, Vertex, COUNT(Vertex), &Output, 1));
    }
    return 0;
}

static int Window(void)
{
    static const uint32_t Checksum[] = {0x807baae0, 0x1fcdcff6, 0x109e4395, 0x43ee0f1a};
    static const uint32_t Registers[] = {4095, 0, 9, 123, 8, 2056, 4, 7};
    static const unsigned Blocks[][2] = {
        {70, 136}, {147, 283}, {288, 339}, {344, 735}, {748, 799}, {812, 1184},
        {1197, 1450}, {1344, 1408}, {1463, 1524}, {1524, 1570},
    };
    uint32_t Code[COUNT(WindowPS)];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    unsigned i, Bit;

    CHECK(!WindowShaderCases(&Ps, WindowPS, COUNT(WindowPS), Checksum, Blocks, COUNT(Blocks), 0));
    CHECK(Ps.Kind == LG110_PS_WINDOW && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(!Ps.SizeSlot && Ps.SizeIndex == 2 && !Ps.ExtentSlot && Ps.ExtentIndex == 17);
    CHECK(!Ps.ScaleSlot && Ps.ScaleIndex == 51 && !Ps.OriginSlot && Ps.OriginIndex == 13);
    CHECK(!Ps.SampleExtentSlot && Ps.SampleExtentIndex == 12 && !Ps.CaptureSlot && Ps.CaptureIndex == 4);
    CHECK(!Ps.FlagsSlot && Ps.FlagsIndex == 8 && !Ps.ExtraSlot && Ps.ExtraIndex == 9);
    CHECK(!Ps.BrushSlot && Ps.BrushIndex == 5 && !Ps.ColorizationSlot && Ps.ColorizationIndex == 6);
    CHECK(!Ps.ClientSlot && Ps.ClientIndex == 3 && !Ps.FrameClientSlot && Ps.FrameClientIndex == 15);
    CHECK(!Ps.ColorKeySlot && Ps.ColorKeyIndex == 7 && !Ps.ConstantSlot && Ps.ConstantIndex == 2 &&
          Ps.ConstantComponent == 2);
    memcpy(Code, WindowPS, sizeof(Code));
    for (i = 0; i < COUNT(Code); ++i)
    {
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = WindowPS[i] ^ (1u << Bit);
            Ddi = Sentinel;
            if ((i == 5 && Code[i] >= 52 && Code[i] <= 4096) || (i == 23 && Code[i] >= 8 && Code[i] <= 4096) ||
                ((i == 126 || i == 304 || i == 1116) && Code[i] < Code[5]))
            {
                LG110_PIXEL_SHADER Expected = Ps;
                if (i == 126)
                    Expected.SampleExtentIndex = Code[i];
                if (i == 304)
                    Expected.ColorKeyIndex = Code[i];
                if (i == 1116)
                    Expected.ColorizationIndex = Code[i];
                CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Expected, &Ddi, sizeof(Ddi)));
            }
            else
            {
                CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
            }
        }
        Code[i] = WindowPS[i];
    }
    Code[5] = 51;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[4] = 13;
    Code[5] = Code[23] = 4096;
    Code[8] = Code[144] = 15;
    Code[11] = Code[142] = 127;
    Code[18] = Code[21] = Code[33] = Code[69] = Code[382] = 31;
    memcpy(In, Vertex, sizeof(In));
    In[1].Register = In[2].Register = 31;
    for (i = 24; i < COUNT(Code); ++i)
    {
        if ((Code[i] & 0x7ffff000u) == 0x00208000u)
        {
            i += 1 + (Code[i] >> 31);
            CHECK(i + 1 < COUNT(Code));
            Code[i] = 13;
            Code[i + 1] += 4044;
        }
    }
    CHECK(!RemapTemps(Code, Registers, COUNT(Registers)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_WINDOW && Ddi.Slots.Input == 31 && Ddi.Slots.Resource == 127 && Ddi.Slots.Sampler == 15);
    CHECK(Ddi.ConstantSlot == 13 && Ddi.ConstantIndex == 4046 && Ddi.ConstantComponent == 2);
    CHECK(Ddi.SizeSlot == 13 && Ddi.SizeIndex == 4046 && Ddi.ExtentSlot == 13 && Ddi.ExtentIndex == 4061);
    CHECK(Ddi.ScaleSlot == 13 && Ddi.ScaleIndex == 4095 && Ddi.OriginSlot == 13 && Ddi.OriginIndex == 4057);
    CHECK(Ddi.SampleExtentSlot == 13 && Ddi.SampleExtentIndex == 4056 && Ddi.CaptureSlot == 13 && Ddi.CaptureIndex == 4048);
    CHECK(Ddi.FlagsSlot == 13 && Ddi.FlagsIndex == 4052 && Ddi.ExtraSlot == 13 && Ddi.ExtraIndex == 4053);
    CHECK(Ddi.BrushSlot == 13 && Ddi.BrushIndex == 4049 && Ddi.ColorizationSlot == 13 && Ddi.ColorizationIndex == 4050);
    CHECK(Ddi.ClientSlot == 13 && Ddi.ClientIndex == 4047 && Ddi.FrameClientSlot == 13 && Ddi.FrameClientIndex == 4059);
    CHECK(Ddi.ColorKeySlot == 13 && Ddi.ColorKeyIndex == 4051);
    Code[23] = 4095;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    Code[23] = 4096;
    Code[304] = 4096;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    return 0;
}

static int ChromeShader(void)
{
    static const uint32_t Checksum[] = {0xbc3c4eee, 0x837828f7, 0xfd001c2d, 0xc5323e0a};
    static const uint32_t Registers[] = {11, 0, 4095, 1, 21};
    static const unsigned Blocks[][2] = {{35, 54}, {59, 398}, {90, 120}, {128, 266}, {282, 340}, {387, 397}};
    uint32_t Code[COUNT(ChromePS)];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    unsigned i, Bit;

    CHECK(!WindowShaderCases(&Ps, ChromePS, COUNT(ChromePS), Checksum, Blocks, COUNT(Blocks), 0));
    CHECK(Ps.Kind == LG110_PS_CHROME && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(!Ps.ClientSlot && Ps.ClientIndex == 3 && !Ps.SizeSlot && Ps.SizeIndex == 2);
    CHECK(!Ps.ConstantSlot && Ps.ConstantIndex == 2 && Ps.ConstantComponent == 2);
    memcpy(Code, ChromePS, sizeof(Code));
    for (i = 0; i < COUNT(Code); ++i)
    {
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = ChromePS[i] ^ (1u << Bit);
            Ddi = Sentinel;
            if ((i == 5 && Code[i] >= 4 && Code[i] <= 4096) || (i == 23 && Code[i] >= 5 && Code[i] <= 4096))
            {
                CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ps, &Ddi, sizeof(Ddi)));
            }
            else
            {
                CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
            }
        }
        Code[i] = ChromePS[i];
    }
    Code[5] = 4;
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[5] = 3;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[5] = Code[23] = 4096;
    Code[4] = Code[42] = Code[48] = Code[52] = Code[65] = Code[132] = Code[407] = 13;
    Code[43] = Code[49] = Code[53] = 4095;
    Code[66] = Code[133] = Code[408] = 4094;
    Code[8] = Code[32] = 15;
    Code[11] = Code[30] = 127;
    Code[18] = Code[21] = Code[28] = Code[39] = 31;
    memcpy(In, Vertex, sizeof(In));
    In[1].Register = In[2].Register = 31;
    CHECK(!RemapTemps(Code, Registers, COUNT(Registers)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_CHROME && Ddi.Slots.Input == 31 && Ddi.Slots.Resource == 127 && Ddi.Slots.Sampler == 15);
    CHECK(Ddi.ClientSlot == 13 && Ddi.ClientIndex == 4095 && Ddi.SizeSlot == 13 && Ddi.SizeIndex == 4094);
    CHECK(Ddi.ConstantSlot == 13 && Ddi.ConstantIndex == 4094 && Ddi.ConstantComponent == 2);
    Code[23] = 4095;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    Code[23] = 4096;
    Code[43] = Code[49] = Code[53] = 4096;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    return 0;
}

static int BorderShader(void)
{
    static const uint32_t Checksum[] = {0x2f817621, 0x56516e7b, 0x149921ab, 0xf665ccbc};
    static const uint32_t Registers[] = {4095, 5, 7, 0, 18, 4094};
    static const unsigned Blocks[][2] = {
        {23, 44}, {44, 363}, {103, 109}, {144, 247}, {363, 761}, {452, 508},
        {542, 645}, {761, 774}, {774, 784}, {793, 800},
    };
    static const unsigned Uniforms[] = {22, 28, 49, 108, 114, 368, 789, 792, 805};
    uint32_t Code[COUNT(BorderPS) + 7];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    unsigned i, Bit;

    CHECK(!WindowShaderCases(&Ps, BorderPS, COUNT(BorderPS), Checksum, Blocks, COUNT(Blocks), 1));
    CHECK(Ps.Kind == LG110_PS_BORDER && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(!Ps.ClientSlot && Ps.ClientIndex == 3 && !Ps.SizeSlot && Ps.SizeIndex == 2);
    CHECK(!Ps.BrushSlot && Ps.BrushIndex == 5);
    memcpy(Code, BorderPS, sizeof(BorderPS));
    for (i = 0; i < COUNT(BorderPS); ++i)
    {
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = BorderPS[i] ^ (1u << Bit);
            Ddi = Sentinel;
            if ((i == 5 || i == 13) && Code[i] >= 6 && Code[i] <= 4096)
            {
                CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(BorderPS), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ps, &Ddi, sizeof(Ddi)));
            }
            else
            {
                CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(BorderPS), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
            }
        }
        Code[i] = BorderPS[i];
    }
    for (i = 0; i < 3; ++i)
    {
        unsigned Count = i == 0 ? 3 : i == 1 ? 4 : 7;
        memcpy(Code + 6, BackdropPlainPS + (i == 1 ? 9 : 6), Count * 4);
        memcpy(Code + 6 + Count, BorderPS + 6, sizeof(BorderPS) - 6 * 4);
        Code[1] = COUNT(BorderPS) + Count;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
    }
    memcpy(Code, BackdropPlainPS, 6 * 4);
    memcpy(Code + 6, BackdropPlainPS + 13, sizeof(BackdropPlainPS) - 13 * 4);
    Code[1] = COUNT(BackdropPlainPS) - 7;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
    memcpy(Code, BorderPS, sizeof(BorderPS));
    Code[5] = 6;
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(BorderPS), Vertex, COUNT(Vertex), &Output, 1));
    Code[5] = 5;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(BorderPS), Vertex, COUNT(Vertex), &Output, 1));
    Code[5] = Code[13] = 4096;
    Code[4] = 13;
    for (i = 0; i < COUNT(Uniforms); ++i)
        Code[Uniforms[i] - 1] = 13;
    Code[22] = Code[49] = Code[368] = 4095;
    Code[28] = Code[108] = Code[114] = Code[792] = 4094;
    Code[789] = Code[805] = 4093;
    Code[11] = Code[18] = 31;
    memcpy(In, Vertex, sizeof(In));
    In[1].Register = In[2].Register = 31;
    CHECK(!RemapTemps(Code, Registers, COUNT(Registers)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(BorderPS), In, COUNT(In), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_BORDER && Ddi.Slots.Input == 31 && !Ddi.Slots.Resource && !Ddi.Slots.Sampler);
    CHECK(Ddi.ClientSlot == 13 && Ddi.ClientIndex == 4095 && Ddi.SizeSlot == 13 && Ddi.SizeIndex == 4094);
    CHECK(Ddi.BrushSlot == 13 && Ddi.BrushIndex == 4093);
    Code[13] = 4095;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(BorderPS), In, COUNT(In), &Output, 1));
    Code[13] = 4096;
    Code[789] = Code[805] = 4096;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(BorderPS), In, COUNT(In), &Output, 1));
    return 0;
}

static int PositionSignatures(LG110_PIXEL_SHADER *Ps, const uint32_t *Tokens, size_t Bytes,
                              const uint32_t Checksum[4], uint32_t Position, uint32_t Uv)
{
    static const struct { unsigned Index; uint32_t Value; } BadSignature[] = {
        {16, 1}, {17, 0}, {17, 2}, {18, 2}, {19, 1}, {19, 2}, {20, 15}, {20, 0x010f}, {20, 0x0202},
        {20, 0x020f}, {20, 0x0303}, {20, 0x030f}, {20, 0x0f0f}, {26, 3}, {26, 0x0303}, {32, 0x0c0c},
    };
    uint32_t Dxbc[COUNT(CopyPlainPrefix) + COUNT(VisualPS)];
    size_t Size = sizeof(CopyPlainPrefix) + Bytes;
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ddi;
    unsigned i;

    CHECK(Bytes <= sizeof(VisualPS));
    memcpy(Dxbc, CopyPlainPrefix, sizeof(CopyPlainPrefix));
    memcpy(Dxbc + 1, Checksum, 4 * sizeof(*Checksum));
    Dxbc[6] = (uint32_t)Size;
    Dxbc[20] = Position;
    Dxbc[26] = Uv;
    Dxbc[COUNT(CopyPlainPrefix) - 1] = (uint32_t)Bytes;
    memcpy(Dxbc + COUNT(CopyPlainPrefix), Tokens, Bytes);
    CHECK(Lg110TranslateDxbcPixelShader(Ps, Dxbc, Size));
    for (i = 0; i < COUNT(BadSignature); ++i)
    {
        unsigned Index = BadSignature[i].Index;
        uint32_t Saved = Dxbc[Index];
        if (Saved == BadSignature[i].Value)
            continue;
        Dxbc[Index] = BadSignature[i].Value;
        Ddi = Sentinel;
        CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, Size));
        CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
        Dxbc[Index] = Saved;
    }
    memcpy(In, Vertex, sizeof(In));
    for (i = 0; i < COUNT(In); ++i)
        In[i].RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, Tokens, Bytes, In, COUNT(In), &Output, 1));
    CHECK(!memcmp(&Ddi, Ps, sizeof(Ddi)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Tokens, Bytes, In, Uv == 3 ? 1 : 2, &Output, 1));
    CHECK(!memcmp(&Ddi, Ps, sizeof(Ddi)));
    CHECK(!Lg110TranslatePixelShader(&Ddi, Tokens, Bytes, In + 1, 2, &Output, 1));
    if (Uv != 3)
        CHECK(!Lg110TranslatePixelShader(&Ddi, Tokens, Bytes, In, 1, &Output, 1));
    In[0].Register = 2;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Tokens, Bytes, In, COUNT(In), &Output, 1));
    return 0;
}

static int ProgramMutations(const uint32_t *Tokens, unsigned Words, unsigned Temps,
                            const unsigned (*Blocks)[2], unsigned Count)
{
    uint32_t Code[COUNT(VisualPS)];
    LG110_PIXEL_SHADER Ddi;
    unsigned i;
    CHECK(Words <= COUNT(Code) && Tokens[1] == Words);
    CHECK(!TempMutations(Tokens, Words, Temps));
    for (i = 0; i < Count; ++i)
    {
        unsigned Start = Blocks[i][0], End = Blocks[i][1];
        CHECK(Start >= 2 && Start < End && End <= Words);
        memcpy(Code, Tokens, Start * 4);
        memcpy(Code + Start, Tokens + End, (Words - End) * 4);
        Code[1] -= End - Start;
        Ddi = Sentinel;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
        CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
    }
    memcpy(Code, Tokens, Words * 4);
    for (i = 2; i < Words; ++i)
    {
        Code[1] = i;
        Ddi = Sentinel;
        CHECK(!Lg110TranslatePixelShader(&Ddi, Code, i * 4, Vertex, COUNT(Vertex), &Output, 1));
        CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
    }
    return 0;
}

static int ProgressiveShader(void)
{
    static const uint32_t Checksum[] = {0x5d2b03c8, 0x82575120, 0x897617ea, 0xdb926f6e};
    static const uint32_t Registers[] = {4095, 0};
    static const unsigned Uniforms[] = {32, 38, 46, 66, 72, 100, 108, 169, 175, 188, 202, 210, 287, 293, 314, 322};
    static const unsigned Blocks[][2] = {
        {25, 33}, {33, 59}, {67, 95}, {95, 162}, {162, 178}, {183, 302},
        {191, 302}, {211, 280}, {307, 323}, {334, 351},
    };
    uint32_t Code[COUNT(ProgressivePS)];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    unsigned i, Bit;

    CHECK(!PositionSignatures(&Ps, ProgressivePS, sizeof(ProgressivePS), Checksum, 0x020f, 0x0303));
    CHECK(Ps.Kind == LG110_PS_PROGRESSIVE && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(!Ps.ExtraSlot && Ps.ExtraIndex == 9 && !Ps.CaptureSlot && Ps.CaptureIndex == 4);
    CHECK(!Ps.OriginSlot && Ps.OriginIndex == 13 && !Ps.ExtentSlot && Ps.ExtentIndex == 12);
    CHECK(!Ps.FlagsSlot && Ps.FlagsIndex == 8);
    memcpy(In, Vertex, sizeof(In));
    memcpy(Code, PointerPS, 12 * 4);
    memcpy(Code + 12, ProgressivePS + 16, 4 * 4);
    memcpy(Code + 16, PointerPS + 12, sizeof(PointerPS) - 12 * 4);
    Code[1] = COUNT(PointerPS) + 4;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, Code[1] * 4, Vertex, COUNT(Vertex), &Output, 1));
    memcpy(Code, ProgressivePS, sizeof(Code));
    Code[29] = Vertex[1].Register;
    Code[166] = Vertex[0].Register;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(!ProgramMutations(ProgressivePS, COUNT(ProgressivePS), COUNT(Registers), Blocks, COUNT(Blocks)));
    memcpy(Code, ProgressivePS, sizeof(Code));
    for (i = 0; i < COUNT(Code); ++i)
    {
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = ProgressivePS[i] ^ (1u << Bit);
            Ddi = Sentinel;
            if ((i == 5 && Code[i] >= 14 && Code[i] <= 4096) || (i == 24 && Code[i] >= 2 && Code[i] <= 4096) ||
                ((i == 32 || i == 188) && Code[i] < Code[5]))
            {
                LG110_PIXEL_SHADER Expected = Ps;
                if (i == 32)
                    Expected.CaptureIndex = Code[i];
                if (i == 188)
                    Expected.FlagsIndex = Code[i];
                CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Expected, sizeof(Ddi)));
            }
            else
            {
                CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
            }
        }
        Code[i] = ProgressivePS[i];
    }
    Code[5] = 14;
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[5] = 13;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[5] = Code[24] = 4096;
    Code[4] = 13;
    for (i = 0; i < COUNT(Uniforms); ++i)
        Code[Uniforms[i] - 1] = 13;
    Code[32] = 4095;
    Code[38] = Code[46] = Code[66] = Code[72] = Code[100] = Code[108] = 4094;
    Code[169] = Code[210] = Code[287] = Code[322] = 4093;
    Code[175] = Code[202] = Code[293] = Code[314] = 4092;
    Code[188] = 4091;
    Code[8] = Code[331] = 15;
    Code[11] = Code[329] = 127;
    Code[18] = Code[29] = In[0].Register = 30;
    Code[22] = Code[166] = In[1].Register = In[2].Register = 31;
    CHECK(!RemapTemps(Code, Registers, COUNT(Registers)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_PROGRESSIVE && Ddi.Slots.Input == 31 && Ddi.Slots.Resource == 127 && Ddi.Slots.Sampler == 15);
    CHECK(Ddi.CaptureSlot == 13 && Ddi.CaptureIndex == 4095 && Ddi.ExtraSlot == 13 && Ddi.ExtraIndex == 4094);
    CHECK(Ddi.ExtentSlot == 13 && Ddi.ExtentIndex == 4093 && Ddi.OriginSlot == 13 && Ddi.OriginIndex == 4092);
    CHECK(Ddi.FlagsSlot == 13 && Ddi.FlagsIndex == 4091);
    Code[18] = Code[29] = In[0].Register = 31;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    Code[18] = Code[29] = In[0].Register = 30;
    Code[32] = 4096;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    return 0;
}

static int ShadowShader(void)
{
    static const uint32_t Checksum[] = {0xa320b0f7, 0xd86403cc, 0xe2a64516, 0x050aadfc};
    static const uint32_t Registers[] = {4095, 0};
    static const unsigned Uniforms[] = {37, 45, 64, 86, 147, 175};
    static const unsigned Blocks[][2] = {
        {19, 167}, {38, 167}, {49, 166}, {96, 118}, {156, 166}, {167, 181},
        {181, 208}, {208, 235}, {242, 257}, {264, 291}, {291, 305}, {305, 320},
    };
    uint32_t Code[COUNT(ShadowPS)], Extra[COUNT(ShadowPS) + 3];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    unsigned i, Bit;

    CHECK(!PositionSignatures(&Ps, ShadowPS, sizeof(ShadowPS), Checksum, 0x030f, 3));
    CHECK(Ps.Kind == LG110_PS_SHADOW && !Ps.Slots.Input && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(!Ps.ExtraSlot && Ps.ExtraIndex == 9 && !Ps.CaptureSlot && Ps.CaptureIndex == 4);
    CHECK(!Ps.SizeSlot && Ps.SizeIndex == 2 && !Ps.ClientSlot && Ps.ClientIndex == 3);
    memcpy(In, Vertex, sizeof(In));
    memcpy(Extra, ShadowPS, 6 * 4);
    memcpy(Extra + 6, ProgressivePS + 6, 3 * 4);
    memcpy(Extra + 9, ShadowPS + 6, sizeof(ShadowPS) - 6 * 4);
    Extra[1] = COUNT(Extra);
    CHECK(!Lg110TranslatePixelShader(&Ddi, Extra, sizeof(Extra), Vertex, COUNT(Vertex), &Output, 1));
    memcpy(Extra + 6, ProgressivePS + 20, 3 * 4);
    CHECK(!Lg110TranslatePixelShader(&Ddi, Extra, sizeof(Extra), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(!ProgramMutations(ShadowPS, COUNT(ShadowPS), COUNT(Registers), Blocks, COUNT(Blocks)));
    memcpy(Code, ShadowPS, sizeof(Code));
    for (i = 0; i < COUNT(Code); ++i)
    {
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = ShadowPS[i] ^ (1u << Bit);
            Ddi = Sentinel;
            if ((i == 5 && Code[i] >= 10 && Code[i] <= 4096) || (i == 18 && Code[i] >= 2 && Code[i] <= 4096) ||
                ((i == 37 || i == 64 || i == 175) && Code[i] < Code[5]))
            {
                LG110_PIXEL_SHADER Expected = Ps;
                if (i == 37)
                    Expected.CaptureIndex = Code[i];
                if (i == 64)
                    Expected.SizeIndex = Code[i];
                if (i == 175)
                    Expected.ClientIndex = Code[i];
                CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Expected, sizeof(Ddi)));
            }
            else
            {
                CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
            }
        }
        Code[i] = ShadowPS[i];
    }
    Code[5] = 10;
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[5] = 9;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[5] = Code[18] = 4096;
    Code[4] = 13;
    for (i = 0; i < COUNT(Uniforms); ++i)
        Code[Uniforms[i] - 1] = 13;
    Code[37] = 4095;
    Code[45] = Code[86] = Code[147] = 4094;
    Code[64] = 4093;
    Code[175] = 4092;
    Code[8] = Code[207] = Code[234] = 127;
    Code[15] = Code[23] = Code[171] = In[0].Register = 31;
    CHECK(!RemapTemps(Code, Registers, COUNT(Registers)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_SHADOW && !Ddi.Slots.Input && Ddi.Slots.Resource == 127 && !Ddi.Slots.Sampler);
    CHECK(Ddi.CaptureSlot == 13 && Ddi.CaptureIndex == 4095 && Ddi.ExtraSlot == 13 && Ddi.ExtraIndex == 4094);
    CHECK(Ddi.SizeSlot == 13 && Ddi.SizeIndex == 4093 && Ddi.ClientSlot == 13 && Ddi.ClientIndex == 4092);
    Code[8] = Code[207] = Code[234] = 128;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    Code[8] = Code[207] = Code[234] = 127;
    Code[37] = 4096;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    return 0;
}

static int KawaseShader(void)
{
    static const uint32_t Checksum[] = {0xe606098a, 0x5de911ba, 0xf235ac43, 0x8f462bae};
    static const uint32_t Registers[] = {4095, 0, 37, 2048};
    static const unsigned Uniforms[] = {32, 38, 72, 95, 98, 115, 123, 147, 190, 229, 256, 267, 367};
    static const unsigned Blocks[][2] = {
        {25, 41}, {41, 61}, {61, 185}, {62, 85}, {80, 85}, {85, 101}, {108, 124}, {135, 150},
        {150, 167}, {167, 184}, {185, 406}, {196, 249}, {249, 405}, {268, 276}, {276, 304},
        {304, 362}, {318, 340}, {362, 388}, {388, 405}, {406, 421},
    };
    uint32_t Code[COUNT(KawasePS)];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    unsigned i, Bit;

    CHECK(!PositionSignatures(&Ps, KawasePS, sizeof(KawasePS), Checksum, 0x030f, 0x0303));
    CHECK(Ps.Kind == LG110_PS_KAWASE && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(!Ps.ExtraSlot && Ps.ExtraIndex == 9 && !Ps.CaptureSlot && Ps.CaptureIndex == 4);
    CHECK(!Ps.OriginSlot && Ps.OriginIndex == 13 && !Ps.ExtentSlot && Ps.ExtentIndex == 12);
    CHECK(!Ps.FlagsSlot && Ps.FlagsIndex == 8 && !Ps.FilterSlot && Ps.FilterIndex == 11);
    CHECK(!Ps.TapsSlot && Ps.TapsIndex == 18 && Ps.TapCapacity == 33);
    memcpy(In, Vertex, sizeof(In));
    CHECK(!ProgramMutations(KawasePS, COUNT(KawasePS), COUNT(Registers), Blocks, COUNT(Blocks)));
    memcpy(Code, KawasePS, sizeof(Code));
    for (i = 0; i < COUNT(Code); ++i)
    {
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = KawasePS[i] ^ (1u << Bit);
            Ddi = Sentinel;
            if ((i == 5 && Code[i] >= 19 && Code[i] <= 4096) || (i == 24 && Code[i] >= 4 && Code[i] <= 4096) ||
                ((i == 190 || i == 256) && Code[i] < Code[5]))
            {
                LG110_PIXEL_SHADER Expected = Ps;
                if (i == 190)
                    Expected.FlagsIndex = Code[i];
                if (i == 256)
                    Expected.CaptureIndex = Code[i];
                CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Expected, sizeof(Ddi)));
            }
            else
            {
                CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
            }
        }
        Code[i] = KawasePS[i];
    }
    Code[5] = 18;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    for (i = 1; i <= 34; ++i)
    {
        Code[5] = 18 + i;
        CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
        CHECK(Ddi.TapCapacity == (i > 33 ? 33 : i));
    }
    Code[5] = Code[24] = 4096;
    Code[4] = 13;
    for (i = 0; i < COUNT(Uniforms); ++i)
        Code[Uniforms[i] - 1] = 13;
    Code[32] = Code[123] = 4095;
    Code[38] = Code[115] = 4094;
    Code[72] = Code[95] = 4093;
    Code[98] = Code[147] = 4057;
    Code[190] = 4092;
    Code[229] = Code[267] = Code[367] = 4091;
    Code[256] = 4090;
    Code[8] = Code[132] = 15;
    Code[11] = Code[130] = 127;
    Code[18] = Code[253] = In[0].Register = 30;
    Code[22] = Code[29] = In[1].Register = In[2].Register = 31;
    CHECK(!RemapTemps(Code, Registers, COUNT(Registers)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_KAWASE && Ddi.Slots.Input == 31 && Ddi.Slots.Resource == 127 && Ddi.Slots.Sampler == 15);
    CHECK(Ddi.ExtentSlot == 13 && Ddi.ExtentIndex == 4095 && Ddi.OriginSlot == 13 && Ddi.OriginIndex == 4094);
    CHECK(Ddi.FilterSlot == 13 && Ddi.FilterIndex == 4093 && Ddi.FlagsSlot == 13 && Ddi.FlagsIndex == 4092);
    CHECK(Ddi.ExtraSlot == 13 && Ddi.ExtraIndex == 4091 && Ddi.CaptureSlot == 13 && Ddi.CaptureIndex == 4090);
    CHECK(Ddi.TapsSlot == 13 && Ddi.TapsIndex == 4057 && Ddi.TapCapacity == 33);
    Code[100] = Code[149] = Registers[1];
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    Code[100] = Code[149] = Registers[0];
    Code[18] = Code[253] = In[0].Register = 31;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    Code[18] = Code[253] = In[0].Register = 30;
    Code[98] = Code[147] = 4096;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    return 0;
}

static int BackdropShader(void)
{
    static const uint32_t Checksum[] = {0x1ac00fb4, 0x99a46249, 0xc6076b1c, 0xb4564865};
    static const uint32_t Registers[] = {4095, 0, 2048, 3, 10, 4};
    static const unsigned Uniforms[] = {
        34, 42, 55, 63, 83, 93, 145, 164, 167, 182, 191, 421, 446, 460, 657, 718, 758, 784, 799, 808,
    };
    static const unsigned Blocks[][2] = {
        {26, 48}, {48, 64}, {75, 159}, {94, 116}, {116, 130}, {159, 175}, {175, 700},
        {186, 403}, {270, 335}, {335, 403}, {403, 431}, {431, 639}, {506, 571}, {571, 639},
        {639, 667}, {667, 699}, {700, 846}, {713, 743}, {743, 771}, {771, 794}, {794, 818}, {818, 845},
    };
    static const struct { unsigned Index; uint32_t Value; } BadSignature[] = {
        {20, 0x030f}, {25, 2}, {26, 0x0303}, {28, 0}, {29, 1}, {30, 2}, {31, 0}, {31, 2}, {32, 12}, {32, 0x040c},
    };
    uint32_t Dxbc[COUNT(CopyPlainPrefix) + COUNT(BackdropPS)], Code[COUNT(BackdropPS)];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    unsigned i, Bit;

    memcpy(Dxbc, CopyPlainPrefix, sizeof(CopyPlainPrefix));
    memcpy(Dxbc + 1, Checksum, sizeof(Checksum));
    Dxbc[6] = sizeof(Dxbc);
    Dxbc[26] = 3;
    Dxbc[32] = 0x0c0c;
    Dxbc[COUNT(CopyPlainPrefix) - 1] = sizeof(BackdropPS);
    memcpy(Dxbc + COUNT(CopyPlainPrefix), BackdropPS, sizeof(BackdropPS));
    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Dxbc, sizeof(Dxbc)));
    CHECK(Ps.Kind == LG110_PS_BACKDROP && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(!Ps.CaptureSlot && Ps.CaptureIndex == 4 && !Ps.ExtentSlot && Ps.ExtentIndex == 12);
    CHECK(!Ps.SizeSlot && Ps.SizeIndex == 2 && !Ps.ClientSlot && Ps.ClientIndex == 3);
    CHECK(!Ps.ExtraSlot && Ps.ExtraIndex == 9 && !Ps.BrushSlot && Ps.BrushIndex == 5);
    CHECK(!Ps.FlagsSlot && Ps.FlagsIndex == 8);
    for (i = 0; i < COUNT(BadSignature); ++i)
    {
        unsigned Index = BadSignature[i].Index;
        uint32_t Saved = Dxbc[Index];
        Dxbc[Index] = BadSignature[i].Value;
        Ddi = Sentinel;
        CHECK(!Lg110TranslateDxbcPixelShader(&Ddi, Dxbc, sizeof(Dxbc)));
        CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
        Dxbc[Index] = Saved;
    }
    memcpy(In, Vertex, sizeof(In));
    for (i = 0; i < COUNT(In); ++i)
        In[i].RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, BackdropPS, sizeof(BackdropPS), In, COUNT(In), &Output, 1));
    CHECK(!memcmp(&Ddi, &Ps, sizeof(Ddi)));
    CHECK(Lg110TranslatePixelShader(&Ddi, BackdropPS, sizeof(BackdropPS), In + 1, 2, &Output, 1));
    CHECK(!memcmp(&Ddi, &Ps, sizeof(Ddi)));
    CHECK(!Lg110TranslatePixelShader(&Ddi, BackdropPS, sizeof(BackdropPS), In, 2, &Output, 1));
    In[2].Register = 2;
    CHECK(!Lg110TranslatePixelShader(&Ddi, BackdropPS, sizeof(BackdropPS), In, COUNT(In), &Output, 1));
    CHECK(!ProgramMutations(BackdropPS, COUNT(BackdropPS), COUNT(Registers), Blocks, COUNT(Blocks)));
    memcpy(Code, BackdropPS, sizeof(Code));
    for (i = 0; i < COUNT(Code); ++i)
    {
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = BackdropPS[i] ^ (1u << Bit);
            Ddi = Sentinel;
            if ((i == 5 && Code[i] >= 13 && Code[i] <= 4096) || (i == 20 && Code[i] >= 6 && Code[i] <= 4096) ||
                (i == 718 && Code[i] < Code[5]))
            {
                LG110_PIXEL_SHADER Expected = Ps;
                if (i == 718)
                    Expected.FlagsIndex = Code[i];
                CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Expected, sizeof(Ddi)));
            }
            else
            {
                CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
            }
        }
        Code[i] = BackdropPS[i];
    }
    memcpy(Code + 726, BackdropPS + 731, 5 * 4);
    memcpy(Code + 731, BackdropPS + 726, 5 * 4);
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    memcpy(Code, BackdropPS, sizeof(Code));
    Code[5] = 13;
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[5] = 12;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[5] = Code[20] = 4096;
    Code[4] = 13;
    for (i = 0; i < COUNT(Uniforms); ++i)
    {
        Code[Uniforms[i] - 1] = 13;
        Code[Uniforms[i]] += 4083;
    }
    Code[8] = Code[72] = 15;
    Code[11] = Code[70] = 127;
    Code[18] = Code[30] = Code[79] = In[1].Register = In[2].Register = 31;
    CHECK(!RemapTemps(Code, Registers, COUNT(Registers)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_BACKDROP && Ddi.Slots.Input == 31 && Ddi.Slots.Resource == 127 && Ddi.Slots.Sampler == 15);
    CHECK(Ddi.CaptureSlot == 13 && Ddi.CaptureIndex == 4087 && Ddi.ExtentSlot == 13 && Ddi.ExtentIndex == 4095);
    CHECK(Ddi.SizeSlot == 13 && Ddi.SizeIndex == 4085 && Ddi.ClientSlot == 13 && Ddi.ClientIndex == 4086);
    CHECK(Ddi.ExtraSlot == 13 && Ddi.ExtraIndex == 4092 && Ddi.BrushSlot == 13 && Ddi.BrushIndex == 4088);
    CHECK(Ddi.FlagsSlot == 13 && Ddi.FlagsIndex == 4091);
    Code[55] = Code[63] = 4096;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    return 0;
}

static int VisualShader(void)
{
    static const uint32_t Checksum[] = {0x1e3ce4d7, 0x83ff8617, 0x7694a377, 0xb64a2231};
    static const uint32_t Registers[] = {4095, 0, 2048, 3, 10, 4, 5};
    static const unsigned Uniforms[] = {
        44, 57, 66, 77, 96, 157, 184, 195, 203, 216, 233, 239, 256, 262, 279, 342, 346, 402,
        434, 437, 445, 448, 465, 468, 476, 479, 789, 800, 808, 821, 838, 844, 861, 867, 884,
        947, 951, 1007, 1039, 1042, 1050, 1053, 1070, 1073, 1081, 1084, 1412, 1422, 1430, 1436,
        1453, 1463, 1471, 1486, 1533, 1539, 1574, 1582, 1601, 1610, 1641, 1659, 1668, 1729,
        1732, 1745, 1793, 1916, 1985,
    };
    static const unsigned Blocks[][2] = {
        {50, 177}, {177, 782}, {782, 1387}, {188, 295}, {295, 337}, {337, 413}, {413, 499}, {499, 781},
        {793, 900}, {900, 942}, {942, 1018}, {1018, 1104}, {1104, 1386}, {1387, 1402}, {1415, 1481},
        {1481, 1520}, {1520, 1594}, {1594, 1775}, {1605, 1711}, {1711, 1774}, {1788, 1909},
        {1909, 1965}, {1965, 2073}, {2036, 2072},
    };
    uint32_t Code[COUNT(VisualPS)];
    LG110_PS_SIGNATURE_ENTRY In[COUNT(Vertex)];
    LG110_PIXEL_SHADER Ps, Ddi;
    unsigned i, Bit;

    CHECK(!PositionSignatures(&Ps, VisualPS, sizeof(VisualPS), Checksum, 0x030f, 0x0303));
    CHECK(Ps.Kind == LG110_PS_VISUAL && Ps.Slots.Input == 1 && !Ps.Slots.Resource && !Ps.Slots.Sampler);
    CHECK(Ps.BackdropResource == 1 && Ps.PointSampler == 1);
    CHECK(!Ps.CaptureSlot && Ps.CaptureIndex == 4 && !Ps.ExtentSlot && Ps.ExtentIndex == 12);
    CHECK(!Ps.SizeSlot && Ps.SizeIndex == 2 && !Ps.ClientSlot && Ps.ClientIndex == 3);
    CHECK(!Ps.ExtraSlot && Ps.ExtraIndex == 9 && !Ps.BrushSlot && Ps.BrushIndex == 5);
    CHECK(!Ps.FlagsSlot && Ps.FlagsIndex == 8 && !Ps.ScaleSlot && Ps.ScaleIndex == 51);
    CHECK(!Ps.OriginSlot && Ps.OriginIndex == 13 && !Ps.SourceOriginSlot && Ps.SourceOriginIndex == 17);
    for (i = 0; i < 2; ++i)
    {
        CHECK(!Ps.ClipMatrixSlot[i] && Ps.ClipMatrixIndex[i] == 56 + 7 * i);
        CHECK(!Ps.ClipRectSlot[i] && Ps.ClipRectIndex[i] == 60 + 7 * i);
        CHECK(!Ps.ClipRadiiXSlot[i] && Ps.ClipRadiiXIndex[i] == 61 + 7 * i);
        CHECK(!Ps.ClipRadiiYSlot[i] && Ps.ClipRadiiYIndex[i] == 62 + 7 * i);
    }
    CHECK(!ProgramMutations(VisualPS, COUNT(VisualPS), COUNT(Registers), Blocks, COUNT(Blocks)));
    memcpy(Code, VisualPS, sizeof(Code));
    for (i = 0; i < COUNT(Code); ++i)
    {
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = VisualPS[i] ^ (1u << Bit);
            Ddi = Sentinel;
            if ((i == 5 && Code[i] >= 70 && Code[i] <= 4096) || (i == 31 && Code[i] >= 7 && Code[i] <= 4096) ||
                ((i == 44 || i == 1412) && Code[i] < Code[5]))
            {
                LG110_PIXEL_SHADER Expected = Ps;
                if (i == 44)
                    Expected.CaptureIndex = Code[i];
                if (i == 1412)
                    Expected.SizeIndex = Code[i];
                CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Expected, sizeof(Ddi)));
            }
            else
            {
                CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
                CHECK(!memcmp(&Ddi, &Sentinel, sizeof(Ddi)));
            }
        }
        Code[i] = VisualPS[i];
    }
    Code[5] = 69;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[5] = 70;
    Code[8] = Code[14] = 1;
    Code[11] = Code[18] = 0;
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(!memcmp(&Ddi, &Ps, sizeof(Ddi)));
    Code[1497] = Code[1508] = Code[1591] = 0;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[1497] = 1;
    Code[1589] = 0;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[1589] = 1;
    Code[233] = Code[256] = Code[279] = 58;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    Code[233] = Code[256] = Code[279] = 59;
    Code[821] = Code[844] = Code[867] = 0;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    memcpy(Code, VisualPS, sizeof(Code));
    memcpy(In, Vertex, sizeof(In));
    Code[5] = Code[31] = 4096;
    Code[4] = 13;
    for (i = 0; i < COUNT(Uniforms); ++i)
    {
        Code[Uniforms[i] - 1] = 13;
        Code[Uniforms[i]] += 4026;
    }
    Code[8] = Code[1497] = 2;
    Code[11] = Code[1508] = Code[1591] = 15;
    Code[14] = Code[1589] = 4;
    Code[18] = Code[1495] = Code[1506] = 127;
    Code[25] = Code[41] = In[0].Register = 30;
    Code[29] = Code[1427] = Code[1447] = In[1].Register = In[2].Register = 31;
    CHECK(!RemapTemps(Code, Registers, COUNT(Registers)));
    CHECK(Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    CHECK(Ddi.Kind == LG110_PS_VISUAL && Ddi.Slots.Input == 31 && Ddi.Slots.Resource == 127 && Ddi.Slots.Sampler == 15);
    CHECK(Ddi.BackdropResource == 4 && Ddi.PointSampler == 2);
    CHECK(Ddi.CaptureSlot == 13 && Ddi.CaptureIndex == 4030 && Ddi.ExtentSlot == 13 && Ddi.ExtentIndex == 4038);
    CHECK(Ddi.SizeSlot == 13 && Ddi.SizeIndex == 4028 && Ddi.ClientSlot == 13 && Ddi.ClientIndex == 4029);
    CHECK(Ddi.ExtraSlot == 13 && Ddi.ExtraIndex == 4035 && Ddi.BrushSlot == 13 && Ddi.BrushIndex == 4031);
    CHECK(Ddi.FlagsSlot == 13 && Ddi.FlagsIndex == 4034 && Ddi.ScaleSlot == 13 && Ddi.ScaleIndex == 4077);
    CHECK(Ddi.OriginSlot == 13 && Ddi.OriginIndex == 4039 && Ddi.SourceOriginSlot == 13 && Ddi.SourceOriginIndex == 4043);
    for (i = 0; i < 2; ++i)
    {
        CHECK(Ddi.ClipMatrixSlot[i] == 13 && Ddi.ClipMatrixIndex[i] == 4082 + 7 * i);
        CHECK(Ddi.ClipRectSlot[i] == 13 && Ddi.ClipRectIndex[i] == 4086 + 7 * i);
        CHECK(Ddi.ClipRadiiXSlot[i] == 13 && Ddi.ClipRadiiXIndex[i] == 4087 + 7 * i);
        CHECK(Ddi.ClipRadiiYSlot[i] == 13 && Ddi.ClipRadiiYIndex[i] == 4088 + 7 * i);
    }
    Code[25] = Code[41] = In[0].Register = 31;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    Code[25] = Code[41] = In[0].Register = 30;
    Code[8] = Code[1497] = 16;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    Code[8] = Code[1497] = 2;
    Code[14] = Code[1589] = 128;
    CHECK(!Lg110TranslatePixelShader(&Ddi, Code, sizeof(Code), In, COUNT(In), &Output, 1));
    return 0;
}

static int BadContainer(void)
{
    static const struct { unsigned Index; uint32_t Value; } Bad[] = {
        {0, 0}, {5, 2}, {6, 32}, {7, 0xffffffff}, {8, 32}, {9, 52}, {10, 0xffffffff}, {11, 333},
        {13, 0x31475349}, {14, 0xffffffff}, {15, 3}, {16, 12}, {17, 0}, {18, 1}, {19, 0}, {20, 2},
        {21, 1}, {22, 0x010f}, {23, 80}, {24, 1}, {25, 1}, {26, 0}, {27, 0}, {28, 0x030f},
        {28, 3}, {28, 0x0103}, {28, 0x1000303}, {29, 0}, {32, 0}, {34, 0xababab41}, {35, 0x3547534f},
        {36, 8}, {37, 0}, {38, 0}, {39, 31}, {40, 1}, {41, 1}, {42, 1}, {43, 1}, {44, 0xf0f},
        {45, 0}, {47, 0x41414141}, {48, 0x52444853}, {83, 0x58454853}, {84, 99}, {84, 104},
        {110, 0x46454452}, {111, 120}, {111, 112},
    };
    uint32_t Changed[COUNT(Sample)];
    LG110_PIXEL_SHADER Ps = Sentinel;
    size_t i;
    CHECK(!Lg110TranslateDxbcPixelShader(NULL, Sample, sizeof(Sample)));
    CHECK(!Lg110TranslateDxbcPixelShader(&Ps, NULL, sizeof(Sample)));
    for (i = 0; i < sizeof(Sample); ++i)
        CHECK(!Lg110TranslateDxbcPixelShader(&Ps, Sample, i));
    for (i = 0; i < COUNT(Bad); ++i)
    {
        memcpy(Changed, Sample, sizeof(Sample));
        Changed[Bad[i].Index] = Bad[i].Value;
        CHECK(!Lg110TranslateDxbcPixelShader(&Ps, Changed, sizeof(Changed)));
    }
    CHECK(!memcmp(&Ps, &Sentinel, sizeof(Ps)));
    memcpy(Changed, Sample, 8 * 4);
    Changed[6] = 44 + 88 + 52 + 108;
    Changed[7] = 3;
    Changed[8] = 44;
    Changed[9] = 44 + 88;
    Changed[10] = 44 + 88 + 52;
    memcpy(Changed + 11, Sample + 13, 88 + 52);
    memcpy(Changed + 46, Sample + 83, 108);
    CHECK(Lg110TranslateDxbcPixelShader(&Ps, Changed, Changed[6]) && Ps.Kind == LG110_PS_SAMPLE);
    return 0;
}

static int SampleMutations(const uint32_t *Code, unsigned Words,
                           const LG110_PS_SIGNATURE_ENTRY *Signature, size_t Entries)
{
    uint32_t Copy[64];
    LG110_PIXEL_SHADER Ps;
    unsigned i, Bit, Length;
    CHECK(Words <= COUNT(Copy) / 2 && Code[1] == Words);
    for (i = 0; i < Words; ++i)
    {
        memcpy(Copy, Code, Words * 4);
        for (Bit = 0; Bit < 32; ++Bit)
        {
            Copy[i] = Code[i] ^ (1u << Bit);
            if (i == 18 && Bit == 10)
                CHECK(Lg110TranslatePixelShader(&Ps, Copy, Words * 4, Signature, Entries, &Output, 1));
            else
            {
                Ps = Sentinel;
                CHECK(!Lg110TranslatePixelShader(&Ps, Copy, Words * 4, Signature, Entries, &Output, 1));
                CHECK(!memcmp(&Ps, &Sentinel, sizeof(Ps)));
            }
        }
        Copy[1] = i;
        CHECK(!Lg110TranslatePixelShader(&Ps, Copy, i * 4, Signature, Entries, &Output, 1));
    }
    for (i = 2; i < Words; i += Length)
    {
        Length = Code[i] >> 24;
        CHECK(Length && Length <= Words - i);
        memcpy(Copy, Code, 4 * i);
        memcpy(Copy + i, Code + i + Length, 4 * (Words - i - Length));
        Copy[1] = Words - Length;
        CHECK(!Lg110TranslatePixelShader(&Ps, Copy, 4 * Copy[1], Signature, Entries, &Output, 1));
        memcpy(Copy + i, Code + i, Length * 4);
        memcpy(Copy + i + Length, Code + i, (Words - i) * 4);
        Copy[1] = Words + Length;
        CHECK(!Lg110TranslatePixelShader(&Ps, Copy, 4 * Copy[1], Signature, Entries, &Output, 1));
    }
    return 0;
}

static int SampleLevelZero(void)
{
    const LG110_GPU_SPAN Storage = {0x100100000ULL, LG110_DRAW_STORAGE};
    const LG110_GPU_SPAN Target = {0x200200000ULL, 8192 * 1080};
    const LG110_GPU_SPAN Source = {0x300300000ULL, 32 * 32 * 4};
    const LG110_PS_SLOTS Bound = {1, 0, 0};
    const uint32_t Crop[] = {0x3f000000, 0x3f000000, 0, 0, 0, 0, 0x3f000000, 0x3f000000};
    LG110_TEXTURE_RECT Rect = {{1920, 1080, 8192}, 32, 32, 128,
        {17, 29, 49, 61}, {0, 0, 32, 32}, LG110_TEXTURE_POINT, LG110_TEXTURE_PREMULTIPLIED, LG110_ALPHA_TEXTURE, 0, 0,
        {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0};
    LG110_TEXTURE_DRAW Draw, Expected;
    LG110_PIXEL_SHADER Ps, Alpha;
    uint32_t Code[COUNT(CopyPlain) + 2];
    unsigned i;

    CHECK(Lg110TranslatePixelShader(&Ps, PointerPS, sizeof(PointerPS), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(Ps.Kind == LG110_PS_SAMPLE && !memcmp(&Ps.Slots, &Bound, sizeof(Bound)));
    CHECK(!SampleMutations(PointerPS, COUNT(PointerPS), Vertex, COUNT(Vertex)));
    for (Rect.Filter = LG110_TEXTURE_POINT; Rect.Filter <= LG110_TEXTURE_LINEAR; ++Rect.Filter)
    {
        CHECK(Lg110BuildSampleShaderRect(&Draw, &Ps, &Bound, Storage, Target, Source, &Rect));
        CHECK(Lg110BuildTextureRect(&Expected, Storage, Target, Source, &Rect));
        CHECK(!memcmp(&Draw, &Expected, sizeof(Draw)));
        CHECK(((Draw.Image[3] >> 9) & 7) == 7);
        CHECK(Draw.Sampler[2] == (Rect.Filter == LG110_TEXTURE_LINEAR ? 0x20500000u : 0x20000000u));
        for (i = 17; i <= 29; i += 4)
            CHECK(Draw.Pixel[i] == 0xf4800f00 && Draw.Pixel[i + 1] == 0x00080002);
    }
    Rect.Filter = LG110_TEXTURE_LINEAR;
    for (i = 0; i < COUNT(Rect.Extent); ++i)
        Rect.Extent[i] = 0x3f000000;
    CHECK(Lg110BuildTextureRect(&Expected, Storage, Target, Source, &Rect));
    CHECK(!Lg110BuildSampleShaderRect(&Draw, &Ps, &Bound, Storage, Target, Source, &Rect));
    memset(Rect.Extent, 0, sizeof(Rect.Extent));
    for (i = 0; i < COUNT(Rect.Window); ++i)
    {
        Rect.Window[i] = 0x3f800000;
        CHECK(!Lg110BuildSampleShaderRect(&Draw, &Ps, &Bound, Storage, Target, Source, &Rect));
        Rect.Window[i] = 0;
    }
    for (i = 0; i < COUNT(Rect.Capture); ++i)
    {
        Rect.Capture[i] = 0x3f800000;
        CHECK(!Lg110BuildSampleShaderRect(&Draw, &Ps, &Bound, Storage, Target, Source, &Rect));
        Rect.Capture[i] = 0;
    }
    for (i = 0; i < COUNT(Rect.Crop); ++i)
    {
        Rect.Crop[i] = 0x3f800000;
        CHECK(!Lg110BuildSampleShaderRect(&Draw, &Ps, &Bound, Storage, Target, Source, &Rect));
        Rect.Crop[i] = 0;
    }
    memcpy(Rect.Crop, Crop, sizeof(Crop));
    CHECK(Lg110BuildTextureRect(&Expected, Storage, Target, Source, &Rect));
    CHECK(!Lg110BuildSampleShaderRect(&Draw, &Ps, &Bound, Storage, Target, Source, &Rect));
    memset(Rect.Crop, 0, sizeof(Rect.Crop));
    Rect.Kernel.Count = 1;
    CHECK(!Lg110BuildSampleShaderRect(&Draw, &Ps, &Bound, Storage, Target, Source, &Rect));
    Rect.Kernel.Count = 0;
    for (i = 0; i < COUNT(Rect.Coverage); ++i)
    {
        Rect.Coverage[i] = 0x3f800000;
        CHECK(!Lg110BuildSampleShaderRect(&Draw, &Ps, &Bound, Storage, Target, Source, &Rect));
        Rect.Coverage[i] = 0;
    }
    CHECK(Lg110BuildSampleShaderRect(&Draw, &Ps, &Bound, Storage, Target, Source, &Rect));
    Rect.AlphaSource = LG110_ALPHA_ONE;
    CHECK(!Lg110BuildSampleShaderRect(&Draw, &Ps, &Bound, Storage, Target, Source, &Rect));

    /* Reproduces the 49 DWORDs from compiling CopyPlainPS with SampleLevel(linearClamp, v.uv, 0). */
    memcpy(Code, CopyPlain, 30 * sizeof(*Code));
    Code[1] = COUNT(Code);
    Code[21] = PointerPS[15];
    memcpy(Code + 30, PointerPS + 24, 2 * sizeof(*Code));
    memcpy(Code + 32, CopyPlain + 30, sizeof(CopyPlain) - 30 * sizeof(*Code));
    CHECK(Lg110TranslatePixelShader(&Alpha, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    CHECK(Alpha.Kind == LG110_PS_SAMPLE_ALPHA && Alpha.ConstantSlot == 0 && Alpha.ConstantIndex == 2 &&
          Alpha.ConstantComponent == 2);
    Code[31] = 0x3f800000;
    CHECK(!Lg110TranslatePixelShader(&Ps, Code, sizeof(Code), Vertex, COUNT(Vertex), &Output, 1));
    return 0;
}

static int TokenChanges(void)
{
    const uint32_t *Code = Sample + Sample[11] / 4 + 2;
    uint32_t Copy[25];
    LG110_PIXEL_SHADER Ps;
    LG110_PS_SIGNATURE_ENTRY In[2], Out;
    CHECK(!SampleMutations(Code, COUNT(Copy), Inputs, COUNT(Inputs)));
    memcpy(Copy, Code, 25 * 4);
    Copy[4] = Copy[23] = 15;
    Copy[7] = Copy[21] = 127;
    Copy[14] = Copy[19] = 31;
    memcpy(In, Inputs, sizeof(In));
    In[1].Register = 31;
    CHECK(Lg110TranslatePixelShader(&Ps, Copy, 100, In, 2, &Output, 1));
    CHECK(Ps.Slots.Input == 31 && Ps.Slots.Sampler == 15 && Ps.Slots.Resource == 127);
    Copy[4] = Copy[23] = 16;
    CHECK(!Lg110TranslatePixelShader(&Ps, Copy, 100, In, 2, &Output, 1));
    Copy[4] = Copy[23] = 0;
    Copy[7] = Copy[21] = 128;
    CHECK(!Lg110TranslatePixelShader(&Ps, Copy, 100, In, 2, &Output, 1));
    Copy[7] = Copy[21] = 0;
    Copy[14] = Copy[19] = In[1].Register = 32;
    CHECK(!Lg110TranslatePixelShader(&Ps, Copy, 100, In, 2, &Output, 1));
    memcpy(In, Inputs, sizeof(In));
    In[1].RegisterComponentType = 0;
    Out = Output;
    Out.RegisterComponentType = 0;
    CHECK(Lg110TranslatePixelShader(&Ps, Code, 100, In, 2, &Out, 1));
    In[1].MinPrecision = 1;
    CHECK(!Lg110TranslatePixelShader(&Ps, Code, 100, In, 2, &Out, 1));
    Out.Stream = 1;
    CHECK(!Lg110TranslatePixelShader(&Ps, Code, 100, Inputs, 2, &Out, 1));
    CHECK(!Lg110TranslatePixelShader(&Ps, Code, 100, NULL, 2, &Output, 1));
    CHECK(!Lg110TranslatePixelShader(&Ps, Code, 100, Inputs, 2, &Output, 2));
    CHECK(!Lg110TranslatePixelShader(&Ps, Code, 100, Inputs, 2, NULL, 1));
    CHECK(!Lg110TranslatePixelShader(&Ps, Code, 100, NULL, 0, &Output, 1));
    return 0;
}

static int Flow(void)
{
    static const uint32_t Forward[] = {
        0x40, 37, 0x0300005a, 0x00106000, 0, 0x04001858, 0x00107000, 0, 0x5555,
        0x03001062, 0x00101032, 1, 0x03000065, 0x001020f2, 0, 0x02000068, 2,
        0x05000036, 0x00100032, 0, 0x00101046, 1,
        0x09000045, 0x001000f2, 1, 0x00100046, 0, 0x00107e46, 0, 0x00106000, 0,
        0x05000036, 0x001020f2, 0, 0x00100e46, 1, 0x0100003e,
    };
    static const uint32_t Scalar[] = {
        0x40, 18, 0x03000065, 0x001020f2, 0, 0x02000068, 1,
        0x05000036, 0x001000f2, 0, 0x00004001, 0x3f000000,
        0x05000036, 0x001020f2, 0, 0x00100e46, 0, 0x0100003e,
    };
    static const struct { unsigned Index; uint32_t Value; } Bad[] = {
        {16, 0}, {16, 4097}, {18, 0x001000f2}, {19, 2}, {20, 0x00100046}, {21, 0},
        {22, 0x09002045}, {23, 0x00100072}, {24, 2}, {25, 0x00101046}, {26, 1},
        {27, 0x00107e16}, {31, 0x05000038}, {34, 0x00100e16}, {35, 0}, {36, 0x01000030},
    };
    static const uint32_t Extra[] = {0x01000030, 0x01000016, 0x0100003a, 0x0100003e};
    LG110_PIXEL_SHADER Ps;
    uint32_t Copy[COUNT(Forward) + COUNT(Extra)];
    const LG110_PS_SIGNATURE_ENTRY Uv = {0, 0, 3, 0, 3, 0};
    unsigned i;
    CHECK(!Lg110TranslatePixelShader(&Ps, Scaled, sizeof(Scaled), &Uv, 1, &Output, 1));
    CHECK(Lg110TranslatePixelShader(&Ps, Forward, sizeof(Forward), Inputs, 2, &Output, 1));
    CHECK(Ps.Kind == LG110_PS_SAMPLE && !Ps.Slots.Sampler && !Ps.Slots.Resource);
    for (i = 0; i < COUNT(Bad); ++i)
    {
        memcpy(Copy, Forward, sizeof(Forward));
        Copy[Bad[i].Index] = Bad[i].Value;
        CHECK(!Lg110TranslatePixelShader(&Ps, Copy, sizeof(Forward), Inputs, 2, &Output, 1));
    }
    for (i = 0; i < COUNT(Extra); ++i)
    {
        memcpy(Copy, Forward, 22 * 4);
        Copy[22] = Extra[i];
        memcpy(Copy + 23, Forward + 22, sizeof(Forward) - 22 * 4);
        ++Copy[1];
        CHECK(!Lg110TranslatePixelShader(&Ps, Copy, sizeof(Forward) + 4, Inputs, 2, &Output, 1));
    }
    memcpy(Copy, Forward, 22 * 4);
    Copy[1] += 2;
    Copy[22] = 0x01000030;
    memcpy(Copy + 23, Forward + 22, 9 * 4);
    Copy[32] = 0x01000016;
    memcpy(Copy + 33, Forward + 31, 6 * 4);
    CHECK(!Lg110TranslatePixelShader(&Ps, Copy, sizeof(Forward) + 8, Inputs, 2, &Output, 1));
    memcpy(Copy, Forward, 35 * 4);
    Copy[1]++;
    Copy[31] = 0x06000036;
    Copy[34] |= 0x80000000u;
    Copy[35] = 0x00000041;
    memcpy(Copy + 36, Forward + 35, 2 * 4);
    CHECK(!Lg110TranslatePixelShader(&Ps, Copy, sizeof(Forward) + 4, Inputs, 2, &Output, 1));
    CHECK(Lg110TranslatePixelShader(&Ps, Scalar, sizeof(Scalar), NULL, 0, &Output, 1));
    for (i = 0; i < 4; ++i)
        CHECK(Ps.RgbaBits[i] == 0x3f000000);
    for (i = 0; i < 14; ++i)
    {
        memcpy(Copy, Solid + 49, 14 * 4);
        Copy[i] = i >= 9 && i < 13 ? 0x7fc00000 : Copy[i] ^ 0x80000000u;
        CHECK(!Lg110TranslatePixelShader(&Ps, Copy, 14 * 4, NULL, 0, &Output, 1));
    }
    return 0;
}

int main(void)
{
    CHECK(!Compiled());
    CHECK(!SolidUnorm());
    CHECK(!ConstantBuffer());
    CHECK(!SampleAlpha());
    CHECK(!SampleExtentAlpha());
    CHECK(!SampleModulate());
    CHECK(!BackdropPlain());
    CHECK(!Copy());
    CHECK(!SampleLevelZero());
    CHECK(!FilterInner());
    CHECK(!Filter());
    CHECK(!WindowPlain());
    CHECK(!Window());
    CHECK(!ChromeShader());
    CHECK(!BorderShader());
    CHECK(!ProgressiveShader());
    CHECK(!ShadowShader());
    CHECK(!KawaseShader());
    CHECK(!BackdropShader());
    CHECK(!VisualShader());
    CHECK(!BadContainer());
    CHECK(!TokenChanges());
    CHECK(!Flow());
    puts("LG110 ps_4_0: DXBC, signatures, token mutations, data flow, DWM SolidPS/CopyPlainPS/PointerPS/BlurCopyPS/PictureLayerPS/BackdropPlainPS/BackdropPS/CopyPS/FilterInnerPS/FilterPS/WindowPlainPS/WindowPS/ChromePS/BorderPS/ProgressivePS/ShadowPS/KawasePS/VisualPS, solid UNORM8 and hardware program comparison passed");
    return 0;
}
