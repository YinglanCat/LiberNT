/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Translate SM4 vertex ID programs and input pass-through shaders
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "vertex.h"
#include "../../../sdk/include/ddk/d3d10tokenizedprogramformat.hpp"
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define OP(Name, Length) (D3D10_SB_OPCODE_##Name | ((Length) << D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH_SHIFT))
#define TYPE(Name) (D3D10_SB_OPERAND_TYPE_##Name << D3D10_SB_OPERAND_TYPE_SHIFT)
#define REG(Name) (TYPE(Name) | (D3D10_SB_OPERAND_INDEX_1D << D3D10_SB_OPERAND_INDEX_DIMENSION_SHIFT))
#define BUFFER (TYPE(CONSTANT_BUFFER) | (D3D10_SB_OPERAND_INDEX_2D << D3D10_SB_OPERAND_INDEX_DIMENSION_SHIFT))
#define MASK(Bits) (D3D10_SB_OPERAND_4_COMPONENT | ((Bits) << D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT))
#define SWIZZLE(Bits) (D3D10_SB_OPERAND_4_COMPONENT | (D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE << \
                       D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE_SHIFT) | \
                       ((Bits) << D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SHIFT))
#define MODIFIER(Name) (D3D10_SB_EXTENDED_OPERAND_MODIFIER | \
                        (D3D10_SB_OPERAND_MODIFIER_##Name << D3D10_SB_OPERAND_MODIFIER_SHIFT))

enum { VertexIdValue = 1, Literal = D3D10_SB_OPCODE_TYPE_MASK + 1, Constant, Negate, Absolute };

typedef struct _VS_CONTEXT
{
    LG110_VERTEX_SHADER Shader;
    uint8_t Temps[8][4];
    uint32_t TempCount, ConstantCount;
} VS_CONTEXT;

static int Entry(const LG110_PS_SIGNATURE_ENTRY *Signature, uint32_t Name, uint32_t Register,
                 uint32_t Mask, uint32_t Type)
{
    return Signature->SystemValue == Name && Signature->Register == Register && Signature->Mask == Mask &&
           !Signature->Stream && !Signature->MinPrecision &&
           (Signature->RegisterComponentType == D3D10_SB_REGISTER_COMPONENT_UNKNOWN ||
            Signature->RegisterComponentType == Type);
}

static int Signatures(const LG110_PS_SIGNATURE_ENTRY *Inputs, size_t InputCount,
                      const LG110_PS_SIGNATURE_ENTRY *Outputs, size_t OutputCount)
{
    return InputCount == 1 && OutputCount == 3 &&
           Entry(Inputs, D3D10_SB_NAME_VERTEX_ID, 0, 1, D3D10_SB_REGISTER_COMPONENT_UINT32) &&
           Entry(Outputs, D3D10_SB_NAME_POSITION, 0, 15, D3D10_SB_REGISTER_COMPONENT_FLOAT32) &&
           Entry(Outputs + 1, D3D10_SB_NAME_UNDEFINED, 1, 3, D3D10_SB_REGISTER_COMPONENT_FLOAT32) &&
           Entry(Outputs + 2, D3D10_SB_NAME_UNDEFINED, 1, 12, D3D10_SB_REGISTER_COMPONENT_FLOAT32);
}

static int PositionOnly(LG110_VERTEX_SHADER *Shader, const uint32_t *Words, size_t Count,
                        const LG110_PS_SIGNATURE_ENTRY *Input, const LG110_PS_SIGNATURE_ENTRY *Output)
{
    const uint32_t Register = Input->Register;
    const uint32_t In[] = {OP(DCL_INPUT, 3), REG(INPUT) | MASK(15), Register};
    const uint32_t Out[] = {OP(DCL_OUTPUT_SIV, 4), REG(OUTPUT) | MASK(15), 0, D3D10_SB_NAME_POSITION};
    const uint32_t Body[] = {
        OP(MOV, 5), REG(OUTPUT) | MASK(15), 0, REG(INPUT) | SWIZZLE(0xe4), Register, OP(RET, 1)
    };
    if (Register >= 32 || !Entry(Input, D3D10_SB_NAME_UNDEFINED, Register, 15, D3D10_SB_REGISTER_COMPONENT_FLOAT32) ||
        !Entry(Output, D3D10_SB_NAME_POSITION, 0, 15, D3D10_SB_REGISTER_COMPONENT_FLOAT32) ||
        Count != COUNT(In) + COUNT(Out) + COUNT(Body) ||
        ((memcmp(Words, In, sizeof(In)) || memcmp(Words + COUNT(In), Out, sizeof(Out))) &&
         (memcmp(Words, Out, sizeof(Out)) || memcmp(Words + COUNT(Out), In, sizeof(In)))) ||
        memcmp(Words + COUNT(In) + COUNT(Out), Body, sizeof(Body)))
        return 0;
    memset(Shader, 0, sizeof(*Shader));
    Shader->PositionRegister = (uint8_t)Register;
    Shader->UvRegister = UINT8_MAX;
    Shader->HasInputs = 1;
    return 1;
}

static int PassThrough(LG110_VERTEX_SHADER *Shader, const uint32_t *Words, size_t Count,
                       const LG110_PS_SIGNATURE_ENTRY *Inputs, const LG110_PS_SIGNATURE_ENTRY *Outputs)
{
    unsigned int PosIndex = Inputs[0].Mask == 15 ? 0 : 1;
    uint32_t Position = Inputs[PosIndex].Register, Uv = Inputs[1 - PosIndex].Register;
    if (Position > 1 || Uv != 1 - Position ||
        !Entry(Inputs + PosIndex, D3D10_SB_NAME_UNDEFINED, Position, 15, D3D10_SB_REGISTER_COMPONENT_FLOAT32) ||
        !Entry(Inputs + (1 - PosIndex), D3D10_SB_NAME_UNDEFINED, Uv, 3, D3D10_SB_REGISTER_COMPONENT_FLOAT32) ||
        !Entry(Outputs, D3D10_SB_NAME_POSITION, 0, 15, D3D10_SB_REGISTER_COMPONENT_FLOAT32) ||
        !Entry(Outputs + 1, D3D10_SB_NAME_UNDEFINED, 1, 3, D3D10_SB_REGISTER_COMPONENT_FLOAT32))
        return 0;

    const uint32_t Body[] =
    {
        OP(DCL_OUTPUT_SIV, 4), REG(OUTPUT) | MASK(15), 0, D3D10_SB_NAME_POSITION,
        OP(DCL_OUTPUT, 3), REG(OUTPUT) | MASK(3), 1,
        OP(DCL_INPUT, 3), REG(INPUT) | MASK(Position == 0 ? 15 : 3), 0,
        OP(DCL_INPUT, 3), REG(INPUT) | MASK(Position == 1 ? 15 : 3), 1,
        OP(MOV, 5), REG(OUTPUT) | MASK(15), 0, REG(INPUT) | SWIZZLE(0xe4), Position,
        OP(MOV, 5), REG(OUTPUT) | MASK(3), 1, REG(INPUT) | SWIZZLE(0x04), Uv,
        OP(RET, 1)
    };

    if (Count != COUNT(Body) || memcmp(Words, Body, sizeof(Body)))
        return 0;
    memset(Shader, 0, sizeof(*Shader));
    Shader->PositionRegister = (uint8_t)Position;
    Shader->UvRegister = (uint8_t)Uv;
    Shader->HasInputs = 1;
    return 1;
}

static uint8_t Emit(VS_CONTEXT *Context, uint16_t Op, uint8_t A, uint8_t B, uint32_t Data)
{
    LG110_VERTEX_SHADER *Shader = &Context->Shader;
    LG110_VS_VALUE Value = {Op, A, B, Data};
    if (Shader->Count >= COUNT(Shader->Values))
        return 0;
    Shader->Values[Shader->Count] = Value;
    return (uint8_t)Shader->Count++;
}

static int Source(VS_CONTEXT *Context, const uint32_t **Cursor, const uint32_t *End,
                  uint32_t Mask, int AllowModifier, uint8_t Values[4])
{
    const uint32_t *Next = *Cursor;
    uint32_t Token, Kind, Index = 0, Width = 1, Lane;
    uint16_t Modifier = 0;

    if (Next == End)
        return 0;
    Token = *Next++;
    if (DECODE_IS_D3D10_SB_OPERAND_EXTENDED(Token))
    {
        if (!AllowModifier || Next == End)
            return 0;
        if (*Next == MODIFIER(NEG))
            Modifier = Negate;
        else if (*Next == MODIFIER(ABS))
            Modifier = Absolute;
        else
            return 0;
        ++Next;
        Token &= ~D3D10_SB_OPERAND_EXTENDED_MASK;
    }
    Kind = Token & ~(0xffu << D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SHIFT);
    if (Token == (TYPE(IMMEDIATE32) | D3D10_SB_OPERAND_1_COMPONENT) ||
        Token == (TYPE(IMMEDIATE32) | D3D10_SB_OPERAND_4_COMPONENT))
    {
        Width = Token == (TYPE(IMMEDIATE32) | D3D10_SB_OPERAND_1_COMPONENT) ? 1 : 4;
        if ((size_t)(End - Next) < Width)
            return 0;
    }
    else if (Kind == (BUFFER | SWIZZLE(0)))
    {
        if (End - Next < 2 || Next[0] || Next[1] >= Context->ConstantCount)
            return 0;
        Index = Next[1];
        Width = 2;
    }
    else if (Kind == (REG(TEMP) | SWIZZLE(0)) || Kind == (REG(INPUT) | SWIZZLE(0)))
    {
        if (Next == End || *Next >= (Kind == (REG(TEMP) | SWIZZLE(0)) ? Context->TempCount : 1))
            return 0;
        Index = *Next;
    }
    else
        return 0;

    for (Lane = 0; Lane < 4; ++Lane)
    {
        uint32_t Component = DECODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SOURCE(Token, Lane);
        uint8_t Id;
        if (!(Mask & (1u << Lane)))
            continue;
        if (Kind == (REG(INPUT) | SWIZZLE(0)))
            Id = Component ? 0 : VertexIdValue;
        else if (Kind == (REG(TEMP) | SWIZZLE(0)))
            Id = Context->Temps[Index][Component];
        else if (Kind == (BUFFER | SWIZZLE(0)))
        {
            uint32_t Offset = Index * 16 + Component * 4;
            if (Context->Shader.ConstantBytes < Offset + 4)
                Context->Shader.ConstantBytes = Offset + 4;
            Id = Emit(Context, Constant, 0, 0, Offset);
        }
        else
            Id = Emit(Context, Literal, 0, 0, Next[Width == 1 ? 0 : Lane]);
        if (Id && Modifier)
            Id = Emit(Context, Modifier, Id, 0, 0);
        if (!Id)
            return 0;
        Values[Lane] = Id;
    }
    *Cursor = Next + Width;
    return 1;
}

static int Instruction(VS_CONTEXT *Context, const uint32_t *Words, uint32_t Length)
{
    const uint32_t *Next, *End = Words + Length;
    uint32_t Op = DECODE_D3D10_SB_OPCODE_TYPE(Words[0]);
    uint32_t Mask, Lane;
    uint8_t A[4] = {0}, B[4] = {0}, C[4] = {0}, *Dest;
    int FloatOp = Op == D3D10_SB_OPCODE_ADD || Op == D3D10_SB_OPCODE_MUL ||
                  Op == D3D10_SB_OPCODE_DIV || Op == D3D10_SB_OPCODE_LT;
    int Select = Op == D3D10_SB_OPCODE_MOVC;
    int Unary = Op == D3D10_SB_OPCODE_MOV || Op == D3D10_SB_OPCODE_UTOF;

    if (Length < 4 || Words[0] != (Op | (Length << D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH_SHIFT)) ||
        (!FloatOp && !Unary && !Select && Op != D3D10_SB_OPCODE_AND && Op != D3D10_SB_OPCODE_USHR))
        return 0;
    Mask = DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(Words[1]) >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;
    if (!Mask)
        return 0;
    if (Words[1] == (REG(TEMP) | MASK(Mask)) && Words[2] < Context->TempCount)
        Dest = Context->Temps[Words[2]];
    else if (Words[1] == (REG(OUTPUT) | MASK(Mask)) && Words[2] < COUNT(Context->Shader.Outputs))
        Dest = Context->Shader.Outputs[Words[2]];
    else
        return 0;

    Next = Words + 3;
    if (!Source(Context, &Next, End, Mask, FloatOp, A) ||
        (!Unary && !Source(Context, &Next, End, Mask, FloatOp || Select, B)) ||
        (Select && !Source(Context, &Next, End, Mask, 1, C)) || Next != End)
        return 0;
    for (Lane = 0; Lane < 4; ++Lane)
    {
        if (!(Mask & (1u << Lane)))
            continue;
        Dest[Lane] = Op == D3D10_SB_OPCODE_MOV ? A[Lane] : Emit(Context, (uint16_t)Op, A[Lane], B[Lane], C[Lane]);
        if (!Dest[Lane])
            return 0;
    }
    return 1;
}

int Lg110TranslateVertexShader(LG110_VERTEX_SHADER *Shader, const void *Tokens, size_t TokenBytes,
                               const LG110_PS_SIGNATURE_ENTRY *Inputs, size_t InputCount,
                               const LG110_PS_SIGNATURE_ENTRY *Outputs, size_t OutputCount)
{
    static const uint32_t Declarations[] =
    {
        OP(DCL_OUTPUT_SIV, 4), REG(OUTPUT) | MASK(15), 0, D3D10_SB_NAME_POSITION,
        OP(DCL_OUTPUT, 3), REG(OUTPUT) | MASK(3), 1,
        OP(DCL_OUTPUT, 3), REG(OUTPUT) | MASK(12), 1,
        OP(DCL_INPUT_SGV, 4), REG(INPUT) | MASK(1), 0, D3D10_SB_NAME_VERTEX_ID,
        OP(DCL_TEMPS, 2)
    };
    VS_CONTEXT Context = {0};
    uint32_t Words[512];
    size_t Offset = 6 + COUNT(Declarations), Count = TokenBytes / 4;
    unsigned int Lane;

    if (!Shader || !Tokens || !Inputs || !Outputs || TokenBytes % 4 || Count < 2 || Count > COUNT(Words))
        return 0;
    memcpy(Words, Tokens, TokenBytes);
    if (Words[0] != ((D3D10_SB_VERTEX_SHADER << D3D10_SB_TOKENIZED_PROGRAM_TYPE_SHIFT) |
                     (4 << D3D10_SB_TOKENIZED_PROGRAM_MAJOR_VERSION_SHIFT)) || Words[1] != Count)
        return 0;
    if (InputCount == 1 && OutputCount == 1)
        return PositionOnly(Shader, Words + 2, Count - 2, Inputs, Outputs);
    if (InputCount == 2 && OutputCount == 2)
        return PassThrough(Shader, Words + 2, Count - 2, Inputs, Outputs);
    if (Count < Offset + 2 || !Signatures(Inputs, InputCount, Outputs, OutputCount) ||
        Words[2] != OP(DCL_CONSTANT_BUFFER, 4) || Words[3] != (BUFFER | SWIZZLE(0xe4)) || Words[4] ||
        !Words[5] || Words[5] > 4096 || memcmp(Words + 6, Declarations, sizeof(Declarations)) != 0)
        return 0;
    Context.ConstantCount = Words[5];
    Context.TempCount = Words[Offset++];
    if (!Context.TempCount || Context.TempCount > COUNT(Context.Temps))
        return 0;
    Context.Shader.Count = VertexIdValue + 1;
    while (Offset < Count - 1)
    {
        uint32_t Length = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(Words[Offset]);
        if (Length > Count - 1 - Offset || !Instruction(&Context, Words + Offset, Length))
            return 0;
        Offset += Length;
    }
    if (Words[Offset] != OP(RET, 1))
        return 0;
    for (Lane = 0; Lane < 4; ++Lane)
        if (!Context.Shader.Outputs[0][Lane] || !Context.Shader.Outputs[1][Lane])
            return 0;
    *Shader = Context.Shader;
    return 1;
}

static int Finite(uint32_t Bits)
{
    return (Bits & 0x7f800000u) != 0x7f800000u;
}

int Lg110EvaluateInputVertex(const LG110_VERTEX_SHADER *Shader, const float Position[4],
                             const float Uv[2], LG110_VERTEX *Vertex)
{
    uint32_t Values[6];
    if (!Shader || !Position || !Uv || !Vertex || Shader->HasInputs != 1 || Shader->Count ||
        Shader->ConstantBytes || Shader->PositionRegister >= 32 ||
        (Shader->UvRegister != UINT8_MAX && (Shader->PositionRegister > 1 || Shader->UvRegister != 1 - Shader->PositionRegister)))
        return 0;
    memcpy(Values, Position, sizeof(Vertex->Position));
    memcpy(Values + 4, Uv, sizeof(Vertex->Uv));
    for (unsigned int i = 0; i < COUNT(Values); ++i)
        if (!Finite(Values[i]))
            return 0;
    memcpy(Vertex->Position, Values, sizeof(Vertex->Position));
    memcpy(Vertex->Uv, Values + 4, sizeof(Vertex->Uv));
    Vertex->ScreenPos[0] = Vertex->ScreenPos[1] = 0;
    return 1;
}

static int Evaluate(const LG110_VS_VALUE *Value, uint32_t A, uint32_t B,
                    const unsigned char *Constants, uint32_t Bytes, uint32_t *Bits)
{
    float X, Y, Result;
    switch (Value->Op)
    {
        case Literal:
            *Bits = Value->Data;
            return 1;
        case Constant:
            if (!Constants || Bytes < 4 || Value->Data > Bytes - 4)
                return 0;
            memcpy(Bits, Constants + Value->Data, 4);
            return 1;
        case Absolute:
            *Bits = A & 0x7fffffffu;
            return 1;
        case Negate:
            *Bits = A ^ 0x80000000u;
            return 1;
        case D3D10_SB_OPCODE_AND:
            *Bits = A & B;
            return 1;
        case D3D10_SB_OPCODE_USHR:
            if (B >= 32)
                return 0;
            *Bits = A >> B;
            return 1;
        case D3D10_SB_OPCODE_LT:
            if ((A & 0x7fffffffu) > 0x7f800000u || (B & 0x7fffffffu) > 0x7f800000u)
            {
                *Bits = 0;
                return 1;
            }
            memcpy(&X, &A, 4);
            memcpy(&Y, &B, 4);
            if (!(A & 0x7f800000u))
                X = 0;
            if (!(B & 0x7f800000u))
                Y = 0;
            *Bits = X < Y ? UINT32_MAX : 0;
            return 1;
        case D3D10_SB_OPCODE_UTOF:
            Result = (float)A;
            break;
        default:
            if (!Finite(A) || !Finite(B))
                return 0;
            memcpy(&X, &A, 4);
            memcpy(&Y, &B, 4);
            if (Value->Op == D3D10_SB_OPCODE_ADD)
                Result = X + Y;
            else if (Value->Op == D3D10_SB_OPCODE_MUL)
                Result = X * Y;
            else if (Value->Op == D3D10_SB_OPCODE_DIV && Y != 0)
                Result = X / Y;
            else
                return 0;
            break;
    }
    memcpy(Bits, &Result, 4);
    return Finite(*Bits);
}

int Lg110EvaluateVertex(const LG110_VERTEX_SHADER *Shader, uint32_t VertexId,
                        const void *Constants, size_t ConstantBytes, LG110_VERTEX *Vertex)
{
    uint32_t Values[LG110_VS_VALUE_LIMIT] = {0, VertexId};
    uint8_t Valid[LG110_VS_VALUE_LIMIT] = {1, 1};
    uint32_t Output[2][4];
    unsigned int i, Lane;

    if (!Shader || !Vertex || Shader->HasInputs || Shader->Count <= VertexIdValue || Shader->Count > COUNT(Values) ||
        Shader->ConstantBytes > ConstantBytes || (Shader->ConstantBytes && !Constants))
        return 0;
    for (i = VertexIdValue + 1; i < Shader->Count; ++i)
    {
        const LG110_VS_VALUE *Value = Shader->Values + i;
        if (Value->A >= i || Value->B >= i)
            return 0;
        if (Value->Op == D3D10_SB_OPCODE_MOVC)
        {
            uint32_t FalseId = Value->Data, Selected;
            if (!Value->A || !Value->B || !FalseId || FalseId >= i)
                return 0;
            Selected = Values[Value->A] ? Value->B : FalseId;
            Values[i] = Values[Selected];
            Valid[i] = Valid[Value->A] && Valid[Selected];
        }
        else
        {
            /* LayerVS and VisualVS can discard a zero-divisor result with MOVC. */
            Valid[i] = Valid[Value->A] && Valid[Value->B] &&
                       Evaluate(Value, Values[Value->A], Values[Value->B], Constants, Shader->ConstantBytes, Values + i);
        }
    }
    for (i = 0; i < COUNT(Output); ++i)
    {
        for (Lane = 0; Lane < 4; ++Lane)
        {
            uint8_t Id = Shader->Outputs[i][Lane];
            if (!Id || Id >= Shader->Count || !Valid[Id] || !Finite(Values[Id]))
                return 0;
            Output[i][Lane] = Values[Id];
        }
    }
    memcpy(Vertex->Position, Output[0], sizeof(Vertex->Position));
    memcpy(Vertex->Uv, Output[1], sizeof(Vertex->Uv));
    memcpy(Vertex->ScreenPos, Output[1] + 2, sizeof(Vertex->ScreenPos));
    return 1;
}
