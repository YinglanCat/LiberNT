/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise the Gallium D3D UMD's SHDR to NIR path offline
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "ShaderNIRCore.h"
#include "State.h"
#include "compiler/glsl_types.h"
#include <d3dcommon.h>
#include <d3d10tokenizedprogramformat.hpp>
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>
#define min(a, b) std::min<ULONG>(a, b)
#include "gpud3dshader.h"
#undef min
#include "../../vertex.h"
#include "../quad.h"
#include "../pointer.h"
#ifdef LG110_TEST_ISA
#include "isa.h"
#include "gpud3d_internal.h"
#include "kawase.h"
#endif

extern "C" DWORD WINAPI GetCurrentThreadId(void)
{
    return gettid();
}

extern "C" void DebugPrintf(const char *Format, ...)
{
    va_list Args;
    va_start(Args, Format);
    vfprintf(stderr, Format, Args);
    va_end(Args);
}

struct Bytecode
{
    vkd3d_shader_code Dxbc = {};
    vkd3d_shader_dxbc_desc Container = {};
    std::vector<D3D10DDIARG_SIGNATURE_ENTRY> Inputs, Outputs;
    const UINT *Tokens = nullptr;

    ~Bytecode()
    {
        vkd3d_shader_free_dxbc(&Container);
        vkd3d_shader_free_shader_code(&Dxbc);
    }

    bool Compile(const char *Source, const char *Entry, bool Vertex)
    {
        const vkd3d_shader_compile_option Options[] = {
            {VKD3D_SHADER_COMPILE_OPTION_API_VERSION, VKD3D_SHADER_API_VERSION_2_0},
            {VKD3D_SHADER_COMPILE_OPTION_STRIP_DEBUG, 1},
            {VKD3D_SHADER_COMPILE_OPTION_BACKWARD_COMPATIBILITY, VKD3D_SHADER_COMPILE_OPTION_CONST_GLOBAL_UNIFORMS}
        };
        vkd3d_shader_hlsl_source_info Hlsl = {};
        Hlsl.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;
        Hlsl.entry_point = Entry;
        Hlsl.profile = Vertex ? "vs_4_0" : "ps_4_0";
        vkd3d_shader_compile_info Info = {};
        Info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
        Info.next = &Hlsl;
        Info.source = {Source, strlen(Source)};
        Info.source_name = Entry;
        Info.source_type = VKD3D_SHADER_SOURCE_HLSL;
        Info.target_type = VKD3D_SHADER_TARGET_DXBC_TPF;
        Info.options = Options;
        Info.option_count = ARRAYSIZE(Options);
        Info.log_level = VKD3D_SHADER_LOG_WARNING;
        char *Messages = nullptr;
        int Result = vkd3d_shader_compile(&Info, &Dxbc, &Messages);
        if (Messages)
            fputs(Messages, stderr);
        vkd3d_shader_free_messages(Messages);
        if (Result < 0 || vkd3d_shader_parse_dxbc(&Dxbc, 0, &Container, nullptr) < 0)
            return false;

        bool HasInput = false, HasOutput = false;
        for (size_t i = 0; i < Container.section_count; ++i)
        {
            const auto &Section = Container.sections[i];
            const auto *Words = static_cast<const UINT *>(Section.data.code);
            size_t Size = Section.data.size;
            if (Section.tag == MAKEFOURCC('S','H','D','R'))
            {
                if (Tokens || Size < 8 || Size % 4 || Words[1] != Size / 4 ||
                    DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(Words[0]) != (Vertex ? D3D10_SB_VERTEX_SHADER : D3D10_SB_PIXEL_SHADER) ||
                    DECODE_D3D10_SB_TOKENIZED_PROGRAM_MAJOR_VERSION(Words[0]) != 4 ||
                    DECODE_D3D10_SB_TOKENIZED_PROGRAM_MINOR_VERSION(Words[0]) != 0)
                    return false;
                Tokens = Words;
            }
            bool Input = Section.tag == MAKEFOURCC('I','S','G','N');
            if (!Input && Section.tag != MAKEFOURCC('O','S','G','N'))
                continue;
            bool &Seen = Input ? HasInput : HasOutput;
            if (Seen || Size < 8 || Words[0] > (Size - 8) / 24)
                return false;
            Seen = true;
            for (UINT j = 0; j < Words[0]; ++j)
            {
                const UINT *Item = Words + 2 + 6 * j;
                UINT System = Item[2] < D3D_NAME_TARGET ? Item[2] : D3D10_SB_NAME_UNDEFINED;
                (Input ? Inputs : Outputs).push_back({System, Item[4], BYTE(Item[5] & 15)});
            }
        }
        return Tokens && HasInput && HasOutput;
    }
};

static bool CheckRectangle(const Bytecode &Code, bool Vertex)
{
    std::vector<LG110_PS_SIGNATURE_ENTRY> Inputs, Outputs;
    for (const auto &Item : Code.Inputs)
        Inputs.push_back({Item.SystemValue, Item.Register, Item.Mask, 0, 0, 0});
    for (const auto &Item : Code.Outputs)
        Outputs.push_back({Item.SystemValue, Item.Register, Item.Mask, 0, 0, 0});
    const size_t Size = Code.Tokens[1] * sizeof(UINT);
    if (Vertex)
    {
        LG110_VERTEX_SHADER Vs;
        return Lg110TranslateVertexShader(&Vs, Code.Tokens, Size, Inputs.data(), Inputs.size(),
                                          Outputs.data(), Outputs.size());
    }
    LG110_PIXEL_SHADER Ddi, Dxbc;
    return Lg110TranslatePixelShader(&Ddi, Code.Tokens, Size, Inputs.data(), Inputs.size(),
                                     Outputs.data(), Outputs.size()) &&
           Lg110TranslateDxbcPixelShader(&Dxbc, Code.Dxbc.code, Code.Dxbc.size) &&
           !memcmp(&Ddi, &Dxbc, sizeof(Ddi));
}

static const char Arithmetic[] =
    "float4 ArithmeticPS(float2 uv:TEXCOORD0):SV_Target {return float4(uv*0.25+0.125,uv.x*uv.y,1);}";
static const char Sample[] =
    "cbuffer Params:register(b2) {float4 tint;};"
    "Texture2D t:register(t3); SamplerState s:register(s2);"
    "float4 SamplePS(float2 uv:TEXCOORD0):SV_Target {return t.Sample(s,uv)*tint;}";

#ifdef LG110_TEST_ISA
struct Coverage
{
    unsigned Total, Raw, Adapted;
};

static Coverage Dwm, Independent;
static LG110_SAMPLE_CONTRACT Contract;

static bool CheckArithmetic(const lg1xx_program &Program, float U, float V)
{
    const uint32_t *Code = Program.code;
    unsigned End = Program.num_dwords - 3;
    if (End < 5 || Code[0] != 0xd400097c || Code[1] != 0xdc000002 || Code[2] != 0xdc010003 ||
        Code[3] != 0xdd000102 || Code[4] != 0xdd010103)
        return false;

    /* Begin after the two interpolations, with the supplied UV as the interpolated result. */
    float Vector[256], Scalar[256];
    std::fill_n(Vector, 256, NAN);
    std::fill_n(Scalar, 256, NAN);
    Vector[2] = U;
    Vector[3] = V;
    Scalar[0xf2] = 1.0f;
    for (unsigned i = 5; i < End; )
    {
        uint32_t Op = Code[i++];
        unsigned Dst = Op & 255, Src = (Op >> 8) & 255;
        if ((Op & 0xffff0000) == 0xd9010000)
            Vector[Dst] = Vector[Src];
        else if ((Op & 0xffff0000) == 0xd8010000)
            Vector[Dst] = Scalar[Src];
        else if (i == End)
            return false;
        else if ((Op & 0xffffff00) == 0xd400ff00)
            memcpy(&Scalar[Dst], &Code[i++], sizeof(float));
        else
        {
            uint32_t Args = Code[i++];
            unsigned A = Args & 255, B = (Args >> 8) & 255, C = (Args >> 16) & 255;
            if (Op == 0xe81c1001)
                Vector[Args >> 24] = Vector[A] * Scalar[B] + Scalar[C];
            else if (Op == 0xe8105009)
                Vector[Args >> 24] = Vector[A] * Vector[B];
            else
                return false;
        }
    }
    const float Expected[] = {U * 0.25f + 0.125f, V * 0.25f + 0.125f, U * V, 1.0f};
    for (unsigned i = 0; i < 4; ++i)
    {
        unsigned Reg = (Code[End + 1] >> (8 * i)) & 255;
        if (Reg >= Program.num_vgprs || Vector[Reg] != Expected[i])
            return false;
    }
    return true;
}

static bool ProbeRawNir(const nir_shader *Template)
{
    lg1xx_program Program = {};
    nir_shader *Nir = nir_shader_clone(nullptr, Template);
    lg1xx_nir_prepare(Nir);
    nir_validate_shader(Nir, "lg1xx raw");
    auto *Compiler = lg1xx_compiler_create();
    bool Success = Compiler && !lg1xx_compile_nir(Compiler, Nir, &Program, nullptr, 0);
    if (Compiler)
        lg1xx_compiler_destroy(Compiler);
    lg1xx_program_destroy(&Program);
    ralloc_free(Nir);
    return Success;
}

static bool SameProgram(const LG110_ISA &First, const LG110_ISA &Second)
{
    const auto &A = First.Program;
    const auto &B = Second.Program;
    const unsigned N = A.num_dwords;
    return A.code && B.code && N >= 3 && N == B.num_dwords &&
           First.ConstantBuffer == Second.ConstantBuffer && First.ConstantBytes == Second.ConstantBytes &&
           First.Texture == Second.Texture && First.Sampler == Second.Sampler &&
           First.LoweredLodZero == Second.LoweredLodZero && First.Discards == Second.Discards &&
           First.Samples == Second.Samples && First.Samples == unsigned(First.Texture >= 0) &&
           First.IndexedLoads == Second.IndexedLoads && First.BoolToInt == Second.BoolToInt &&
           A.code_size == N * sizeof(uint32_t) && A.code_size == B.code_size &&
           !memcmp(A.code, B.code, A.code_size) && !memcmp(A.config, B.config, sizeof(A.config)) &&
           A.num_vgprs && A.num_vgprs == B.num_vgprs && A.num_sgprs == B.num_sgprs &&
           !A.scratch_size && !B.scratch_size && A.code[N - 1] == 0xe0000001 &&
           A.tex_units_mask == First.Samples && A.tex_units_mask == B.tex_units_mask &&
           std::count(A.code, A.code + N, 0xf4800f00u) == First.Samples * 4;
}

static bool CheckFilterVariant(const Shader &Input, const char *Entry, unsigned Count)
{
    bool Kawase = !strcmp(Entry, "KawasePS");
    bool Inner = !strcmp(Entry, "FilterInnerPS");
    DwmGpuConstants Data = {};
    Data.Filter[2] = float(Count);
    Data.Flags[0] = !Inner && !Kawase;
    LG110_CONSTANT_KEY Key = {};
    auto Add = [&](unsigned Offset) {
        auto &Word = Key.Words[Key.Count++];
        Word.Offset = Offset;
        memcpy(&Word.Bits, (const unsigned char *)&Data + Offset, sizeof(Word.Bits));
    };
    if (!Inner)
        Add(Kawase ? offsetof(DwmGpuConstants, Flags[2]) : offsetof(DwmGpuConstants, Flags[0]));
    Add(offsetof(DwmGpuConstants, Filter[2]));
    auto Compile = [&](LG110_ISA *Out) {
        return Lg110CompileTriangleVariant(Input.nir_template, Input.resources.slots, Input.resources.count,
                                           Contract, &Key, Out);
    };
    LG110_ISA First, Second;
    if (Inner && Count == 1)
    {
        auto Rejected = [&]() {
            const char *Error = Compile(&First);
            bool Valid = Error && !strcmp(Error, "constant-key") && !First.Program.code;
            lg1xx_program_destroy(&First.Program);
            return Valid;
        };
        Key.Slot = 1;
        if (!Rejected())
            return false;
        Key.Slot = 0;
        Key.Words[1] = Key.Words[0];
        Key.Count = 2;
        if (!Rejected())
            return false;
        Key.Count = 1;
    }
    unsigned Samples = Kawase ? Count : 2 * Count - 1;
    if (Samples > 1)
    {
        nir_shader *Nir = nir_shader_clone(nullptr, Input.nir_template);
        const char *Error = Lg110PrepareTriangleNir(Nir, Input.resources.slots, Input.resources.count,
                                                   Contract, &Key, &First);
        unsigned Rows = 0;
        bool Valid = !Error && !First.IndexedLoads && First.LoweredLodZero == Samples && First.Samples == Samples;
        nir_foreach_block(Block, nir_shader_get_entrypoint(Nir))
        {
            nir_foreach_instr(Instr, Block)
            {
                if (Instr->type != nir_instr_type_intrinsic)
                    continue;
                auto *Op = nir_instr_as_intrinsic(Instr);
                Valid &= Op->intrinsic != nir_intrinsic_load_ubo;
                if (Op->intrinsic == nir_intrinsic_load_uniform)
                {
                    Valid &= nir_src_is_zero(Op->src[0]);
                    unsigned Row = nir_intrinsic_base(Op) - offsetof(DwmGpuConstants, Taps) / 16;
                    if (Row < Count)
                        Rows |= 1u << Row;
                }
            }
        }
        ralloc_free(Nir);
        Error = Compile(&Second);
        Valid &= Rows == (1u << Count) - 1 && Error && !strcmp(Error, "multiple-samples") && !Second.Program.code;
        lg1xx_program_destroy(&Second.Program);
        printf("  %s variant count=%u NIR samples=%u ISA=%s %s\n", Entry, Count, First.Samples,
               Error ? Error : "unexpected", Valid ? "PASS" : "FAIL");
        return Valid;
    }
    const char *Error = Compile(&First);
    if (Error)
    {
        fprintf(stderr, "%s count=%u variant rejected: %s\n", Entry, Count, Error);
        return false;
    }
    const auto &A = First.Program;
    bool Valid = !Compile(&Second) && SameProgram(First, Second) && First.Texture == 0 && First.Sampler == 0 &&
                 First.ConstantBytes == offsetof(DwmGpuConstants, Taps) + Count * sizeof(Data.Taps[0]) &&
                 !First.IndexedLoads && First.LoweredLodZero == Samples && A.code[A.num_dwords - 3] == 0xf000180f;
    bool Found = false;
    for (unsigned j = 0; j + 1 < A.num_dwords; ++j)
        Found |= (A.code[j] & 0xff00ffff) == 0xc9000402 && A.code[j + 1] == offsetof(DwmGpuConstants, Taps);
    Valid &= Found;
    Valid &= Lg110MatchConstants(&First, 0, &Data, sizeof(Data)) &&
             !Lg110MatchConstants(&First, 1, &Data, sizeof(Data)) &&
             !Lg110MatchConstants(&First, 0, &Data, First.ConstantBytes - 1);
    Data.Taps[0][0] += 1;
    Valid &= Lg110MatchConstants(&First, 0, &Data, sizeof(Data));
    Data.Filter[2] += 1;
    Valid &= !Lg110MatchConstants(&First, 0, &Data, sizeof(Data));
    if (!Inner)
    {
        Data.Filter[2] -= 1;
        Data.Flags[Kawase ? 2 : 0] += 1;
        Valid &= !Lg110MatchConstants(&First, 0, &Data, sizeof(Data));
    }
    printf("  %s variant count=%u lod0=%u bytes=%u ISA=%u %s\n", Entry, Count, First.LoweredLodZero,
           First.ConstantBytes, A.num_dwords, Valid ? "PASS" : "FAIL");
    lg1xx_program_destroy(&First.Program);
    lg1xx_program_destroy(&Second.Program);
    return Valid;
}

static bool CheckIsa(const Shader &Input, const char *Source, const char *Entry, bool Dump)
{
    bool Compositor = Source == DwmD3dShaderSource;
    bool Vertex = Input.nir_template->info.stage == MESA_SHADER_VERTEX;
    bool SingleMip = Contract == LG110_SAMPLE_SINGLE_MIP_CLAMP;
    bool Filter = Compositor && (!strcmp(Entry, "FilterPS") || !strcmp(Entry, "FilterInnerPS") ||
                                 !strcmp(Entry, "KawasePS"));
    bool Implicit = Compositor && (!strcmp(Entry, "CopyPlainPS") || !strcmp(Entry, "WindowOpaquePS"));
    bool RequireLodZero = Compositor && !Vertex && !Implicit && strcmp(Entry, "SolidPS") && strcmp(Entry, "BorderPS");
    Coverage &Stats = Compositor ? Dwm : Independent;
    ++Stats.Total;
    bool Raw = ProbeRawNir(Input.nir_template);
    Stats.Raw += Raw;
    LG110_ISA First, Second;
    auto Compile = [&](LG110_ISA *Out) {
        return Lg110CompileTriangleNir(Input.nir_template, Input.resources.slots, Input.resources.count, Contract, Out);
    };
    const char *Error = Compile(&First);
    printf("  %-16s raw=%s ", Entry, Raw ? "yes" : "no");
    if (Error)
    {
        printf("ISA rejected: %s\n", Error);
        if (!Compositor || Vertex)
            return false;
        if (!strcmp(Entry, "ShadowPS"))
            return !strcmp(Error, "texel-fetch");
        if (!SingleMip && RequireLodZero && strcmp(Entry, "KawasePS"))
            return !strcmp(Error, "explicit-lod");
        if (!strcmp(Entry, "VisualPS"))
            return !strcmp(Error, "multiple-sample-pairs");
        if (!Filter || strcmp(Error, "dynamic-ubo"))
            return false;
        if (!SingleMip)
            return true;
        if (!strcmp(Entry, "KawasePS"))
        {
            DwmGpuConstants Data = {};
            return CheckFilterVariant(Input, Entry, DwmKawaseTaps(TRUE, Data.Taps)) &&
                   CheckFilterVariant(Input, Entry, DwmKawaseTaps(FALSE, Data.Taps)) &&
                   CheckFilterVariant(Input, Entry, 1);
        }
        return CheckFilterVariant(Input, Entry, 2) && CheckFilterVariant(Input, Entry, 3) &&
               (!strcmp(Entry, "FilterPS") || CheckFilterVariant(Input, Entry, 1));
    }

    Error = Compile(&Second);
    const auto &A = First.Program;
    const unsigned N = A.num_dwords;
    printf("ISA=%u SGPR=%u VGPR=%u CB=%d bytes=%u indexed=%u b2i=%u kill=%u SRV=%d sampler=%d lod0=%u\n",
           N, A.num_sgprs, A.num_vgprs, First.ConstantBuffer, First.ConstantBytes, First.IndexedLoads,
           First.BoolToInt, First.Discards, First.Texture, First.Sampler, First.LoweredLodZero);
    bool Valid = !Error && SameProgram(First, Second);
    if (Valid)
    {
        auto Contains = [&](uint32_t Word) { return std::find(A.code, A.code + N, Word) != A.code + N; };
        Valid &= Vertex ? Contains(0xf00008cf) : A.code[N - 3] == 0xf000180f;
        if (RequireLodZero)
            Valid &= First.LoweredLodZero == 1 && First.Texture == 0 && First.Sampler == 0;
        if (First.LoweredLodZero)
            Valid &= SingleMip && !Vertex && Contains(0xf4800f00);
        if (Compositor && !strcmp(Entry, "SolidPS"))
            Valid &= First.ConstantBuffer == 0 && First.ConstantBytes == 96 &&
                     (A.code[0] & 0xff00ffff) == 0xc9000402 && A.code[1] == 80;
        if (Compositor)
        {
            unsigned Kills = !strcmp(Entry, "WindowPS") ? 2 :
                (!strcmp(Entry, "WindowPlainPS") || !strcmp(Entry, "ChromePS") || !strcmp(Entry, "BorderPS"));
            Valid &= First.Discards == Kills && std::count(A.code, A.code + N, 0xa96a7efeu) == Kills;
        }
        if (Implicit)
            Valid &= First.ConstantBuffer == 0 && First.ConstantBytes == 48 &&
                     First.Texture == 0 && First.Sampler == 0 && Contains(0xf4800f00);
        if (Source == Arithmetic)
            Valid &= Raw && First.ConstantBuffer == -1 && CheckArithmetic(A, 0.25f, 0.75f) &&
                     CheckArithmetic(A, -0.5f, 0.125f) && CheckArithmetic(A, 1.0f, 0.0f);
        if (Source == Sample)
            Valid &= First.Texture == 3 && First.Sampler == 2 && First.ConstantBuffer == 2 &&
                     First.ConstantBytes == 16 && Contains(0xf4800f00);
        if (Dump)
            for (unsigned i = 0; i < N; ++i)
                printf("%08x%c", A.code[i], (i + 1) % 8 && i + 1 < N ? ' ' : '\n');
    }
    if (!Valid)
        fprintf(stderr, "%s: inconsistent LG110 code, exports or resource mapping\n", Entry);
    Stats.Adapted += Valid;
    lg1xx_program_destroy(&First.Program);
    lg1xx_program_destroy(&Second.Program);
    return Valid;
}
#endif

template<size_t N>
static bool Matches(const UINT *Tokens, const uint32_t (&Fixture)[N])
{
    return Tokens[1] == N && !memcmp(Tokens, Fixture, sizeof(Fixture));
}

static bool Check(Device *Dev, const char *Source, const char *Entry, bool Vertex, const char *Dump)
{
    Bytecode Code;
    if (!Code.Compile(Source, Entry, Vertex))
    {
        fprintf(stderr, "%s: HLSL to SM4 SHDR/signatures failed\n", Entry);
        return false;
    }
    if (Source == DwmD3dShaderSource && !CheckRectangle(Code, Vertex))
    {
        fprintf(stderr, "%s: LG110 DDI or DXBC rectangle translation failed\n", Entry);
        return false;
    }
    if (Source == DwmD3dShaderSource &&
        ((!strcmp(Entry, "QuadVS") && !Matches(Code.Tokens, Quad)) ||
         (!strcmp(Entry, "PointerPS") && !Matches(Code.Tokens, PointerPS))))
    {
        fprintf(stderr, "%s: SHDR differs from LG110 test fixture\n", Entry);
        return false;
    }
    D3D10DDIARG_STAGE_IO_SIGNATURES Signatures = {
        Code.Inputs.data(), UINT(Code.Inputs.size()), Code.Outputs.data(), UINT(Code.Outputs.size())
    };
    mesa_shader_stage Stage = Vertex ? MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT;
    Shader Program = {};
    if (!ShaderCompileNIR(Dev, &Program, Stage, Code.Tokens, &Signatures, nullptr, nullptr))
    {
        fprintf(stderr, "%s: ShaderCompileNIR failed\n", Entry);
        return false;
    }
    nir_shader *Nir = Program.nir_template;
    bool Valid = Program.is_nir && Nir && Nir->info.stage == Stage && nir_shader_get_entrypoint(Nir);
    if (Valid)
    {
        nir_validate_shader(Nir, Entry);
        unsigned Alu = 0, Tex = 0, Ubo = 0;
        bool SampleSlots = false, ConstantSlot = false;
        nir_foreach_block(Block, nir_shader_get_entrypoint(Nir))
        {
            nir_foreach_instr(Instr, Block)
            {
                Alu += Instr->type == nir_instr_type_alu;
                if (Instr->type == nir_instr_type_tex)
                {
                    const nir_tex_instr *Op = nir_instr_as_tex(Instr);
                    SampleSlots |= Op->op == nir_texop_tex && Op->texture_index == 0 && Op->sampler_index == 2;
                    ++Tex;
                }
                if (Instr->type == nir_instr_type_intrinsic)
                {
                    const nir_intrinsic_instr *Op = nir_instr_as_intrinsic(Instr);
                    if (Op->intrinsic == nir_intrinsic_load_ubo)
                    {
                        ConstantSlot |= nir_src_is_const(Op->src[0]) && nir_src_as_uint(Op->src[0]) == 3;
                        ++Ubo;
                    }
                }
            }
        }
        printf("%-18s SHDR=%5u ALU=%5u TEX=%3u UBO=%3u SRV=%u OUT=0x%llx\n", Entry, Code.Tokens[1], Alu, Tex, Ubo,
               Program.resources.count, (unsigned long long)Nir->info.outputs_written);
        Valid = Nir->info.outputs_written && Nir->info.num_textures == Program.resources.count;
        if (Vertex)
            Valid &= Program.writes_position && (Nir->info.outputs_written & VARYING_BIT_POS);
        else if (Source == DwmD3dShaderSource || Source == Arithmetic || Source == Sample)
            Valid &= (Nir->info.outputs_written & BITFIELD64_BIT(FRAG_RESULT_DATA0)) != 0;
        if (Source == Arithmetic)
            Valid &= Alu && !Tex && !Ubo && !Program.resources.count;
        if (Source == Sample)
            Valid &= Tex == 1 && SampleSlots && ConstantSlot && Nir->info.num_ubos == 4 &&
                     Program.resources.count == 1 && Program.resources.slots[0] == 3 &&
                     BITSET_TEST(Nir->info.textures_used, 0) && BITSET_TEST(Nir->info.samplers_used, 2);
        if (!strcmp(Entry, Dump))
            nir_print_shader(Nir, stdout);
    }
    if (!Valid)
        fprintf(stderr, "%s: invalid NIR stage, outputs or resource bindings\n", Entry);
#ifdef LG110_TEST_ISA
    if (Valid)
        Valid = CheckIsa(Program, Source, Entry, !strcmp(Entry, Dump));
#endif
    ShaderDestroyNIR(Dev, &Program);
    return Valid;
}

int main(int argc, char **argv)
{
#ifdef LG110_TEST_ISA
    if (argc > 1 && !strcmp(argv[1], "--single-mip"))
    {
        Contract = LG110_SAMPLE_SINGLE_MIP_CLAMP;
        --argc;
        ++argv;
    }
#endif
    if (argc < 3 || (argc == 3 && !*argv[2]))
        return 2;
    const char *Dump = argv[1], *Extra = argv[2];
    setvbuf(stdout, nullptr, _IONBF, 0);
    glsl_type_singleton_init_or_ref();
    pipe_screen Screen = {};
    pipe_context Pipe = {};
    Device Dev = {};
    nir_shader_compiler_options Options = {};
    Screen.nir_options[MESA_SHADER_VERTEX] = &Options;
    Screen.nir_options[MESA_SHADER_FRAGMENT] = &Options;
    Pipe.screen = &Screen;
    Dev.screen = &Screen;
    Dev.pipe = &Pipe;
    bool Passed = true;
    for (int i = 3; i < argc; ++i)
    {
        const char *Name = argv[i];
        size_t Length = strlen(Name);
        Passed &= Length > 2 && Check(&Dev, DwmD3dShaderSource, Name, Name[Length - 2] == 'V', Dump);
    }
    if (argc > 3)
    {
        Passed &= Check(&Dev, Arithmetic, "ArithmeticPS", false, Dump);
        Passed &= Check(&Dev, Sample, "SamplePS", false, Dump);
    }
    if (*Extra)
    {
        std::vector<char> Source;
        for (int c; (c = getchar()) != EOF; )
            Source.push_back(char(c));
        Source.push_back(0);
        Passed &= !ferror(stdin) && Check(&Dev, Source.data(), Extra, false, Dump);
    }
#ifdef LG110_TEST_ISA
    printf("LG110 DWM: raw=%u/%u triangle=%u/%u; independent: raw=%u/%u triangle=%u/%u\n",
           Dwm.Raw, Dwm.Total, Dwm.Adapted, Dwm.Total,
           Independent.Raw, Independent.Total, Independent.Adapted, Independent.Total);
#endif
    glsl_type_singleton_decref();
    return Passed ? 0 : 1;
}
