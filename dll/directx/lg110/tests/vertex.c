/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SM4 vertex shader translation, input registers and triangle strip evaluation
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "../vertex.h"
#include "input.h"
#include "quad.h"
#include "visual.h"
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("vertex.c:%d: %s\n", __LINE__, #x); return 1; } } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const LG110_PS_SIGNATURE_ENTRY Input = {6, 0, 1, 0, 1, 0};
static const LG110_PS_SIGNATURE_ENTRY Attributes[] = {{0, 0, 15, 0, 3, 0}, {0, 1, 3, 0, 3, 0}};
static const LG110_PS_SIGNATURE_ENTRY Outputs[] =
{
    {1, 0, 15, 0, 3, 0}, {0, 1, 3, 0, 3, 0}, {0, 1, 12, 0, 3, 0}
};

static int Translate(LG110_VERTEX_SHADER *Shader, const void *Code, size_t Bytes)
{
    return Lg110TranslateVertexShader(Shader, Code, Bytes, &Input, 1, Outputs, COUNT(Outputs));
}

static int InputProgram(LG110_VERTEX_SHADER *Shader, const void *Code, size_t Bytes)
{
    return Lg110TranslateVertexShader(Shader, Code, Bytes, Attributes, 2, Outputs, 2);
}

static int InputPrograms(void)
{
    LG110_VERTEX_SHADER Shader, Previous;
    uint32_t Code[COUNT(InputVs) + 1];
    unsigned char Unaligned[sizeof(InputVs) + 1];

    memcpy(Unaligned + 1, InputVs, sizeof(InputVs));
    CHECK(InputProgram(&Shader, Unaligned + 1, sizeof(InputVs)));
    Previous = Shader;
    CHECK(!Translate(&Shader, InputVs, sizeof(InputVs)));
    CHECK(!InputProgram(&Shader, Quad, sizeof(Quad)));
    for (size_t Bytes = 0; Bytes < sizeof(InputVs); ++Bytes)
        CHECK(!InputProgram(&Shader, InputVs, Bytes));
    for (size_t i = 0; i < COUNT(InputVs); ++i)
    {
        memcpy(Code, InputVs, sizeof(InputVs));
        for (unsigned int Bit = 0; Bit < 32; ++Bit)
        {
            Code[i] = InputVs[i] ^ (1u << Bit);
            CHECK(!InputProgram(&Shader, Code, sizeof(InputVs)));
        }
    }
    memcpy(Code, InputVs, sizeof(InputVs));
    Code[18] = 0x00101b46;
    CHECK(!InputProgram(&Shader, Code, sizeof(InputVs)));
    Code[18] = InputVs[18];
    Code[23] = 0x00101516;
    CHECK(!InputProgram(&Shader, Code, sizeof(InputVs)));
    Code[23] = InputVs[23];
    Code[1] = COUNT(Code);
    Code[COUNT(InputVs)] = InputVs[COUNT(InputVs) - 1];
    CHECK(!InputProgram(&Shader, Code, sizeof(Code)));
    CHECK(!memcmp(&Shader, &Previous, sizeof(Shader)));
    return 0;
}

static int InputSignatures(void)
{
    LG110_PS_SIGNATURE_ENTRY In[2], Out[2];
    LG110_VERTEX_SHADER Shader;
    uint32_t Reversed[COUNT(InputVs)];

    CHECK(!Lg110TranslateVertexShader(&Shader, InputVs, sizeof(InputVs), NULL, 2, Outputs, 2));
    CHECK(!Lg110TranslateVertexShader(&Shader, InputVs, sizeof(InputVs), Attributes, 2, NULL, 2));
    CHECK(!Lg110TranslateVertexShader(&Shader, InputVs, sizeof(InputVs), Attributes, 1, Outputs, 2));
    CHECK(!Lg110TranslateVertexShader(&Shader, InputVs, sizeof(InputVs), Attributes, 2, Outputs, 3));
    memcpy(In, Attributes, sizeof(In));
    memcpy(Out, Outputs, sizeof(Out));
    for (unsigned int i = 0; i < 4; ++i)
    {
        LG110_PS_SIGNATURE_ENTRY *Entry = i < 2 ? In + i : Out + (i - 2);
        LG110_PS_SIGNATURE_ENTRY Original = *Entry;
        uint32_t *Fields[] = {&Entry->SystemValue, &Entry->Register, &Entry->Mask, &Entry->Stream,
                              &Entry->MinPrecision, &Entry->RegisterComponentType};
        for (unsigned int j = 0; j < COUNT(Fields); ++j)
        {
            *Fields[j] ^= 1;
            CHECK(!Lg110TranslateVertexShader(&Shader, InputVs, sizeof(InputVs), In, 2, Out, 2));
            *Entry = Original;
        }
        Entry->Register = UINT32_MAX;
        CHECK(!Lg110TranslateVertexShader(&Shader, InputVs, sizeof(InputVs), In, 2, Out, 2));
        *Entry = Original;
    }
    In[0].RegisterComponentType = In[1].RegisterComponentType = 0;
    Out[0].RegisterComponentType = Out[1].RegisterComponentType = 0;
    CHECK(Lg110TranslateVertexShader(&Shader, InputVs, sizeof(InputVs), In, 2, Out, 2));
    CHECK(Shader.HasInputs && Shader.PositionRegister == 0 && Shader.UvRegister == 1);

    memcpy(Reversed, InputVs, sizeof(Reversed));
    Reversed[10] = InputVs[13];
    Reversed[13] = InputVs[10];
    Reversed[19] = 1;
    Reversed[24] = 0;
    CHECK(!InputProgram(&Shader, Reversed, sizeof(Reversed)));
    In[0].Mask = 3;
    In[1].Mask = 15;
    CHECK(!Lg110TranslateVertexShader(&Shader, InputVs, sizeof(InputVs), In, 2, Out, 2));
    CHECK(Lg110TranslateVertexShader(&Shader, Reversed, sizeof(Reversed), In, 2, Out, 2));
    CHECK(Shader.HasInputs && Shader.PositionRegister == 1 && Shader.UvRegister == 0);
    In[0] = Attributes[1];
    In[1] = Attributes[0];
    CHECK(Lg110TranslateVertexShader(&Shader, InputVs, sizeof(InputVs), In, 2, Out, 2));
    CHECK(Shader.PositionRegister == 0 && Shader.UvRegister == 1);
    return 0;
}

static int InputVertices(void)
{
    const LG110_VERTEX Expected = {{-0.75f, 0.5f, 0.25f, 2}, {-0.0f, 1.5f}, {0, 0}};
    const uint32_t Invalid[] = {0x7f800000, 0xff800000, 0x7fc00000};
    LG110_VERTEX_SHADER Shader;
    LG110_VERTEX Vertex, Bad;

    CHECK(InputProgram(&Shader, InputVs, sizeof(InputVs)));
    CHECK(Shader.HasInputs && !Shader.Count && !Shader.ConstantBytes);
    memset(&Vertex, 0xff, sizeof(Vertex));
    CHECK(Lg110EvaluateInputVertex(&Shader, Expected.Position, Expected.Uv, &Vertex));
    CHECK(!memcmp(&Vertex, &Expected, sizeof(Vertex)));
    CHECK(!Lg110EvaluateVertex(&Shader, 0, NULL, 0, &Vertex));
    CHECK(!Lg110EvaluateInputVertex(NULL, Expected.Position, Expected.Uv, &Vertex));
    CHECK(!Lg110EvaluateInputVertex(&Shader, NULL, Expected.Uv, &Vertex));
    CHECK(!Lg110EvaluateInputVertex(&Shader, Expected.Position, NULL, &Vertex));
    CHECK(!Lg110EvaluateInputVertex(&Shader, Expected.Position, Expected.Uv, NULL));
    for (unsigned int i = 0; i < COUNT(Invalid); ++i)
        for (unsigned int Lane = 0; Lane < 6; ++Lane)
        {
            Bad = Expected;
            memcpy(Lane < 4 ? Bad.Position + Lane : Bad.Uv + (Lane - 4), Invalid + i, sizeof(Invalid[i]));
            CHECK(!Lg110EvaluateInputVertex(&Shader, Bad.Position, Bad.Uv, &Vertex));
        }
    Shader.UvRegister = Shader.PositionRegister;
    CHECK(!Lg110EvaluateInputVertex(&Shader, Expected.Position, Expected.Uv, &Vertex));
    CHECK(Translate(&Shader, Quad, sizeof(Quad)) && !Shader.HasInputs);
    CHECK(!Lg110EvaluateInputVertex(&Shader, Expected.Position, Expected.Uv, &Vertex));
    CHECK(!memcmp(&Vertex, &Expected, sizeof(Vertex)));
    return 0;
}

static int Equal(const LG110_VERTEX *A, const LG110_VERTEX *B)
{
    unsigned int i;
    for (i = 0; i < 4; ++i)
        if (A->Position[i] != B->Position[i])
            return 0;
    for (i = 0; i < 2; ++i)
        if (A->Uv[i] != B->Uv[i] || A->ScreenPos[i] != B->ScreenPos[i])
            return 0;
    return 1;
}

static int Strip(void)
{
    const float State[] = {240, 270, 1680, 945, 1920, 1080};
    const LG110_VERTEX Expected[] =
    {
        {{-0.75f,  0.5f,  0, 1}, {0, 0}, { 240, 270}},
        {{ 0.75f,  0.5f,  0, 1}, {1, 0}, {1680, 270}},
        {{-0.75f, -0.75f, 0, 1}, {0, 1}, { 240, 945}},
        {{ 0.75f, -0.75f, 0, 1}, {1, 1}, {1680, 945}}
    };
    unsigned char Code[sizeof(Quad) + 1], Data[sizeof(State) + 1];
    float Full[70 * 4] = {0, 0, 1920, 1080, 1920, 1080};
    LG110_VERTEX_SHADER Shader;
    LG110_VERTEX Vertex;
    unsigned int i;

    memcpy(Code + 1, Quad, sizeof(Quad));
    memcpy(Data + 1, State, sizeof(State));
    CHECK(Translate(&Shader, Code + 1, sizeof(Quad)));
    CHECK(Shader.ConstantBytes == sizeof(State));
    memset(Code, 0, sizeof(Code));
    for (i = 0; i < COUNT(Expected); ++i)
    {
        CHECK(Lg110EvaluateVertex(&Shader, i, Data + 1, sizeof(State), &Vertex));
        CHECK(Equal(&Vertex, &Expected[i]));
    }
    CHECK(Lg110EvaluateVertex(&Shader, 3, Full, sizeof(Full), &Vertex));
    CHECK(Vertex.Position[0] == 1 && Vertex.Position[1] == -1);
    CHECK(Vertex.ScreenPos[0] == 1920 && Vertex.ScreenPos[1] == 1080);
    Full[0] = -12.5f;
    Full[1] = 3.25f;
    CHECK(Lg110EvaluateVertex(&Shader, 0, Full, sizeof(Full), &Vertex));
    CHECK(Vertex.ScreenPos[0] == -12.5f && Vertex.ScreenPos[1] == 3.25f);
    return 0;
}

static int LayerStrip(void)
{
    float State[18 * 4] = {240, 270, 1680, 945, 1920, 1080, 0, 0, 640, 320};
    static const uint32_t Fallback[] = {0xbf800000, 0x80000000, 0x00000001, 0x7fc00000};
    float *Origin = State + 68;
    LG110_VERTEX_SHADER Base, Shader;
    LG110_VERTEX Vertex, Expected;
    unsigned int i;

    CHECK(Translate(&Base, Quad, sizeof(Quad)));
    CHECK(Translate(&Shader, Layer, sizeof(Layer)));
    CHECK(Shader.ConstantBytes == sizeof(State));
    for (i = 0; i < 4; ++i)
    {
        CHECK(Lg110EvaluateVertex(&Base, i, State, sizeof(State), &Expected));
        CHECK(Lg110EvaluateVertex(&Shader, i, State, sizeof(State), &Vertex));
        CHECK(Equal(&Vertex, &Expected));
    }
    Origin[0] = 128;
    Origin[1] = 64;
    Origin[2] = 1024;
    Origin[3] = 512;
    for (i = 0; i < 4; ++i)
    {
        CHECK(Lg110EvaluateVertex(&Base, i, State, sizeof(State), &Expected));
        Expected.Uv[0] = (i & 1) ? 0.75f : 0.125f;
        Expected.Uv[1] = (i & 2) ? 0.75f : 0.125f;
        CHECK(Lg110EvaluateVertex(&Shader, i, State, sizeof(State), &Vertex));
        CHECK(Equal(&Vertex, &Expected));
    }
    CHECK(!Lg110EvaluateVertex(&Shader, 0, State, sizeof(State) - 1, &Vertex));
    Origin[3] = 0;
    CHECK(!Lg110EvaluateVertex(&Shader, 0, State, sizeof(State), &Vertex));
    CHECK(Equal(&Vertex, &Expected));
    for (i = 0; i < COUNT(Fallback); ++i)
    {
        memcpy(Origin + 2, Fallback + i, sizeof(*Fallback));
        CHECK(Lg110EvaluateVertex(&Shader, 1, State, sizeof(State), &Vertex));
        CHECK(Vertex.Uv[0] == 1 && Vertex.Uv[1] == 0);
    }
    Origin[2] = 0;
    State[4] = 0;
    CHECK(!Lg110EvaluateVertex(&Shader, 0, State, sizeof(State), &Vertex));
    return 0;
}

static int LayerInstructions(void)
{
    static const struct { unsigned int Offset; uint32_t Word; } Invalid[] =
    {
        {5, 17}, {167, 0x07000031}, {174, 70}, {191, 0x08000037}, {191, 0x0a000037},
        {194, 0x00100556}, {195, 4}, {197, 4}, {198, 0x00900046}, {199, 4}
    };
    float State[18 * 4] = {0, 0, 1920, 1080, 1920, 1080, 0, 0, 640, 320};
    uint32_t Program[COUNT(Layer)];
    LG110_VERTEX_SHADER Shader;
    LG110_VERTEX Vertex;
    unsigned int i;

    for (i = 0; i < COUNT(Invalid); ++i)
    {
        memcpy(Program, Layer, sizeof(Program));
        Program[Invalid[i].Offset] = Invalid[i].Word;
        CHECK(!Translate(&Shader, Program, sizeof(Program)));
    }
    State[70] = 1024;
    State[71] = 512;
    memcpy(Program, Layer, sizeof(Program));
    Program[171] = 0x44800000;
    CHECK(Translate(&Shader, Program, sizeof(Program)));
    CHECK(Lg110EvaluateVertex(&Shader, 3, State, sizeof(State), &Vertex));
    CHECK(Vertex.Uv[0] == 1 && Vertex.Uv[1] == 1);
    State[69] = 64;
    Program[194] = 0x00100046;
    Program[195] = 0;
    CHECK(Translate(&Shader, Program, sizeof(Program)));
    CHECK(Lg110EvaluateVertex(&Shader, 1, State, sizeof(State), &Vertex));
    CHECK(Vertex.Uv[0] == 0.625f && Vertex.Uv[1] == 0);
    Shader.Values[Shader.Outputs[1][0]].Data = UINT32_MAX;
    CHECK(!Lg110EvaluateVertex(&Shader, 1, State, sizeof(State), &Vertex));
    return 0;
}

static int VisualStrip(void)
{
    float State[56 * 4] = {0, 0, 0, 0, 1920, 1080, 0, 0, 480, 270};
    float *World = State + 208;
    const LG110_VERTEX Expected[] =
    {
        {{-0.75f,  0.5f, 0, 1}, {0, 0}, { 260, 260}},
        {{ 0.25f,  0.5f, 0, 1}, {1, 0}, {1220, 260}},
        {{-0.75f, -0.5f, 0, 1}, {0, 1}, { 260, 800}},
        {{ 0.25f, -0.5f, 0, 1}, {1, 1}, {1220, 800}}
    };
    LG110_VERTEX_SHADER Shader;
    LG110_VERTEX Vertex;
    unsigned int i;

    State[16] = 20;
    State[17] = -10;
    World[0] = World[5] = 2;
    World[10] = World[15] = 1;
    World[12] = 240;
    World[13] = 270;
    CHECK(Translate(&Shader, Visual, sizeof(Visual)));
    CHECK(Shader.ConstantBytes == sizeof(State));
    CHECK(!Lg110EvaluateVertex(&Shader, 0, State, sizeof(State) - 1, &Vertex));
    for (i = 0; i < COUNT(Expected); ++i)
    {
        CHECK(Lg110EvaluateVertex(&Shader, i, State, sizeof(State), &Vertex));
        CHECK(Equal(&Vertex, &Expected[i]));
    }
    World[0] = 1;
    World[5] = 0.5f;
    CHECK(Lg110EvaluateVertex(&Shader, 3, State, sizeof(State), &Vertex));
    CHECK(Vertex.Position[0] == -0.25f && Vertex.Position[1] == 0.25f);
    World[1] = 0.5f;
    World[4] = -1;
    CHECK(Lg110EvaluateVertex(&Shader, 3, State, sizeof(State), &Vertex));
    CHECK(Vertex.ScreenPos[0] == 470 && Vertex.ScreenPos[1] == 635);
    World[0] = World[5] = 0;
    World[1] = 1;
    CHECK(Lg110EvaluateVertex(&Shader, 1, State, sizeof(State), &Vertex));
    CHECK(Vertex.ScreenPos[0] == 260 && Vertex.ScreenPos[1] == 740);
    return 0;
}

static int VisualProjection(void)
{
    float State[56 * 4] = {0, 0, 0, 0, 1024, 512, 0, 0, 512, 256};
    float *World = State + 208;
    LG110_VERTEX_SHADER Shader;
    LG110_VERTEX Vertex;
    uint32_t Program[COUNT(Visual)];
    static const struct { unsigned int Offset; uint32_t Word; } Invalid[] =
    {
        {5, 55}, {21, 2}, {252, 70}, {273, 0x07000031}, {279, 0x80000081},
        {279, 0x82}, {280, 3}, {288, 0x08000037}, {382, 0}
    };
    unsigned int i;

    CHECK(Translate(&Shader, Visual, sizeof(Visual)));
    World[0] = World[5] = World[15] = 1;
    World[3] = 1.0f / 512;
    CHECK(Lg110EvaluateVertex(&Shader, 2, State, sizeof(State), &Vertex));
    CHECK(Vertex.Position[3] == 1 && Vertex.ScreenPos[1] == 256);
    CHECK(Lg110EvaluateVertex(&Shader, 3, State, sizeof(State), &Vertex));
    CHECK(Vertex.Position[3] == 2 && Vertex.Position[0] == -1 && Vertex.Position[1] == 1);
    CHECK(Vertex.ScreenPos[0] == 256 && Vertex.ScreenPos[1] == 128);
    World[3] = 0;
    World[15] = -2;
    CHECK(Lg110EvaluateVertex(&Shader, 3, State, sizeof(State), &Vertex));
    CHECK(Vertex.Position[3] == -2 && Vertex.Position[0] == 3 && Vertex.Position[1] == -3);
    CHECK(Vertex.ScreenPos[0] == -256 && Vertex.ScreenPos[1] == -128);
    memcpy(Program, Visual, sizeof(Program));
    Program[277] = 0x40800000;
    CHECK(Translate(&Shader, Program, sizeof(Program)));
    CHECK(Lg110EvaluateVertex(&Shader, 3, State, sizeof(State), &Vertex));
    CHECK(Vertex.ScreenPos[0] == 512 && Vertex.ScreenPos[1] == 256);
    CHECK(Translate(&Shader, Visual, sizeof(Visual)));
    World[15] = 1e-5f;
    CHECK(Lg110EvaluateVertex(&Shader, 3, State, sizeof(State), &Vertex));
    CHECK(Vertex.ScreenPos[0] == 512 && Vertex.ScreenPos[1] == 256);
    World[15] = 0;
    CHECK(Lg110EvaluateVertex(&Shader, 3, State, sizeof(State), &Vertex));
    CHECK(Vertex.ScreenPos[0] == 512 && Vertex.ScreenPos[1] == 256);
    CHECK(Vertex.Position[0] == 0 && Vertex.Position[1] == 0 && Vertex.Position[3] == 0);
    for (i = 0; i < COUNT(Invalid); ++i)
    {
        memcpy(Program, Visual, sizeof(Visual));
        Program[Invalid[i].Offset] = Invalid[i].Word;
        CHECK(!Translate(&Shader, Program, sizeof(Program)));
    }
    return 0;
}

static int Signatures(void)
{
    LG110_VERTEX_SHADER Shader;
    LG110_PS_SIGNATURE_ENTRY In = Input, Out[3];
    unsigned int i;

    memcpy(Out, Outputs, sizeof(Out));
    In.RegisterComponentType = 0;
    for (i = 0; i < COUNT(Out); ++i)
        Out[i].RegisterComponentType = 0;
    CHECK(Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), &In, 1, Out, 3));
    CHECK(Lg110TranslateVertexShader(&Shader, Visual, sizeof(Visual), &In, 1, Out, 3));
    CHECK(!Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), NULL, 1, Out, 3));
    CHECK(!Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), &In, 0, Out, 3));
    CHECK(!Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), &In, 1, NULL, 3));
    CHECK(!Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), &In, 1, Out, 2));
    In.RegisterComponentType = 3;
    CHECK(!Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), &In, 1, Out, 3));
    In = Input;
    In.SystemValue = 0;
    CHECK(!Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), &In, 1, Out, 3));
    Out[2].Register = 2;
    CHECK(!Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), &Input, 1, Out, 3));
    Out[2].Register = 1;
    Out[2].Mask = 3;
    CHECK(!Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), &Input, 1, Out, 3));
    Out[2].Mask = 12;
    Out[0].SystemValue = 0;
    CHECK(!Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), &Input, 1, Out, 3));
    Out[0] = Outputs[0];
    Out[1].RegisterComponentType = 1;
    CHECK(!Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), &Input, 1, Out, 3));
    Out[1] = Outputs[1];
    Out[1].Stream = 1;
    CHECK(!Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), &Input, 1, Out, 3));
    Out[1] = Outputs[1];
    Out[1].MinPrecision = 1;
    CHECK(!Lg110TranslateVertexShader(&Shader, Quad, sizeof(Quad), &Input, 1, Out, 3));
    return 0;
}

static int Programs(void)
{
    static const struct { unsigned int Offset; uint32_t Word; } Invalid[] =
    {
        {0, 0x40}, {0, 0x10041}, {1, 144}, {2, 0x04000859}, {4, 1}, {5, 1}, {5, 4097},
        {9, 6}, {14, 0x102032}, {19, 0}, {21, 1}, {21, UINT32_MAX}, {22, 1},
        {22, 0x07002001}, {22, 0x0700003e}, {22, 0xff000001}, {23, 0x00100002},
        {25, 0x00101556}, {25, 0x00100006}, {26, 1}, {61, 0x09000000},
        {64, 0x00a08e06}, {68, 0x101}, {69, 1}, {70, 70}, {93, UINT32_MAX},
        {94, 0x09000038}, {129, 0x06000036}, {130, 0x00102072}, {136, 2},
        {140, 0x00102032}, {144, 0x0200003e}
    };
    uint32_t Program[COUNT(Quad) + 1];
    LG110_VERTEX_SHADER Shader, Previous;
    LG110_VERTEX Vertex;
    float State[] = {0, 0, 16, 8, 16, 8};
    unsigned int i;

    CHECK(!Translate(NULL, Quad, sizeof(Quad)));
    CHECK(!Translate(&Shader, NULL, sizeof(Quad)));
    CHECK(Translate(&Shader, Quad, sizeof(Quad)));
    Previous = Shader;
    for (size_t Bytes = sizeof(Quad); Bytes > 0; --Bytes)
        CHECK(!Translate(&Shader, Quad, Bytes - 1));
    memcpy(Program, Quad, sizeof(Quad));
    for (i = 2; i < COUNT(Quad); ++i)
    {
        Program[1] = i;
        CHECK(!Translate(&Shader, Program, i * sizeof(*Program)));
    }
    Program[1] = COUNT(Program);
    Program[COUNT(Quad)] = Quad[COUNT(Quad) - 1];
    CHECK(!Translate(&Shader, Program, sizeof(Program)));
    for (i = 0; i < COUNT(Invalid); ++i)
    {
        memcpy(Program, Quad, sizeof(Quad));
        Program[Invalid[i].Offset] = Invalid[i].Word;
        CHECK(!Translate(&Shader, Program, sizeof(Quad)));
    }
    CHECK(!memcmp(&Previous, &Shader, sizeof(Shader)));
    memcpy(Program, Quad, sizeof(Quad));
    Program[100] = 0x3f800000;
    CHECK(Translate(&Shader, Program, sizeof(Quad)));
    CHECK(Lg110EvaluateVertex(&Shader, 3, State, sizeof(State), &Vertex));
    CHECK(Vertex.Position[0] == 0 && Vertex.Position[1] == -1);
    return 0;
}

static int Limits(void)
{
    LG110_VERTEX_SHADER Shader;
    LG110_VERTEX Vertex;
    float State[] = {0, 0, 16, 8, 16, 8};
    uint32_t Program[513] = {0};
    size_t Offset = COUNT(Quad) - 1;

    memcpy(Program, Quad, sizeof(Quad));
    CHECK(!Translate(&Shader, Program, sizeof(Program)));
    Program[5] = 4096;
    Program[93] = 4095;
    CHECK(Translate(&Shader, Program, sizeof(Quad)));
    CHECK(Shader.ConstantBytes == 65528);
    CHECK(!Lg110EvaluateVertex(&Shader, 0, State, sizeof(State), &Vertex));
    Program[93] = 4096;
    CHECK(!Translate(&Shader, Program, sizeof(Quad)));
    memcpy(Program, Quad, sizeof(Quad));
    while (Offset + 10 < COUNT(Program))
    {
        memcpy(Program + Offset, Quad + 94, 10 * sizeof(*Program));
        Offset += 10;
    }
    Program[Offset] = Quad[COUNT(Quad) - 1];
    Program[1] = (uint32_t)Offset + 1;
    CHECK(!Translate(&Shader, Program, (Offset + 1) * sizeof(*Program)));
    return 0;
}

static int EvaluationErrors(void)
{
    float State[] = {0, 0, 16, 8, 16, 8};
    LG110_VERTEX_SHADER Shader;
    LG110_VERTEX Vertex, Previous;
    uint32_t Bits = 0x7fc00000;

    CHECK(Translate(&Shader, Quad, sizeof(Quad)));
    CHECK(Lg110EvaluateVertex(&Shader, 0, State, sizeof(State), &Previous));
    Vertex = Previous;
    CHECK(!Lg110EvaluateVertex(NULL, 1, State, sizeof(State), &Vertex));
    CHECK(!Lg110EvaluateVertex(&Shader, 1, NULL, sizeof(State), &Vertex));
    CHECK(!Lg110EvaluateVertex(&Shader, 1, State, sizeof(State), NULL));
    CHECK(!Lg110EvaluateVertex(&Shader, 1, State, sizeof(State) - 1, &Vertex));
    State[4] = 0;
    CHECK(!Lg110EvaluateVertex(&Shader, 1, State, sizeof(State), &Vertex));
    State[4] = 16;
    memcpy(State, &Bits, 4);
    CHECK(!Lg110EvaluateVertex(&Shader, 1, State, sizeof(State), &Vertex));
    State[0] = 0;
    Shader.Outputs[1][3] = 255;
    CHECK(!Lg110EvaluateVertex(&Shader, 1, State, sizeof(State), &Vertex));
    Shader.Count = UINT32_MAX;
    CHECK(!Lg110EvaluateVertex(&Shader, 1, State, sizeof(State), &Vertex));
    CHECK(Equal(&Vertex, &Previous));
    return 0;
}

int main(void)
{
    CHECK(!InputPrograms());
    CHECK(!InputSignatures());
    CHECK(!InputVertices());
    CHECK(!Strip());
    CHECK(!LayerStrip());
    CHECK(!LayerInstructions());
    CHECK(!VisualStrip());
    CHECK(!VisualProjection());
    CHECK(!Signatures());
    CHECK(!Programs());
    CHECK(!Limits());
    CHECK(!EvaluationErrors());
    puts("LG110 input pass-through, QuadVS, LayerVS and VisualVS tests passed");
    return 0;
}
