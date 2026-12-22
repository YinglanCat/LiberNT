/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Validate textured RECTLIST programs, descriptor layout and private reconstruction
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "../texture.h"
#include <stdio.h>
#include <string.h>
#ifdef LG110_MESA_DIFF
#include <lg1xx_encoder.h>
#endif

#define CHECK(x) do { if (!(x)) { printf("texture.c:%d: %s\n", __LINE__, #x); return 1; } } while (0)

static const LG110_GPU_SPAN Storage = {0x100100000ULL, LG110_DRAW_STORAGE};
static const LG110_GPU_SPAN Target = {0x200200000ULL, 8192 * 1080};
static const LG110_GPU_SPAN Source = {0x300300000ULL, 7680 * 1080};
static const LG110_TEXTURE_RECT Full = {{1920, 1080, 8192}, 1920, 1080, 7680,
    {17, 29, 1901, 1053}, {21, 7, 1801, 1079}, LG110_TEXTURE_POINT, LG110_TEXTURE_OPAQUE, LG110_ALPHA_TEXTURE, 0, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0};

static uint32_t Bits(float Value)
{
    uint32_t Word;
    memcpy(&Word, &Value, sizeof(Word));
    return Word;
}

static int CheckCoordinates(const LG110_TEXTURE_DRAW *Draw, const LG110_TEXTURE_RECT *Rect)
{
    const uint32_t *State = Draw->Ib + 4;
    const uint32_t *Vs = Draw->Vertex;
    const LG110_TEX_BOX *Box = &Rect->Source;
    CHECK(State[83] == Bits((float)Box->Left / Rect->SourceWidth));
    CHECK(State[84] == Bits((float)Box->Top / Rect->SourceHeight));
    CHECK(State[85] == Bits((float)Box->Right / Rect->SourceWidth));
    CHECK(State[86] == Bits((float)Box->Bottom / Rect->SourceHeight));
    for (unsigned Id = 0; Id < 3; ++Id)
    {
        uint32_t V[5] = {Id};
        for (unsigned i = 23; i < 27; ++i)
        {
            unsigned Reg = Vs[i] & 255, Scalar = (Vs[i] >> 8) & 255;
            CHECK((Vs[i] >> 16) == 0xd801 && Reg > 0 && Reg < 5 && Scalar >= 7 && Scalar <= 10);
            V[Reg] = State[76 + Scalar];
        }
        for (unsigned i = 27; i < 35; i += 4)
        {
            unsigned Cmp = Vs[i + 1] >> 8, D = Vs[i + 3] >> 24;
            unsigned A = Vs[i + 3] & 255, B = (Vs[i + 3] >> 8) & 255;
            CHECK(Vs[i] == 0xe80ca001 && !(Vs[i + 1] & 255) && Cmp >= 128 && Cmp <= 130);
            CHECK(Vs[i + 2] == 0xe8100009 && !(Vs[i + 3] & 0xff0000) && D < 5 && A < 5 && B < 5);
            V[D] = V[V[0] == Cmp - 128 ? B : A];
        }
        CHECK(V[0] == Id && V[1] == State[Id == 2 ? 85 : 83] && V[2] == State[Id == 1 ? 86 : 84]);
        CHECK(Vs[35] == 0xd8018003 && Vs[36] == 0xd801f204 && Vs[37] == 0xf000020f);
        CHECK(Vs[38] == 0x04030201 && Vs[39] == 0xe0000001);
    }
    return 0;
}

static int CheckPixel(const uint32_t *Ps)
{
    uint32_t Lanes = 0;
    CHECK(Ps[0] == 0xd4017e04 && Ps[1] == 0xd4077e7e && Ps[2] == 0xd400097c);
    CHECK(Ps[3] == 0xc9080603 && !Ps[4] && Ps[5] == 0xc9000602 && Ps[6] == 48);
    CHECK(Ps[7] == 0xdc000002 && Ps[8] == 0xdc010003 && Ps[9] == 0xdd000102 && Ps[10] == 0xdd010103);
    CHECK(Ps[11] == 0xa6047efe && Ps[12] == 0xe000000c && Ps[13] == 0xd4008010 && Ps[14] == 0xd4007e10);
    for (unsigned i = 15; i < 31; i += 4)
    {
        CHECK(Ps[i] == 0xd400ff7e && !(Lanes & Ps[i + 1]));
        CHECK(Ps[i + 2] == 0xf4800f00 && Ps[i + 3] == 0x00080002);
        Lanes |= Ps[i + 1];
    }
    CHECK(Lanes == UINT32_MAX && Ps[31] == 0xd400107e && Ps[32] == 0xe000000c);
    CHECK(Ps[33] == 0xf000180f && Ps[34] == 0x03020100 && Ps[35] == 0xe0000001);
    return 0;
}

#ifdef LG110_MESA_DIFF
#define EMIT(Call) do { int n = (Call); CHECK(n > 0); p += n; } while (0)
#define MOV(Src, Dst) EMIT(lg1xx_enc_vop1(p, LG1XX_VOP1_MOV_B32, Src, Dst))
#define CMP(Id) EMIT(lg1xx_enc_vopc(p, LG1XX_VOPC_DOMAIN_U32, LG1XX_VOPC_EQ, 1, lg1xx_reg("v0"), lg1xx_imm(Id), "s0"))
#define SELECT(D, A, B) EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_CNDMASK_B32, lg1xx_reg(A), lg1xx_reg(B), lg1xx_reg("s0"), D))
#define WAIT() EMIT(lg1xx_enc_sopp(p, LG1XX_SOPP_WAITCNT, 0))
#define END() EMIT(lg1xx_enc_sopp(p, LG1XX_SOPP_ENDPGM, 0))

static int MesaDiff(const LG110_TEXTURE_DRAW *Draw)
{
    uint32_t Words[128], *p = Words;
    const uint32_t Masks[] = {0xf000f000u, 0x0f000f00u, 0x00f000f0u, 0x000f000fu};
    lg1xx_operand Exec = lg1xx_reg("exec"), None = lg1xx_none();
    MOV(lg1xx_reg("s4"), "v1");
    MOV(lg1xx_reg("s5"), "v2");
    CMP(2);
    SELECT("v3", "v1", "v2");
    CMP(1);
    SELECT("v4", "v1", "v2");
    EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_BFE_I32, lg1xx_reg("v3"), lg1xx_imm(0), lg1xx_imm(16), "v3"));
    EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_ASHRREV_I32, lg1xx_imm(16), lg1xx_reg("v4"), None, "v4"));
    EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_CVT_F32_I32, lg1xx_reg("v3"), None, None, "v3"));
    EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_CVT_F32_I32, lg1xx_reg("v4"), None, None, "v4"));
    MOV(lg1xx_fimm(1), "v5");
    MOV(lg1xx_reg("s6"), "v6");
    EMIT(lg1xx_enc_exp(p, 12, 15, 1, 0, "v3", "v4", "v5", "v6"));
    WAIT();
    MOV(lg1xx_reg("s7"), "v1");
    MOV(lg1xx_reg("s8"), "v2");
    MOV(lg1xx_reg("s9"), "v3");
    MOV(lg1xx_reg("s10"), "v4");
    CMP(2);
    SELECT("v1", "v1", "v3");
    CMP(1);
    SELECT("v2", "v2", "v4");
    MOV(lg1xx_imm(0), "v3");
    MOV(lg1xx_fimm(1), "v4");
    EMIT(lg1xx_enc_exp(p, 32, 15, 0, 0, "v1", "v2", "v3", "v4"));
    END();
    CHECK(p == Words + 40 && !memcmp(Words, Draw->Vertex, sizeof(Draw->Vertex)));
    p = Words;
    EMIT(lg1xx_enc_sop1(p, LG1XX_SOP1_MOV_B64, Exec, "s4"));
    EMIT(lg1xx_enc_sop1(p, LG1XX_SOP1_WQM_B64, Exec, "exec"));
    EMIT(lg1xx_enc_sop1(p, LG1XX_SOP1_MOV_B32, lg1xx_reg("s9"), "m0"));
    EMIT(lg1xx_enc_smem(p, LG1XX_SMEM_LOAD_DWORDX8, "s8", "s6", 0));
    EMIT(lg1xx_enc_smem(p, LG1XX_SMEM_LOAD_DWORDX4, "s0", "s6", 48));
    EMIT(lg1xx_enc_interp_p1(p, 0, 0, "v2", 0));
    EMIT(lg1xx_enc_interp_p1(p, 0, 1, "v3", 0));
    EMIT(lg1xx_enc_interp_p2(p, 0, 0, "v2", 1));
    EMIT(lg1xx_enc_interp_p2(p, 0, 1, "v3", 1));
    EMIT(lg1xx_enc_sop2(p, LG1XX_SOP2_AND_B64, Exec, lg1xx_reg("s4"), "exec"));
    WAIT();
    EMIT(lg1xx_enc_sop1(p, LG1XX_SOP1_MOV_B32, lg1xx_imm(0), "s16"));
    EMIT(lg1xx_enc_sop1(p, LG1XX_SOP1_MOV_B32, Exec, "s16"));
    for (unsigned i = 0; i < 4; ++i)
    {
        EMIT(lg1xx_enc_sop1(p, LG1XX_SOP1_MOV_B32, lg1xx_imm((int32_t)Masks[i]), "exec"));
        EMIT(lg1xx_enc_mimg(p, LG1XX_MIMG_IMAGE_SAMPLE, 15, 0, 0, 0, "v2", "v0", "s8", "s0"));
    }
    EMIT(lg1xx_enc_sop1(p, LG1XX_SOP1_MOV_B32, lg1xx_reg("s16"), "exec"));
    WAIT();
    EMIT(lg1xx_enc_exp(p, 0, 15, 1, 1, "v0", "v1", "v2", "v3"));
    END();
    CHECK(p == Words + 36 && !memcmp(Words, Draw->Pixel, 36 * sizeof(*Words)));
    puts("Mesa encoder diff: VS 40/40, PS 36/36 DWORDs match");
    return 0;
}
#endif

#ifdef LG110_MESA_DIFF
static int MesaFilter(const LG110_TEXTURE_DRAW *Draw, const LG110_FILTER_KERNEL *Kernel, const float *Crop)
{
    const char *V[] = {"v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10",
                       "v11", "v12", "v13", "v14", "v15", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23"};
    const uint32_t Masks[] = {0xf000f000u, 0x0f000f00u, 0x00f000f0u, 0x000f000fu};
    uint32_t Words[4096], *p = Words;
    lg1xx_operand Exec = lg1xx_reg("exec"), None = lg1xx_none();
#define REG(N) lg1xx_reg(V[N])
#define BINARY(Op, D, A, B) EMIT(lg1xx_enc_vop3(p, Op, REG(A), REG(B), None, V[D]))
    for (unsigned j = 0; j < 2; ++j)
    {
        MOV(lg1xx_imm(Bits(Crop[2 * j])), "v0");
        MOV(lg1xx_imm(Bits(Crop[2 * j + 1])), "v1");
        for (unsigned i = 0; i < 2; ++i)
            BINARY(j ? LG1XX_VOP3_ADD_F32 : LG1XX_VOP3_MUL_F32, (j ? 12 : 2) + i, 2 + i, i);
    }
    for (unsigned i = 0; i < 4; ++i)
        MOV(lg1xx_imm(Bits(Crop[4 + i])), V[14 + i]);
    WAIT();
    EMIT(lg1xx_enc_sop1(p, LG1XX_SOP1_MOV_B32, lg1xx_imm(0), "s16"));
    EMIT(lg1xx_enc_sop1(p, LG1XX_SOP1_MOV_B32, Exec, "s16"));
    if (Kernel->Mirror)
    {
        unsigned Axis = Kernel->Mirror - LG110_MIRROR_X;
        MOV(lg1xx_imm(Bits(Crop[2 + Axis])), "v21");
        MOV(lg1xx_imm(Bits(Crop[Axis])), "v23");
        BINARY(LG1XX_VOP3_ADD_F32, 23, 23, 23);
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_RCP_F32, REG(23), None, None, "v22"));
    }
    for (unsigned Tap = 0; Tap < Kernel->Count; ++Tap)
    {
        if (Tap)
        {
            for (unsigned i = 0; i < 2; ++i)
            {
                uint32_t Bits = Kernel->Pairs[Tap - 1].Step[i];
                MOV(Bits ? lg1xx_imm(Bits) : lg1xx_fimm(0), V[18 + i]);
            }
            MOV(lg1xx_imm(Kernel->Pairs[Tap - 1].Weight), "v20");
        }
        for (unsigned Sample = 0; Sample < (Tap ? 2u : 1u); ++Sample)
        {
            if (Tap)
                for (unsigned i = 0; i < 2; ++i)
                    BINARY(Sample ? LG1XX_VOP3_SUB_F32 : LG1XX_VOP3_ADD_F32, 2 + i, 12 + i, 18 + i);
            for (unsigned i = 0; i < 2; ++i)
            {
                unsigned Input = (Tap ? 2 : 12) + i;
                if (Kernel->Mirror == LG110_MIRROR_X + i)
                {
                    BINARY(LG1XX_VOP3_SUB_F32, 0, Input, 21);
                    BINARY(LG1XX_VOP3_MUL_F32, 0, 0, 22);
                    EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_FRACT_F32, REG(0), None, None, "v0"));
                    MOV(lg1xx_fimm(1), "v1");
                    BINARY(LG1XX_VOP3_SUB_F32, 2 + i, 1, 0);
                    MOV(lg1xx_imm(0), "v1");
                    EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MED3_F32, REG(0), REG(1), REG(2 + i), "v0"));
                    BINARY(LG1XX_VOP3_MUL_F32, 0, 0, 23);
                    BINARY(LG1XX_VOP3_ADD_F32, 0, 0, 21);
                    Input = 0;
                }
                EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MED3_F32, REG(Input),
                                     REG(14 + i), REG(16 + i), V[2 + i]));
            }
            for (unsigned i = 0; i < 4; ++i)
            {
                EMIT(lg1xx_enc_sop1(p, LG1XX_SOP1_MOV_B32, lg1xx_imm((int32_t)Masks[i]), "exec"));
                EMIT(lg1xx_enc_mimg(p, LG1XX_MIMG_IMAGE_SAMPLE, 15, 0, 0, 0, "v2",
                                     Tap && !Sample ? "v4" : "v0", "s8", "s0"));
            }
            EMIT(lg1xx_enc_sop1(p, LG1XX_SOP1_MOV_B32, lg1xx_reg("s16"), "exec"));
            WAIT();
        }
        if (!Tap)
            MOV(lg1xx_imm(Kernel->Center), "v20");
        for (unsigned i = 0; i < 4; ++i)
        {
            if (Tap)
            {
                BINARY(LG1XX_VOP3_ADD_F32, i, 4 + i, i);
                BINARY(LG1XX_VOP3_MUL_F32, i, i, 20);
                BINARY(LG1XX_VOP3_ADD_F32, 8 + i, 8 + i, i);
            }
            else
                BINARY(LG1XX_VOP3_MUL_F32, 8 + i, i, 20);
        }
    }
    EMIT(lg1xx_enc_sop2(p, LG1XX_SOP2_AND_B64, Exec, lg1xx_reg("s4"), "exec"));
    EMIT(lg1xx_enc_exp(p, 0, 15, 1, 1, "v8", "v9", "v10", "v11"));
    END();
    CHECK(p - Words == (Kernel->Mirror ? 3746 : 2698) - 11);
    CHECK(!memcmp(Draw->Pixel + 11, Words, (p - Words) * sizeof(*p)));
    printf("Mesa %s diff: %u transform, 65 samples, RGBA accumulation and export DWORDs match\n",
           Kernel->Mirror == LG110_MIRROR_X ? "FilterPS X" : Kernel->Mirror ? "FilterPS Y" : "FilterInnerPS",
           (unsigned)(p - Words));
#undef REG
#undef BINARY
    return 0;
}
#endif

#ifdef LG110_MESA_DIFF
static int MesaWindow(const LG110_TEXTURE_DRAW *Draw, const LG110_TEXTURE_RECT *R)
{
    const char *V[] = {"v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10",
                       "v11", "v12", "v13", "v14", "v15", "v16", "v17", "v18", "v19", "v20", "v21"};
    uint32_t Words[256], *p = Words;
    lg1xx_operand None = lg1xx_none();
#define REG(N) lg1xx_reg(V[N])
#define UNARY(Op, D, A) EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_##Op##_F32, REG(A), None, None, V[D]))
#define BINARY(Op, D, A, B) EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_##Op##_F32, REG(A), REG(B), None, V[D]))
#define MAXIMUM(D, A, B) EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MAX_F32, REG(A), REG(B), REG(B), V[D]))
#define POSITIVE(A) EMIT(lg1xx_enc_vopc(p, LG1XX_VOPC_DOMAIN_F32, LG1XX_VOPC_LT, 0, REG(4), REG(A), "s0"))
    MOV(REG(2), "v16");
    MOV(REG(3), "v17");
    CHECK(p == Words + 2 && !memcmp(Words, Draw->Pixel + 11, 2 * sizeof(*p)));
    p = Words;
    MOV(lg1xx_imm(R->AlphaBits), "v6");
    for (unsigned i = 0; i < 8; ++i)
        MOV(lg1xx_imm(R->Coverage[i]), V[8 + i]);
    MOV(lg1xx_imm(0), "v4");
    MOV(lg1xx_fimm(1), "v5");
    MOV(lg1xx_fimm(1e-4f), "v7");
    for (unsigned i = 0; i < 2; ++i)
    {
        BINARY(MUL, 16 + i, 16 + i, 8 + i);
        BINARY(ADD, 16 + i, 16 + i, 10 + i);
        BINARY(SUB, 18 + i, 4, 16 + i);
        MAXIMUM(16 + i, 16 + i, 18 + i);
        BINARY(SUB, 18 + i, 12 + i, 14 + i);
        BINARY(SUB, 18 + i, 16 + i, 18 + i);
        BINARY(SUB, 16 + i, 16 + i, 12 + i);
        UNARY(RCP, 14 + i, 14 + i);
        MAXIMUM(20 + i, 18 + i, 4);
        BINARY(MUL, 20 + i, 20 + i, 14 + i);
    }
    MAXIMUM(8, 16, 17);
    for (unsigned k = 0; k < 2; ++k)
    {
        if (k)
        {
            BINARY(MUL, 20, 20, 14);
            BINARY(MUL, 21, 21, 15);
        }
        BINARY(MUL, 10, 20, 20);
        BINARY(MUL, 11, 21, 21);
        BINARY(ADD, 10, 10, 11);
        UNARY(SQRT, 12 + k, 10);
    }
    MAXIMUM(13, 13, 7);
    UNARY(RCP, 13, 13);
    BINARY(SUB, 9, 12, 5);
    BINARY(MUL, 9, 12, 9);
    BINARY(MUL, 9, 9, 13);
    BINARY(SUB, 9, 9, 8);
    POSITIVE(18);
    SELECT("v9", "v4", "v9");
    POSITIVE(19);
    SELECT("v9", "v4", "v9");
    BINARY(ADD, 9, 8, 9);
    MOV(lg1xx_fimm(0.5f), "v5");
    BINARY(SUB, 9, 5, 9);
    EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MAX_F32_CLAMP, REG(9), REG(9), REG(9), "v9"));
    POSITIVE(9);
    EMIT(lg1xx_enc_sop2(p, LG1XX_SOP2_AND_B64, lg1xx_reg("exec"), lg1xx_reg("s0"), "exec"));
    BINARY(MUL, 3, 6, 9);
    for (unsigned i = 0; i < 3; ++i)
        BINARY(MUL, i, i, 3);
    EMIT(lg1xx_enc_exp(p, 0, 15, 1, 1, "v0", "v1", "v2", "v3"));
    END();
    CHECK((uint32_t)(p - Words + 35) * 4 + 20 == Draw->Ib[97] >> 16);
    CHECK(!memcmp(Words, Draw->Pixel + 35, (p - Words) * sizeof(*p)));
    printf("Mesa WindowPlainPS diff: %u UV save, coverage, discard and export DWORDs match\n", (unsigned)(p - Words + 2));
#undef POSITIVE
#undef MAXIMUM
#undef BINARY
#undef UNARY
#undef REG
    return 0;
}
#endif

static int CheckWindow(void)
{
    const float Params[] = {1920, 1080, -960, -540, 960, 540, 16, 16};
    LG110_TEXTURE_DRAW Draw;
    LG110_TEXTURE_RECT R = Full;
    R.AlphaSource = LG110_ALPHA_WINDOW;
    R.AlphaBits = Bits(0.75f);
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    CHECK(Draw.Pixel[33] == 0xd801ff06 && Draw.Pixel[34] == R.AlphaBits && Draw.Pixel[35] == 0xd9010603);
    memcpy(R.Coverage, Params, sizeof(Params));
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    CHECK(Draw.Pixel[11] == 0xd9010210 && Draw.Pixel[12] == 0xd9010311);
    CHECK(Draw.Pixel[35] == 0xd801ff06 && Draw.Pixel[36] == R.AlphaBits);
#ifdef LG110_MESA_DIFF
    CHECK(!MesaWindow(&Draw, &R));
#endif
    for (unsigned i = 0; i < 8; ++i)
    {
        CHECK(Draw.Pixel[38 + i * 2] == R.Coverage[i]);
        R.Coverage[i] = 0x7fc00000;
        CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
        R.Coverage[i] = Bits(Params[i]);
    }
    R.Coverage[7] = Bits(541);
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    R.Coverage[7] = Bits(16);
    R.AlphaSource = LG110_ALPHA_MODULATE;
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    return 0;
}

#ifdef LG110_MESA_DIFF
static int MesaColorKey(void)
{
    const char *V[] = {"v0", "v1", "v2"};
    const float Key[] = {0.25f, 0.5f, 0.75f};
    uint32_t Words[100], *p = Words;
    LG110_TEXTURE_DRAW Draw;
    LG110_TEXTURE_RECT R = Full;
    R.AlphaSource = LG110_ALPHA_WINDOW;
    R.AlphaBits = Bits(0.8f);
    R.Style.Mode = LG110_WINDOW_PREMULTIPLIED;
    R.Style.Keyed = 1;
    memcpy(R.Style.Key, Key, sizeof(Key));
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    MOV(lg1xx_imm(0), "v4");
    for (unsigned i = 0; i < 3; ++i)
    {
        MOV(lg1xx_imm(R.Style.Key[i]), "v5");
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_SUB_F32, lg1xx_reg(V[i]), lg1xx_reg("v5"), lg1xx_none(), "v6"));
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_SUB_F32, lg1xx_reg("v5"), lg1xx_reg(V[i]), lg1xx_none(), "v7"));
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MAX_F32, lg1xx_reg("v4"), lg1xx_reg("v6"), lg1xx_reg("v6"), "v4"));
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MAX_F32, lg1xx_reg("v4"), lg1xx_reg("v7"), lg1xx_reg("v7"), "v4"));
    }
    MOV(lg1xx_fimm(0.5f / 255), "v5");
    EMIT(lg1xx_enc_vopc(p, LG1XX_VOPC_DOMAIN_F32, LG1XX_VOPC_LE, 0, lg1xx_reg("v5"), lg1xx_reg("v4"), "s0"));
    EMIT(lg1xx_enc_sop2(p, LG1XX_SOP2_AND_B64, lg1xx_reg("exec"), lg1xx_reg("s0"), "exec"));
    MOV(lg1xx_reg("v3"), "v22");
    MOV(lg1xx_imm(R.AlphaBits), "v6");
    MOV(lg1xx_reg("v6"), "v3");
    for (unsigned i = 0; i < 3; ++i)
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MUL_F32, lg1xx_reg(V[i]), lg1xx_reg("v3"), lg1xx_none(), V[i]));
    EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MUL_F32, lg1xx_reg("v22"), lg1xx_reg("v3"), lg1xx_none(), "v3"));
    EMIT(lg1xx_enc_exp(p, 0, 15, 1, 1, "v0", "v1", "v2", "v3"));
    END();
    CHECK((uint32_t)(p - Words + 33) * 4 + 20 == Draw.Ib[97] >> 16);
    CHECK(!memcmp(Words, Draw.Pixel + 33, (p - Words) * sizeof(*p)));
    printf("Mesa WindowPS diff: %u color key, discard, premultiplied RGBA and export DWORDs match\n", (unsigned)(p - Words));
    return 0;
}
#endif

static int CheckComposite(void)
{
    static uint32_t Packed[LG110_DRAW_STORAGE / 4];
    const float Coverage[] = {1920, 1080, -960, -540, 960, 540, 16, 16};
    const float Window[] = {1920, 1080, 0, 0, 1.f / 1920, 1.f / 1080};
    const float Crop[] = {0.5f, 0.75f, 0.25f, 0, 0.25f, 0, 0.75f, 0.75f};
    const float Interior[] = {12, 31, 1910, 1060}, Client[] = {4, 17, 1915, 1070};
    LG110_TEXTURE_DRAW Draw;
    for (unsigned Mode = LG110_WINDOW_OPAQUE; Mode <= LG110_WINDOW_GLASS; ++Mode)
    for (unsigned Mask = 0; Mask < 64; ++Mask)
    {
        LG110_TEXTURE_RECT R = Full;
        LG110_WINDOW_STYLE *Style = &R.Style;
        Style->Mode = Mode;
        R.AlphaSource = LG110_ALPHA_WINDOW;
        R.AlphaBits = Bits(0.75f);
        if (Mask & 1)
            memcpy(R.Coverage, Coverage, sizeof(Coverage));
        if (Mask & 2)
            memcpy(R.Window, Window, sizeof(Window));
        if (Mask & 4)
            memcpy(R.Crop, Crop, sizeof(Crop));
        Style->Srgb = !!(Mask & 8);
        Style->Keyed = !!(Mask & 16);
        if (Style->Keyed)
            Style->Key[1] = Bits(1);
        if (Mode == LG110_WINDOW_GLASS)
        {
            Style->Brush[2] = Bits(0.4f);
            Style->Tint[0] = Bits(0.25f);
            Style->Opacity = Bits((Mask & 32) ? 1 : 0.8f);
        }
        else if (Mode != LG110_WINDOW_PREMULTIPLIED && (Mask & 32))
        {
            Style->Frame = 1;
            Style->Size[0] = Bits(1920);
            Style->Size[1] = Bits(1080);
            Style->Brush[3] = Bits(1);
            memcpy(Style->Interior, Interior, sizeof(Interior));
            memcpy(Style->Client, Client, sizeof(Client));
        }
        CHECK(Lg110PackTextureRect(Packed, sizeof(Packed), Storage, Target, Source, &R));
        CHECK(!memcmp(Packed + LG110_WINDOW_DATA_OFFSET / 4, Style, sizeof(*Style)));
        CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
        CHECK(!memcmp(Packed + 2 * LG110_CODE_PAGE / 4, Draw.Pixel, sizeof(Draw.Pixel)));
        unsigned Words = (Draw.Ib[97] >> 18) - 5;
        CHECK(Words < 1024 && Draw.Pixel[Words - 1] == 0xe0000001 && !Draw.Pixel[Words]);
        Style->Key[2] = 0x7fc00000;
        CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
        Style->Key[2] = 0;
        Style->Mode = LG110_WINDOW_VISUAL + 1;
        CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    }
    return 0;
}

static int CheckBorder(void)
{
    const float Screen[] = {-3, 5, 65, 33}, Shape[] = {1, 1, 3, -5, 34, 14, 8, 8};
    const float Inner[] = {33, 13, 7, 7};
    LG110_TEXTURE_RECT R = {0};
    LG110_TEXTURE_DRAW Draw;
    LG110_GPU_SPAN Empty = {0};
    R.Target = Full.Target;
    R.Destination = (LG110_TEX_BOX){0, 5, 65, 33};
    R.NormalizedSource = 1;
    memcpy(&R.Source, Screen, sizeof(Screen));
    memcpy(R.Coverage, Shape, sizeof(Shape));
    memcpy(R.Style.Inner, Inner, sizeof(Inner));
    R.AlphaSource = LG110_ALPHA_WINDOW;
    R.AlphaBits = Bits(0.75f);
    R.Blend = LG110_TEXTURE_PREMULTIPLIED;
    R.Style.Mode = LG110_WINDOW_BORDER;
    R.Style.Brush[1] = R.Style.Brush[3] = Bits(1);
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    for (unsigned i = 0; i < 4; ++i)
    {
        CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Empty, &R));
        unsigned Words = (Draw.Ib[97] >> 18) - 5, Masks = 0;
        CHECK(Words < 320 && Draw.Pixel[Words - 1] == 0xe0000001);
        CHECK(!Draw.Image[0] && !Draw.Sampler[0]);
        for (unsigned j = 0; j < Words; ++j)
        {
            CHECK(Draw.Pixel[j] != 0xf4800f00 && Draw.Pixel[j] != 0xc9080603);
            Masks += Draw.Pixel[j] == 0xa6007efe;
        }
        CHECK(Masks == 1);
        if (!i)
            R.Style.Inner[2] = R.Style.Inner[3] = 0;
        else if (i == 1)
            R.Coverage[6] = R.Coverage[7] = 0;
        else
            memset(R.Style.Inner, 0, sizeof(R.Style.Inner));
    }
    R.Style.Inner[1] = Bits(2);
    CHECK(!Lg110CheckTextureRect(Storage, Target, Empty, &R));
    R.Style.Inner[0] = Bits(38);
    CHECK(!Lg110CheckTextureRect(Storage, Target, Empty, &R));
    R.Style.Inner[0] = Bits(4);
    R.Style.Inner[2] = Bits(5);
    CHECK(!Lg110CheckTextureRect(Storage, Target, Empty, &R));
    R.Style.Inner[2] = 0;
    R.SourceWidth = 1;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Empty, &R));
    return 0;
}

static int CheckProgressive(void)
{
    static uint32_t Packed[LG110_DRAW_STORAGE / 4];
    const float Crop[] = {0.5f, 0.75f, 0.125f, 0.0625f, 0.1875f, 0.125f, 0.5625f, 0.625f};
    LG110_TEXTURE_DRAW Draw;
    LG110_TEXTURE_RECT R = Full;
    LG110_PROGRESSIVE *P = &R.Style.Progressive;
    memcpy(R.Crop, Crop, sizeof(Crop));
    R.AlphaSource = LG110_ALPHA_WINDOW;
    R.Filter = LG110_TEXTURE_LINEAR;
    R.Style.Mode = LG110_WINDOW_PROGRESSIVE;
    R.NormalizedSource = 1;
    R.Source = (LG110_TEX_BOX){0, Bits(0.25f), Bits(1), Bits(0.75f)};
    *P = (LG110_PROGRESSIVE){Bits(-483), Bits(2048), Bits(12), Bits(2160), 0, 0};
    for (unsigned i = 0; i < 10; ++i)
    {
        P->Layer = i % 5;
        P->Bottom = i / 5;
        CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
        CHECK(Lg110PackTextureRect(Packed, sizeof(Packed), Storage, Target, Source, &R));
        CHECK(!memcmp(Packed + LG110_WINDOW_DATA_OFFSET / 4, &R.Style, sizeof(R.Style)));
        CHECK(!memcmp(Packed + 2 * LG110_CODE_PAGE / 4, Draw.Pixel, sizeof(Draw.Pixel)));
        unsigned Words = (Draw.Ib[97] >> 18) - 5;
        CHECK(Words < 160 && Draw.Pixel[Words - 1] == 0xe0000001 && !Draw.Pixel[Words]);
        CHECK(Draw.Pixel[11] == 0xd9010310 && Draw.Pixel[Words - 2] == 0x03020100);
    }
    ++P->Layer;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    P->Layer = 0;
    P->Bottom = 2;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    P->Bottom = 0;
    P->Height = 0;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    P->Height = Bits(100);
    P->Span = 0x7fc00000;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    P->Span = Bits(100);
    R.Style.Keyed = 1;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    R.Style.Keyed = 0;
    R.Filter = LG110_TEXTURE_POINT;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    R.Filter = LG110_TEXTURE_LINEAR;
    R.Style.Mode = LG110_WINDOW_PREMULTIPLIED;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    return 0;
}

static int CheckShadow(void)
{
    static uint32_t Packed[LG110_DRAW_STORAGE / 4];
    const LG110_GPU_SPAN Table = {Source.GpuVa, 2 * 2056};
    LG110_TEXTURE_DRAW Draw;
    LG110_TEXTURE_RECT R = {0};
    LG110_SHADOW *S = &R.Style.Shadow;
    R.Target = Full.Target;
    R.Destination = (LG110_TEX_BOX){3, 5, 245, 180};
    R.NormalizedSource = 1;
    R.Source = (LG110_TEX_BOX){Bits(3), Bits(5), Bits(245), Bits(180)};
    R.SourceWidth = 256;
    R.SourceHeight = 2;
    R.SourcePitchBytes = 2056;
    R.AlphaSource = LG110_ALPHA_WINDOW;
    R.Blend = LG110_TEXTURE_ALPHA;
    R.Style.Mode = LG110_WINDOW_SHADOW;
    S->Client[0] = Bits(-7);
    S->Client[1] = Bits(2);
    for (unsigned i = 0; i < 2; ++i)
    {
        unsigned Samples = 0, Masks = 0;
        CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Table, &R));
        CHECK(Lg110PackTextureRect(Packed, sizeof(Packed), Storage, Target, Table, &R));
        CHECK(!memcmp(Packed + LG110_WINDOW_DATA_OFFSET / 4, &R.Style, sizeof(R.Style)));
        CHECK(!memcmp(Packed + 2 * LG110_CODE_PAGE / 4, Draw.Pixel, sizeof(Draw.Pixel)));
        CHECK(Draw.Image[0] == (uint32_t)Table.GpuVa && Draw.Image[1] == 0x1cb00003);
        CHECK(Draw.Image[2] == 0x40008100 && Draw.Image[3] == 0x9000022c && Draw.Image[4] == 0x202001);
        CHECK(Draw.Sampler[2] == 0x20000000);
        unsigned Words = (Draw.Ib[97] >> 18) - 5;
        CHECK(Words < 256 && Draw.Pixel[Words - 1] == 0xe0000001 && !Draw.Pixel[Words]);
        for (unsigned j = 0; j < Words; ++j)
        {
            Samples += Draw.Pixel[j] == 0xf4800f00;
            Masks += Draw.Pixel[j] == 0xa6007efe;
        }
        CHECK(Samples == 8 && Masks == i);
        S->Capture[0] = Bits(17);
        S->Capture[1] = Bits(23);
        S->Half[0] = Bits(101);
        S->Half[1] = Bits(68);
        S->Radius = Bits(9);
    }
    CHECK(!Lg110CheckTextureRect(Storage, Target, (LG110_GPU_SPAN){Table.GpuVa, Table.SizeBytes - 1}, &R));
    R.SourcePitchBytes = 2040;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Table, &R));
    R.SourcePitchBytes = 2056;
    S->Capture[1] = 0x7fc00000;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Table, &R));
    S->Capture[1] = 0;
    S->Radius = 0;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Table, &R));
    S->Radius = Bits(4);
    R.Filter = LG110_TEXTURE_LINEAR;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Table, &R));
    R.Filter = LG110_TEXTURE_POINT;
    R.SourceHeight = 1;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Table, &R));
    return 0;
}

static int CheckKawase(void)
{
    static uint32_t Packed[LG110_DRAW_STORAGE / 4];
    const float Crop[] = {0.5f, 0.75f, 0.125f, 0.0625f, 0.1875f, 0.125f, 0.5625f, 0.625f};
    LG110_TEXTURE_DRAW Draw;
    LG110_TEXTURE_RECT R = Full;
    LG110_KAWASE *K = &R.Style.Kawase;
    R.Style.Mode = LG110_WINDOW_KAWASE;
    R.AlphaSource = LG110_ALPHA_WINDOW;
    R.Filter = LG110_TEXTURE_LINEAR;
    R.NormalizedSource = 1;
    R.Source = (LG110_TEX_BOX){0, 0, Bits(1), Bits(1)};
    memcpy(R.Crop, Crop, sizeof(Crop));
    for (unsigned Pass = 0; Pass < 2; ++Pass)
    {
        memset(&R.Kernel, 0, sizeof(R.Kernel));
        for (unsigned Count = 0; Count <= LG110_FILTER_TAPS; ++Count)
        {
            R.Kernel.Count = Count;
            if (Count)
            {
                R.Kernel.Pairs[Count - 1].Step[0] = Bits(((int)Count - 16) / 256.f);
                R.Kernel.Pairs[Count - 1].Step[1] = Bits((Count & 1) ? 0.125f : -0.125f);
                R.Kernel.Pairs[Count - 1].Weight = Bits(1.f / 33);
            }
            CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
            CHECK(Lg110PackTextureRect(Packed, sizeof(Packed), Storage, Target, Source, &R));
            CHECK(!memcmp(Packed + LG110_KAWASE_DATA_OFFSET / 4, &R.Kernel, sizeof(R.Kernel)));
            CHECK(!memcmp(Packed + 2 * LG110_CODE_PAGE / 4, Draw.Pixel, sizeof(Draw.Pixel)));
            unsigned Samples = 0, Words = (Draw.Ib[97] >> 18) - 5;
            CHECK(Words < 1800 && Draw.Pixel[Words - 1] == 0xe0000001 && !Draw.Pixel[Words]);
            for (unsigned j = 0; j < Words; ++j)
                Samples += Draw.Pixel[j] == 0xf4800f00;
            CHECK(Samples == Count * 4);
        }
        *K = (LG110_KAWASE){{Bits(100), Bits(20)}, {Bits(1920), Bits(1080)}, Bits(2), Bits(1.5f), 5};
    }
    ++R.Kernel.Count;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    R.Kernel.Count -= 2;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    ++R.Kernel.Count;
    K->Noise = 0;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    K->Noise = 5;
    K->Scale = 0;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    K->Scale = Bits(1.5f);
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    K->Scale = Bits(1);
    K->Origin[1] = Bits(0.5f);
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    K->Origin[1] = 0;
    R.Kernel.Pairs[32].Step[1] = 0x7fc00000;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    return 0;
}

static int CheckMaterial(void)
{
    static uint32_t Packed[LG110_DRAW_STORAGE / 4];
    const float Client[] = {925, 520, 897, 486}, Brush[] = {0.25f, 0.125f, 0.75f, 0.5f};
    LG110_TEXTURE_DRAW Draw;
    LG110_TEXTURE_RECT R = Full;
    LG110_BACKDROP *K = &R.Style.Backdrop;
    R.Style.Mode = LG110_WINDOW_BACKDROP;
    R.AlphaSource = LG110_ALPHA_WINDOW;
    R.AlphaBits = Bits(0.75f);
    R.Filter = LG110_TEXTURE_LINEAR;
    R.Blend = LG110_TEXTURE_PREMULTIPLIED;
    R.NormalizedSource = 1;
    R.Source = (LG110_TEX_BOX){Bits(-30), Bits(0), Bits(1854), Bits(1024)};
    memcpy(R.Style.Client, Client, sizeof(Client));
    memcpy(R.Style.Brush, Brush, sizeof(Brush));
    K->Radius = Bits(8);
    K->Extra[1] = Bits(1.5f);
    K->Extra[3] = Bits(1);
    for (unsigned Pass = 0; Pass < 4; ++Pass)
    {
        CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
        CHECK(Lg110PackTextureRect(Packed, sizeof(Packed), Storage, Target, Source, &R));
        LG110_WINDOW_DATA Data;
        memcpy(&Data, Packed + LG110_WINDOW_DATA_OFFSET / 4, sizeof(Data));
        CHECK(!memcmp(&Data.Style, &R.Style, sizeof(R.Style)));
        CHECK(!memcmp(Data.Capture, R.Capture, sizeof(Data.Capture)));
        CHECK(!memcmp(Data.Extent, R.Extent, sizeof(Data.Extent)));
        unsigned Words = (Draw.Ib[97] >> 18) - 5;
        CHECK(Words < 640 && Draw.Pixel[Words - 1] == 0xe0000001 && !Draw.Pixel[Words]);
        CHECK(Draw.Pixel[11] == 0xd9010210 && Draw.Pixel[12] == 0xd9010311);
        R.Capture[0] = Bits(-30);
        R.Capture[2] = Bits(1.f / 1920);
        R.Capture[3] = Bits(1.f / 1080);
        for (unsigned j = 0; j < 4; ++j)
            R.Extent[j] = Bits(0.875f);
        K->Glass = Pass == 1;
        K->Extra[0] = Pass == 2 ? Bits(1) : 0;
    }
    K->Glass = 2;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    K->Glass = 0;
    R.Style.Brush[2] = 0x7fc00000;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    R.Style.Brush[2] = 0;
    R.Style.Client[2] = Bits(-1);
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    R.Style.Client[2] = 0;
    R.Capture[3] = 0x7f800000;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    return 0;
}

static int CheckVisual(void)
{
    static uint32_t Packed[LG110_DRAW_STORAGE / 4];
    LG110_TEXTURE_DRAW Draw;
    LG110_TEXTURE_RECT R = Full;
    LG110_VISUAL *V = &R.Style.Visual;
    R.Style.Mode = LG110_WINDOW_VISUAL;
    R.AlphaSource = LG110_ALPHA_WINDOW;
    R.AlphaBits = Bits(0.75f);
    R.Filter = LG110_TEXTURE_LINEAR;
    R.Blend = LG110_TEXTURE_PREMULTIPLIED;
    R.NormalizedSource = 1;
    R.Source = (LG110_TEX_BOX){0, 0, Bits(1), Bits(1)};
    V->Span[0] = Bits(1884);
    V->Span[1] = Bits(1024);
    V->Radius = Bits(10);
    V->Host[0] = V->Host[1] = Bits(64);
    V->Host[2] = V->Host[3] = Bits(54);
    for (unsigned Planes = 0; Planes <= 2; ++Planes)
    {
        if (Planes)
        {
            LG110_CLIP_PLANE *C = &V->Clip[Planes - 1];
            C->Matrix[0][0] = C->Matrix[1][1] = C->Matrix[2][2] = Bits(1);
            C->Half[0] = C->Half[1] = C->Center[0] = C->Center[1] = Bits(64);
            C->Radii[0][1] = C->Radii[1][1] = Bits(5);
            C->Radii[0][2] = Bits(7);
            C->Radii[1][2] = Bits(8);
        }
        V->Count = Planes;
        for (unsigned Mode = 1; Mode <= LG110_VISUAL_BLUR; ++Mode)
        {
            V->Mode = Mode;
            R.Style.Srgb = Mode == LG110_WINDOW_STRAIGHT;
            if (Mode >= LG110_VISUAL_BRUSH)
                R.Style.Brush[0] = R.Style.Brush[3] = Bits(0.5f);
            if (Mode == LG110_VISUAL_BLUR)
            {
                V->Saturation = Bits(1.5f);
                R.Style.Client[2] = R.Style.Client[3] = Bits(1.f / 128);
                for (unsigned i = 0; i < 4; ++i)
                    R.Extent[i] = Bits(1);
            }
            CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
            CHECK(Lg110PackTextureRect(Packed, sizeof(Packed), Storage, Target, Source, &R));
            CHECK(!memcmp(Packed + LG110_WINDOW_DATA_OFFSET / 4, &R.Style, sizeof(R.Style)));
            unsigned Words = (Draw.Ib[97] >> 18) - 5, Masks = 0;
            CHECK(Words < 1024 && Draw.Pixel[Words - 1] == 0xe0000001 && !Draw.Pixel[Words]);
            for (unsigned j = 0; j < Words; ++j)
                Masks += Draw.Pixel[j] == 0xa6007efe;
            CHECK(Masks == 1);
        }
        memset(R.Style.Brush, 0, sizeof(R.Style.Brush));
        memset(R.Style.Client, 0, sizeof(R.Style.Client));
        memset(R.Extent, 0, sizeof(R.Extent));
        V->Saturation = 0;
    }
    V->Mode = LG110_WINDOW_OPAQUE;
    V->Count = 3;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    V->Count = 1;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    V->Count = 2;
    V->Clip[0].Matrix[1][0] = 0x7fc00000;
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    V->Clip[0].Matrix[1][0] = 0;
    V->Clip[1].Radii[0][3] = Bits(65);
    CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
    return 0;
}

static int CheckFilter(void)
{
    static uint32_t Packed[LG110_DRAW_STORAGE / 4];
    LG110_TEXTURE_DRAW Draw;
    LG110_TEXTURE_RECT R = Full;
    const float Crop[] = {0.5f, 0.75f, 0.125f, 0.0625f, 0.1875f, 0.125f, 0.5625f, 0.625f};
    memcpy(R.Crop, Crop, sizeof(Crop));
    R.Filter = LG110_TEXTURE_LINEAR;
    R.Kernel.Center = Bits(0.375f);
    for (unsigned Count = 1; Count <= 33; ++Count)
    {
        R.Kernel.Count = Count;
        if (Count > 1)
        {
            R.Kernel.Pairs[Count - 2].Step[Count & 1] = Bits((Count - 1) / 1920.f);
            R.Kernel.Pairs[Count - 2].Weight = Bits(0.3125f / (Count - 1));
        }
        unsigned Words = 74 + 82 * (Count - 1);
        CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
        CHECK(Draw.Ib[97] >> 16 == Words * 4 + 20);
        CHECK(Draw.Pixel[61] == R.Kernel.Center && Draw.Pixel[Words - 1] == 0xe0000001);
        CHECK(Lg110PackTextureRect(Packed, sizeof(Packed), Storage, Target, Source, &R));
        CHECK(!memcmp(Packed + 8192, Draw.Pixel, sizeof(Draw.Pixel)));
        for (unsigned i = Words; i < 4096; ++i)
            CHECK(!Packed[8192 + i]);
    }
#ifdef LG110_MESA_DIFF
    for (unsigned i = 0; i < 32; ++i)
        R.Kernel.Pairs[i].Step[1 - (i & 1)] = Bits(0.125f);
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    CHECK(!MesaFilter(&Draw, &R.Kernel, Crop));
#endif
    for (unsigned Axis = 0; Axis < 2; ++Axis)
    {
        R.Kernel.Mirror = LG110_MIRROR_X + Axis;
        for (unsigned i = 0; i < 32; ++i)
        {
            R.Kernel.Pairs[i].Step[Axis] = Bits((i + 1) * 0.125f);
            R.Kernel.Pairs[i].Step[1 - Axis] = 0;
        }
        for (unsigned Count = 1; Count <= 33; ++Count)
        {
            unsigned Words = 98 + 114 * (Count - 1);
            R.Kernel.Count = Count;
            CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
            CHECK(Draw.Ib[97] >> 16 == Words * 4 + 20);
            CHECK(Draw.Pixel[85] == R.Kernel.Center && Draw.Pixel[Words - 1] == 0xe0000001);
            CHECK(Lg110PackTextureRect(Packed, sizeof(Packed), Storage, Target, Source, &R));
            CHECK(!memcmp(Packed + 8192, Draw.Pixel, sizeof(Draw.Pixel)));
            for (unsigned i = Words; i < 4096; ++i)
                CHECK(!Packed[8192 + i]);
        }
#ifdef LG110_MESA_DIFF
        CHECK(!MesaFilter(&Draw, &R.Kernel, Crop));
#endif
        R.Kernel.Pairs[31].Step[Axis] = Bits(-64.f * Crop[Axis]);
        CHECK(Lg110CheckTextureRect(Storage, Target, Source, &R));
        ++R.Kernel.Pairs[31].Step[Axis];
        CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
        R.Kernel.Pairs[31].Step[Axis] = Bits(32768.f);
        CHECK(!Lg110CheckTextureRect(Storage, Target, Source, &R));
        R.Kernel.Pairs[31].Step[Axis] = Bits(4);
        R.Kernel.Pairs[31].Step[1 - Axis] = Bits(0.125f);
        CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    }
    R.Kernel.Mirror = 3;
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    R.Kernel.Mirror = 0;
    R.Kernel.Count = 34;
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    R.Kernel.Count = 33;
    R.Kernel.Pairs[31].Weight = 0x7fc00000;
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    R.Kernel.Pairs[31].Weight = Bits(0.25f);
    R.Kernel.Pairs[31].Step[0] = 0x7f800000;
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    R.Kernel.Count = 1;
    R.AlphaSource = LG110_ALPHA_ONE;
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    return 0;
}

static int CheckCrop(void)
{
    const float Crop[] = {0.625f, 0.75f, 0.125f, 0.0625f, 0.1875f, 0.09375f, 0.6875f, 0.78125f};
    LG110_TEXTURE_RECT R = Full;
    LG110_TEXTURE_DRAW Draw;
    memcpy(R.Crop, Crop, sizeof(Crop));
    R.AlphaSource = LG110_ALPHA_LITERAL;
    R.AlphaBits = Bits(0.375f);
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    CHECK(Draw.Pixel[61] == 0xd801ff03 && Draw.Pixel[65] == 0xe0000001);
    R.AlphaSource = LG110_ALPHA_SRGB;
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    CHECK(Draw.Ib[97] == 0x02580202 && Draw.Pixel[140] == 0xd801ff03 && Draw.Pixel[141] == R.AlphaBits);
    CHECK(Draw.Pixel[142] == 0xf000180f && Draw.Pixel[144] == 0xe0000001);
#ifdef LG110_MESA_DIFF
    uint32_t Words[107], *p = Words;
    const char *Channels[] = {"v0", "v1", "v2", "v3"};
    for (unsigned Phase = 0; Phase < 2; ++Phase)
    {
        MOV(lg1xx_fimm(Crop[2 * Phase]), "v0");
        MOV(lg1xx_fimm(Crop[2 * Phase + 1]), "v1");
        for (unsigned i = 0; i < 2; ++i)
            EMIT(lg1xx_enc_vop3(p, Phase ? LG1XX_VOP3_ADD_F32 : LG1XX_VOP3_MUL_F32, lg1xx_reg(Channels[2 + i]),
                                 lg1xx_reg(Channels[i]), lg1xx_none(), Channels[2 + i]));
    }
    MOV(lg1xx_fimm(Crop[4]), "v0");
    MOV(lg1xx_fimm(Crop[5]), "v1");
    MOV(lg1xx_fimm(Crop[6]), "v4");
    MOV(lg1xx_fimm(Crop[7]), "v5");
    for (unsigned i = 0; i < 2; ++i)
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MED3_F32, lg1xx_reg(Channels[2 + i]), lg1xx_reg(Channels[i]),
                             lg1xx_reg(i ? "v5" : "v4"), Channels[2 + i]));
    CHECK(p == Words + 28 && !memcmp(Words, Draw.Pixel + 11, 28 * sizeof(*p)));
    MOV(lg1xx_fimm(1.f / 2.4f), "v4");
    MOV(lg1xx_fimm(1.055f), "v5");
    MOV(lg1xx_fimm(0.055f), "v6");
    MOV(lg1xx_fimm(12.92f), "v7");
    MOV(lg1xx_fimm(0.0031308f), "v8");
    MOV(lg1xx_imm(0), "v11");
    MOV(lg1xx_imm(0x00800000), "v12");
    for (unsigned i = 0; i < 3; ++i)
    {
        lg1xx_operand C = lg1xx_reg(Channels[i]), T = lg1xx_reg("v9"), None = lg1xx_none();
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MAX_F32, C, lg1xx_reg("v12"), lg1xx_reg("v12"), "v9"));
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_LOG_F32, T, None, None, "v9"));
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MUL_F32, T, lg1xx_reg("v4"), None, "v9"));
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_EXP_F32, T, None, None, "v9"));
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MUL_F32, T, lg1xx_reg("v5"), None, "v9"));
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_SUB_F32, T, lg1xx_reg("v6"), None, "v9"));
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MUL_F32, C, lg1xx_reg("v7"), None, "v10"));
        EMIT(lg1xx_enc_vopc(p, LG1XX_VOPC_DOMAIN_F32, LG1XX_VOPC_LE, 0, C, lg1xx_reg("v8"), "s0"));
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_SUB_F32, lg1xx_reg("v10"), T, None, "v10"));
        SELECT("v10", "v11", "v10");
        EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_ADD_F32, T, lg1xx_reg("v10"), None, Channels[i]));
    }
    CHECK(p == Words + 107 && !memcmp(Words + 28, Draw.Pixel + 61, 79 * sizeof(*p)));
    puts("Mesa CopyPS diff: 28/28 crop and 79/79 sRGB DWORDs match");
#endif
    R.Crop[6] = Bits(0.125f);
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    R.Crop[6] = Bits(Crop[6]);
    R.Crop[5] = 0x7f800000;
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    R.Crop[0] = 0;
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    memset(R.Crop, 0, sizeof(R.Crop));
    R.AlphaBits = 0;
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    CHECK(Draw.Pixel[112] == 0xd801ff03 && !Draw.Pixel[113] && Draw.Pixel[116] == 0xe0000001);
    return 0;
}

static int CheckStorage(const LG110_TEXTURE_DRAW *Draw)
{
    static uint32_t Expected[LG110_DRAW_STORAGE / 4], Packed[LG110_DRAW_STORAGE / 4 + 1];
    LG110_GPU_SPAN Private = {0x4ffff0000ULL, LG110_DRAW_STORAGE};
    LG110_TEXTURE_DRAW Relocated;
    memset(Packed, 0xa5, sizeof(Packed));
    CHECK(!Lg110PackTextureRect(Packed, LG110_DRAW_STORAGE - 1, Storage, Target, Source, &Full));
    CHECK(!Lg110PackTextureRect(Packed, sizeof(Packed), Storage, Target, Target, &Full));
    for (unsigned i = 0; i < sizeof(Packed) / 4; ++i)
        CHECK(Packed[i] == 0xa5a5a5a5);
    memcpy(Expected, Draw->Ib, sizeof(Draw->Ib));
    memcpy(Expected + 0x1000, Draw->Vertex, sizeof(Draw->Vertex));
    memcpy(Expected + 0x2000, Draw->Pixel, sizeof(Draw->Pixel));
    memcpy(Expected + 0x4d00, Draw->Image, sizeof(Draw->Image));
    memcpy(Expected + 0x4d0c, Draw->Sampler, sizeof(Draw->Sampler));
    CHECK(Lg110PackTextureRect(Packed, sizeof(Packed), Storage, Target, Source, &Full));
    CHECK(!memcmp(Expected, Packed, sizeof(Expected)) && Packed[LG110_DRAW_STORAGE / 4] == 0xa5a5a5a5);
    CHECK(Lg110BuildTextureRect(&Relocated, Private, Target, Source, &Full));
    CHECK(Lg110PackTextureRect(Packed, sizeof(Packed), Private, Target, Source, &Full));
    CHECK(Packed[74] == 0xffff4000 && Packed[75] == 4 && Packed[98] == 0xffff8000 && Packed[99] == 4);
    CHECK(Packed[80] == 0 && Packed[81] == 5 && Packed[104] == 128 && Packed[105] == 5);
    CHECK(Packed[110] == 0x3400 && Packed[111] == 5 && !memcmp(Packed, Relocated.Ib, sizeof(Relocated.Ib)));
    CHECK(!memcmp(Expected + LG110_DRAW_WORDS, Packed + LG110_DRAW_WORDS, sizeof(Expected) - sizeof(Draw->Ib)));
    return 0;
}

static int CheckRejected(void)
{
    LG110_TEXTURE_DRAW Draw, Saved;
    memset(&Saved, 0x5a, sizeof(Saved));
    Draw = Saved;
    for (unsigned i = 0; i < 20; ++i)
    {
        LG110_GPU_SPAN S = Source, T = Target, I = Storage;
        LG110_TEXTURE_RECT R = Full;
        switch (i)
        {
            case 0: --S.SizeBytes; break;
            case 1: S.GpuVa = 0; break;
            case 2: ++S.GpuVa; break;
            case 3: S.GpuVa = UINT64_MAX - 0x3fff; break;
            case 4: S.GpuVa = T.GpuVa + LG110_CODE_PAGE; break;
            case 5: S.GpuVa = I.GpuVa - LG110_CODE_PAGE; break;
            case 6: --I.SizeBytes; break;
            case 7: --T.SizeBytes; break;
            case 8: R.SourceWidth = 0; break;
            case 9: R.SourceHeight = UINT32_MAX; break;
            case 10: R.SourcePitchBytes -= 8; break;
            case 11: R.SourcePitchBytes += 4; break;
            case 12: R.SourcePitchBytes = 65536; break;
            case 13: R.Source.Top = R.Source.Bottom; break;
            case 14: R.Source.Right = 1921; break;
            case 15: R.Destination.Left = R.Destination.Right; break;
            case 16: R.Target.PitchBytes = 0; break;
            case 17: R.Filter = 2; break;
            case 18: R.Blend = LG110_TEXTURE_INVERT + 1; break;
            default: T.GpuVa = I.GpuVa; break;
        }
        CHECK(!Lg110BuildTextureRect(&Draw, I, T, S, &R));
        CHECK(!memcmp(&Saved, &Draw, sizeof(Saved)));
    }
    CHECK(!Lg110BuildTextureRect(NULL, Storage, Target, Source, &Full));
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, NULL));
    return 0;
}

int main(void)
{
    LG110_TEXTURE_DRAW Draw;
    LG110_DRAW Base;
    LG110_TEXTURE_RECT Rect = Full;
    const uint32_t *State = Draw.Ib + 4;
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect));
    CHECK(Lg110BuildTiledRect(&Base, Storage, Target, Rect.Target, 17, 29, 1901, 1053, 0));
    CHECK(!memcmp(Draw.Vertex, Base.Vertex, 23 * 4));
    CHECK(Draw.Ib[0] == 0x10088 && Draw.Ib[2] == 0x810089 && Draw.Ib[132] == 0x10088);
    for (unsigned i = 134; i < LG110_DRAW_WORDS; ++i)
        CHECK(Draw.Ib[i] == 0x80);
    CHECK(State[38] == 0x08000000 && State[40] == 0x78000000 && State[49] == 0x04380780);
    CHECK(State[69] == 0x00b40401 && State[92] == 0x1820 && State[93] == 0x00a40202 && State[96] == 0x20002);
    CHECK(State[106] == 0x113400 && State[107] == 1);
    CHECK(Draw.Image[0] == 0x300000 && Draw.Image[1] == 0x00a00003 && Draw.Image[2] == 0x410e0780);
    CHECK(Draw.Image[3] == 0x90000f2e && Draw.Image[4] == 0xf00001 && !Draw.Image[5] && !Draw.Image[6] && !Draw.Image[7]);
    CHECK(Draw.Sampler[0] == 0x92 && Draw.Sampler[1] == 0xf00000 && Draw.Sampler[2] == 0x20000000 && !Draw.Sampler[3]);
    CHECK(!CheckCoordinates(&Draw, &Rect) && !CheckPixel(Draw.Pixel));
    CHECK(!CheckStorage(&Draw) && !CheckRejected());
#ifdef LG110_MESA_DIFF
    CHECK(!MesaDiff(&Draw));
#endif
    {
        LG110_TEXTURE_DRAW Invert;
        CHECK(LG110_TEXTURE_INVERT == 3u);
        Rect.Blend = LG110_TEXTURE_INVERT;
        CHECK(Lg110BuildTextureRect(&Invert, Storage, Target, Source, &Rect));
        CHECK(Invert.Ib[44] == 0x78622551u);
        Invert.Ib[44] = Draw.Ib[44];
        CHECK(!memcmp(&Invert, &Draw, sizeof(Draw)));
        Rect.Blend = LG110_TEXTURE_OPAQUE;
    }
    Rect.AlphaSource = LG110_ALPHA_ZERO;
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect) && Draw.Image[3] == 0x9000012e);
    Rect.AlphaSource = LG110_ALPHA_ONE;
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect) && Draw.Image[3] == 0x9000032e);
    Rect.AlphaSource = LG110_ALPHA_LITERAL;
    Rect.AlphaBits = 0x3ec00000;
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect));
    CHECK(State[93] == 0x00ac0202 && Draw.Pixel[33] == 0xd801ff03 && Draw.Pixel[34] == Rect.AlphaBits);
    CHECK(Draw.Pixel[35] == 0xf000180f && Draw.Pixel[36] == 0x03020100 && Draw.Pixel[37] == 0xe0000001);
#ifdef LG110_MESA_DIFF
    {
        uint32_t Op[2];
        CHECK(lg1xx_enc_vop1(Op, LG1XX_VOP1_MOV_B32, lg1xx_fimm(0.375f), "v3") == 2);
        CHECK(!memcmp(Op, Draw.Pixel + 33, sizeof(Op)));
    }
#endif
    Rect.Extent[0] = Bits(0.375f);
    Rect.Extent[1] = Bits(0.625f);
    Rect.Extent[2] = Bits(0.3125f);
    Rect.Extent[3] = Bits(0.5625f);
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect));
    CHECK(State[93] == 0x00f00202 && Draw.Pixel[50] == 0xd801ff03 && Draw.Pixel[51] == Rect.AlphaBits);
    CHECK(Draw.Pixel[52] == 0xf000180f && Draw.Pixel[54] == 0xe0000001);
#ifdef LG110_MESA_DIFF
    {
        uint32_t Words[17], *p = Words;
        for (unsigned Phase = 0; Phase < 2; ++Phase)
        {
            float Param[2];
            memcpy(Param, Rect.Extent + Phase * 2, sizeof(Param));
            MOV(lg1xx_fimm(Param[0]), "v0");
            MOV(lg1xx_fimm(Param[1]), "v1");
            if (Phase)
                MOV(lg1xx_imm(0), "v4");
            for (unsigned i = 0; i < 2; ++i)
            {
                const char *Uv = i ? "v3" : "v2";
                EMIT(lg1xx_enc_vop3(p, Phase ? LG1XX_VOP3_MED3_F32 : LG1XX_VOP3_MUL_F32,
                                     lg1xx_reg(Uv), lg1xx_reg(i ? "v1" : "v0"), Phase ? lg1xx_reg("v4") : lg1xx_none(), Uv));
            }
        }
        CHECK(p == Words + 17 && !memcmp(Words, Draw.Pixel + LG110_EXTENT_WORD, sizeof(Words)));
        puts("Mesa BlurCopyPS diff: 17/17 UV transform DWORDs match");
    }
#endif
    Rect.Extent[3] = 0x7fc00000;
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect));
    memset(Rect.Extent, 0, sizeof(Rect.Extent));
    Rect.AlphaBits = 0x7fc00000;
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect));
    Rect.AlphaBits = 0;
    Rect.AlphaSource = LG110_ALPHA_MODULATE;
    Rect.AlphaBits = Bits(0.375f);
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect));
    CHECK(State[93] == 0x00cc0202 && Draw.Pixel[33] == 0xd801ff04 && Draw.Pixel[34] == Rect.AlphaBits);
    CHECK(Draw.Pixel[43] == 0xf000180f && Draw.Pixel[45] == 0xe0000001);
    {
        const float Window[] = {35, 9, 7, 3, 1.f / 70, 1.f / 9};
        memcpy(Rect.Window, Window, sizeof(Window));
        CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect));
        CHECK(State[93] == 0x012c0202 && Draw.Pixel[57] == 0xd801ff04 && Draw.Pixel[69] == 0xe0000001);
#ifdef LG110_MESA_DIFF
        uint32_t Words[34], *p = Words;
        const char *Channels[] = {"v0", "v1", "v2", "v3"};
        for (unsigned Phase = 0; Phase < 3; ++Phase)
        {
            MOV(lg1xx_fimm(Window[2 * Phase]), "v0");
            MOV(lg1xx_fimm(Window[2 * Phase + 1]), "v1");
            for (unsigned i = 0; i < 2; ++i)
                EMIT(lg1xx_enc_vop3(p, Phase == 1 ? LG1XX_VOP3_ADD_F32 : LG1XX_VOP3_MUL_F32,
                                     lg1xx_reg(Channels[2 + i]), lg1xx_reg(Channels[i]), lg1xx_none(), Channels[2 + i]));
        }
        CHECK(p == Words + 24 && !memcmp(Words, Draw.Pixel + 11, 24 * sizeof(*p)));
        MOV(lg1xx_fimm(0.375f), "v4");
        for (unsigned i = 0; i < 4; ++i)
            EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MUL_F32, lg1xx_reg(Channels[i]), lg1xx_reg("v4"), lg1xx_none(), Channels[i]));
        CHECK(p == Words + 34 && !memcmp(Words + 24, Draw.Pixel + 57, 10 * sizeof(*p)));
        puts("Mesa PictureLayerPS diff: 24/24 UV and 10/10 RGBA modulation DWORDs match");
#endif
        Rect.Window[5] = 0;
        CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect));
        memset(Rect.Window, 0, sizeof(Rect.Window));
    }
    {
        LG110_TEXTURE_RECT R = Rect;
        const float Screen[] = {-40, -60, 1920, 1080};
        const float Capture[] = {-33, 75, 1.f / 1920, 1.f / 1080};
        const float Extent[] = {0.75f, 0.625f, 0.6875f, 0.5625f};
        R.AlphaSource = LG110_ALPHA_BACKDROP;
        R.NormalizedSource = 1;
        memcpy(&R.Source, Screen, sizeof(Screen));
        memcpy(R.Capture, Capture, sizeof(Capture));
        memcpy(R.Extent, Extent, sizeof(Extent));
        CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
        CHECK(!memcmp(State + 83, Screen, sizeof(Screen)) && State[93] == 0x01580202);
        CHECK(Draw.Pixel[70] == 0xd801ff03 && Draw.Pixel[71] == R.AlphaBits && Draw.Pixel[80] == 0xe0000001);
#ifdef LG110_MESA_DIFF
        uint32_t Words[45], *p = Words;
        const char *Channels[] = {"v0", "v1", "v2", "v3"};
        for (unsigned Phase = 0; Phase < 4; ++Phase)
        {
            const float *Pair = Phase < 2 ? Capture + 2 * Phase : Extent + 2 * (Phase - 2);
            MOV(lg1xx_fimm(Pair[0]), "v0");
            MOV(lg1xx_fimm(Pair[1]), "v1");
            if (Phase == 3)
                MOV(lg1xx_imm(0), "v4");
            for (unsigned i = 0; i < 2; ++i)
                EMIT(lg1xx_enc_vop3(p, !Phase ? LG1XX_VOP3_SUB_F32 : Phase == 3 ? LG1XX_VOP3_MED3_F32 : LG1XX_VOP3_MUL_F32,
                                     lg1xx_reg(Channels[2 + i]), lg1xx_reg(Channels[i]), Phase == 3 ? lg1xx_reg("v4") : lg1xx_none(), Channels[2 + i]));
            if (Phase == 1)
                for (unsigned i = 2; i < 4; ++i)
                    EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MAX_F32_CLAMP, lg1xx_reg(Channels[i]), lg1xx_reg(Channels[i]),
                                         lg1xx_reg(Channels[i]), Channels[i]));
        }
        CHECK(p == Words + 37 && !memcmp(Words, Draw.Pixel + 11, 37 * sizeof(*p)));
        MOV(lg1xx_fimm(0.375f), "v3");
        for (unsigned i = 0; i < 3; ++i)
            EMIT(lg1xx_enc_vop3(p, LG1XX_VOP3_MUL_F32, lg1xx_reg(Channels[i]), lg1xx_reg("v3"), lg1xx_none(), Channels[i]));
        CHECK(p == Words + 45 && !memcmp(Words + 37, Draw.Pixel + 70, 8 * sizeof(*p)));
        puts("Mesa BackdropPlainPS diff: 37/37 screen transform and 8/8 RGB/alpha DWORDs match");
#endif
        R.AlphaBits = 0;
        CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R) && !Draw.Pixel[71]);
        R.Capture[2] = 0;
        CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
        R.Capture[2] = Bits(Capture[2]);
        R.Source.Left = Bits(1920.f);
        CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
        R.Source.Left = Bits(-40.f);
        R.Capture[1] = 0x7fc00000;
        CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
        R.Capture[1] = Bits(75.f);
        R.AlphaSource = LG110_ALPHA_TEXTURE;
        CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &R));
    }
    Rect.AlphaBits = 0;
    CHECK(!CheckCrop());
    CHECK(!CheckFilter());
    CHECK(!CheckWindow());
    CHECK(!CheckComposite());
    CHECK(!CheckBorder());
    CHECK(!CheckProgressive());
    CHECK(!CheckShadow());
    CHECK(!CheckKawase());
    CHECK(!CheckMaterial());
    CHECK(!CheckVisual());
#ifdef LG110_MESA_DIFF
    CHECK(!MesaColorKey());
#endif
    Rect.AlphaSource = LG110_ALPHA_WINDOW + 1;
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect));
    Rect.AlphaSource = LG110_ALPHA_TEXTURE;
    Rect.Filter = LG110_TEXTURE_LINEAR;
    Rect.Blend = LG110_TEXTURE_ALPHA;
    Rect.SourceWidth = 5;
    Rect.SourceHeight = 3;
    Rect.SourcePitchBytes = 24;
    Rect.Source = (LG110_TEX_BOX){0, 0, 5, 3};
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect));
    CHECK(!CheckCoordinates(&Draw, &Rect) && Draw.Sampler[2] == 0x20500000 && State[40] == 0x7cc22631);
    CHECK(Draw.Image[2] == 0x4000c005 && Draw.Image[4] == 0xc001);
    Rect.Bgrx8 = 1;
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect) && Draw.Image[3] == 0x9000032e);
    Rect.AlphaSource = LG110_ALPHA_ZERO;
    CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect) && Draw.Image[3] == 0x9000012e);
    Rect.Bgrx8 = 2;
    CHECK(!Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect));
    Rect.Bgrx8 = 0;
    Rect.AlphaSource = LG110_ALPHA_TEXTURE;
    Rect.Blend = LG110_TEXTURE_PREMULTIPLIED;
    Rect.SourceWidth = 4096;
    Rect.SourcePitchBytes = 16384;
    for (unsigned i = 1; i <= 4096; ++i)
    {
        Rect.SourceWidth = i;
        Rect.Source.Left = i / 3;
        Rect.Source.Right = i;
        CHECK(Lg110BuildTextureRect(&Draw, Storage, Target, Source, &Rect));
        CHECK(!CheckCoordinates(&Draw, &Rect) && State[40] == 0x7cc22611);
    }
    puts("LG110 texture: RECTLIST UV, P1/P2, quad MIMG, MRT0, private packing and bounds PASS");
    return 0;
}
