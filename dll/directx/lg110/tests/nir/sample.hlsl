/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     External SM4 input for the offline ISA probe
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
cbuffer User : register(b2) { float4 Tint; };
Texture2D Albedo : register(t5);
SamplerState LinearClamp : register(s1);

float4 main(float2 UV : TEXCOORD0) : SV_Target
{
    float4 Color = Albedo.Sample(LinearClamp, UV);
    return saturate(lerp(Color, Color.bgra, UV.y) * Tint);
}

float4 ExplicitLod(float2 UV : TEXCOORD0) : SV_Target
{
    return Albedo.SampleLevel(LinearClamp, UV, 1);
}

float4 ZeroLod(float2 UV : TEXCOORD0) : SV_Target
{
    return Albedo.SampleLevel(LinearClamp, UV, 0);
}

float4 Implicit(float2 UV : TEXCOORD0) : SV_Target
{
    return Albedo.Sample(LinearClamp, UV);
}

float4 DynamicLod(float2 UV : TEXCOORD0) : SV_Target
{
    return Albedo.SampleLevel(LinearClamp, UV, UV.x);
}

float4 OffsetLod(float2 UV : TEXCOORD0) : SV_Target
{
    return Albedo.SampleLevel(LinearClamp, UV, 0, int2(1, -1));
}

float4 Biased(float2 UV : TEXCOORD0) : SV_Target
{
    return Albedo.SampleBias(LinearClamp, UV, 1);
}

cbuffer Table : register(b3) { float4 Rows[4]; };
cbuffer LargeTable : register(b4) { float4 LargeRows[128]; };

float4 Indexed(float2 UV : TEXCOORD0) : SV_Target
{
    return Rows[asuint(UV.x) & 3];
}

float4 WideIndex(float2 UV : TEXCOORD0) : SV_Target
{
    return LargeRows[asuint(UV.x) & 127];
}

float4 TwoBuffers(float2 UV : TEXCOORD0) : SV_Target
{
    return Rows[0] * Tint;
}

float4 BoolToInt(float2 UV : TEXCOORD0) : SV_Target
{
    int x = UV.x < UV.y;
    return asfloat(int4(x, -x, x + 7, x));
}

float4 Unbounded(float2 UV : TEXCOORD0) : SV_Target
{
    return Rows[asuint(UV.x)];
}

float4 DiscardAll(float2 UV : TEXCOORD0) : SV_Target
{
    discard;
    return UV.xyxy;
}

float4 TwoSamples(float2 UV : TEXCOORD0) : SV_Target
{
    return Albedo.Sample(LinearClamp, UV) + Albedo.Sample(LinearClamp, UV.yx);
}

SamplerState Other : register(s2);
float4 TwoPairs(float2 UV : TEXCOORD0) : SV_Target
{
    return Albedo.Sample(LinearClamp, UV) + Albedo.Sample(Other, UV);
}
