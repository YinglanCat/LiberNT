/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     SM4 pixel shader translation and rectangle program bindings
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#pragma once

#include "texture.h"

typedef struct _LG110_PS_SIGNATURE_ENTRY
{
    uint32_t SystemValue, Register, Mask;
    uint32_t Stream, RegisterComponentType, MinPrecision;
} LG110_PS_SIGNATURE_ENTRY;

typedef struct _LG110_PS_SLOTS
{
    uint32_t Input, Resource, Sampler;
} LG110_PS_SLOTS;

typedef enum _LG110_PS_KIND
{
    LG110_PS_INVALID,
    LG110_PS_SOLID,
    LG110_PS_SAMPLE,
    LG110_PS_CONSTANT,
    LG110_PS_SAMPLE_ALPHA,
    LG110_PS_SAMPLE_EXTENT_ALPHA,
    LG110_PS_SAMPLE_MODULATE,
    LG110_PS_BACKDROP_PLAIN,
    LG110_PS_COPY,
    LG110_PS_FILTER_INNER,
    LG110_PS_WINDOW_PLAIN,
    LG110_PS_FILTER,
    LG110_PS_WINDOW,
    LG110_PS_CHROME,
    LG110_PS_BORDER,
    LG110_PS_PROGRESSIVE,
    LG110_PS_SHADOW,
    LG110_PS_KAWASE,
    LG110_PS_BACKDROP,
    LG110_PS_VISUAL
} LG110_PS_KIND;

typedef struct _LG110_PIXEL_SHADER
{
    LG110_PS_KIND Kind;
    LG110_PS_SLOTS Slots;
    uint32_t RgbaBits[4];
    uint32_t ConstantSlot, ConstantIndex, ConstantComponent;
    uint32_t ExtentSlot, ExtentIndex;
    uint32_t SizeSlot, SizeIndex;
    uint32_t CaptureSlot, CaptureIndex;
    uint32_t ScaleSlot, ScaleIndex;
    uint32_t OriginSlot, OriginIndex;
    uint32_t FilterSlot, FilterIndex;
    uint32_t TapsSlot, TapsIndex, TapCapacity;
    uint32_t FlagsSlot, FlagsIndex;
    uint32_t SampleExtentSlot, SampleExtentIndex;
    uint32_t ClientSlot, ClientIndex;
    uint32_t BrushSlot, BrushIndex;
    uint32_t ColorizationSlot, ColorizationIndex;
    uint32_t ColorKeySlot, ColorKeyIndex;
    uint32_t ExtraSlot, ExtraIndex;
    uint32_t FrameClientSlot, FrameClientIndex;
    uint32_t SourceOriginSlot, SourceOriginIndex;
    uint32_t ClipMatrixSlot[2], ClipMatrixIndex[2];
    uint32_t ClipRectSlot[2], ClipRectIndex[2];
    uint32_t ClipRadiiXSlot[2], ClipRadiiXIndex[2];
    uint32_t ClipRadiiYSlot[2], ClipRadiiYIndex[2];
    uint32_t BackdropResource, PointSampler;
} LG110_PIXEL_SHADER;

#ifdef __cplusplus
extern "C" {
#endif

int Lg110TranslatePixelShader(LG110_PIXEL_SHADER *Shader, const void *Tokens, size_t TokenBytes,
                              const LG110_PS_SIGNATURE_ENTRY *Inputs, size_t InputCount,
                              const LG110_PS_SIGNATURE_ENTRY *Outputs, size_t OutputCount);
int Lg110TranslateDxbcPixelShader(LG110_PIXEL_SHADER *Shader, const void *Dxbc, size_t Bytes);
int Lg110BuildSampleShaderRect(LG110_TEXTURE_DRAW *Draw, const LG110_PIXEL_SHADER *Shader,
                               const LG110_PS_SLOTS *Bound, LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                               LG110_GPU_SPAN Source, const LG110_TEXTURE_RECT *Rect);
int Lg110SolidShaderBgra(const LG110_PIXEL_SHADER *Shader, uint32_t *Bgra);
int Lg110BuildSolidShaderRect(LG110_DRAW *Draw, const LG110_PIXEL_SHADER *Shader,
                              LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                              LG110_TILED_LAYOUT Layout, LG110_TEX_BOX Destination);

#ifdef __cplusplus
}
#endif
