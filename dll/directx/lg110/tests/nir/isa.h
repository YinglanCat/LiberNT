/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Offline lg1xx compilation of Gallium D3D NIR templates
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#pragma once

#include "lg1xx_compiler.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    LG110_SAMPLE_UNSPECIFIED,
    LG110_SAMPLE_SINGLE_MIP_CLAMP
} LG110_SAMPLE_CONTRACT;

typedef struct
{
    unsigned Slot, Count;
    struct { unsigned Offset; uint32_t Bits; } Words[8];
} LG110_CONSTANT_KEY;

typedef struct
{
    struct lg1xx_program Program;
    int ConstantBuffer, Texture, Sampler;
    unsigned ConstantBytes, LoweredLodZero, IndexedLoads, BoolToInt, Discards, Samples;
    LG110_CONSTANT_KEY Key;
} LG110_ISA;

const char *Lg110PrepareTriangleNir(struct nir_shader *Nir, const unsigned char *Slots, unsigned Count,
                                    LG110_SAMPLE_CONTRACT Contract, const LG110_CONSTANT_KEY *Key, LG110_ISA *Result);
const char *Lg110CompileTriangleNir(const struct nir_shader *Template, const unsigned char *Slots,
                                   unsigned Count, LG110_SAMPLE_CONTRACT Contract, LG110_ISA *Result);
const char *Lg110CompileTriangleVariant(const struct nir_shader *Template, const unsigned char *Slots,
                                       unsigned Count, LG110_SAMPLE_CONTRACT Contract,
                                       const LG110_CONSTANT_KEY *Key, LG110_ISA *Result);
bool Lg110MatchConstants(const LG110_ISA *Shader, unsigned Slot, const void *Data, unsigned Bytes);

#ifdef __cplusplus
}
#endif
