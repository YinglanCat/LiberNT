/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Adapt a zero-based triangle draw to the public lg1xx ACO compiler
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "isa.h"
#include "compiler/nir/nir_builder.h"
#include "util/ralloc.h"
#include <string.h>

static int Compile(nir_shader *Nir, struct lg1xx_program *Program)
{
    struct lg1xx_compiler *Compiler = lg1xx_compiler_create();
    if (!Compiler)
        return -1;
    int Status = lg1xx_compile_nir(Compiler, Nir, Program, NULL, 0);
    lg1xx_compiler_destroy(Compiler);
    return Status;
}

static const char *BindSample(nir_tex_instr *Tex, const unsigned char *Slots, unsigned Count,
                              LG110_SAMPLE_CONTRACT Contract, LG110_ISA *Result)
{
    if (Tex->op == nir_texop_txf)
        return "texel-fetch";
    if (Tex->op == nir_texop_txb)
        return "sample-bias";
    int Coord = nir_tex_instr_src_index(Tex, nir_tex_src_coord);
    if (Tex->sampler_dim != GLSL_SAMPLER_DIM_2D || Tex->is_array || Tex->is_sparse || Tex->is_shadow ||
        Tex->embedded_sampler || Tex->texture_non_uniform || Tex->sampler_non_uniform ||
        Tex->coord_components != 2 || Coord < 0 || Tex->src[Coord].src.ssa->bit_size != 32 ||
        Tex->def.bit_size != 32 || Tex->dest_type != nir_type_float32 || Tex->texture_index >= Count || !Slots)
        return "texture-mode";
    if (nir_tex_instr_src_index(Tex, nir_tex_src_offset) >= 0)
        return "sample-offset";
    if (Tex->op == nir_texop_txl)
    {
        if (Contract != LG110_SAMPLE_SINGLE_MIP_CLAMP)
            return "explicit-lod";
        int Index = nir_tex_instr_src_index(Tex, nir_tex_src_lod);
        if (Index < 0 || Tex->num_srcs != 2)
            return "texture-mode";
        nir_src *Lod = &Tex->src[Index].src;
        if (Lod->ssa->bit_size != 32 || Lod->ssa->num_components != 1 || !nir_src_is_const(*Lod))
            return "dynamic-lod";
        if ((nir_src_as_uint(*Lod) & 0x7fffffffu) != 0)
            return "nonzero-lod";

        /* view.c restricts the SRV to mip 0 and the clamp sampler to MIN == MAG, zero bias and LOD range containing 0. */
        nir_tex_instr_remove_src(Tex, Index);
        Tex->op = nir_texop_tex;
        Tex->can_speculate = false;
        Tex->skip_helpers = false;
        ++Result->LoweredLodZero;
    }
    if (Tex->op != nir_texop_tex || Tex->num_srcs != 1)
        return "texture-mode";
    if (Result->Texture >= 0 && (Result->Texture != Slots[Tex->texture_index] ||
                                (unsigned)Result->Sampler != Tex->sampler_index))
        return "multiple-sample-pairs";
    Result->Texture = Slots[Tex->texture_index];
    Result->Sampler = Tex->sampler_index;
    Tex->texture_index = 0;
    Tex->sampler_index = 0;
    return NULL;
}

static nir_def *LoadRow(nir_builder *Builder, unsigned Row, LG110_ISA *Result)
{
    Result->ConstantBytes = MAX2(Result->ConstantBytes, (Row + 1) * 16);
    return nir_load_uniform(Builder, 4, 32, nir_imm_int(Builder, 0),
                            .base = Row, .range = 1, .dest_type = nir_type_float32);
}

static const char *LowerIndexed(nir_builder *Builder, nir_intrinsic_instr *Load, LG110_ISA *Result)
{
    nir_alu_instr *Shift = nir_src_as_alu(Load->src[1]);
    if (Load->def.num_components != 4 || !Shift || Shift->op != nir_op_ishl || Shift->def.num_components != 1 ||
        !nir_src_is_const(Shift->src[1].src) || nir_alu_src_as_uint(Shift->src[1]) != 4)
        return "dynamic-ubo";
    nir_alu_instr *Index = nir_src_as_alu(Shift->src[0].src);
    if (!Index || Index->op != nir_op_iand || Index->def.num_components != 1 ||
        !nir_src_is_const(Index->src[1].src))
        return "dynamic-ubo";
    unsigned Max = nir_alu_src_as_uint(Index->src[1]);
    if (Max >= 8 || nir_intrinsic_range_base(Load) || nir_intrinsic_range(Load) < (Max + 1) * 16)
        return "dynamic-ubo";

    /* The hardware load has an immediate offset. Select the complete row by the proven bounded index. */
    nir_def *Value = LoadRow(Builder, 0, Result);
    for (unsigned Row = 1; Row <= Max; ++Row)
    {
        nir_def *Next = LoadRow(Builder, Row, Result);
        Value = nir_bcsel(Builder, nir_ieq_imm(Builder, &Index->def, Row), Next, Value);
    }
    nir_def_replace(&Load->def, Value);
    ++Result->IndexedLoads;
    return NULL;
}

static const char *LowerConstant(nir_builder *Builder, nir_intrinsic_instr *Load, LG110_ISA *Result)
{
    if (Load->src[0].ssa->bit_size != 32 || Load->src[0].ssa->num_components != 1 ||
        Load->src[1].ssa->bit_size != 32 || !nir_src_is_const(Load->src[0]))
        return "dynamic-ubo";
    unsigned Slot = nir_src_as_uint(Load->src[0]);
    if (!Slot || Slot > 14 || Load->def.bit_size != 32 || nir_intrinsic_access(Load))
        return "ubo-layout";
    if (Result->ConstantBuffer >= 0 && (unsigned)Result->ConstantBuffer != Slot - 1)
        return "multiple-ubos";
    Result->ConstantBuffer = Slot - 1;
    if (!nir_src_is_const(Load->src[1]))
        return LowerIndexed(Builder, Load, Result);

    /* D3D bN is pipe UBO N+1; lg1xx reads complete vec4 rows from the single s[4:5] base. */
    unsigned Offset = nir_src_as_uint(Load->src[1]);
    unsigned Components = Load->def.num_components;
    if ((Offset & 3) || Offset >= 65536 || (Offset & 15) + 4 * Components > 16)
        return "ubo-layout";
    nir_def *Value = LoadRow(Builder, Offset / 16, Result);
    unsigned Mask = ((1u << Components) - 1) << ((Offset & 15) / 4);
    nir_def_replace(&Load->def, nir_channels(Builder, Value, Mask));
    return NULL;
}

static void Simplify(nir_shader *Nir)
{
    bool Progress;
    do
    {
        Progress = nir_opt_copy_prop(Nir);
        Progress |= nir_opt_constant_folding(Nir);
        Progress |= nir_opt_remove_phis(Nir);
        Progress |= nir_opt_dce(Nir);
        Progress |= nir_opt_dead_cf(Nir);
    } while (Progress);
}

bool Lg110MatchConstants(const LG110_ISA *Shader, unsigned Slot, const void *Data, unsigned Bytes)
{
    if (!Shader || !Data || Shader->ConstantBuffer < 0 || (unsigned)Shader->ConstantBuffer != Slot ||
        Bytes < Shader->ConstantBytes || Bytes < 4 || Shader->Key.Count > ARRAY_SIZE(Shader->Key.Words))
        return false;
    for (unsigned i = 0; i < Shader->Key.Count; ++i)
        if (Shader->Key.Words[i].Offset > Bytes - 4 ||
            memcmp((const uint8_t *)Data + Shader->Key.Words[i].Offset, &Shader->Key.Words[i].Bits, 4))
            return false;
    return true;
}

static bool Specialize(nir_shader *Nir, const LG110_CONSTANT_KEY *Key, LG110_ISA *Result)
{
    if (!Key->Count || Key->Count > ARRAY_SIZE(Key->Words) || Key->Slot >= 14)
        return false;
    for (unsigned i = 0; i < Key->Count; ++i)
    {
        unsigned Offset = Key->Words[i].Offset;
        if (Offset >= 65536 || (Offset & 3) || (i && Key->Words[i - 1].Offset >= Offset))
            return false;
        Result->ConstantBytes = (Offset & ~15u) + 16;
    }
    Result->Key = *Key;
    Result->ConstantBuffer = Key->Slot;
    unsigned Found = 0;
    nir_function_impl *Impl = nir_shader_get_entrypoint(Nir);
    nir_foreach_block(Block, Impl)
    {
        nir_foreach_instr_safe(Instr, Block)
        {
            if (Instr->type != nir_instr_type_intrinsic)
                continue;
            nir_intrinsic_instr *Load = nir_instr_as_intrinsic(Instr);
            if (Load->intrinsic != nir_intrinsic_load_ubo || Load->def.num_components != 1 ||
                Load->def.bit_size != 32 || nir_intrinsic_access(Load) || Load->src[0].ssa->num_components != 1 ||
                Load->src[0].ssa->bit_size != 32 || Load->src[1].ssa->bit_size != 32 ||
                !nir_src_is_const(Load->src[0]) || nir_src_as_uint(Load->src[0]) != Key->Slot + 1 ||
                !nir_src_is_const(Load->src[1]))
                continue;
            for (unsigned i = 0; i < Key->Count; ++i)
            {
                if (nir_src_as_uint(Load->src[1]) != Key->Words[i].Offset)
                    continue;
                nir_builder B = nir_builder_at(nir_before_instr(Instr));
                nir_def_replace(&Load->def, nir_imm_intN_t(&B, Key->Words[i].Bits, 32));
                Found |= 1u << i;
                break;
            }
        }
    }
    if (Found != (1u << Key->Count) - 1)
        return false;
    nir_progress(true, Impl, nir_metadata_control_flow);
    nir_lower_all_phis_to_scalar(Nir);
    Simplify(Nir);
    const nir_shader_compiler_options *Original = Nir->options;
    nir_shader_compiler_options Options = *Original;
    Options.max_unroll_iterations = 32;
    Nir->options = &Options;
    if (nir_opt_loop_unroll(Nir))
        Simplify(Nir);
    Nir->options = Original;
    nir_validate_shader(Nir, "lg1xx constant specialization");
    return true;
}

static nir_def *BoolInt(nir_builder *B, nir_def *Condition)
{
    if (nir_def_is_const(Condition))
        return nir_imm_int(B, nir_scalar_as_bool(nir_get_scalar(Condition, 0)));
    return nir_bcsel(B, Condition, nir_imm_int(B, 1), nir_imm_int(B, 0));
}

static void LowerIntegers(nir_function_impl *Impl, LG110_ISA *Result)
{
    nir_builder B = nir_builder_create(Impl);
    nir_foreach_block(Block, Impl)
    {
        nir_foreach_instr_safe(Instr, Block)
        {
            if (Instr->type != nir_instr_type_alu)
                continue;
            nir_alu_instr *Op = nir_instr_as_alu(Instr);
            B.cursor = nir_before_instr(Instr);
            if (Op->def.bit_size == 1 && (Op->op == nir_op_iand || Op->op == nir_op_ior || Op->op == nir_op_ixor))
            {
                /* Materialize booleans per lane rather than treating an SGPR mask pair as a scalar integer. */
                nir_def *X = BoolInt(&B, nir_ssa_for_alu_src(&B, Op, 0));
                nir_def *Y = BoolInt(&B, nir_ssa_for_alu_src(&B, Op, 1));
                nir_def *Bits = nir_build_alu(&B, Op->op, X, Y, NULL, NULL);
                nir_def_replace(&Op->def, nir_ine_imm(&B, Bits, 0));
            }
            else if (Op->def.bit_size == 1 && Op->op == nir_op_inot)
            {
                nir_def *X = BoolInt(&B, nir_ssa_for_alu_src(&B, Op, 0));
                nir_def_replace(&Op->def, nir_ieq_imm(&B, X, 0));
            }
            else if (Op->def.bit_size == 1 && Op->op == nir_op_bcsel)
            {
                nir_def *Test = nir_ssa_for_alu_src(&B, Op, 0);
                nir_def *Yes = BoolInt(&B, nir_ssa_for_alu_src(&B, Op, 1));
                nir_def *No = BoolInt(&B, nir_ssa_for_alu_src(&B, Op, 2));
                nir_def_replace(&Op->def, nir_ine_imm(&B, nir_bcsel(&B, Test, Yes, No), 0));
            }
            else if (Op->op == nir_op_b2i32)
            {
                nir_def_replace(&Op->def, BoolInt(&B, nir_ssa_for_alu_src(&B, Op, 0)));
                ++Result->BoolToInt;
            }
            else if (Op->def.bit_size == 32 && Op->op == nir_op_ineg)
            {
                nir_def *X = nir_ssa_for_alu_src(&B, Op, 0);
                nir_def_replace(&Op->def, nir_iadd_imm(&B, nir_ixor(&B, X, nir_imm_int(&B, -1)), 1));
            }
        }
    }
    nir_progress(true, Impl, nir_metadata_control_flow);
}

static void LocalizeMasks(nir_shader *Nir, nir_function_impl *Impl)
{
    /* ACO can issue single-consumer comparisons straight to VCC instead of reserving fixed SGPR pairs. */
    nir_foreach_block(Block, Impl)
    {
        nir_foreach_instr_safe(Instr, Block)
        {
            if (Instr->type != nir_instr_type_alu || !nir_alu_instr_is_comparison(nir_instr_as_alu(Instr)))
                continue;
            nir_def *Def = &nir_instr_as_alu(Instr)->def;
            if (Def->bit_size != 1 || Def->num_components != 1)
                continue;
            nir_foreach_use_safe(Src, Def)
            {
                if (list_is_singular(&Def->uses))
                    break;
                nir_instr *Use = nir_src_use_instr(Src);
                if (Use->type != nir_instr_type_alu || &nir_instr_as_alu(Use)->src[0].src != Src ||
                    (nir_instr_as_alu(Use)->op != nir_op_bcsel && nir_instr_as_alu(Use)->op != nir_op_b2f32))
                    continue;
                nir_instr *Copy = nir_instr_clone(Nir, Instr);
                nir_instr_insert(nir_before_instr(Use), Copy);
                nir_src_rewrite(Src, &nir_instr_as_alu(Copy)->def);
            }
        }
    }
    nir_progress(true, Impl, nir_metadata_control_flow);
}

static bool LowerDiscard(nir_function_impl *Impl, LG110_ISA *Result)
{
    nir_block *Block = nir_start_block(Impl);
    if (Block != nir_impl_last_block(Impl))
        return false;
    nir_intrinsic_instr *Store = NULL;
    nir_foreach_instr(Instr, Block)
    {
        if (Instr->type != nir_instr_type_intrinsic)
            continue;
        nir_intrinsic_instr *Op = nir_instr_as_intrinsic(Instr);
        switch (Op->intrinsic)
        {
            case nir_intrinsic_load_uniform:
            case nir_intrinsic_load_deref:
                break;
            case nir_intrinsic_demote_if:
                if (Store)
                    return false;
                break;
            case nir_intrinsic_store_deref:
                if (Store || !nir_deref_mode_is(nir_src_as_deref(Op->src[0]), nir_var_shader_out))
                    return false;
                Store = Op;
                break;
            default:
                return false;
        }
    }
    if (!Store)
        return false;

    /* Preserve helper lanes through all samples and derivatives; kill only at the sole color write. */
    nir_builder B = nir_builder_at(nir_before_instr(&Store->instr));
    nir_foreach_instr_safe(Instr, Block)
    {
        if (Instr->type == nir_instr_type_intrinsic && nir_instr_as_intrinsic(Instr)->intrinsic == nir_intrinsic_demote_if)
        {
            nir_terminate_if(&B, nir_instr_as_intrinsic(Instr)->src[0].ssa);
            nir_instr_remove(Instr);
            ++Result->Discards;
        }
    }
    nir_progress(true, Impl, nir_metadata_control_flow);
    return true;
}

const char *Lg110PrepareTriangleNir(nir_shader *Nir, const unsigned char *Slots, unsigned Count,
                                    LG110_SAMPLE_CONTRACT Contract, const LG110_CONSTANT_KEY *Key, LG110_ISA *Result)
{
    *Result = (LG110_ISA){.ConstantBuffer = -1, .Texture = -1, .Sampler = -1};
    bool Vertex = Nir->info.stage == MESA_SHADER_VERTEX;
    if ((Vertex && (Nir->info.inputs_read || !(Nir->info.outputs_written & VARYING_BIT_POS))) ||
        (!Vertex && (Nir->info.stage != MESA_SHADER_FRAGMENT ||
                     Nir->info.outputs_written != BITFIELD64_BIT(FRAG_RESULT_DATA0))))
        return "stage-io";
    if (Key && !Specialize(Nir, Key, Result))
        return "constant-key";
    nir_function_impl *Impl = nir_shader_get_entrypoint(Nir);
    bool Discard = false;
    bool Flow = nir_start_block(Impl) != nir_impl_last_block(Impl);
    nir_builder Builder = nir_builder_create(Impl);
    nir_foreach_block(Block, Impl)
    {
        nir_foreach_instr_safe(Instr, Block)
        {
            if (Instr->type == nir_instr_type_tex)
            {
                if (Vertex)
                    return "vertex-texture";
                const char *Error = BindSample(nir_instr_as_tex(Instr), Slots, Count, Contract, Result);
                if (Error)
                    return Error;
            }
            if (Instr->type != nir_instr_type_intrinsic)
                continue;
            nir_intrinsic_instr *Op = nir_instr_as_intrinsic(Instr);
            if (Op->intrinsic == nir_intrinsic_load_uniform)
                return "foreign-uniform";
            Builder.cursor = nir_before_instr(Instr);
            if (Op->intrinsic == nir_intrinsic_load_ubo)
            {
                const char *Error = LowerConstant(&Builder, Op, Result);
                if (Error)
                    return Error;
            }
            else if (Op->intrinsic == nir_intrinsic_demote || Op->intrinsic == nir_intrinsic_demote_if)
                Discard = true;
            else if (Vertex && Op->intrinsic == nir_intrinsic_load_first_vertex)
                nir_def_replace(&Op->def, nir_imm_int(&Builder, 0));
        }
    }
    nir_progress(true, Impl, nir_metadata_control_flow);
    Nir->num_uniforms = Result->ConstantBytes / 16;
    nir_lower_all_phis_to_scalar(Nir);
    Simplify(Nir);
    const nir_opt_peephole_select_options Options = {.limit = 256, .expensive_alu_ok = true, .discard_ok = true};
    while (nir_opt_peephole_select(Nir, &Options))
        Simplify(Nir);
    if (Discard && (Vertex || !LowerDiscard(Impl, Result)))
        return "demote";
    lg1xx_nir_prepare(Nir);
    if (Flow || Result->Key.Count)
    {
        Simplify(Nir);
        nir_opt_cse(Nir);
        nir_opt_dce(Nir);
    }
    LowerIntegers(Impl, Result);
    nir_opt_dce(Nir);
    if (Flow || Result->Key.Count)
        LocalizeMasks(Nir, Impl);
    if (Vertex)
    {
        nir_foreach_block(Block, Impl)
        {
            nir_foreach_instr_safe(Instr, Block)
            {
                if (Instr->type != nir_instr_type_intrinsic)
                    continue;
                nir_intrinsic_instr *Op = nir_instr_as_intrinsic(Instr);
                if (Op->intrinsic == nir_intrinsic_store_output &&
                    nir_intrinsic_io_semantics(Op).location == VARYING_SLOT_PSIZ)
                    nir_instr_remove(Instr);
            }
        }
        nir_progress(true, Impl, nir_metadata_control_flow);
        nir_opt_dce(Nir);
    }
    nir_shader_gather_info(Nir, Impl);
    nir_validate_shader(Nir, "lg1xx triangle");
    nir_foreach_block(Block, Impl)
    {
        nir_foreach_instr(Instr, Block)
            Result->Samples += Instr->type == nir_instr_type_tex;
    }
    return NULL;
}

const char *Lg110CompileTriangleNir(const nir_shader *Template, const unsigned char *Slots,
                                   unsigned Count, LG110_SAMPLE_CONTRACT Contract, LG110_ISA *Result)
{
    return Lg110CompileTriangleVariant(Template, Slots, Count, Contract, NULL, Result);
}

const char *Lg110CompileTriangleVariant(const nir_shader *Template, const unsigned char *Slots,
                                       unsigned Count, LG110_SAMPLE_CONTRACT Contract,
                                       const LG110_CONSTANT_KEY *Key, LG110_ISA *Result)
{
    nir_shader *Nir = nir_shader_clone(NULL, Template);
    const char *Error = Lg110PrepareTriangleNir(Nir, Slots, Count, Contract, Key, Result);
    /* lg1xx ACO's single-unit path emits only the first MIMG group and aliases subsequent results. */
    if (!Error && Result->Samples > 1)
        Error = "multiple-samples";
    if (!Error && Compile(Nir, &Result->Program))
        Error = "aco-rejected";
    ralloc_free(Nir);
    if (Error)
    {
        lg1xx_program_destroy(&Result->Program);
        *Result = (LG110_ISA){.ConstantBuffer = -1, .Texture = -1, .Sampler = -1};
    }
    return Error;
}
