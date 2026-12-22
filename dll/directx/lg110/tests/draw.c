/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Check graphics bindings and execute the rectangle shader subset on the CPU
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#include "../draw.h"
#include <stdio.h>
#include <string.h>
#ifdef LG110_MESA_DIFF
#include <lg1xx_state.h>
#include <lg1xx_state_map.h>
#endif

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static uint32_t FloatBits(float Value)
{
    uint32_t Bits;
    memcpy(&Bits, &Value, sizeof(Bits));
    return Bits;
}

static int RunVertex(const LG110_DRAW *Draw, unsigned Id, unsigned X, unsigned Y)
{
    uint32_t V[8] = {Id}, S[12] = {0}, Exports[2][4] = {{0}};
    const uint32_t *Code = Draw->Vertex;
    unsigned Count = 0;
    memcpy(S + 4, Draw->Ib + 84, 8 * sizeof(uint32_t));
    for (unsigned Pc = 0; Pc < 30; ++Pc)
    {
        uint32_t Op = Code[Pc];
        if ((Op >> 16) == 0xd801)
        {
            unsigned Src = (Op >> 8) & 255;
            CHECK((Op & 255) < 8 && (Src < 12 || Src == 0xf2));
            V[Op & 255] = Src == 0xf2 ? FloatBits(1) : S[Src];
        }
        else if (Op == 0xe000000c || Op == 0xe0000001)
        {
            CHECK((Pc == 22 && Op == 0xe000000c) || (Pc == 29 && Op == 0xe0000001));
        }
        else
        {
            CHECK(Pc + 1 < 30);
            uint32_t Args = Code[++Pc];
            unsigned D = Args >> 24, A = Args & 255, B = (Args >> 8) & 255;
            if (Op == 0xf00008cf || Op == 0xf000020f)
            {
                CHECK(Count < 2 && Op == (Count ? 0xf000020f : 0xf00008cf));
                for (unsigned i = 0; i < 4; ++i)
                {
                    unsigned Src = (Args >> (i * 8)) & 255;
                    CHECK(Src < 8);
                    Exports[Count][i] = V[Src];
                }
                ++Count;
                continue;
            }
            CHECK(D < 8);
            switch (Op)
            {
                case 0xe80ca001:
                    CHECK(A < 8 && B >= 128 && B <= 192);
                    S[D] = V[A] == B - 128;
                    break;
                case 0xe8100009:
                    CHECK(A < 8 && B < 8 && !(Args & 0xff0000));
                    V[D] = S[0] ? V[B] : V[A];
                    break;
                case 0xe81c9001:
                    CHECK(A < 8 && (Args & 0xffff00) == 0x908000);
                    V[D] = (uint32_t)(int16_t)V[A];
                    break;
                case 0xe8111008:
                    CHECK(A == 0x90 && B < 8);
                    V[D] = V[B] >> 16;
                    break;
                case 0xe8145001:
                    CHECK(A < 8);
                    V[D] = FloatBits((float)(int32_t)V[A]);
                    break;
                default: return 1;
            }
        }
    }
    CHECK(Count == 2 && Exports[0][0] == FloatBits((float)X) && Exports[0][1] == FloatBits((float)Y));
    CHECK(Exports[0][2] == FloatBits(1) && Exports[0][3] == FloatBits(1));
    CHECK(Draw->Pixel[0] == 0xd400097c && Draw->Pixel[5] == 0xf000180f && Draw->Pixel[7] == 0xe0000001);
    for (unsigned i = 0; i < 4; ++i)
    {
        unsigned Register = (Draw->Pixel[6] >> (8 * i)) & 255;
        CHECK(Draw->Pixel[i + 1] == (0xde000200u | (i << 16) | Register));
        CHECK(Exports[1][i] == S[7 + i]);
    }
    return 0;
}

static int CheckLayouts(LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target)
{
    static const struct
    {
        LG110_TILED_LAYOUT Layout;
        uint32_t Bytes, PitchWord, Extent;
    } Cases[] = {
        {{1, 1, 256}, 1024, 0x00400000, 0x00010001},
        {{256, 256, 1024}, LG110_DRAW_TARGET, 0x01000000, 0x01000100},
        {{640, 480, 4096}, 1966080, 0x04000000, 0x01e00280},
        {{800, 600, 4096}, 2457600, 0x04000000, 0x02580320},
        {{1366, 769, 5632}, 5632 * 772, 0x05800000, 0x03010556},
        {{1920, 1080, 7680}, 8294400, 0x07800000, 0x04380780},
        {{1920, 1080, 8192}, 8847360, 0x08000000, 0x04380780},
        {{1920, 1080, 65280}, 70502400, 0x3fc00000, 0x04380780},
        {{3840, 2160, 16384}, 35389440, 0x10000000, 0x08700f00},
        {{4096, 4096, 16384}, 67108864, 0x10000000, 0x10001000},
    };
    LG110_DRAW Draw, Reference;
    CHECK(Lg110BuildRect(&Reference, Storage, Target, 0, 0, 256, 256, 0xff336699));
    CHECK(Reference.Ib[42] == 0x01000000 && Reference.Ib[53] == 0x01000100);
    for (unsigned i = 0; i < sizeof(Cases) / sizeof(Cases[0]); ++i)
    {
        LG110_TILED_LAYOUT Layout = Cases[i].Layout;
        unsigned W = Layout.Width, H = Layout.Height;
        Target.SizeBytes = Cases[i].Bytes;
        CHECK(Lg110TiledTargetBytes(Layout) == Target.SizeBytes);
        CHECK(Lg110BuildTiledRect(&Draw, Storage, Target, Layout, 0, 0, W, H, 0xff336699));
        Reference.Ib[42] = Cases[i].PitchWord;
        Reference.Ib[53] = Reference.Ib[85] = Cases[i].Extent;
        CHECK(!memcmp(&Draw, &Reference, sizeof(Draw)));
        --Target.SizeBytes;
        CHECK(!Lg110BuildTiledRect(&Draw, Storage, Target, Layout, 0, 0, 1, 1, 0));
        CHECK(!memcmp(&Draw, &Reference, sizeof(Draw)));
        ++Target.SizeBytes;
        CHECK(Lg110BuildTiledRect(&Draw, Storage, Target, Layout, W - 1, H - 1, W, H, 0xff336699));
        CHECK(Draw.Ib[53] == Cases[i].Extent && Draw.Ib[42] == Cases[i].PitchWord);
        CHECK(!RunVertex(&Draw, 0, W - 1, H - 1) && !RunVertex(&Draw, 1, W - 1, H));
        CHECK(!RunVertex(&Draw, 2, W, H - 1));
    }
    return 0;
}

static int CheckLayoutBounds(LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target)
{
    static const LG110_TILED_LAYOUT Invalid[] = {
        {0, 1, 256}, {1, 0, 256}, {4097, 1, 32768}, {1, 4097, 256},
        {1920, 1080, 0}, {1920, 1080, 7424}, {1920, 1080, 7684},
        {1920, 1080, 8193}, {1920, 1080, 65536}, {1, 1, 0xffffff00},
        {UINT32_MAX, UINT32_MAX, UINT32_MAX},
    };
    LG110_TILED_LAYOUT Layout = {1920, 1081, 8192};
    LG110_DRAW Draw, Saved;
    Target.SizeBytes = 8192ULL * 1084;
    Target.GpuVa = (1ULL << 40) - (1u << 20) - Target.SizeBytes;
    CHECK(Lg110BuildTiledRect(&Draw, Storage, Target, Layout, 17, 29, 1901, 1053, 0xffd47126));
    CHECK(Draw.Ib[53] == 0x04390780 && Draw.Ib[84] == 0x001d0011 && Draw.Ib[85] == 0x041d076d);
    Saved = Draw;
    for (unsigned i = 0; i < sizeof(Invalid) / sizeof(Invalid[0]); ++i)
    {
        CHECK(!Lg110TiledTargetBytes(Invalid[i]));
        CHECK(!Lg110BuildTiledRect(&Draw, Storage, Target, Invalid[i], 0, 0, 1, 1, 0));
    }
    CHECK(!Lg110BuildRect(&Draw, Storage, Target, 0, 0, 1920, 1080, 0));
    CHECK(!Lg110BuildTiledRect(&Draw, Storage, Target, Layout, 0, 0, 1921, 1081, 0));
    CHECK(!Lg110BuildTiledRect(&Draw, Storage, Target, Layout, 0, 0, 1920, 1082, 0));
    CHECK(!Lg110BuildTiledRect(&Draw, Storage, Target, Layout, 12, 0, 12, 1, 0));
    Target.GpuVa += LG110_CODE_PAGE;
    CHECK(!Lg110BuildTiledRect(&Draw, Storage, Target, Layout, 0, 0, 1, 1, 0));
    Target.GpuVa = Storage.GpuVa - Target.SizeBytes + LG110_CODE_PAGE;
    CHECK(!Lg110BuildTiledRect(&Draw, Storage, Target, Layout, 0, 0, 1, 1, 0));
    Target.GpuVa = Storage.GpuVa + Storage.SizeBytes - LG110_CODE_PAGE;
    CHECK(!Lg110BuildTiledRect(&Draw, Storage, Target, Layout, 0, 0, 1, 1, 0));
    Target.GpuVa = Storage.GpuVa + Storage.SizeBytes + 4;
    CHECK(!Lg110BuildTiledRect(&Draw, Storage, Target, Layout, 0, 0, 1, 1, 0));
    Target.GpuVa -= 4;
    Target.SizeBytes = 8192ULL * 1081;
    CHECK(!Lg110BuildTiledRect(&Draw, Storage, Target, Layout, 0, 0, 1, 1, 0));
    CHECK(!memcmp(&Draw, &Saved, sizeof(Draw)));
    Target.SizeBytes = 8192ULL * 1084;
    CHECK(Lg110BuildTiledRect(&Draw, Storage, Target, Layout, 0, 0, 1, 1, 0));
    return 0;
}

static int CheckBlend(LG110_DRAW Draw)
{
    const uint32_t Invalid[] = {1, 0x80000001, 0x3f800001, 0xff800000, 0x7fc00000};
    LG110_SOLID_BLEND Blend = {0, {0, 0x3e000000, 0x3f800000, 0x3ec00000}};
    LG110_DRAW Saved = Draw;
    CHECK(!Lg110ApplySolidBlend(&Draw, &Blend));
    CHECK(LG110_BLEND_INVERT == 0x78622551u);
    Blend.Control = LG110_BLEND_INVERT;
    CHECK(Lg110ApplySolidBlend(&Draw, &Blend));
    Saved.Ib[44] = 0x78622551u;
    memcpy(Saved.Ib + 87, Blend.Rgba, sizeof(Blend.Rgba));
    CHECK(!memcmp(&Draw, &Saved, sizeof(Draw)) && !RunVertex(&Draw, 0, 17, 29));
    for (unsigned Bit = 0; Bit < 32; ++Bit)
    {
        Blend.Control = LG110_BLEND_INVERT ^ (1u << Bit);
        CHECK(!Lg110ApplySolidBlend(&Draw, &Blend) && !memcmp(&Draw, &Saved, sizeof(Draw)));
    }
    Blend.Control = LG110_BLEND_INVERT;
    Blend.Rgba[3] = 0x7fc00000;
    CHECK(!Lg110ApplySolidBlend(&Draw, &Blend) && !memcmp(&Draw, &Saved, sizeof(Draw)));
    Blend.Rgba[3] = 0x3ec00000;
    for (unsigned Mode = 0; Mode < 2; ++Mode)
    {
        Blend.Control = Mode ? LG110_BLEND_PREMULTIPLIED : LG110_BLEND_STRAIGHT;
        CHECK(Lg110ApplySolidBlend(&Draw, &Blend));
        CHECK(Draw.Ib[44] == (Mode ? 0x7cc22611 : 0x7cc22631));
        CHECK(!memcmp(Draw.Ib + 87, Blend.Rgba, sizeof(Blend.Rgba)));
        CHECK(!RunVertex(&Draw, 0, 17, 29));
#ifdef LG110_MESA_DIFF
        struct lg1xx_draw_state State = {0};
        struct lg1xx_pipe_blend Ref = {0};
        Ref.colormask = 15;
        Ref.blend_enable = 1;
        Ref.rgb_func = Ref.alpha_func = LG1XX_BLEND_ADD;
        Ref.rgb_src_factor = Mode ? LG1XX_BLENDFACTOR_ONE : LG1XX_BLENDFACTOR_SRC_ALPHA;
        Ref.alpha_src_factor = LG1XX_BLENDFACTOR_ONE;
        Ref.rgb_dst_factor = Ref.alpha_dst_factor = LG1XX_BLENDFACTOR_INV_SRC_ALPHA;
        lg1xx_state_map_apply_blend(&State, &Ref);
        CHECK(State.slots[40] == Draw.Ib[44]);
        printf("Mesa slot 40: %08x match\n", Draw.Ib[44]);
#endif
        Saved = Draw;
        for (unsigned i = 0; i < sizeof(Invalid) / sizeof(Invalid[0]); ++i)
        {
            Blend.Rgba[0] = Invalid[i];
            CHECK(!Lg110ApplySolidBlend(&Draw, &Blend) && !memcmp(&Draw, &Saved, sizeof(Draw)));
        }
        Blend.Rgba[0] = 0;
    }
    return 0;
}

int main(void)
{
    LG110_GPU_SPAN Storage = {0x101000000ULL, LG110_DRAW_STORAGE};
    LG110_GPU_SPAN Target = {0x202000000ULL, LG110_DRAW_TARGET};
    LG110_DRAW Draw, Saved;
    CHECK(!CheckLayouts(Storage, Target) && !CheckLayoutBounds(Storage, Target));
    CHECK(Lg110BuildRect(&Draw, Storage, Target, 17, 29, 198, 116, 0xff336699));
    CHECK(!CheckBlend(Draw));
    CHECK(!RunVertex(&Draw, 0, 17, 29) && !RunVertex(&Draw, 1, 17, 116) && !RunVertex(&Draw, 2, 198, 29));
    CHECK(Draw.Ib[0] == 0x10088 && Draw.Ib[1] == 3 && Draw.Ib[2] == 0x810089 && Draw.Ib[3] == 15);
    CHECK(Draw.Ib[54] == 0x2000000 && Draw.Ib[55] == 0xc60002);
    CHECK(Draw.Ib[74] == 0x1004000 && Draw.Ib[75] == 1 && Draw.Ib[98] == 0x1008000 && Draw.Ib[99] == 1);
    CHECK(Draw.Ib[87] == FloatBits(.2f) && Draw.Ib[88] == FloatBits(.4f) && Draw.Ib[89] == FloatBits(.6f));
    CHECK(Draw.Ib[90] == FloatBits(1) && Draw.Ib[132] == 0x10088 && Draw.Ib[133] == 3);
    for (unsigned i = 134; i < 144; ++i)
        CHECK(Draw.Ib[i] == 0x80);
    for (uint32_t i = 0; i <= 255; ++i)
    {
        CHECK(Lg110BuildRect(&Draw, Storage, Target, 0, 0, 256, 256, i * 0x01010101u));
        for (unsigned Channel = 0; Channel < 4; ++Channel)
            CHECK(Draw.Ib[87 + Channel] == FloatBits((float)i / 255.0f));
    }
    Saved = Draw;
    CHECK(!Lg110BuildRect(NULL, Storage, Target, 0, 0, 256, 256, 0));
    CHECK(!Lg110BuildRect(&Draw, Storage, Target, 0, 0, 257, 256, 0));
    CHECK(!Lg110BuildRect(&Draw, Storage, Target, 0, 1, 256, 1, 0));
    CHECK(!Lg110BuildRect(&Draw, Target, Target, 0, 0, 256, 256, 0));
    --Target.SizeBytes;
    CHECK(!Lg110BuildRect(&Draw, Storage, Target, 0, 0, 256, 256, 0));
    ++Target.SizeBytes;
    Target.GpuVa = 1ULL << 48;
    CHECK(!Lg110BuildRect(&Draw, Storage, Target, 0, 0, 256, 256, 0));
    Target.GpuVa = 0x104001;
    CHECK(!Lg110BuildRect(&Draw, Storage, Target, 0, 0, 256, 256, 0));
    CHECK(!memcmp(&Draw, &Saved, sizeof(Draw)));
    puts("LG110 RECTLIST: tiled BGRA8 layouts, shader exports, GPU VA and rejection checks passed");
    return 0;
}
