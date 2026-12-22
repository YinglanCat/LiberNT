/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SM4 vertex shader translation and per-vertex evaluation
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#pragma once

#include "shader.h"

typedef struct _LG110_VERTEX
{
    float Position[4], Uv[2], ScreenPos[2];
} LG110_VERTEX;

typedef struct _LG110_VS_VALUE
{
    uint16_t Op;
    uint8_t A, B;
    uint32_t Data;
} LG110_VS_VALUE;

enum { LG110_VS_VALUE_LIMIT = 96 };

typedef struct _LG110_VERTEX_SHADER
{
    uint32_t ConstantBytes, Count;
    uint8_t Outputs[2][4];
    LG110_VS_VALUE Values[LG110_VS_VALUE_LIMIT];
    uint8_t PositionRegister, UvRegister, HasInputs;
} LG110_VERTEX_SHADER;

#ifdef __cplusplus
extern "C" {
#endif

int Lg110TranslateVertexShader(LG110_VERTEX_SHADER *Shader, const void *Tokens, size_t TokenBytes,
                               const LG110_PS_SIGNATURE_ENTRY *Inputs, size_t InputCount,
                               const LG110_PS_SIGNATURE_ENTRY *Outputs, size_t OutputCount);
int Lg110EvaluateVertex(const LG110_VERTEX_SHADER *Shader, uint32_t VertexId,
                        const void *Constants, size_t ConstantBytes, LG110_VERTEX *Vertex);
int Lg110EvaluateInputVertex(const LG110_VERTEX_SHADER *Shader, const float Position[4],
                             const float Uv[2], LG110_VERTEX *Vertex);

#ifdef __cplusplus
}
#endif
