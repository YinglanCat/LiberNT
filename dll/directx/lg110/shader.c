/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Lower PS 4.0 texture samples and uniform colors to LG110 RECTLIST programs
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "shader.h"
#include "../../../sdk/include/ddk/d3d10tokenizedprogramformat.hpp"
#include <string.h>

#define OP(Name, Length) (D3D10_SB_OPCODE_##Name | ((Length) << D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH_SHIFT))
#define REG(Type) ((D3D10_SB_OPERAND_INDEX_1D << D3D10_SB_OPERAND_INDEX_DIMENSION_SHIFT) | \
                   (D3D10_SB_OPERAND_TYPE_##Type << D3D10_SB_OPERAND_TYPE_SHIFT))
#define IMM(Count) ((D3D10_SB_OPERAND_TYPE_IMMEDIATE32 << D3D10_SB_OPERAND_TYPE_SHIFT) | \
                    D3D10_SB_OPERAND_##Count##_COMPONENT)
#define NULL_DEST (D3D10_SB_OPERAND_TYPE_NULL << D3D10_SB_OPERAND_TYPE_SHIFT)
#define MASK(Bits) (D3D10_SB_OPERAND_4_COMPONENT | ((Bits) << D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT))
#define SWIZZLE(Bits) (D3D10_SB_OPERAND_4_COMPONENT | (D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE << \
                       D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE_SHIFT) | \
                       ((Bits) << D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SHIFT))
#define XXXX SWIZZLE(0x00)
#define XXXY SWIZZLE(0x40)
#define XXYX SWIZZLE(0x10)
#define XXYZ SWIZZLE(0x90)
#define XXZW SWIZZLE(0xe0)
#define XXXW SWIZZLE(0xc0)
#define XXWX SWIZZLE(0x30)
#define XWXX SWIZZLE(0x0c)
#define ZXXW SWIZZLE(0xc2)
#define XZWX SWIZZLE(0x38)
#define XYXX SWIZZLE(0x04)
#define XYXY SWIZZLE(0x44)
#define XYXZ SWIZZLE(0x84)
#define XYZX SWIZZLE(0x24)
#define XYZW SWIZZLE(0xe4)
#define YYYY SWIZZLE(0x55)
#define YZYY SWIZZLE(0x59)
#define YZWY SWIZZLE(0x79)
#define ZWZZ SWIZZLE(0xae)
#define ZZZZ SWIZZLE(0xaa)
#define WWWW SWIZZLE(0xff)
#define CB ((D3D10_SB_OPERAND_INDEX_2D << D3D10_SB_OPERAND_INDEX_DIMENSION_SHIFT) | \
            (D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER << D3D10_SB_OPERAND_TYPE_SHIFT))
#define CB_XYZW (CB | XYZW)
#define CB_RELATIVE (CB | (D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE << \
                           D3D10_SB_OPERAND_INDEX_REPRESENTATION_SHIFT(1)))
#define SELECT_COMPONENT(Name) (D3D10_SB_OPERAND_4_COMPONENT | (D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE << \
                                D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE_SHIFT) | \
                                (D3D10_SB_4_COMPONENT_##Name << D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_SHIFT))
#define SELECT_W SELECT_COMPONENT(W)
#define IF_NZ (OP(IF, 3) | (D3D10_SB_INSTRUCTION_TEST_NONZERO << D3D10_SB_INSTRUCTION_TEST_BOOLEAN_SHIFT))
#define DISCARD_NZ (OP(DISCARD, 3) | (D3D10_SB_INSTRUCTION_TEST_NONZERO << D3D10_SB_INSTRUCTION_TEST_BOOLEAN_SHIFT))
#define ABSOLUTE (D3D10_SB_EXTENDED_OPERAND_MODIFIER | (D3D10_SB_OPERAND_MODIFIER_ABS << D3D10_SB_OPERAND_MODIFIER_SHIFT))
#define NEG_ABS (D3D10_SB_EXTENDED_OPERAND_MODIFIER | (D3D10_SB_OPERAND_MODIFIER_ABSNEG << D3D10_SB_OPERAND_MODIFIER_SHIFT))
#define NEGATE (D3D10_SB_EXTENDED_OPERAND_MODIFIER | (D3D10_SB_OPERAND_MODIFIER_NEG << D3D10_SB_OPERAND_MODIFIER_SHIFT))
#define DCL_LINEAR (OP(DCL_INPUT_PS, 3) | (D3D10_SB_INTERPOLATION_LINEAR << D3D10_SB_INPUT_INTERPOLATION_MODE_SHIFT))
#define DCL_POSITION (OP(DCL_INPUT_PS_SIV, 4) | (D3D10_SB_INTERPOLATION_LINEAR << D3D10_SB_INPUT_INTERPOLATION_MODE_SHIFT))
#define DCL_TEXTURE (OP(DCL_RESOURCE, 4) | (D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D << D3D10_SB_RESOURCE_DIMENSION_SHIFT))

enum { InputLimit = 32, ResourceLimit = 128, SamplerLimit = 16, TempLimit = 4096,
       ConstantSlots = 14, ConstantLimit = 4096, SignatureLimit = 3, PositionYRead = 0x20, PositionXyRead = 0x30 };

typedef struct _PS_PARSER
{
    const unsigned char *Next;
    size_t Remaining;
    uint32_t Op[15];
    uint32_t Temps, ConstantCount, InputMask, Position, Sampled;
} PS_PARSER;

static uint32_t Word(const unsigned char *Data)
{
    return Data[0] | ((uint32_t)Data[1] << 8) | ((uint32_t)Data[2] << 16) | ((uint32_t)Data[3] << 24);
}

static int Instruction(PS_PARSER *Reader)
{
    uint32_t Length, i;
    if (!Reader->Remaining)
        return 0;
    Reader->Op[0] = Word(Reader->Next);
    Length = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(Reader->Op[0]);
    if (!Length || Length > sizeof(Reader->Op) / sizeof(Reader->Op[0]) || Length > Reader->Remaining)
        return 0;
    for (i = 1; i < Length; ++i)
        Reader->Op[i] = Word(Reader->Next + 4 * i);
    Reader->Next += 4 * Length;
    Reader->Remaining -= Length;
    return 1;
}

static int ValidEntry(const LG110_PS_SIGNATURE_ENTRY *Entry)
{
    return !Entry->Stream && !Entry->MinPrecision &&
           (Entry->RegisterComponentType == D3D10_SB_REGISTER_COMPONENT_UNKNOWN ||
            Entry->RegisterComponentType == D3D10_SB_REGISTER_COMPONENT_FLOAT32);
}

static int Signatures(const LG110_PS_SIGNATURE_ENTRY *Inputs, size_t InputCount,
                      const LG110_PS_SIGNATURE_ENTRY *Outputs, size_t OutputCount, uint32_t Input, const PS_PARSER *Reader)
{
    uint32_t InputMask = Reader->InputMask;
    uint32_t Position = InputLimit, Xy = InputLimit, Zw = InputLimit;
    size_t i;
    if (!Outputs || OutputCount != 1 || !ValidEntry(Outputs) || Outputs->SystemValue ||
        Outputs->Register || Outputs->Mask != 15 || InputCount > SignatureLimit || (InputCount && !Inputs))
        return 0;
    for (i = 0; i < InputCount; ++i)
    {
        const LG110_PS_SIGNATURE_ENTRY *Entry = Inputs + i;
        if (!ValidEntry(Entry) || Entry->Register >= InputLimit)
            return 0;
        if (Entry->SystemValue == D3D10_SB_NAME_POSITION && Entry->Mask == 15 && Position == InputLimit)
            Position = Entry->Register;
        else if (!Entry->SystemValue && Entry->Mask == 3 && Xy == InputLimit)
            Xy = Entry->Register;
        else if (!Entry->SystemValue && Entry->Mask == 12 && Zw == InputLimit)
            Zw = Entry->Register;
        else
            return 0;
    }
    if ((Position != InputLimit && Position == Xy) || (Reader->Position != InputLimit && Position != Reader->Position))
        return 0;
    return (!(InputMask & 3) || Xy == Input) && (!(InputMask & 12) || Zw == Input) &&
           (Zw == InputLimit || Zw == Xy);
}

static int Declarations(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result)
{
    const uint32_t *Op = Reader->Op;
    LG110_PS_SLOTS *Slots = &Result->Slots;
    unsigned Output = 0, Resource = 0, Sampler = 0;
    Slots->Input = InputLimit;
    Reader->Position = InputLimit;
    while (Instruction(Reader))
    {
        switch (Op[0])
        {
            case DCL_POSITION:
                if (Reader->Position != InputLimit || Op[1] != (REG(INPUT) | MASK(15)) ||
                    Op[2] >= InputLimit || Op[3] != D3D10_SB_NAME_POSITION)
                    return 0;
                Reader->Position = Op[2];
                break;
            case DCL_LINEAR:
            {
                uint32_t Mask = Op[1] == (REG(INPUT) | MASK(12)) ? 12 : 3;
                if (Op[2] >= InputLimit || (Reader->InputMask && Slots->Input != Op[2]) ||
                    (Reader->InputMask & Mask) || Op[1] != (REG(INPUT) | MASK(Mask)))
                    return 0;
                Reader->InputMask |= Mask;
                Slots->Input = Op[2];
                break;
            }
            case OP(DCL_OUTPUT, 3):
                if (Output || Op[1] != (REG(OUTPUT) | MASK(15)) || Op[2])
                    return 0;
                Output = 1;
                break;
            case DCL_TEXTURE:
                if (Resource == 2 || Op[1] != REG(RESOURCE) || Op[2] >= ResourceLimit ||
                    Op[3] != 0x1111u * D3D10_SB_RETURN_TYPE_FLOAT)
                    return 0;
                if (!Resource)
                    Slots->Resource = Op[2];
                else if (Slots->Resource != Op[2])
                    Result->BackdropResource = Op[2];
                else
                    return 0;
                ++Resource;
                break;
            case OP(DCL_SAMPLER, 3):
                if (Sampler == 2 || Op[1] != REG(SAMPLER) || Op[2] >= SamplerLimit)
                    return 0;
                if (!Sampler)
                    Slots->Sampler = Op[2];
                else if (Slots->Sampler != Op[2])
                    Result->PointSampler = Op[2];
                else
                    return 0;
                ++Sampler;
                break;
            case OP(DCL_CONSTANT_BUFFER, 4):
                if (Reader->ConstantCount || Op[1] != CB_XYZW || Op[2] >= ConstantSlots ||
                    !Op[3] || Op[3] > ConstantLimit)
                    return 0;
                Result->ConstantSlot = Op[2];
                Reader->ConstantCount = Op[3];
                break;
            case OP(DCL_TEMPS, 2):
                if (Reader->Temps || !Op[1] || Op[1] > TempLimit)
                    return 0;
                Reader->Temps = Op[1];
                break;
            default:
                if (!Output)
                    return 0;
                if (Reader->Position != InputLimit && !Reader->InputMask)
                    return Resource == 1 && !Sampler && Reader->ConstantCount;
                if (Resource != Sampler)
                    return 0;
                Reader->Sampled = Resource;
                if (Resource == 2)
                    return Reader->Position != InputLimit && Reader->InputMask == 3 && Reader->ConstantCount;
                if (Slots->Input == InputLimit)
                    return !Resource;
                return Resource || (Reader->InputMask == 12 && Reader->ConstantCount);
        }
    }
    return 0;
}

static int FiniteColor(const uint32_t *Rgba)
{
    unsigned i;
    for (i = 0; i < 4; ++i)
        if ((Rgba[i] & 0x7f800000u) == 0x7f800000u)
            return 0;
    return 1;
}

static int ScalarConstant(const PS_PARSER *Reader, LG110_PIXEL_SHADER *Result, const uint32_t *Operand)
{
    uint32_t Component = DECODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SOURCE(Operand[0], D3D10_SB_4_COMPONENT_W);
    if (Operand[0] != (CB | SWIZZLE(Component * 0x55u)) || Operand[1] != Result->ConstantSlot ||
        Operand[2] >= Reader->ConstantCount)
        return 0;
    Result->ConstantIndex = Operand[2];
    Result->ConstantComponent = Component;
    return 1;
}

static int MergeSampleAlpha(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result, uint32_t *Index)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Sample = Op[2];

    if (Op[1] != (REG(TEMP) | MASK(15)) || Sample >= Reader->Temps)
        return 0;
    if (Result->Kind == LG110_PS_BACKDROP_PLAIN)
    {
        if (!Instruction(Reader) || Op[0] != OP(MUL, 8) || Op[1] != (REG(TEMP) | MASK(7)) ||
            Op[2] >= Reader->Temps || Op[3] != (REG(TEMP) | XYZX) || Op[4] != Sample ||
            !ScalarConstant(Reader, Result, Op + 5))
            return 0;
        Sample = Op[2];
    }
    if (!Instruction(Reader) || Op[0] != OP(MOV, 5) || Op[1] != (REG(TEMP) | MASK(7)) ||
        Op[2] >= Reader->Temps || Op[3] != (REG(TEMP) | XYZX) || Op[4] != Sample)
        return 0;
    *Index = Op[2];
    if (!Instruction(Reader) || Op[0] != OP(MOV, 6) || Op[1] != (REG(TEMP) | MASK(8)) || Op[2] != *Index)
        return 0;
    if (Result->Kind == LG110_PS_BACKDROP_PLAIN)
        return Op[3] == (CB | SWIZZLE(Result->ConstantComponent * 0x55u)) &&
               Op[4] == Result->ConstantSlot && Op[5] == Result->ConstantIndex;
    return ScalarConstant(Reader, Result, Op + 3);
}

static int ModulateSample(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Sample = Op[2];

    return Op[1] == (REG(TEMP) | MASK(15)) && Sample < Reader->Temps &&
           Instruction(Reader) && Op[0] == OP(MUL, 8) && Op[1] == (REG(OUTPUT) | MASK(15)) && !Op[2] &&
           Op[3] == (REG(TEMP) | XYZW) && Op[4] == Sample && ScalarConstant(Reader, Result, Op + 5);
}

static int WindowCoordinates(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result, uint32_t Product)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Predicate = Op[2], Sum, Quotient;

    if (Op[1] != (REG(TEMP) | MASK(4)) || Predicate >= Reader->Temps || Op[3] != IMM(1) || Op[4] ||
        Op[5] != (CB | ZZZZ) || Op[6] != Result->ConstantSlot || Op[7] >= Reader->ConstantCount)
        return 0;
    Result->ExtentSlot = Op[6];
    Result->ExtentIndex = Op[7];
    if (!Instruction(Reader) || Op[0] != OP(ADD, 8) || Op[1] != (REG(TEMP) | MASK(3)) ||
        Op[2] >= Reader->Temps || Op[3] != (CB | XYXX) || Op[4] != Result->ExtentSlot ||
        Op[5] != Result->ExtentIndex || Op[6] != (REG(TEMP) | XYXX) || Op[7] != Product)
        return 0;
    Sum = Op[2];
    if (!Instruction(Reader) || Op[0] != OP(DIV, 8) || Op[1] != (REG(TEMP) | MASK(3)) ||
        Op[2] >= Reader->Temps || Op[3] != (REG(TEMP) | XYXX) || Op[4] != Sum ||
        Op[5] != (CB | ZWZZ) || Op[6] != Result->ExtentSlot || Op[7] != Result->ExtentIndex)
        return 0;
    Quotient = Op[2];
    if (Reader->InputMask == 15)
        return Predicate == Product && Sum != Product && Quotient == Sum &&
               Instruction(Reader) && Op[0] == OP(MOVC, 9) && Op[1] == (REG(TEMP) | MASK(12)) &&
               Op[2] == Product && Op[3] == (REG(TEMP) | ZZZZ) && Op[4] == Predicate &&
               Op[5] == (REG(TEMP) | XXXY) && Op[6] == Quotient &&
               Op[7] == (REG(INPUT) | XXXY) && Op[8] == Result->Slots.Input;
    return Instruction(Reader) && Op[0] == OP(MOVC, 9) && Op[1] == (REG(TEMP) | MASK(3)) &&
           Op[2] < Reader->Temps && Op[3] == (REG(TEMP) | ZZZZ) && Op[4] == Predicate &&
           Op[5] == (REG(TEMP) | XYXX) && Op[6] == Quotient &&
           Op[7] == (REG(INPUT) | XYXX) && Op[8] == Result->Slots.Input;
}

static int CaptureCoordinates(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result, uint32_t *Index)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Delta, Product;

    if (Op[0] != OP(ADD, 9) || Op[1] != (REG(TEMP) | MASK(3)) || Op[2] >= Reader->Temps ||
        Op[3] != (REG(INPUT) | ZWZZ) || Op[4] != Result->Slots.Input ||
        Op[5] != (CB | XYXX | D3D10_SB_OPERAND_EXTENDED_MASK) || Op[6] != NEGATE ||
        Op[7] != Result->ConstantSlot || Op[8] >= Reader->ConstantCount)
        return 0;
    Delta = Op[2];
    Result->CaptureSlot = Op[7];
    Result->CaptureIndex = Op[8];
    if (!Instruction(Reader) || Op[0] != OP(MUL, 8) || Op[1] != (REG(TEMP) | MASK(3)) ||
        Op[2] >= Reader->Temps || Op[3] != (REG(TEMP) | XYXX) || Op[4] != Delta ||
        Op[5] != (CB | ZWZZ) || Op[6] != Result->CaptureSlot || Op[7] != Result->CaptureIndex)
        return 0;
    Product = Op[2];
    if (!Instruction(Reader) || Op[0] != (OP(MOV, 5) | D3D10_SB_INSTRUCTION_SATURATE_MASK) ||
        Op[1] != (REG(TEMP) | MASK(3)) || Op[2] >= Reader->Temps ||
        Op[3] != (REG(TEMP) | XYXX) || Op[4] != Product)
        return 0;
    *Index = Op[2];
    return Instruction(Reader) && Op[0] == OP(MUL, 8);
}

static int ScaledCoordinates(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result, uint32_t *Index)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Product = Op[2], Scale;
    int Capture = Reader->InputMask == 12;
    uint32_t Source = Capture ? REG(TEMP) : REG(INPUT);

    if (Op[1] != (REG(TEMP) | MASK(3)) || Product >= Reader->Temps ||
        Op[3] != (Source | XYXX) || Op[4] != *Index ||
        Op[5] != (CB | XYXX) || Op[6] != Result->ConstantSlot || Op[7] >= Reader->ConstantCount)
        return 0;
    Scale = Op[7];
    if (!Instruction(Reader))
        return 0;
    if (Reader->InputMask == 15 && Op[0] != OP(LT, 8))
        return 0;
    if (!Capture && Op[0] == OP(ADD, 8))
    {
        if (Op[1] != (REG(TEMP) | MASK(3)) || Op[2] != Product || Op[3] != (CB | XYXX) ||
            Op[4] != Result->ConstantSlot || Op[5] >= Reader->ConstantCount ||
            Op[6] != (REG(TEMP) | XYXX) || Op[7] != Product)
            return 0;
        Result->ExtentSlot = Result->ConstantSlot;
        Result->ExtentIndex = Scale;
        Result->OriginSlot = Op[4];
        Result->OriginIndex = Op[5];
        Result->Kind = Reader->Remaining && Word(Reader->Next) == OP(MOV, 5) ? LG110_PS_FILTER : LG110_PS_FILTER_INNER;
        *Index = Product;
        return 1;
    }
    if (!Capture && Op[0] == OP(LT, 8))
    {
        Result->SizeSlot = Result->ConstantSlot;
        Result->SizeIndex = Scale;
        if (!WindowCoordinates(Reader, Result, Product))
            return 0;
        Result->Kind = Reader->InputMask == 15 ? LG110_PS_WINDOW_PLAIN : LG110_PS_SAMPLE_MODULATE;
    }
    else
    {
        if (Op[0] != OP(MIN, 8) || Op[1] != (REG(TEMP) | MASK(3)) || Op[2] >= Reader->Temps ||
            Op[3] != (REG(TEMP) | XYXX) || Op[4] != Product || Op[5] != (CB | ZWZZ) ||
            Op[6] != Result->ConstantSlot || Op[7] != Scale)
            return 0;
        Result->ExtentSlot = Op[6];
        Result->ExtentIndex = Scale;
        Result->Kind = Capture ? LG110_PS_BACKDROP_PLAIN : LG110_PS_SAMPLE_EXTENT_ALPHA;
    }
    *Index = Op[2];
    return Instruction(Reader) && Op[0] == OP(SAMPLE_L, 11);
}

static int TempInstruction(PS_PARSER *Reader, uint32_t Opcode, uint32_t Mask)
{
    const uint32_t *Op = Reader->Op;
    return Instruction(Reader) && Op[0] == Opcode && Op[1] == (REG(TEMP) | MASK(Mask)) && Op[2] < Reader->Temps;
}

static int TempSource(const uint32_t *Operand, uint32_t Index, uint32_t Swizzle)
{
    return Operand[0] == (REG(TEMP) | Swizzle) && Operand[1] == Index;
}

static int TempBinary(PS_PARSER *Reader, uint32_t Opcode, uint32_t Dst, uint32_t Mask,
                      uint32_t Left, uint32_t LeftSwizzle, uint32_t Right, uint32_t RightSwizzle)
{
    const uint32_t *Op = Reader->Op;
    return TempInstruction(Reader, Opcode, Mask) && Op[2] == Dst &&
           TempSource(Op + 3, Left, LeftSwizzle) && TempSource(Op + 5, Right, RightSwizzle);
}

static int TempUnary(PS_PARSER *Reader, uint32_t Opcode, uint32_t Dst, uint32_t Mask,
                     uint32_t Source, uint32_t Swizzle)
{
    const uint32_t *Op = Reader->Op;
    return TempInstruction(Reader, Opcode, Mask) && Op[2] == Dst && TempSource(Op + 3, Source, Swizzle);
}

static int TempNegated(const uint32_t *Operand, uint32_t Index, uint32_t Swizzle)
{
    return Operand[0] == (REG(TEMP) | Swizzle | D3D10_SB_OPERAND_EXTENDED_MASK) &&
           Operand[1] == NEGATE && Operand[2] == Index;
}

static int Splat(const uint32_t *Operand, uint32_t Bits)
{
    return Operand[0] == IMM(4) && Operand[1] == Bits && Operand[2] == Bits &&
           Operand[3] == Bits && Operand[4] == Bits;
}

static int WindowTest(PS_PARSER *Reader, uint32_t Dst, uint32_t Mask, uint32_t Threshold,
                      uint32_t Source, uint32_t Swizzle)
{
    const uint32_t *Op = Reader->Op;
    return TempInstruction(Reader, OP(LT, 7), Mask) && Op[2] == Dst && Op[3] == IMM(1) &&
           Op[4] == Threshold && TempSource(Op + 5, Source, Swizzle);
}

static int WindowFlag(PS_PARSER *Reader, uint32_t Point, uint32_t Mask, uint32_t Swizzle)
{
    const uint32_t *Op = Reader->Op;
    return TempInstruction(Reader, OP(MOVC, 9), Mask) && Op[2] == Point && TempSource(Op + 3, Point, Swizzle) &&
           Op[5] == IMM(1) && Op[6] == 0x3f800000 && Op[7] == IMM(1) && !Op[8];
}

static int WindowPosition(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result, uint32_t Point, uint32_t Texel,
                          uint32_t *Half)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Size;

    if (!TempInstruction(Reader, OP(LT, 8), 8) || Op[2] != Point || Op[3] != IMM(1) || Op[4] ||
        Op[5] != (CB | ZZZZ) || Op[6] != Result->ConstantSlot || Op[7] >= Reader->ConstantCount)
        return 0;
    Result->CaptureSlot = Op[6];
    Result->CaptureIndex = Op[7];
    if (!TempInstruction(Reader, OP(ADD, 9), 3) || Op[2] == Point || Op[2] == Texel ||
        Op[3] != (REG(INPUT) | ZWZZ) || Op[4] != Result->Slots.Input ||
        Op[5] != (CB | XYXX | D3D10_SB_OPERAND_EXTENDED_MASK) || Op[6] != NEGATE ||
        Op[7] != Result->CaptureSlot || Op[8] != Result->CaptureIndex)
        return 0;
    Size = Op[2];
    if (!TempInstruction(Reader, OP(MOVC, 9), 3) || Op[2] != Point || !TempSource(Op + 3, Point, WWWW) ||
        !TempSource(Op + 5, Size, XYXX) || !TempSource(Op + 7, Point, XYXX))
        return 0;
    if (!TempInstruction(Reader, OP(MOVC, 11), 3) || Op[2] != Size || !TempSource(Op + 3, Point, WWWW) ||
        Op[5] != (CB | ZWZZ) || Op[6] != Result->CaptureSlot || Op[7] != Result->CaptureIndex ||
        Op[8] != (CB | XYXX) || Op[9] != Result->SizeSlot || Op[10] != Result->SizeIndex)
        return 0;
    if (!TempInstruction(Reader, OP(MUL, 10), 3) || Op[2] != Size || !TempSource(Op + 3, Size, XYXX) ||
        Op[5] != IMM(4) || Op[6] != 0x3f000000 || Op[7] != 0x3f000000 || Op[8] || Op[9] ||
        !TempInstruction(Reader, OP(MAX, 10), 3) || Op[2] != Size || !TempSource(Op + 3, Size, XYXX) || !Splat(Op + 5, 0))
        return 0;
    *Half = Size;
    return WindowTest(Reader, Point, 8, 0, Size, XXXX) && WindowTest(Reader, Size, 4, 0, Size, YYYY) &&
           TempBinary(Reader, OP(AND, 7), Point, 8, Point, WWWW, Size, ZZZZ) && WindowFlag(Reader, Point, 8, WWWW) &&
           TempInstruction(Reader, OP(ADD, 8), 3) && Op[2] == Point && TempSource(Op + 3, Point, XYXX) &&
           TempNegated(Op + 5, Size, XYXX);
}

static int WindowAbsDifference(PS_PARSER *Reader, uint32_t Dst, uint32_t Point, uint32_t Offset, uint32_t Swizzle)
{
    const uint32_t *Op = Reader->Op;
    return TempInstruction(Reader, OP(ADD, 9), 3) && Op[2] == Dst &&
           Op[3] == (REG(TEMP) | XYXX | D3D10_SB_OPERAND_EXTENDED_MASK) && Op[4] == ABSOLUTE &&
           Op[5] == Point && TempNegated(Op + 6, Offset, Swizzle);
}

static int WindowCorner(PS_PARSER *Reader, const LG110_PIXEL_SHADER *Result, uint32_t Point,
                        uint32_t Texel, uint32_t Radius, uint32_t *Corner)
{
    const uint32_t *Op = Reader->Op;
    int Chrome = Result->Kind == LG110_PS_CHROME;
    uint32_t Size = Chrome ? Point : Radius;
    uint32_t Edge, Unit;

    if (!TempInstruction(Reader, OP(MAX, 11), 12) || Op[2] != Radius || Op[3] != (CB | WWWW) ||
        Op[4] != Result->SizeSlot || Op[5] != Result->SizeIndex || !Splat(Op + 6, 0) ||
        !TempBinary(Reader, OP(MIN, 7), Radius, 12, Radius, XXZW, Size, Chrome ? XXZW : XXXY))
        return 0;
    if (!TempInstruction(Reader, OP(ADD, 8), 3) || Op[2] == Point || Op[2] == Texel || Op[2] == Radius ||
        !TempSource(Op + 3, Size, Chrome ? ZWZZ : XYXX) || !TempNegated(Op + 5, Radius, ZWZZ))
        return 0;
    Edge = Op[2];
    if (!WindowAbsDifference(Reader, Edge, Point, Edge, XYXX) || !TempInstruction(Reader, OP(MAX, 10), 12) ||
        Op[2] != Edge || !TempSource(Op + 3, Radius, XXZW) || !Splat(Op + 5, 0x38d1b717) ||
        !TempInstruction(Reader, OP(DIV, 10), 12) || Op[2] != Edge || !Splat(Op + 3, 0x3f800000) ||
        !TempSource(Op + 8, Edge, XXZW))
        return 0;
    if (!TempInstruction(Reader, OP(MAX, 10), 3) || Op[2] == Point || Op[2] == Texel ||
        Op[2] == Radius || Op[2] == Edge || !TempSource(Op + 3, Edge, XYXX) || !Splat(Op + 5, 0))
        return 0;
    Unit = Op[2];
    if (!TempBinary(Reader, OP(MUL, 7), Unit, 3, Unit, XYXX, Edge, ZWZZ) ||
        !TempBinary(Reader, OP(DP2, 7), Unit, 4, Unit, XYXX, Unit, XYXX) ||
        !TempUnary(Reader, OP(SQRT, 5), Unit, 4, Unit, ZZZZ) ||
        !TempBinary(Reader, OP(MUL, 7), Edge, 12, Unit, XXXY, Edge, XXZW) ||
        !TempBinary(Reader, OP(DP2, 7), Edge, 4, Edge, ZWZZ, Edge, ZWZZ) ||
        !TempUnary(Reader, OP(SQRT, 5), Edge, 4, Edge, ZZZZ))
        return 0;
    if (!TempInstruction(Reader, OP(ADD, 7), 8) || Op[2] != Edge || !TempSource(Op + 3, Unit, ZZZZ) ||
        Op[5] != IMM(1) || Op[6] != 0xbf800000 || !TempBinary(Reader, OP(MUL, 7), Edge, 8, Unit, ZZZZ, Edge, WWWW))
        return 0;
    *Corner = Edge;
    return TempInstruction(Reader, OP(MAX, 7), 4) && Op[2] == Edge && TempSource(Op + 3, Edge, ZZZZ) &&
           Op[5] == IMM(1) && Op[6] == 0x38d1b717 && TempInstruction(Reader, OP(DIV, 7), 4) &&
           Op[2] == Edge && Op[3] == IMM(1) && Op[4] == 0x3f800000 && TempSource(Op + 5, Edge, ZZZZ) &&
           TempBinary(Reader, OP(MUL, 7), Edge, 4, Edge, WWWW, Edge, ZZZZ);
}

static int DecodeWindowCoverage(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result, uint32_t Point,
                                uint32_t Texel, uint32_t Radius)
{
    const uint32_t *Op = Reader->Op;
    int Chrome = Result->Kind == LG110_PS_CHROME;
    uint32_t Scratch = Chrome ? Point : Radius, Mask = Chrome ? 4 : 1, Lane = Chrome ? ZZZZ : XXXX;
    uint32_t Coverage = Chrome ? Radius : Point, Edge;

    if (!WindowCorner(Reader, Result, Point, Texel, Radius, &Edge) ||
        !WindowAbsDifference(Reader, Point, Point, Chrome ? Point : Radius, Chrome ? ZWZZ : XYXX) ||
        !TempBinary(Reader, OP(MAX, 7), Point, 1, Point, XXXX, Point, YYYY) ||
        !WindowTest(Reader, Point, 2, 0, Edge, XXXX) || !WindowTest(Reader, Scratch, Mask, 0, Edge, YYYY) ||
        !TempBinary(Reader, OP(AND, 7), Point, 2, Point, YYYY, Scratch, Lane) ||
        !WindowTest(Reader, Scratch, Mask, 0x38d1b717, Radius, ZZZZ) ||
        !TempBinary(Reader, OP(AND, 7), Point, 2, Point, YYYY, Scratch, Lane) ||
        !WindowTest(Reader, Scratch, Mask, 0x38d1b717, Radius, WWWW) ||
        !TempBinary(Reader, OP(AND, 7), Point, 2, Point, YYYY, Scratch, Lane) || !WindowFlag(Reader, Point, 2, YYYY))
        return 0;
    if (!TempInstruction(Reader, OP(ADD, 8), Mask) || Op[2] != Scratch || !TempSource(Op + 3, Edge, ZZZZ) ||
        !TempNegated(Op + 5, Point, XXXX) || !TempBinary(Reader, OP(MUL, 7), Point, 2, Point, YYYY, Scratch, Lane) ||
        !TempBinary(Reader, OP(ADD, 7), Point, 1, Point, XXXX, Point, YYYY))
        return 0;
    if (!TempInstruction(Reader, OP(ADD, 8), 1) || Op[2] != Point || !TempNegated(Op + 3, Point, XXXX) ||
        Op[6] != IMM(1) || Op[7] != 0x3f000000 ||
        !TempUnary(Reader, OP(MOV, 5) | D3D10_SB_INSTRUCTION_SATURATE_MASK, Point, 1, Point, XXXX) ||
        !TempBinary(Reader, OP(MUL, 7), Point, 1, Point, XXXX, Coverage, Chrome ? YYYY : WWWW) ||
        !TempUnary(Reader, OP(MOV, 5), Coverage, Chrome ? 1 : 4, Point, XXXX))
        return 0;
    if (!TempInstruction(Reader, OP(GE, 7), 1) || Op[2] != Point || Op[3] != IMM(1) || Op[4] ||
        !TempSource(Op + 5, Point, XXXX) || !Instruction(Reader) || Op[0] != DISCARD_NZ ||
        !TempSource(Op + 1, Point, SELECT_COMPONENT(X)) || !Instruction(Reader) || Op[0] != OP(ENDIF, 1))
        return 0;
    if (!TempUnary(Reader, OP(MOV, 5), Point, 1, Coverage, Chrome ? XXXX : ZZZZ) ||
        !TempInstruction(Reader, OP(MUL, 8), 1) || Op[2] != Point || Op[3] != (CB | ZZZZ) ||
        Op[4] != Result->SizeSlot || Op[5] != Result->SizeIndex || !TempSource(Op + 6, Point, XXXX))
        return 0;
    Result->ConstantIndex = Op[5];
    Result->ConstantComponent = D3D10_SB_4_COMPONENT_Z;
    return 1;
}

static int DecodeChromeProgram(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Texel = Op[2], Point, Coverage;

    if (Op[1] != (REG(TEMP) | MASK(15)) || Texel >= Reader->Temps || Op[3] != (REG(INPUT) | XYXX) ||
        Op[4] != Result->Slots.Input || Op[5] != (REG(RESOURCE) | XYZW) || Op[6] != Result->Slots.Resource ||
        Op[7] != REG(SAMPLER) || Op[8] != Result->Slots.Sampler || Op[9] != IMM(1) || Op[10])
        return 0;
    if (!TempInstruction(Reader, OP(ADD, 9), 3) || Op[2] == Texel || Op[3] != (REG(INPUT) | ZWZZ) ||
        Op[4] != Result->Slots.Input || Op[5] != (CB | XYXX | D3D10_SB_OPERAND_EXTENDED_MASK) ||
        Op[6] != NEGATE || Op[7] != Result->ConstantSlot || Op[8] >= Reader->ConstantCount)
        return 0;
    Point = Op[2];
    Result->ClientSlot = Op[7];
    Result->ClientIndex = Op[8];
    if (!TempInstruction(Reader, OP(ADD, 10), 12) || Op[2] != Point || Op[3] != (CB | XXZW) ||
        Op[4] != Result->ClientSlot || Op[5] != Result->ClientIndex ||
        Op[6] != (CB | XXXY | D3D10_SB_OPERAND_EXTENDED_MASK) || Op[7] != NEGATE ||
        Op[8] != Result->ClientSlot || Op[9] != Result->ClientIndex)
        return 0;
    if (!TempInstruction(Reader, OP(MOV, 5), 1) || Op[2] == Point || Op[2] == Texel ||
        Op[3] != IMM(1) || Op[4] != 0x3f800000)
        return 0;
    Coverage = Op[2];
    if (!TempInstruction(Reader, OP(LT, 8), 2) || Op[2] != Coverage || Op[3] != IMM(1) || Op[4] ||
        Op[5] != (CB | WWWW) || Op[6] != Result->ConstantSlot || Op[7] >= Reader->ConstantCount)
        return 0;
    Result->SizeSlot = Op[6];
    Result->SizeIndex = Op[7];
    if (!Instruction(Reader) || Op[0] != IF_NZ || !TempSource(Op + 1, Coverage, SELECT_COMPONENT(Y)) ||
        !TempInstruction(Reader, OP(MUL, 10), 12) || Op[2] != Point || !TempSource(Op + 3, Point, XXZW) ||
        !Splat(Op + 5, 0x3f000000) || !TempInstruction(Reader, OP(MAX, 10), 12) || Op[2] != Point ||
        !TempSource(Op + 3, Point, XXZW) || !Splat(Op + 5, 0))
        return 0;
    if (!WindowTest(Reader, Coverage, 2, 0, Point, ZZZZ) || !WindowTest(Reader, Coverage, 4, 0, Point, WWWW) ||
        !TempBinary(Reader, OP(AND, 7), Coverage, 2, Coverage, YYYY, Coverage, ZZZZ) ||
        !WindowFlag(Reader, Coverage, 2, YYYY) || !TempInstruction(Reader, OP(ADD, 8), 3) || Op[2] != Point ||
        !TempSource(Op + 3, Point, XYXX) || !TempNegated(Op + 5, Point, ZWZZ))
        return 0;
    Result->Kind = LG110_PS_CHROME;
    return DecodeWindowCoverage(Reader, Result, Point, Texel, Coverage) &&
           Instruction(Reader) && Op[0] == OP(MUL, 7) && Op[1] == (REG(OUTPUT) | MASK(15)) && !Op[2] &&
           TempSource(Op + 3, Texel, XYZW) && TempSource(Op + 5, Point, XXXX) &&
           Instruction(Reader) && Op[0] == OP(RET, 1) && !Reader->Remaining;
}

static int WindowPlain(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result, uint32_t Point)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Texel = Op[2], Half;

    if (Op[1] != (REG(TEMP) | MASK(15)) || Texel >= Reader->Temps || Texel == Point ||
        !TempSource(Op + 3, Point, ZWZZ) || Op[5] != (REG(RESOURCE) | XYZW) || Op[6] != Result->Slots.Resource ||
        Op[7] != REG(SAMPLER) || Op[8] != Result->Slots.Sampler || Op[9] != IMM(1) || Op[10])
        return 0;
    if (!TempInstruction(Reader, OP(MOV, 5), 4) || Op[2] != Point || Op[3] != IMM(1) || Op[4] != 0x3f800000 ||
        !TempInstruction(Reader, OP(LT, 8), 8) || Op[2] != Point || Op[3] != IMM(1) || Op[4] ||
        Op[5] != (CB | WWWW) || Op[6] != Result->SizeSlot || Op[7] != Result->SizeIndex ||
        !Instruction(Reader) || Op[0] != IF_NZ || !TempSource(Op + 1, Point, SELECT_W))
        return 0;
    if (!WindowPosition(Reader, Result, Point, Texel, &Half) ||
        !DecodeWindowCoverage(Reader, Result, Point, Texel, Half))
        return 0;
    return TempBinary(Reader, OP(MUL, 7), Point, 14, Texel, XXYZ, Point, XXXX) &&
           TempUnary(Reader, OP(MOV, 5), Texel, 7, Point, YZWY) &&
           TempUnary(Reader, OP(MOV, 5), Texel, 8, Point, XXXX) &&
           Instruction(Reader) && Op[0] == OP(MOV, 5) && Op[1] == (REG(OUTPUT) | MASK(15)) && !Op[2] &&
           TempSource(Op + 3, Texel, XYZW) && Instruction(Reader) && Op[0] == OP(RET, 1) && !Reader->Remaining;
}

typedef struct _FILTER_LANES
{
    uint32_t Mask, Packed, FromXy, FromZw, ToXy, ToZw;
} FILTER_LANES;

static const FILTER_LANES FilterXy = {3, XYXX, XYXX, ZWZZ, XYXX, XXXY};
static const FILTER_LANES FilterYz = {6, XYZX, XXYX, XZWX, YZYY, XXYZ};
static const FILTER_LANES FilterZw = {12, XXZW, XXXY, XXZW, ZWZZ, XXZW};

static int FilterSample(PS_PARSER *Reader, const LG110_PIXEL_SHADER *Result, uint32_t Coord,
                        const FILTER_LANES *Lanes, uint32_t Source)
{
    const uint32_t *Op = Reader->Op;
    if (!TempInstruction(Reader, OP(MAX, 8), Lanes->Mask) || Op[2] != Coord || !TempSource(Op + 3, Coord, Source) ||
        Op[5] != (CB | Lanes->FromZw) || Op[6] != Result->OriginSlot || Op[7] != Result->OriginIndex)
        return 0;
    if (!TempInstruction(Reader, OP(MIN, 8), Lanes->Mask) || Op[2] != Coord || !TempSource(Op + 3, Coord, Lanes->Packed) ||
        Op[5] != (CB | Lanes->FromZw) || Op[6] != Result->ExtentSlot || Op[7] != Result->ExtentIndex)
        return 0;
    return TempInstruction(Reader, OP(SAMPLE_L, 11), 15) && TempSource(Op + 3, Coord, Lanes->ToXy) &&
           Op[5] == (REG(RESOURCE) | XYZW) && Op[6] == Result->Slots.Resource &&
           Op[7] == REG(SAMPLER) && Op[8] == Result->Slots.Sampler && Op[9] == IMM(1) && !Op[10];
}

static int MirrorLiteral(const uint32_t *Operand, uint32_t Mask, uint32_t Bits)
{
    return Operand[0] == IMM(4) && Operand[1] == Bits && Operand[2] == Bits &&
           Operand[3] == (Mask == 3 ? 0 : Bits) && Operand[4] == (Mask == 12 ? Bits : 0);
}

static int MirrorFold(PS_PARSER *Reader, uint32_t Coord, const FILTER_LANES *Lanes, uint32_t *Fraction)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Mask = Lanes->Mask, Packed = Lanes->Packed;
    uint32_t Extended = REG(TEMP) | D3D10_SB_OPERAND_EXTENDED_MASK;
    uint32_t FromFraction = Mask == 3 ? Lanes->FromZw : Lanes->FromXy;

    if (!TempInstruction(Reader, OP(DIV, 11), Mask) || Op[2] != Coord || Op[3] != (Extended | Packed) ||
        Op[4] != ABSOLUTE || Op[5] != Coord || !MirrorLiteral(Op + 6, Mask, 0x40000000))
        return 0;
    if (!TempInstruction(Reader, OP(FRC, 6), Mask == 3 ? 12 : 3) ||
        Op[3] != (Extended | (Mask == 3 ? Lanes->ToZw : Lanes->ToXy)) || Op[4] != ABSOLUTE || Op[5] != Coord)
        return 0;
    *Fraction = Op[2];
    if (!TempInstruction(Reader, OP(GE, 10), Mask) || Op[2] != Coord || !TempSource(Op + 3, Coord, Packed) ||
        !Splat(Op + 5, 0) || !TempInstruction(Reader, OP(MOVC, 10), Mask) || Op[2] != Coord ||
        !TempSource(Op + 3, Coord, Packed) || !TempSource(Op + 5, *Fraction, FromFraction) ||
        !TempNegated(Op + 7, *Fraction, FromFraction))
        return 0;
    if (!TempInstruction(Reader, OP(MUL, 10), Mask) || Op[2] != Coord || !TempSource(Op + 3, Coord, Packed) ||
        !MirrorLiteral(Op + 5, Mask, 0x40000000))
        return 0;
    return TempInstruction(Reader, OP(ADD, 11), Mask) && Op[2] == Coord && TempNegated(Op + 3, Coord, Packed) &&
           MirrorLiteral(Op + 6, Mask, 0x3f800000) && TempInstruction(Reader, OP(ADD, 11), Mask) &&
           Op[2] == Coord && Op[3] == (Extended | Packed) && Op[4] == NEG_ABS && Op[5] == Coord &&
           MirrorLiteral(Op + 6, Mask, 0x3f800000);
}

static int MirrorSample(PS_PARSER *Reader, const LG110_PIXEL_SHADER *Result, uint32_t Uv, uint32_t Control,
                        uint32_t Coord, const FILTER_LANES *Lanes)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Mask = Lanes->Mask, Packed = Lanes->Packed, Fraction;

    if (!Instruction(Reader) || Op[0] != IF_NZ || !TempSource(Op + 1, Control, SELECT_COMPONENT(X)))
        return 0;
    if (!TempInstruction(Reader, OP(ADD, 9), Mask) || Op[2] != Coord ||
        !TempSource(Op + 3, Mask == 6 ? Uv : Coord, Mask == 6 ? Lanes->FromXy : Packed) ||
        Op[5] != (CB | Lanes->FromXy | D3D10_SB_OPERAND_EXTENDED_MASK) || Op[6] != NEGATE ||
        Op[7] != Result->OriginSlot || Op[8] != Result->OriginIndex)
        return 0;
    if (!TempInstruction(Reader, OP(DIV, 8), Mask) || Op[2] != Coord || !TempSource(Op + 3, Coord, Packed) ||
        Op[5] != (CB | Lanes->FromXy) || Op[6] != Result->ExtentSlot || Op[7] != Result->ExtentIndex ||
        !MirrorFold(Reader, Coord, Lanes, &Fraction))
        return 0;
    if (!TempInstruction(Reader, OP(MUL, 8), Mask) || Op[2] != Coord || !TempSource(Op + 3, Coord, Packed) ||
        Op[5] != (CB | Lanes->FromXy) || Op[6] != Result->ExtentSlot || Op[7] != Result->ExtentIndex)
        return 0;
    if (!TempInstruction(Reader, OP(ADD, 8), Mask) || Op[2] != Coord || Op[3] != (CB | Lanes->FromXy) ||
        Op[4] != Result->OriginSlot || Op[5] != Result->OriginIndex || !TempSource(Op + 6, Coord, Packed))
        return 0;
    return TempUnary(Reader, OP(MOV, 5), Uv, 12, Coord, Lanes->ToZw) &&
           Instruction(Reader) && Op[0] == OP(ENDIF, 1) &&
           TempUnary(Reader, OP(MOV, 5), Coord, Mask, Uv, Lanes->FromZw) &&
           FilterSample(Reader, Result, Coord, Lanes, Packed) && Op[2] == Fraction;
}

static int FilterIndex(PS_PARSER *Reader, uint32_t Control, int Mirror)
{
    return TempUnary(Reader, OP(MOV, 5), Control, Mirror ? 4 : 8, Control, Mirror ? YYYY : ZZZZ);
}

static int FilterTap(const uint32_t *Operand, const LG110_PIXEL_SHADER *Result, uint32_t Control, uint32_t Swizzle)
{
    uint32_t Index = Result->Kind == LG110_PS_FILTER ? SELECT_COMPONENT(Z) : SELECT_W;
    return Operand[0] == (CB_RELATIVE | Swizzle) && Operand[1] == Result->TapsSlot &&
           Operand[2] == Result->TapsIndex && TempSource(Operand + 3, Control, Index);
}

static int FilterPair(PS_PARSER *Reader, const LG110_PIXEL_SHADER *Result, uint32_t Uv, uint32_t Sum, uint32_t Step)
{
    const uint32_t *Op = Reader->Op;
    int Mirror = Result->Kind == LG110_PS_FILTER;
    uint32_t Control = Mirror ? Step : Uv;
    uint32_t Plus, Minus, Pair, Saved;

    if (!FilterIndex(Reader, Control, Mirror) || !TempInstruction(Reader, OP(MUL, 11), Mirror ? 12 : 3) ||
        Op[2] != Step || Op[3] != (CB | (Mirror ? XXXY : XYXX)) || Op[4] != Result->FilterSlot ||
        Op[5] != Result->FilterIndex || !FilterTap(Op + 6, Result, Control, YYYY))
        return 0;
    if (Mirror)
    {
        if (!TempInstruction(Reader, OP(ADD, 7), 3) || !TempSource(Op + 3, Uv, XYXX) || !TempSource(Op + 5, Step, ZWZZ))
            return 0;
        Plus = Op[2];
        if (Plus == Uv || Plus == Sum || Plus == Step || !TempUnary(Reader, OP(MOV, 5), Uv, 12, Plus, XXXY) ||
            !MirrorSample(Reader, Result, Uv, Control, Plus, &FilterXy) || Op[2] != Plus)
            return 0;
        if (!TempInstruction(Reader, OP(ADD, 8), 12) || Op[2] != Step || !TempSource(Op + 3, Uv, XXXY) ||
            !TempNegated(Op + 5, Step, XXZW) || !TempUnary(Reader, OP(MOV, 5), Uv, 12, Step, XXZW) ||
            !MirrorSample(Reader, Result, Uv, Control, Step, &FilterZw))
            return 0;
        Minus = Op[2];
        if (Minus == Uv || Minus == Sum || Minus == Step || Minus == Plus)
            return 0;
    }
    else
    {
        if (!TempBinary(Reader, OP(ADD, 7), Step, 12, Uv, XXXY, Step, XXXY) ||
            !FilterSample(Reader, Result, Step, &FilterZw, XXZW))
            return 0;
        Plus = Op[2];
        if (Plus == Uv || Plus == Sum || Plus == Step || !TempInstruction(Reader, OP(ADD, 8), 3) ||
            Op[2] != Step || !TempSource(Op + 3, Uv, XYXX) || !TempNegated(Op + 5, Step, XYXX) ||
            !FilterSample(Reader, Result, Step, &FilterXy, XYXX) || Op[2] != Step)
            return 0;
        Minus = Step;
    }
    Pair = Mirror ? Plus : Minus;
    Saved = Mirror ? Minus : Plus;
    if (!TempBinary(Reader, OP(ADD, 7), Pair, 15, Plus, XYZW, Minus, XYZW) || !FilterIndex(Reader, Control, Mirror) ||
        !TempInstruction(Reader, OP(MUL, 10), 15) || Op[2] != Pair || !TempSource(Op + 3, Pair, XYZW) ||
        !FilterTap(Op + 5, Result, Control, XXXX))
        return 0;
    return TempUnary(Reader, OP(MOV, 5), Saved, 15, Sum, XYZW) &&
           TempBinary(Reader, OP(ADD, 7), Pair, 15, Saved, XYZW, Pair, XYZW) &&
           TempUnary(Reader, OP(MOV, 5), Sum, 15, Pair, XYZW);
}

static uint32_t TapCapacity(const PS_PARSER *Reader, uint32_t Base)
{
    uint32_t Available = Reader->ConstantCount - Base;
    return Available < LG110_FILTER_TAPS ? Available : LG110_FILTER_TAPS;
}

static int FilterProgram(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result, uint32_t Uv)
{
    const uint32_t *Op = Reader->Op;
    int Mirror = Result->Kind == LG110_PS_FILTER;
    uint32_t Control = Uv, Sum, Step;
    uint32_t CounterMask = Mirror ? 2 : 4, ScratchMask = Mirror ? 4 : 8;
    uint32_t Scratch = Mirror ? ZZZZ : WWWW;

    if (Mirror)
    {
        if (!TempUnary(Reader, OP(MOV, 5), Uv, 12, Uv, XXXY) || !TempInstruction(Reader, OP(NE, 8), 1) ||
            Op[2] == Uv || Op[3] != (CB | XXXX) || Op[4] != Result->ConstantSlot ||
            Op[5] >= Reader->ConstantCount || Op[6] != IMM(1) || Op[7])
            return 0;
        Control = Op[2];
        Result->FlagsSlot = Op[4];
        Result->FlagsIndex = Op[5];
        if (!MirrorSample(Reader, Result, Uv, Control, Control, &FilterYz))
            return 0;
    }
    else if (!FilterSample(Reader, Result, Uv, &FilterZw, XXXY))
        return 0;
    Sum = Op[2];
    if (Sum == Uv || Sum == Control || !TempInstruction(Reader, OP(MUL, 8), 15) || Op[2] != Sum ||
        !TempSource(Op + 3, Sum, XYZW) || Op[5] != (CB | XXXX) || Op[6] != Result->ConstantSlot ||
        Op[7] >= Reader->ConstantCount)
        return 0;
    Result->TapsSlot = Op[6];
    Result->TapsIndex = Op[7];
    Result->TapCapacity = TapCapacity(Reader, Result->TapsIndex);
    if (!TempUnary(Reader, OP(MOV, 5), Sum, 15, Sum, XYZW) || !TempInstruction(Reader, OP(MOV, 5), CounterMask) ||
        Op[2] != Control || Op[3] != IMM(1) || Op[4] != 1 || !Instruction(Reader) || Op[0] != OP(LOOP, 1))
        return 0;
    if (!FilterIndex(Reader, Control, Mirror) || !TempInstruction(Reader, OP(FTOI, 6), Mirror ? 8 : 1) ||
        Op[2] == Uv || Op[2] == Sum || (Mirror && Op[2] != Control) || Op[3] != (CB | ZZZZ) ||
        Op[4] != Result->ConstantSlot || Op[5] >= Reader->ConstantCount)
        return 0;
    Step = Op[2];
    Result->FilterSlot = Op[4];
    Result->FilterIndex = Op[5];
    if (!TempBinary(Reader, OP(IGE, 7), Control, ScratchMask, Control, Scratch, Step, Mirror ? WWWW : XXXX) ||
        !Instruction(Reader) || Op[0] != IF_NZ || !TempSource(Op + 1, Control, Mirror ? SELECT_COMPONENT(Z) : SELECT_W) ||
        !Instruction(Reader) || Op[0] != OP(BREAK, 1) || !Instruction(Reader) || Op[0] != OP(ENDIF, 1))
        return 0;
    if (!FilterPair(Reader, Result, Uv, Sum, Step) || !FilterIndex(Reader, Control, Mirror) ||
        !TempInstruction(Reader, OP(IADD, 7), ScratchMask) || Op[2] != Control || !TempSource(Op + 3, Control, Scratch) ||
        Op[5] != IMM(1) || Op[6] != 1 || !TempUnary(Reader, OP(MOV, 5), Control, CounterMask, Control, Scratch) ||
        !Instruction(Reader) || Op[0] != OP(ENDLOOP, 1))
        return 0;
    return Instruction(Reader) && Op[0] == OP(MOV, 5) && Op[1] == (REG(OUTPUT) | MASK(15)) && !Op[2] &&
           TempSource(Op + 3, Sum, XYZW) && Instruction(Reader) && Op[0] == OP(RET, 1) && !Reader->Remaining;
}

static int ScaleTest(PS_PARSER *Reader, const LG110_PIXEL_SHADER *Result, uint32_t Mask, uint32_t Swizzle)
{
    const uint32_t *Op = Reader->Op;
    return TempInstruction(Reader, OP(NE, 8), Mask) && Op[3] == (CB | Swizzle) &&
           Op[4] == Result->ScaleSlot && Op[5] == Result->ScaleIndex && Op[6] == IMM(1) && !Op[7];
}

static int CopyCoordinates(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result, uint32_t *Index)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Uv = Op[2], Clamped;

    if (Op[1] != (REG(TEMP) | MASK(1)) || Uv >= Reader->Temps || Op[3] != IMM(1) || Op[4] ||
        Op[5] != (CB | XXXX) || Op[6] != Result->ConstantSlot || Op[7] >= Reader->ConstantCount)
        return 0;
    Result->ScaleSlot = Op[6];
    Result->ScaleIndex = Op[7];
    if (!TempInstruction(Reader, OP(MUL, 8), 6) || Op[2] != Uv || Op[3] != (REG(INPUT) | XXYX) ||
        Op[4] != Result->Slots.Input || Op[5] != (CB | XXYX) || Op[6] != Result->ScaleSlot ||
        Op[7] != Result->ScaleIndex)
        return 0;
    if (!TempInstruction(Reader, OP(ADD, 8), 6) || Op[2] != Uv || Op[3] != (CB | XXYX) ||
        Op[4] != Result->ConstantSlot || Op[5] >= Reader->ConstantCount || !TempSource(Op + 6, Uv, XYZX))
        return 0;
    Result->OriginSlot = Op[4];
    Result->OriginIndex = Op[5];
    if (!TempInstruction(Reader, OP(MOVC, 9), 3) || Op[2] != Uv || !TempSource(Op + 3, Uv, XXXX) ||
        !TempSource(Op + 5, Uv, YZYY) || Op[7] != (REG(INPUT) | XYXX) || Op[8] != Result->Slots.Input)
        return 0;
    if (!ScaleTest(Reader, Result, 4, WWWW) || Op[2] != Uv ||
        !TempInstruction(Reader, OP(MAX, 8), 3) || Op[2] == Uv || !TempSource(Op + 3, Uv, XYXX) ||
        Op[5] != (CB | ZWZZ) || Op[6] != Result->OriginSlot || Op[7] != Result->OriginIndex)
        return 0;
    Clamped = Op[2];
    if (!TempInstruction(Reader, OP(MIN, 8), 3) || Op[2] != Clamped || !TempSource(Op + 3, Clamped, XYXX) ||
        Op[5] != (CB | ZWZZ) || Op[6] != Result->ConstantSlot || Op[7] >= Reader->ConstantCount)
        return 0;
    Result->ExtentSlot = Op[6];
    Result->ExtentIndex = Op[7];
    if (!TempInstruction(Reader, OP(MOVC, 9), 3) || !TempSource(Op + 3, Uv, ZZZZ) ||
        !TempSource(Op + 5, Clamped, XYXX) || !TempSource(Op + 7, Uv, XYXX))
        return 0;
    *Index = Op[2];
    Result->Kind = LG110_PS_COPY;
    return TempInstruction(Reader, OP(SAMPLE_L, 11), 15);
}

static int RgbLiteral(PS_PARSER *Reader, uint32_t Opcode, uint32_t Source, uint32_t Swizzle, uint32_t Value)
{
    const uint32_t *Op = Reader->Op;
    return TempInstruction(Reader, Opcode, 7) && TempSource(Op + 3, Source, Swizzle) &&
           Op[5] == IMM(4) && Op[6] == Value && Op[7] == Value && Op[8] == Value && !Op[9];
}

static int SrgbLerp(PS_PARSER *Reader, uint32_t Color, uint32_t High, uint32_t Low)
{
    const uint32_t *Op = Reader->Op;
    const uint32_t Threshold = 0x3b4d2e1c;

    if (!TempInstruction(Reader, OP(GE, 10), 14) || Op[2] != Color || Op[3] != IMM(4) ||
        Op[4] != Threshold || Op[5] != Threshold || Op[6] != Threshold || Op[7] != Threshold ||
        !TempSource(Op + 8, Color, XYZW))
        return 0;
    if (!TempInstruction(Reader, OP(AND, 7), 14) || Op[2] != Color || !TempSource(Op + 3, Color, XYZW) ||
        Op[5] != IMM(1) || Op[6] != 0x3f800000)
        return 0;
    if (!TempInstruction(Reader, OP(ADD, 8), 7) || Op[2] != Low || !TempSource(Op + 3, Low, XYZX) ||
        Op[5] != (REG(TEMP) | XYZX | D3D10_SB_OPERAND_EXTENDED_MASK) || Op[6] != NEGATE || Op[7] != High)
        return 0;
    return TempInstruction(Reader, OP(MUL, 7), 14) && Op[2] == Color &&
           TempSource(Op + 3, Color, XYZW) && TempSource(Op + 5, Low, XXYZ) &&
           TempInstruction(Reader, OP(ADD, 7), 14) && Op[2] == Color &&
           TempSource(Op + 3, High, XXYZ) && TempSource(Op + 5, Color, XYZW);
}

static int CopyColor(PS_PARSER *Reader, const LG110_PIXEL_SHADER *Result)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Sample = Op[2], Color, High, Low;

    if (!ScaleTest(Reader, Result, 1, ZZZZ) || Op[2] == Sample)
        return 0;
    Color = Op[2];
    if (!TempInstruction(Reader, OP(MOV, 5) | D3D10_SB_INSTRUCTION_SATURATE_MASK, 14) ||
        Op[2] != Color || !TempSource(Op + 3, Sample, XXYZ) ||
        !RgbLiteral(Reader, OP(MAX, 10), Color, YZWY, 0) || Op[2] == Sample || Op[2] == Color)
        return 0;
    High = Op[2];
    if (!TempInstruction(Reader, OP(LOG, 5), 7) || Op[2] != High || !TempSource(Op + 3, High, XYZX) ||
        !RgbLiteral(Reader, OP(MUL, 10), High, XYZX, 0x3ed55555) || Op[2] != High ||
        !TempInstruction(Reader, OP(EXP, 5), 7) || Op[2] != High || !TempSource(Op + 3, High, XYZX) ||
        !RgbLiteral(Reader, OP(MUL, 10), High, XYZX, 0x3f870a3d) || Op[2] != High ||
        !RgbLiteral(Reader, OP(ADD, 10), High, XYZX, 0xbd6147ae) || Op[2] != High)
        return 0;
    if (!RgbLiteral(Reader, OP(MUL, 10), Color, YZWY, 0x414eb852) ||
        Op[2] == Sample || Op[2] == Color || Op[2] == High)
        return 0;
    Low = Op[2];
    if (!SrgbLerp(Reader, Color, High, Low))
        return 0;
    return TempInstruction(Reader, OP(MOV, 5), 7) && Op[2] == High && TempSource(Op + 3, Color, YZWY) &&
           TempInstruction(Reader, OP(MOV, 5), 8) && Op[2] == High && TempSource(Op + 3, Sample, WWWW) &&
           TempInstruction(Reader, OP(MOV, 5), 15) && Op[2] == High && TempSource(Op + 3, High, XYZW) &&
           TempInstruction(Reader, OP(MOVC, 9), 15) && TempSource(Op + 3, Color, XXXX) &&
           TempSource(Op + 5, High, XYZW) && TempSource(Op + 7, Sample, XYZW);
}

typedef struct _WINDOW_OPERAND
{
    uint32_t Token, Role, Modifier;
} WINDOW_OPERAND;

typedef struct _WINDOW_STEP
{
    uint32_t Opcode;
    WINDOW_OPERAND Operands[6];
} WINDOW_STEP;

enum { Point, Texel, Saved, Color, Weight, Edge, Falloff, Divisor, WindowTempCount };
enum { WinSize, WinExtent, WinScale, WinOrigin, WinSampleExtent, WinFlags, WinColorKey, WinCapture,
       WinExtra, WinBrush, WinColorization, WinClient, WinFrameClient, WinFilter, WinTaps, WinSourceOrigin,
       WinClipMatrix0, WinClipMatrix1, WinClipRect0, WinClipRect1, WinClipRadiiX0, WinClipRadiiX1,
       WinClipRadiiY0, WinClipRadiiY1, WindowConstantCount };

enum { VisualSource, VisualBackdrop };
enum { VisualLinear, VisualPoint };

typedef struct _WINDOW_FLOW
{
    uint32_t Temps[WindowTempCount], Constants[WindowConstantCount];
    uint32_t Resources[2], Samplers[2];
} WINDOW_FLOW;

static int VisualBinding(uint32_t Slots[2], unsigned Role, uint32_t Index, uint32_t First, uint32_t Second)
{
    if ((Index != First && Index != Second) || Slots[1 - Role] == Index + 1)
        return 0;
    if (Slots[Role])
        return Slots[Role] == Index + 1;
    Slots[Role] = Index + 1;
    return 1;
}

static int WindowRegister(WINDOW_FLOW *Flow, unsigned Role, uint32_t Index)
{
    if (Flow->Temps[Role])
        return Flow->Temps[Role] == Index + 1;
    for (unsigned i = 0; i < WindowTempCount; ++i)
        if (Flow->Temps[i] == Index + 1)
            return 0;
    Flow->Temps[Role] = Index + 1;
    return 1;
}

static int WindowStep(const PS_PARSER *Reader, const LG110_PIXEL_SHADER *Result, WINDOW_FLOW *Flow,
                      const WINDOW_STEP *Step)
{
    const uint32_t *Op = Reader->Op;
    const unsigned Count = sizeof(Step->Operands) / sizeof(Step->Operands[0]);
    unsigned Length = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(Op[0]), At = 1;
    if ((Op[0] & ~D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH_MASK) != Step->Opcode)
        return 0;
    for (unsigned i = 0; i < Count && Step->Operands[i].Token; ++i)
    {
        const WINDOW_OPERAND *Operand = Step->Operands + i;
        uint32_t Token = Operand->Token, Role = Operand->Role, Index;
        if (At >= Length || Op[At++] != Token)
            return 0;
        if (Token == NULL_DEST)
            continue;
        if (Token == IMM(4))
        {
            if (Length - At < 4 || i + 1 >= Count || Op[At] != Role || Op[At + 1] != Operand->Modifier ||
                Op[At + 2] != Operand[1].Role || Op[At + 3] != Operand[1].Modifier)
                return 0;
            ++i;
            At += 4;
            continue;
        }
        if (Token & D3D10_SB_OPERAND_EXTENDED_MASK)
            if (At >= Length || Op[At++] != Operand->Modifier)
                return 0;
        if (At >= Length)
            return 0;
        Index = Op[At++];
        switch (DECODE_D3D10_SB_OPERAND_TYPE(Token))
        {
            case D3D10_SB_OPERAND_TYPE_TEMP:
                if (Index >= Reader->Temps || !WindowRegister(Flow, Role, Index))
                    return 0;
                break;
            case D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER:
                if (Index != Result->ConstantSlot || At >= Length || Op[At] >= Reader->ConstantCount)
                    return 0;
                Index = Op[At++];
                if (Role == WinClipMatrix0 || Role == WinClipMatrix1)
                {
                    if (Index < Operand->Modifier)
                        return 0;
                    Index -= Operand->Modifier;
                }
                if (Flow->Constants[Role] && Flow->Constants[Role] != Index + 1)
                    return 0;
                Flow->Constants[Role] = Index + 1;
                break;
            case D3D10_SB_OPERAND_TYPE_INPUT:
                if (Index != (Role == D3D10_SB_NAME_POSITION ? Reader->Position : Result->Slots.Input))
                    return 0;
                break;
            case D3D10_SB_OPERAND_TYPE_RESOURCE:
                if (Reader->Sampled == 2 ?
                    !VisualBinding(Flow->Resources, Role, Index, Result->Slots.Resource, Result->BackdropResource) :
                    Index != Result->Slots.Resource)
                    return 0;
                break;
            case D3D10_SB_OPERAND_TYPE_SAMPLER:
                if (Reader->Sampled == 2 ?
                    !VisualBinding(Flow->Samplers, Role, Index, Result->Slots.Sampler, Result->PointSampler) :
                    Index != Result->Slots.Sampler)
                    return 0;
                break;
            case D3D10_SB_OPERAND_TYPE_OUTPUT:
            case D3D10_SB_OPERAND_TYPE_IMMEDIATE32:
                if (Index != Role)
                    return 0;
                break;
            default:
                return 0;
        }
    }
    return At == Length;
}

static int MatchWindowSteps(PS_PARSER *Reader, const LG110_PIXEL_SHADER *Result, WINDOW_FLOW *Flow,
                            const WINDOW_STEP *Steps, size_t Count)
{
    for (size_t i = 0; i < Count; ++i)
        if ((i && !Instruction(Reader)) || !WindowStep(Reader, Result, Flow, Steps + i))
            return 0;
    return !Reader->Remaining;
}

#define STEP(Name, ...) {D3D10_SB_OPCODE_##Name, {__VA_ARGS__}}
#define DST(Role, Bits) {REG(TEMP) | MASK(Bits), Role, 0}
#define SRC(Role, Swizzle) {REG(TEMP) | Swizzle, Role, 0}
#define MOD(Role, Swizzle, Mod) {REG(TEMP) | Swizzle | D3D10_SB_OPERAND_EXTENDED_MASK, Role, Mod}
#define UNIFORM(Name, Swizzle) {CB | Swizzle, Win##Name, 0}
#define INDEXED_TAP(Swizzle, Role) {CB_RELATIVE | Swizzle, WinTaps, 0}, SRC(Role, SELECT_W)
#define NEG_CB(Name, Swizzle) {CB | Swizzle | D3D10_SB_OPERAND_EXTENDED_MASK, Win##Name, NEGATE}
#define INPUT_LANES(Swizzle) {REG(INPUT) | Swizzle, 0, 0}
#define POSITION_LANES(Swizzle) {REG(INPUT) | Swizzle, D3D10_SB_NAME_POSITION, 0}
#define LITERAL(Value) {IMM(1), Value, 0}
#define VECTOR4(X, Y, Z, W) {IMM(4), X, Y}, {0, Z, W}
#define SPLAT(Value, Bits) VECTOR4((Bits) & 1 ? Value : 0, (Bits) & 2 ? Value : 0, \
                                  (Bits) & 4 ? Value : 0, (Bits) & 8 ? Value : 0)
#define SAT_MOVE(Role, Bits, Source, Swizzle) \
    {D3D10_SB_OPCODE_MOV | D3D10_SB_INSTRUCTION_SATURATE_MASK, {DST(Role, Bits), SRC(Source, Swizzle)}}
#define BRANCH(Role, Lane) {IF_NZ & ~D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH_MASK, {SRC(Role, SELECT_COMPONENT(Lane))}}
#define KILL(Role, Lane) {DISCARD_NZ & ~D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH_MASK, {SRC(Role, SELECT_COMPONENT(Lane))}}
#define END_BRANCH {D3D10_SB_OPCODE_ENDIF, {{0}}}

static int DecodeWindowProgram(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result)
{
    enum { One = 0x3f800000, Half = 0x3f000000, HalfByte = 0x3b008081, Epsilon = 0x38d1b717 };
    static const WINDOW_STEP WindowSteps[] = {
        STEP(MOV, DST(Point, 1), LITERAL(0)),
        STEP(MUL, DST(Point, 6), INPUT_LANES(XXYX), UNIFORM(Size, XXYX)),
        STEP(LT, DST(Point, 8), LITERAL(0), UNIFORM(Extent, ZZZZ)),
        STEP(ADD, DST(Texel, 3), UNIFORM(Extent, XYXX), SRC(Point, YZYY)),
        STEP(DIV, DST(Texel, 3), SRC(Texel, XYXX), UNIFORM(Extent, ZWZZ)),
        STEP(MOVC, DST(Texel, 3), SRC(Point, WWWW), SRC(Texel, XYXX), INPUT_LANES(XYXX)),
        STEP(LT, DST(Point, 8), LITERAL(0), UNIFORM(Scale, XXXX)),
        STEP(MUL, DST(Texel, 12), SRC(Texel, XXXY), UNIFORM(Scale, XXXY)),
        STEP(ADD, DST(Texel, 12), UNIFORM(Origin, XXXY), SRC(Texel, XXZW)),
        STEP(MOVC, DST(Texel, 3), SRC(Point, WWWW), SRC(Texel, ZWZZ), SRC(Texel, XYXX)),
        STEP(NE, DST(Point, 8), UNIFORM(Scale, WWWW), LITERAL(0)),
        STEP(MAX, DST(Texel, 12), SRC(Texel, XXXY), UNIFORM(Origin, XXZW)),
        STEP(MIN, DST(Texel, 12), SRC(Texel, XXZW), UNIFORM(SampleExtent, XXZW)),
        STEP(MOVC, DST(Texel, 3), SRC(Point, WWWW), SRC(Texel, ZWZZ), SRC(Texel, XYXX)),
        STEP(SAMPLE_L, DST(Texel, 15), SRC(Texel, XYXX), {REG(RESOURCE) | XYZW, 0, 0}, {REG(SAMPLER), 0, 0}, LITERAL(0)),

        STEP(NE, DST(Point, 8), UNIFORM(Scale, ZZZZ), LITERAL(0)),
        SAT_MOVE(Saved, 7, Texel, XYZX),
        STEP(MAX, DST(Color, 7), SRC(Saved, XYZX), SPLAT(0, 7)),
        STEP(LOG, DST(Color, 7), SRC(Color, XYZX)),
        STEP(MUL, DST(Color, 7), SRC(Color, XYZX), SPLAT(0x3ed55555, 7)),
        STEP(EXP, DST(Color, 7), SRC(Color, XYZX)),
        STEP(MUL, DST(Color, 7), SRC(Color, XYZX), SPLAT(0x3f870a3d, 7)),
        STEP(ADD, DST(Color, 7), SRC(Color, XYZX), SPLAT(0xbd6147ae, 7)),
        STEP(MUL, DST(Weight, 7), SRC(Saved, XYZX), SPLAT(0x414eb852, 7)),
        STEP(GE, DST(Saved, 7), SPLAT(0x3b4d2e1c, 7), SRC(Saved, XYZX)),
        STEP(AND, DST(Saved, 7), SRC(Saved, XYZX), LITERAL(One)),
        STEP(ADD, DST(Weight, 7), SRC(Weight, XYZX), MOD(Color, XYZX, NEGATE)),
        STEP(MUL, DST(Saved, 7), SRC(Saved, XYZX), SRC(Weight, XYZX)),
        STEP(ADD, DST(Saved, 7), SRC(Color, XYZX), SRC(Saved, XYZX)),
        STEP(MOV, DST(Saved, 7), SRC(Saved, XYZX)),
        STEP(MOV, DST(Saved, 8), SRC(Texel, WWWW)),
        STEP(MOV, DST(Saved, 15), SRC(Saved, XYZW)),
        STEP(MOVC, DST(Texel, 15), SRC(Point, WWWW), SRC(Saved, XYZW), SRC(Texel, XYZW)),
        STEP(MOV, DST(Saved, 15), SRC(Texel, XYZW)),

        STEP(NE, DST(Point, 8), UNIFORM(Flags, WWWW), LITERAL(0)),
        STEP(ADD, DST(Color, 7), SRC(Texel, XYZX), NEG_CB(ColorKey, XYZX)),
        STEP(MAX, DST(Color, 8), MOD(Color, YYYY, ABSOLUTE), MOD(Color, ZZZZ, ABSOLUTE)),
        STEP(MAX, DST(Color, 1), MOD(Color, XXXX, ABSOLUTE), SRC(Color, WWWW)),
        STEP(LT, DST(Color, 1), SRC(Color, XXXX), LITERAL(HalfByte)),
        STEP(AND, DST(Point, 8), SRC(Point, WWWW), SRC(Color, XXXX)),
        KILL(Point, W),

        STEP(MOV, DST(Point, 8), LITERAL(One)),
        STEP(LT, DST(Color, 1), LITERAL(0), UNIFORM(Size, WWWW)),
        BRANCH(Color, X),
        STEP(LT, DST(Color, 1), LITERAL(0), UNIFORM(Capture, ZZZZ)),
        STEP(LT, DST(Color, 2), UNIFORM(Flags, XXXX), LITERAL(0x3fc00000)),
        STEP(AND, DST(Color, 1), SRC(Color, XXXX), SRC(Color, YYYY)),
        STEP(ADD, DST(Color, 6), INPUT_LANES(XZWX), NEG_CB(Capture, XXYX)),
        STEP(MOVC, DST(Color, 6), SRC(Color, XXXX), SRC(Color, XYZX), SRC(Point, XYZX)),
        STEP(MOVC, DST(Color, 9), SRC(Color, XXXX), UNIFORM(Capture, ZXXW), UNIFORM(Size, XXXY)),
        STEP(MUL, DST(Color, 9), SRC(Color, XXXW), SPLAT(Half, 11)),
        STEP(MAX, DST(Color, 9), SRC(Color, XXXW), SPLAT(0, 15)),
        STEP(LT, DST(Weight, 1), LITERAL(0), SRC(Color, XXXX)),
        STEP(LT, DST(Weight, 2), LITERAL(0), SRC(Color, WWWW)),
        STEP(AND, DST(Weight, 1), SRC(Weight, XXXX), SRC(Weight, YYYY)),
        STEP(MOVC, DST(Weight, 1), SRC(Weight, XXXX), LITERAL(One), LITERAL(0)),
        STEP(ADD, DST(Color, 6), SRC(Color, XYZX), MOD(Color, XXWX, NEGATE)),
        STEP(MAX, DST(Weight, 6), UNIFORM(Size, WWWW), SPLAT(0, 15)),
        STEP(MIN, DST(Weight, 6), SRC(Weight, XYZX), SRC(Color, XXWX)),
        STEP(ADD, DST(Edge, 3), SRC(Color, XWXX), MOD(Weight, YZYY, NEGATE)),
        STEP(ADD, DST(Edge, 3), MOD(Color, YZYY, ABSOLUTE), MOD(Edge, XYXX, NEGATE)),
        STEP(MAX, DST(Edge, 12), SRC(Weight, XXYZ), SPLAT(Epsilon, 15)),
        STEP(DIV, DST(Edge, 12), SPLAT(One, 15), SRC(Edge, XXZW)),
        STEP(MAX, DST(Falloff, 3), SRC(Edge, XYXX), SPLAT(0, 15)),
        STEP(MUL, DST(Falloff, 3), SRC(Falloff, XYXX), SRC(Edge, ZWZZ)),
        STEP(DP2, DST(Weight, 8), SRC(Falloff, XYXX), SRC(Falloff, XYXX)),
        STEP(SQRT, DST(Weight, 8), SRC(Weight, WWWW)),
        STEP(MUL, DST(Edge, 12), SRC(Falloff, XXXY), SRC(Edge, XXZW)),
        STEP(DP2, DST(Edge, 4), SRC(Edge, ZWZZ), SRC(Edge, ZWZZ)),
        STEP(SQRT, DST(Edge, 4), SRC(Edge, ZZZZ)),
        STEP(ADD, DST(Edge, 8), SRC(Weight, WWWW), LITERAL(0xbf800000)),
        STEP(MUL, DST(Weight, 8), SRC(Weight, WWWW), SRC(Edge, WWWW)),
        STEP(MAX, DST(Edge, 4), SRC(Edge, ZZZZ), LITERAL(Epsilon)),
        STEP(DIV, DST(Edge, 4), LITERAL(One), SRC(Edge, ZZZZ)),
        STEP(MUL, DST(Weight, 8), SRC(Weight, WWWW), SRC(Edge, ZZZZ)),
        STEP(ADD, DST(Color, 3), MOD(Color, YZYY, ABSOLUTE), MOD(Color, XWXX, NEGATE)),
        STEP(MAX, DST(Color, 1), SRC(Color, XXXX), SRC(Color, YYYY)),
        STEP(LT, DST(Color, 2), LITERAL(0), SRC(Edge, XXXX)),
        STEP(LT, DST(Color, 4), LITERAL(0), SRC(Edge, YYYY)),
        STEP(AND, DST(Color, 2), SRC(Color, YYYY), SRC(Color, ZZZZ)),
        STEP(LT, DST(Color, 4), LITERAL(Epsilon), SRC(Weight, YYYY)),
        STEP(AND, DST(Color, 2), SRC(Color, YYYY), SRC(Color, ZZZZ)),
        STEP(LT, DST(Color, 4), LITERAL(Epsilon), SRC(Weight, ZZZZ)),
        STEP(AND, DST(Color, 2), SRC(Color, YYYY), SRC(Color, ZZZZ)),
        STEP(MOVC, DST(Color, 2), SRC(Color, YYYY), LITERAL(One), LITERAL(0)),
        STEP(ADD, DST(Color, 4), SRC(Weight, WWWW), MOD(Color, XXXX, NEGATE)),
        STEP(MUL, DST(Color, 2), SRC(Color, YYYY), SRC(Color, ZZZZ)),
        STEP(ADD, DST(Color, 1), SRC(Color, XXXX), SRC(Color, YYYY)),
        STEP(ADD, DST(Color, 1), MOD(Color, XXXX, NEGATE), LITERAL(Half)),
        SAT_MOVE(Color, 1, Color, XXXX),
        STEP(MUL, DST(Color, 1), SRC(Color, XXXX), SRC(Weight, XXXX)),
        STEP(MOV, DST(Point, 8), SRC(Color, XXXX)),
        STEP(GE, DST(Color, 1), LITERAL(0), SRC(Color, XXXX)),
        KILL(Color, X),
        END_BRANCH,
        STEP(MOV, DST(Point, 8), SRC(Point, WWWW)),
        STEP(MUL, DST(Point, 8), UNIFORM(Size, ZZZZ), SRC(Point, WWWW)),

        STEP(NE, DST(Color, 1), UNIFORM(Extra, WWWW), LITERAL(0)),
        BRANCH(Color, X),
        STEP(MUL, DST(Color, 7), SRC(Texel, XYZX), SRC(Point, WWWW)),
        STEP(MUL, DST(Color, 8), SRC(Texel, WWWW), SRC(Point, WWWW)),
        STEP(MOV, DST(Weight, 7), SRC(Color, XYZX)),
        STEP(MOV, DST(Weight, 8), SRC(Color, WWWW)),
        STEP(MOV, DST(Color, 15), SRC(Weight, XYZW)),
        STEP(MOV, DST(Color, 15), SRC(Color, XYZW)),
        STEP(MOV, DST(Point, 1), LITERAL(0xffffffff)),
        END_BRANCH,

        STEP(MOV, DST(Weight, 1), SRC(Point, XXXX)),
        STEP(NOT, DST(Weight, 1), SRC(Weight, XXXX)),
        BRANCH(Weight, X),
        STEP(NE, DST(Weight, 1), UNIFORM(Flags, XXXX), LITERAL(0)),
        STEP(NE, DST(Weight, 2), UNIFORM(Flags, YYYY), LITERAL(0)),
        STEP(AND, DST(Weight, 1), SRC(Weight, XXXX), SRC(Weight, YYYY)),
        BRANCH(Weight, X),
        STEP(ADD, DST(Weight, 7), SRC(Texel, XYZX), NEG_CB(Brush, XYZX)),
        STEP(ADD, DST(Edge, 7), NEG_CB(Brush, XYZX), SPLAT(One, 7)),
        STEP(GE, DST(Falloff, 7), SRC(Texel, XYZX), UNIFORM(Brush, XYZX)),
        STEP(AND, DST(Falloff, 7), SRC(Falloff, XYZX), LITERAL(One)),
        STEP(ADD, DST(Edge, 7), SRC(Edge, XYZX), NEG_CB(Brush, XYZX)),
        STEP(MUL, DST(Edge, 7), SRC(Falloff, XYZX), SRC(Edge, XYZX)),
        STEP(ADD, DST(Edge, 7), UNIFORM(Brush, XYZX), SRC(Edge, XYZX)),
        STEP(ADD, DST(Falloff, 7), SRC(Edge, XYZX), MOD(Weight, XYZX, NEG_ABS)),
        STEP(MAX, DST(Divisor, 7), SRC(Edge, XYZX), SPLAT(0x3b808081, 7)),
        STEP(DIV, DST(Falloff, 7), SRC(Falloff, XYZX), SRC(Divisor, XYZX)),
        SAT_MOVE(Falloff, 7, Falloff, XYZX),
        STEP(GE, DST(Weight, 7), SPLAT(HalfByte, 7), MOD(Weight, XYZX, ABSOLUTE)),
        STEP(AND, DST(Weight, 7), SRC(Weight, XYZX), LITERAL(One)),
        STEP(GE, DST(Edge, 7), SPLAT(0x3cf0f0f1, 7), SRC(Edge, XYZX)),
        STEP(AND, DST(Edge, 7), SRC(Edge, XYZX), LITERAL(One)),
        STEP(MAX, DST(Weight, 7), SRC(Weight, XYZX), SRC(Edge, XYZX)),
        STEP(ADD, DST(Edge, 7), MOD(Falloff, XYZX, NEGATE), SPLAT(One, 7)),
        STEP(MUL, DST(Weight, 7), SRC(Weight, XYZX), SRC(Edge, XYZX)),
        STEP(ADD, DST(Weight, 7), SRC(Falloff, XYZX), SRC(Weight, XYZX)),
        STEP(MIN, DST(Weight, 8), SRC(Weight, YYYY), SRC(Weight, ZZZZ)),
        STEP(MIN, DST(Weight, 1), SRC(Weight, XXXX), SRC(Weight, WWWW)),
        STEP(GE, DST(Weight, 2), SRC(Texel, WWWW), LITERAL(HalfByte)),
        STEP(LT, DST(Weight, 4), UNIFORM(Extra, XXXX), LITERAL(One)),
        STEP(AND, DST(Weight, 2), SRC(Weight, YYYY), SRC(Weight, ZZZZ)),
        STEP(ADD, DST(Weight, 4), UNIFORM(Extra, XXXX), LITERAL(HalfByte)),
        STEP(GE, DST(Weight, 4), SRC(Weight, ZZZZ), SRC(Texel, WWWW)),
        STEP(ADD, DST(Weight, 8), MOD(Texel, WWWW, NEGATE), LITERAL(One)),
        STEP(ADD, DST(Edge, 1), NEG_CB(Extra, XXXX), LITERAL(One)),
        STEP(DIV, DST(Weight, 8), SRC(Weight, WWWW), SRC(Edge, XXXX)),
        STEP(MOVC, DST(Weight, 4), SRC(Weight, ZZZZ), LITERAL(One), SRC(Weight, WWWW)),
        STEP(MOVC, DST(Weight, 1), SRC(Weight, YYYY), SRC(Weight, ZZZZ), SRC(Weight, XXXX)),
        STEP(MUL, DST(Weight, 2), SRC(Edge, XXXX), SRC(Weight, XXXX)),
        STEP(MUL, DST(Edge, 7), UNIFORM(Brush, XYZX), SRC(Weight, YYYY)),
        STEP(ADD, DST(Edge, 7), SRC(Texel, XYZX), MOD(Edge, XYZX, NEGATE)),
        STEP(ADD, DST(Falloff, 7), UNIFORM(Colorization, XYZX), NEG_CB(Brush, XYZX)),
        STEP(MUL, DST(Falloff, 7), SRC(Falloff, XYZX), UNIFORM(Extra, XXXX)),
        STEP(MUL, DST(Weight, 13), SRC(Falloff, XXYZ), SRC(Weight, XXXX)),
        STEP(ADD, DST(Weight, 13), SRC(Edge, XXYZ), SRC(Weight, XXZW)),
        STEP(ADD, DST(Weight, 2), MOD(Weight, YYYY, NEGATE), LITERAL(One)),
        STEP(MOV, DST(Edge, 7), SRC(Weight, XZWX)),
        STEP(MOV, DST(Edge, 8), SRC(Weight, YYYY)),
        STEP(MOV, DST(Weight, 15), SRC(Edge, XYZW)),
        STEP(MUL, DST(Weight, 15), SRC(Weight, XYZW), SRC(Point, WWWW)),
        STEP(MOV, DST(Color, 15), SRC(Weight, XYZW)),
        STEP(MOV, DST(Point, 1), LITERAL(0xffffffff)),
        END_BRANCH,

        STEP(MOV, DST(Weight, 1), SRC(Point, XXXX)),
        STEP(NOT, DST(Weight, 1), SRC(Weight, XXXX)),
        BRANCH(Weight, X),
        STEP(NE, DST(Weight, 1), UNIFORM(Extra, ZZZZ), LITERAL(0)),
        BRANCH(Weight, X),
        STEP(GE, DST(Weight, 1), SRC(Point, YYYY), UNIFORM(Client, XXXX)),
        STEP(GE, DST(Weight, 2), SRC(Point, ZZZZ), UNIFORM(Client, YYYY)),
        STEP(AND, DST(Weight, 1), SRC(Weight, XXXX), SRC(Weight, YYYY)),
        STEP(LT, DST(Weight, 2), SRC(Point, YYYY), UNIFORM(Client, ZZZZ)),
        STEP(AND, DST(Weight, 1), SRC(Weight, XXXX), SRC(Weight, YYYY)),
        STEP(LT, DST(Weight, 2), SRC(Point, ZZZZ), UNIFORM(Client, WWWW)),
        STEP(AND, DST(Weight, 1), SRC(Weight, XXXX), SRC(Weight, YYYY)),
        STEP(GE, DST(Weight, 2), SRC(Point, YYYY), UNIFORM(FrameClient, XXXX)),
        STEP(GE, DST(Weight, 4), SRC(Point, ZZZZ), UNIFORM(FrameClient, YYYY)),
        STEP(AND, DST(Weight, 2), SRC(Weight, YYYY), SRC(Weight, ZZZZ)),
        STEP(LT, DST(Weight, 4), SRC(Point, YYYY), UNIFORM(FrameClient, ZZZZ)),
        STEP(AND, DST(Weight, 2), SRC(Weight, YYYY), SRC(Weight, ZZZZ)),
        STEP(LT, DST(Point, 2), SRC(Point, ZZZZ), UNIFORM(FrameClient, WWWW)),
        STEP(AND, DST(Point, 2), SRC(Weight, YYYY), SRC(Point, YYYY)),
        STEP(NOT, DST(Point, 4), SRC(Weight, XXXX)),
        STEP(GE, DST(Weight, 1), LITERAL(Half), UNIFORM(FrameClient, YYYY)),
        STEP(OR, DST(Point, 2), SRC(Point, YYYY), SRC(Weight, XXXX)),
        STEP(AND, DST(Point, 2), SRC(Point, ZZZZ), SRC(Point, YYYY)),
        BRANCH(Point, Y),
        STEP(MOV, DST(Weight, 15), SRC(Texel, XYZW)),
        STEP(LT, DST(Point, 2), SRC(Texel, WWWW), LITERAL(HalfByte)),
        STEP(MAX, DST(Point, 4), SRC(Texel, YYYY), SRC(Texel, ZZZZ)),
        STEP(MAX, DST(Point, 4), SRC(Texel, XXXX), SRC(Point, ZZZZ)),
        STEP(GE, DST(Point, 4), SRC(Point, ZZZZ), LITERAL(HalfByte)),
        STEP(AND, DST(Point, 2), SRC(Point, YYYY), SRC(Point, ZZZZ)),
        STEP(MOVC, DST(Point, 2), SRC(Point, YYYY), LITERAL(One), SRC(Texel, WWWW)),
        STEP(MOV, DST(Weight, 8), SRC(Point, YYYY)),
        STEP(MOV, DST(Texel, 15), SRC(Weight, XYZW)),
        STEP(MOV, DST(Saved, 15), SRC(Texel, XYZW)),
        STEP(ADD, DST(Point, 2), MOD(Point, YYYY, NEGATE), LITERAL(One)),
        STEP(MUL, DST(Weight, 15), UNIFORM(Brush, XYZW), SRC(Point, YYYY)),
        STEP(ADD, DST(Texel, 15), SRC(Texel, XYZW), SRC(Weight, XYZW)),
        STEP(MUL, DST(Texel, 15), SRC(Texel, XYZW), SRC(Point, WWWW)),
        STEP(MOV, DST(Color, 15), SRC(Texel, XYZW)),
        STEP(MOV, DST(Point, 1), LITERAL(0xffffffff)),
        END_BRANCH,
        END_BRANCH,

        STEP(MOV, DST(Point, 2), SRC(Point, XXXX)),
        STEP(NOT, DST(Point, 2), SRC(Point, YYYY)),
        BRANCH(Point, Y),
        STEP(NE, DST(Point, 2), UNIFORM(Flags, ZZZZ), LITERAL(0)),
        BRANCH(Point, Y),
        STEP(MOV, DST(Texel, 15), SRC(Saved, XYZW)),
        STEP(MUL, DST(Point, 2), SRC(Texel, WWWW), SRC(Point, WWWW)),
        STEP(MOV, DST(Texel, 15), SRC(Saved, XYZW)),
        STEP(MUL, DST(Texel, 7), SRC(Texel, XYZX), SRC(Point, YYYY)),
        STEP(MOV, DST(Texel, 7), SRC(Texel, XYZX)),
        STEP(MOV, DST(Texel, 8), SRC(Point, YYYY)),
        STEP(MOV, DST(Texel, 15), SRC(Texel, XYZW)),
        STEP(MOV, DST(Color, 15), SRC(Texel, XYZW)),
        STEP(MOV, DST(Point, 1), LITERAL(0xffffffff)),
        END_BRANCH,
        STEP(MOV, DST(Point, 1), SRC(Point, XXXX)),
        STEP(NOT, DST(Point, 1), SRC(Point, XXXX)),
        BRANCH(Point, X),
        STEP(MOV, DST(Texel, 15), SRC(Saved, XYZW)),
        STEP(MUL, DST(Point, 7), SRC(Texel, XYZX), SRC(Point, WWWW)),
        STEP(MOV, DST(Texel, 7), SRC(Point, XYZX)),
        STEP(MOV, DST(Texel, 8), SRC(Point, WWWW)),
        STEP(MOV, DST(Point, 15), SRC(Texel, XYZW)),
        STEP(MOV, DST(Color, 15), SRC(Point, XYZW)),
        END_BRANCH,
        END_BRANCH,
        END_BRANCH,
        END_BRANCH,
        STEP(MOV, {REG(OUTPUT) | MASK(15), 0, 0}, SRC(Color, XYZW)),
        {D3D10_SB_OPCODE_RET, {{0}}},
    };
    WINDOW_FLOW Flow = {0};
    if (!MatchWindowSteps(Reader, Result, &Flow, WindowSteps, sizeof(WindowSteps) / sizeof(WindowSteps[0])))
        return 0;
#define BIND(Name) Result->Name##Slot = Result->ConstantSlot; Result->Name##Index = Flow.Constants[Win##Name] - 1
    BIND(Size);
    BIND(Extent);
    BIND(Scale);
    BIND(Origin);
    BIND(SampleExtent);
    BIND(Flags);
    BIND(ColorKey);
    BIND(Capture);
    BIND(Extra);
    BIND(Brush);
    BIND(Colorization);
    BIND(Client);
    BIND(FrameClient);
#undef BIND
    Result->ConstantIndex = Result->SizeIndex;
    Result->ConstantComponent = D3D10_SB_4_COMPONENT_Z;
    Result->Kind = LG110_PS_WINDOW;
    return 1;
}

static int DecodeBorderProgram(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result)
{
    enum { Position, InnerRadius, Center, OuterRadius, Distance, Unit };
    enum { One = 0x3f800000, Half = 0x3f000000, Epsilon = 0x38d1b717 };
    static const WINDOW_STEP BorderSteps[] = {
        STEP(ADD, DST(Position, 3), INPUT_LANES(ZWZZ), NEG_CB(Client, XYXX)),
        STEP(ADD, DST(InnerRadius, 15), UNIFORM(Size, WWWW), SPLAT(0xbf800000, 15)),
        STEP(MAX, DST(InnerRadius, 15), SRC(InnerRadius, XYZW), SPLAT(0, 15)),

        STEP(MUL, DST(Position, 12), UNIFORM(Client, XXZW), SPLAT(Half, 15)),
        STEP(MAX, DST(Position, 12), SRC(Position, XXZW), SPLAT(0, 15)),
        STEP(LT, DST(Center, 1), LITERAL(0), SRC(Position, ZZZZ)),
        STEP(LT, DST(Center, 2), LITERAL(0), SRC(Position, WWWW)),
        STEP(AND, DST(Center, 1), SRC(Center, XXXX), SRC(Center, YYYY)),
        STEP(MOVC, DST(Center, 1), SRC(Center, XXXX), LITERAL(One), LITERAL(0)),
        STEP(ADD, DST(Center, 6), SRC(Position, XXYX), MOD(Position, XZWX, NEGATE)),
        STEP(MOV, DST(OuterRadius, 3), UNIFORM(Size, WWWW)),
        STEP(MAX, DST(OuterRadius, 12), UNIFORM(Size, WWWW), SPLAT(0, 15)),
        STEP(MIN, DST(OuterRadius, 12), SRC(OuterRadius, XXZW), SRC(Position, XXZW)),
        STEP(ADD, DST(Distance, 3), SRC(Position, ZWZZ), MOD(OuterRadius, ZWZZ, NEGATE)),
        STEP(ADD, DST(Distance, 3), MOD(Center, YZYY, ABSOLUTE), MOD(Distance, XYXX, NEGATE)),
        STEP(MAX, DST(Distance, 12), SRC(OuterRadius, XXZW), SPLAT(Epsilon, 15)),
        STEP(DIV, DST(Distance, 12), SPLAT(One, 15), SRC(Distance, XXZW)),
        STEP(MAX, DST(Unit, 3), SRC(Distance, XYXX), SPLAT(0, 15)),
        STEP(MUL, DST(Unit, 3), SRC(Unit, XYXX), SRC(Distance, ZWZZ)),
        STEP(DP2, DST(Center, 8), SRC(Unit, XYXX), SRC(Unit, XYXX)),
        STEP(SQRT, DST(Center, 8), SRC(Center, WWWW)),
        STEP(MUL, DST(Distance, 12), SRC(Unit, XXXY), SRC(Distance, XXZW)),
        STEP(DP2, DST(Distance, 4), SRC(Distance, ZWZZ), SRC(Distance, ZWZZ)),
        STEP(SQRT, DST(Distance, 4), SRC(Distance, ZZZZ)),
        STEP(ADD, DST(Distance, 8), SRC(Center, WWWW), LITERAL(0xbf800000)),
        STEP(MUL, DST(Center, 8), SRC(Center, WWWW), SRC(Distance, WWWW)),
        STEP(MAX, DST(Distance, 4), SRC(Distance, ZZZZ), LITERAL(Epsilon)),
        STEP(DIV, DST(Distance, 4), LITERAL(One), SRC(Distance, ZZZZ)),
        STEP(MUL, DST(Center, 8), SRC(Center, WWWW), SRC(Distance, ZZZZ)),
        STEP(ADD, DST(Position, 12), MOD(Center, XXYZ, ABSOLUTE), MOD(Position, XXZW, NEGATE)),
        STEP(MAX, DST(Position, 4), SRC(Position, ZZZZ), SRC(Position, WWWW)),
        STEP(LT, DST(Position, 8), LITERAL(0), SRC(Distance, XXXX)),
        STEP(LT, DST(Center, 2), LITERAL(0), SRC(Distance, YYYY)),
        STEP(AND, DST(Position, 8), SRC(Position, WWWW), SRC(Center, YYYY)),
        STEP(LT, DST(Center, 2), LITERAL(Epsilon), SRC(OuterRadius, ZZZZ)),
        STEP(AND, DST(Position, 8), SRC(Position, WWWW), SRC(Center, YYYY)),
        STEP(LT, DST(Center, 2), LITERAL(Epsilon), SRC(OuterRadius, WWWW)),
        STEP(AND, DST(Position, 8), SRC(Position, WWWW), SRC(Center, YYYY)),
        STEP(MOVC, DST(Position, 8), SRC(Position, WWWW), LITERAL(One), LITERAL(0)),
        STEP(ADD, DST(Center, 2), SRC(Center, WWWW), MOD(Position, ZZZZ, NEGATE)),
        STEP(MUL, DST(Position, 8), SRC(Position, WWWW), SRC(Center, YYYY)),
        STEP(ADD, DST(Position, 4), SRC(Position, ZZZZ), SRC(Position, WWWW)),
        STEP(ADD, DST(Position, 4), MOD(Position, ZZZZ, NEGATE), LITERAL(Half)),
        SAT_MOVE(Position, 4, Position, ZZZZ),
        STEP(MUL, DST(Position, 4), SRC(Position, ZZZZ), SRC(Center, XXXX)),

        STEP(ADD, DST(Center, 3), UNIFORM(Client, ZWZZ), SPLAT(0xbf800000, 3)),
        STEP(ADD, DST(Center, 3), SRC(Center, XYXX), SPLAT(0xbf800000, 3)),
        STEP(MUL, DST(Center, 3), SRC(Center, XYXX), SPLAT(Half, 3)),
        STEP(MAX, DST(Center, 3), SRC(Center, XYXX), SPLAT(0, 15)),
        STEP(LT, DST(Position, 8), LITERAL(0), SRC(Center, XXXX)),
        STEP(LT, DST(Center, 4), LITERAL(0), SRC(Center, YYYY)),
        STEP(AND, DST(Position, 8), SRC(Position, WWWW), SRC(Center, ZZZZ)),
        STEP(MOVC, DST(Position, 8), SRC(Position, WWWW), LITERAL(One), LITERAL(0)),
        STEP(ADD, DST(Center, 12), SRC(Center, XXXY), SPLAT(One, 15)),
        STEP(ADD, DST(Position, 3), SRC(Position, XYXX), MOD(Center, ZWZZ, NEGATE)),
        STEP(LT, DST(Center, 4), SRC(Position, XXXX), LITERAL(0)),
        STEP(LT, DST(Center, 8), SRC(Position, YYYY), LITERAL(0)),
        STEP(MOVC, DST(OuterRadius, 4), SRC(Center, WWWW), SRC(InnerRadius, XXXX), SRC(InnerRadius, ZZZZ)),
        STEP(MOVC, DST(InnerRadius, 1), SRC(Center, WWWW), SRC(InnerRadius, YYYY), SRC(InnerRadius, WWWW)),
        STEP(MOVC, DST(InnerRadius, 1), SRC(Center, ZZZZ), SRC(OuterRadius, ZZZZ), SRC(InnerRadius, XXXX)),
        STEP(MOV, DST(OuterRadius, 1), SRC(InnerRadius, XXXX)),
        STEP(MOV, DST(OuterRadius, 2), SRC(InnerRadius, XXXX)),
        STEP(MOV, DST(InnerRadius, 3), SRC(OuterRadius, XYXX)),
        STEP(MAX, DST(InnerRadius, 3), SRC(InnerRadius, XYXX), SPLAT(0, 15)),
        STEP(MIN, DST(InnerRadius, 3), SRC(InnerRadius, XYXX), SRC(Center, XYXX)),
        STEP(ADD, DST(InnerRadius, 12), SRC(Center, XXXY), MOD(InnerRadius, XXXY, NEGATE)),
        STEP(ADD, DST(InnerRadius, 12), MOD(Position, XXXY, ABSOLUTE), MOD(InnerRadius, XXZW, NEGATE)),
        STEP(MAX, DST(Center, 12), SRC(InnerRadius, XXXY), SPLAT(Epsilon, 15)),
        STEP(DIV, DST(Center, 12), SPLAT(One, 15), SRC(Center, XXZW)),
        STEP(MAX, DST(OuterRadius, 3), SRC(InnerRadius, ZWZZ), SPLAT(0, 15)),
        STEP(MUL, DST(OuterRadius, 3), SRC(OuterRadius, XYXX), SRC(Center, ZWZZ)),
        STEP(DP2, DST(OuterRadius, 4), SRC(OuterRadius, XYXX), SRC(OuterRadius, XYXX)),
        STEP(SQRT, DST(OuterRadius, 4), SRC(OuterRadius, ZZZZ)),
        STEP(MUL, DST(Center, 12), SRC(OuterRadius, XXXY), SRC(Center, XXZW)),
        STEP(DP2, DST(Center, 4), SRC(Center, ZWZZ), SRC(Center, ZWZZ)),
        STEP(SQRT, DST(Center, 4), SRC(Center, ZZZZ)),
        STEP(ADD, DST(Center, 8), SRC(OuterRadius, ZZZZ), LITERAL(0xbf800000)),
        STEP(MUL, DST(Center, 8), SRC(OuterRadius, ZZZZ), SRC(Center, WWWW)),
        STEP(MAX, DST(Center, 4), SRC(Center, ZZZZ), LITERAL(Epsilon)),
        STEP(DIV, DST(Center, 4), LITERAL(One), SRC(Center, ZZZZ)),
        STEP(MUL, DST(Center, 4), SRC(Center, WWWW), SRC(Center, ZZZZ)),
        STEP(ADD, DST(Position, 3), MOD(Position, XYXX, ABSOLUTE), MOD(Center, XYXX, NEGATE)),
        STEP(MAX, DST(Position, 1), SRC(Position, XXXX), SRC(Position, YYYY)),
        STEP(LT, DST(Position, 2), LITERAL(0), SRC(InnerRadius, ZZZZ)),
        STEP(LT, DST(InnerRadius, 4), LITERAL(0), SRC(InnerRadius, WWWW)),
        STEP(AND, DST(Position, 2), SRC(Position, YYYY), SRC(InnerRadius, ZZZZ)),
        STEP(LT, DST(InnerRadius, 4), LITERAL(Epsilon), SRC(InnerRadius, XXXX)),
        STEP(AND, DST(Position, 2), SRC(Position, YYYY), SRC(InnerRadius, ZZZZ)),
        STEP(LT, DST(InnerRadius, 1), LITERAL(Epsilon), SRC(InnerRadius, YYYY)),
        STEP(AND, DST(Position, 2), SRC(Position, YYYY), SRC(InnerRadius, XXXX)),
        STEP(MOVC, DST(Position, 2), SRC(Position, YYYY), LITERAL(One), LITERAL(0)),
        STEP(ADD, DST(InnerRadius, 1), SRC(Center, ZZZZ), MOD(Position, XXXX, NEGATE)),
        STEP(MUL, DST(Position, 2), SRC(Position, YYYY), SRC(InnerRadius, XXXX)),
        STEP(ADD, DST(Position, 1), SRC(Position, XXXX), SRC(Position, YYYY)),
        STEP(ADD, DST(Position, 1), MOD(Position, XXXX, NEGATE), LITERAL(Half)),
        SAT_MOVE(Position, 1, Position, XXXX),
        STEP(MUL, DST(Position, 1), SRC(Position, XXXX), SRC(Position, WWWW)),

        STEP(ADD, DST(Position, 1), SRC(Position, ZZZZ), MOD(Position, XXXX, NEGATE)),
        SAT_MOVE(Position, 1, Position, XXXX),
        STEP(GE, DST(Position, 2), LITERAL(0), SRC(Position, XXXX)),
        KILL(Position, Y),
        STEP(MUL, DST(Position, 2), UNIFORM(Brush, WWWW), UNIFORM(Size, ZZZZ)),
        STEP(MUL, DST(Position, 1), SRC(Position, YYYY), SRC(Position, XXXX)),
        STEP(MUL, DST(Position, 14), UNIFORM(Brush, XXYZ), SRC(Position, XXXX)),
        STEP(MOV, DST(InnerRadius, 7), SRC(Position, YZWY)),
        STEP(MOV, DST(InnerRadius, 8), SRC(Position, XXXX)),
        STEP(MOV, {REG(OUTPUT) | MASK(15), 0, 0}, SRC(InnerRadius, XYZW)),
        {D3D10_SB_OPCODE_RET, {{0}}},
    };
    WINDOW_FLOW Flow = {0};
    if (!MatchWindowSteps(Reader, Result, &Flow, BorderSteps, sizeof(BorderSteps) / sizeof(BorderSteps[0])))
        return 0;
    Result->ClientSlot = Result->SizeSlot = Result->BrushSlot = Result->ConstantSlot;
    Result->ClientIndex = Flow.Constants[WinClient] - 1;
    Result->SizeIndex = Flow.Constants[WinSize] - 1;
    Result->BrushIndex = Flow.Constants[WinBrush] - 1;
    Result->Kind = LG110_PS_BORDER;
    return 1;
}

static int DecodeProgressiveProgram(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result)
{
    enum { Ramp, Sample };
    enum { One = 0x3f800000, Two = 0x40000000, Three = 0x40400000, Five = 0x40a00000, Fifth = 0x3e4ccccd };
    static const WINDOW_STEP ProgressiveSteps[] = {
        STEP(ADD, DST(Ramp, 1), POSITION_LANES(YYYY), UNIFORM(Capture, YYYY)),
        STEP(NE, DST(Ramp, 2), UNIFORM(Extra, YYYY), LITERAL(0)),
        STEP(ADD, DST(Ramp, 4), UNIFORM(Extra, XXXX), MOD(Ramp, XXXX, NEGATE)),
        STEP(MOVC, DST(Ramp, 1), SRC(Ramp, YYYY), SRC(Ramp, XXXX), SRC(Ramp, ZZZZ)),
        STEP(DIV, DST(Ramp, 1), SRC(Ramp, XXXX), UNIFORM(Extra, XXXX)),
        STEP(MUL, DST(Ramp, 2), UNIFORM(Extra, ZZZZ), LITERAL(Fifth)),
        STEP(ADD, DST(Ramp, 2), SRC(Ramp, XXXX), MOD(Ramp, YYYY, NEGATE)),
        STEP(MUL, DST(Ramp, 2), SRC(Ramp, YYYY), LITERAL(Five)),
        SAT_MOVE(Ramp, 2, Ramp, YYYY),
        STEP(LT, DST(Ramp, 4), UNIFORM(Extra, ZZZZ), LITERAL(Three)),
        STEP(ADD, DST(Ramp, 8), UNIFORM(Extra, ZZZZ), LITERAL(Two)),
        STEP(MUL, DST(Ramp, 8), SRC(Ramp, WWWW), LITERAL(Fifth)),
        STEP(ADD, DST(Ramp, 1), SRC(Ramp, XXXX), MOD(Ramp, WWWW, NEGATE)),
        STEP(MUL, DST(Ramp, 1), SRC(Ramp, XXXX), LITERAL(Five)),
        STEP(ADD, DST(Ramp, 1), MOD(Ramp, XXXX, NEGATE), LITERAL(One)),
        SAT_MOVE(Ramp, 1, Ramp, XXXX),
        STEP(MIN, DST(Ramp, 1), SRC(Ramp, YYYY), SRC(Ramp, XXXX)),
        STEP(MOVC, DST(Ramp, 1), SRC(Ramp, ZZZZ), SRC(Ramp, XXXX), SRC(Ramp, YYYY)),

        STEP(MUL, DST(Ramp, 6), INPUT_LANES(XXYX), UNIFORM(Extent, XXYX)),
        STEP(ADD, DST(Ramp, 6), UNIFORM(Origin, XXYX), SRC(Ramp, XYZX)),
        STEP(MOV, DST(Sample, 3), SRC(Ramp, YZYY)),
        STEP(NE, DST(Ramp, 8), UNIFORM(Flags, XXXX), LITERAL(0)),
        BRANCH(Ramp, W),
        STEP(ADD, DST(Ramp, 6), SRC(Ramp, XYZX), NEG_CB(Origin, XXYX)),
        STEP(DIV, DST(Ramp, 6), SRC(Ramp, XYZX), UNIFORM(Extent, XXYX)),
        STEP(DIV, DST(Ramp, 6), MOD(Ramp, XYZX, ABSOLUTE), SPLAT(Two, 7)),
        STEP(FRC, DST(Sample, 12), MOD(Ramp, XXYZ, ABSOLUTE)),
        STEP(GE, DST(Ramp, 6), SRC(Ramp, XYZX), SPLAT(0, 15)),
        STEP(MOVC, DST(Ramp, 6), SRC(Ramp, XYZX), SRC(Sample, XZWX), MOD(Sample, XZWX, NEGATE)),
        STEP(MUL, DST(Ramp, 6), SRC(Ramp, XYZX), SPLAT(Two, 7)),
        STEP(ADD, DST(Ramp, 6), MOD(Ramp, XYZX, NEGATE), SPLAT(One, 7)),
        STEP(ADD, DST(Ramp, 6), MOD(Ramp, XYZX, NEG_ABS), SPLAT(One, 7)),
        STEP(MUL, DST(Ramp, 6), SRC(Ramp, XYZX), UNIFORM(Extent, XXYX)),
        STEP(ADD, DST(Ramp, 6), UNIFORM(Origin, XXYX), SRC(Ramp, XYZX)),
        STEP(MOV, DST(Sample, 3), SRC(Ramp, YZYY)),
        END_BRANCH,
        STEP(MOV, DST(Ramp, 6), SRC(Sample, XXYX)),
        STEP(MAX, DST(Ramp, 6), SRC(Ramp, XYZX), UNIFORM(Origin, XZWX)),
        STEP(MIN, DST(Ramp, 6), SRC(Ramp, XYZX), UNIFORM(Extent, XZWX)),
        STEP(SAMPLE_L, DST(Sample, 15), SRC(Ramp, YZYY), {REG(RESOURCE) | XYZW, 0, 0}, {REG(SAMPLER), 0, 0}, LITERAL(0)),
        STEP(MUL, DST(Ramp, 14), SRC(Sample, XXYZ), SRC(Ramp, XXXX)),
        STEP(MOV, DST(Sample, 7), SRC(Ramp, YZWY)),
        STEP(MOV, DST(Sample, 8), SRC(Ramp, XXXX)),
        STEP(MOV, {REG(OUTPUT) | MASK(15), 0, 0}, SRC(Sample, XYZW)),
        {D3D10_SB_OPCODE_RET, {{0}}},
    };
    WINDOW_FLOW Flow = {0};
    if (!MatchWindowSteps(Reader, Result, &Flow, ProgressiveSteps, sizeof(ProgressiveSteps) / sizeof(ProgressiveSteps[0])))
        return 0;
    Result->CaptureSlot = Result->ExtraSlot = Result->FlagsSlot = Result->ConstantSlot;
    Result->OriginSlot = Result->ExtentSlot = Result->ConstantSlot;
    Result->CaptureIndex = Flow.Constants[WinCapture] - 1;
    Result->ExtraIndex = Flow.Constants[WinExtra] - 1;
    Result->FlagsIndex = Flow.Constants[WinFlags] - 1;
    Result->OriginIndex = Flow.Constants[WinOrigin] - 1;
    Result->ExtentIndex = Flow.Constants[WinExtent] - 1;
    Result->Kind = LG110_PS_PROGRESSIVE;
    return 1;
}

static int DecodeShadowProgram(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result)
{
    enum { Coord, Horizontal };
    enum { Half = 0x3f000000, One = 0x3f800000, MaxAlpha = 0x437f0000, Scale = 0x43800000 };
    static const WINDOW_STEP ShadowSteps[] = {
        STEP(ADD, DST(Coord, 3), POSITION_LANES(XYXX), SPLAT(0xbf000000u, 3)),
        STEP(ADD, DST(Coord, 3), SRC(Coord, XYXX), NEG_CB(Capture, XYXX)),
        STEP(LT, DST(Coord, 4), LITERAL(0), UNIFORM(Extra, XXXX)),
        BRANCH(Coord, Z),
        STEP(ADD, DST(Coord, 3), SRC(Coord, XYXX), SPLAT(Half, 3)),
        STEP(MUL, DST(Coord, 12), UNIFORM(Size, XXXY), SPLAT(Half, 15)),
        STEP(ADD, DST(Coord, 3), SRC(Coord, XYXX), MOD(Coord, ZWZZ, NEGATE)),
        STEP(ADD, DST(Coord, 12), SRC(Coord, XXZW), NEG_CB(Extra, XXXX)),
        STEP(ADD, DST(Coord, 3), MOD(Coord, XYXX, ABSOLUTE), MOD(Coord, ZWZZ, NEGATE)),
        STEP(MAX, DST(Coord, 12), SRC(Coord, XXXY), SPLAT(0, 15)),
        STEP(DP2, DST(Coord, 4), SRC(Coord, ZWZZ), SRC(Coord, ZWZZ)),
        STEP(SQRT, DST(Coord, 4), SRC(Coord, ZZZZ)),
        STEP(MAX, DST(Coord, 1), SRC(Coord, XXXX), SRC(Coord, YYYY)),
        STEP(MIN, DST(Coord, 1), SRC(Coord, XXXX), LITERAL(0)),
        STEP(ADD, DST(Coord, 1), SRC(Coord, ZZZZ), SRC(Coord, XXXX)),
        STEP(ADD, DST(Coord, 1), SRC(Coord, XXXX), NEG_CB(Extra, XXXX)),
        STEP(ADD, DST(Coord, 1), MOD(Coord, XXXX, NEGATE), LITERAL(Half)),
        STEP(GE, DST(Coord, 1), SRC(Coord, XXXX), LITERAL(One)),
        KILL(Coord, X),
        END_BRANCH,

        STEP(ADD, DST(Coord, 3), POSITION_LANES(XYXX), NEG_CB(Client, XYXX)),
        STEP(FTOI, DST(Coord, 3), SRC(Coord, XYXX)),
        STEP(MOV, DST(Horizontal, 1), SRC(Coord, XXXX)),
        STEP(MOV, DST(Horizontal, 2), LITERAL(0)),
        STEP(MOV, DST(Horizontal, 4), LITERAL(0)),
        STEP(MOV, DST(Horizontal, 7), SRC(Horizontal, XYZX)),
        STEP(LD, DST(Horizontal, 15), SRC(Horizontal, XYXZ), {REG(RESOURCE) | XYZW, 0, 0}),
        STEP(MOV, DST(Coord, 1), SRC(Coord, YYYY)),
        STEP(MOV, DST(Coord, 2), LITERAL(1)),
        STEP(MOV, DST(Coord, 4), LITERAL(0)),
        STEP(MOV, DST(Coord, 7), SRC(Coord, XYZX)),
        STEP(LD, DST(Coord, 15), SRC(Coord, XYXZ), {REG(RESOURCE) | XYZW, 0, 0}),

        STEP(MUL, DST(Coord, 3), SRC(Horizontal, XYXX), SRC(Coord, XYXX)),
        STEP(DIV, DST(Coord, 3), SRC(Coord, XYXX), SPLAT(Scale, 3)),
        STEP(ROUND_NI, DST(Coord, 3), SRC(Coord, XYXX)),
        STEP(ADD, DST(Coord, 4), SRC(Coord, XXXX), SRC(Coord, YYYY)),
        STEP(MUL, DST(Coord, 1), SRC(Coord, XXXX), SRC(Coord, YYYY)),
        STEP(DIV, DST(Coord, 1), SRC(Coord, XXXX), LITERAL(Scale)),
        STEP(ROUND_NI, DST(Coord, 1), SRC(Coord, XXXX)),
        STEP(ADD, DST(Coord, 1), SRC(Coord, ZZZZ), MOD(Coord, XXXX, NEGATE)),
        STEP(MIN, DST(Coord, 1), SRC(Coord, XXXX), LITERAL(MaxAlpha)),
        STEP(DIV, DST(Coord, 1), SRC(Coord, XXXX), LITERAL(Scale)),
        STEP(MOV, DST(Horizontal, 1), LITERAL(0)),
        STEP(MOV, DST(Horizontal, 2), LITERAL(0)),
        STEP(MOV, DST(Horizontal, 4), LITERAL(0)),
        STEP(MOV, DST(Horizontal, 8), SRC(Coord, XXXX)),
        STEP(MOV, {REG(OUTPUT) | MASK(15), 0, 0}, SRC(Horizontal, XYZW)),
        {D3D10_SB_OPCODE_RET, {{0}}},
    };
    WINDOW_FLOW Flow = {0};
    if (!MatchWindowSteps(Reader, Result, &Flow, ShadowSteps, sizeof(ShadowSteps) / sizeof(ShadowSteps[0])))
        return 0;
    Result->CaptureSlot = Result->ExtraSlot = Result->SizeSlot = Result->ClientSlot = Result->ConstantSlot;
    Result->CaptureIndex = Flow.Constants[WinCapture] - 1;
    Result->ExtraIndex = Flow.Constants[WinExtra] - 1;
    Result->SizeIndex = Flow.Constants[WinSize] - 1;
    Result->ClientIndex = Flow.Constants[WinClient] - 1;
    Result->Kind = LG110_PS_SHADOW;
    return 1;
}

static int DecodeKawaseProgram(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result)
{
    enum { Uv, Sum, Tap, Prior };
    static const WINDOW_STEP KawaseSteps[] = {
        STEP(MUL, DST(Uv, 3), INPUT_LANES(XYXX), UNIFORM(Extent, XYXX)),
        STEP(ADD, DST(Uv, 3), UNIFORM(Origin, XYXX), SRC(Uv, XYXX)),
        STEP(MOV, DST(Sum, 1), LITERAL(0)),
        STEP(MOV, DST(Sum, 2), LITERAL(0)),
        STEP(MOV, DST(Sum, 4), LITERAL(0)),
        STEP(MOV, DST(Uv, 4), LITERAL(0)),
        {D3D10_SB_OPCODE_LOOP, {{0}}},
        STEP(MOV, DST(Uv, 8), SRC(Uv, ZZZZ)),
        STEP(FTOI, DST(Sum, 8), UNIFORM(Filter, ZZZZ)),
        STEP(IGE, DST(Uv, 8), SRC(Uv, WWWW), SRC(Sum, WWWW)),
        BRANCH(Uv, W),
        {D3D10_SB_OPCODE_BREAK, {{0}}},
        END_BRANCH,
        STEP(MOV, DST(Uv, 8), SRC(Uv, ZZZZ)),
        STEP(MUL, DST(Tap, 3), UNIFORM(Filter, XYXX), INDEXED_TAP(XYXX, Uv)),
        STEP(ADD, DST(Tap, 3), SRC(Uv, XYXX), SRC(Tap, XYXX)),
        STEP(MAX, DST(Tap, 3), SRC(Tap, XYXX), UNIFORM(Origin, ZWZZ)),
        STEP(MIN, DST(Tap, 3), SRC(Tap, XYXX), UNIFORM(Extent, ZWZZ)),
        STEP(SAMPLE_L, DST(Tap, 15), SRC(Tap, XYXX), {REG(RESOURCE) | XYZW, 0, 0}, {REG(SAMPLER), 0, 0}, LITERAL(0)),
        STEP(MOV, DST(Uv, 8), SRC(Uv, ZZZZ)),
        STEP(MUL, DST(Tap, 7), SRC(Tap, XYZX), INDEXED_TAP(ZZZZ, Uv)),
        STEP(MOV, DST(Prior, 7), SRC(Sum, XYZX)),
        STEP(ADD, DST(Tap, 7), SRC(Prior, XYZX), SRC(Tap, XYZX)),
        STEP(MOV, DST(Sum, 7), SRC(Tap, XYZX)),
        STEP(MOV, DST(Uv, 8), SRC(Uv, ZZZZ)),
        STEP(IADD, DST(Uv, 8), SRC(Uv, WWWW), LITERAL(1)),
        STEP(MOV, DST(Uv, 4), SRC(Uv, WWWW)),
        {D3D10_SB_OPCODE_ENDLOOP, {{0}}},

        STEP(NE, DST(Uv, 1), UNIFORM(Flags, ZZZZ), LITERAL(0)),
        BRANCH(Uv, X),
        STEP(MOV, DST(Uv, 7), SRC(Sum, XYZX)),
        STEP(DP3, DST(Uv, 1), SRC(Uv, XYZX), VECTOR4(0x3e59b3d0, 0x3f371759, 0x3d93dd98, 0)),
        STEP(MOV, DST(Uv, 14), SRC(Sum, XXYZ)),
        STEP(ADD, DST(Uv, 14), SRC(Uv, XYZW), MOD(Uv, XXXX, NEGATE)),
        STEP(MUL, DST(Uv, 14), UNIFORM(Extra, YYYY), SRC(Uv, XYZW)),
        STEP(ADD, DST(Uv, 7), SRC(Uv, XXXX), SRC(Uv, YZWY)),
        SAT_MOVE(Uv, 7, Uv, XYZX),
        STEP(MOV, DST(Sum, 7), SRC(Uv, XYZX)),

        STEP(ADD, DST(Tap, 3), POSITION_LANES(XYXX), UNIFORM(Capture, XYXX)),
        STEP(FTOU, DST(Tap, 3), SRC(Tap, XYXX)),
        STEP(FTOU, DST(Uv, 8), UNIFORM(Extra, ZZZZ)),
        STEP(UDIV, DST(Tap, 3), {NULL_DEST, 0, 0}, SRC(Tap, XYXX), SRC(Uv, WWWW)),
        STEP(AND, DST(Uv, 8), SRC(Tap, XXXX), LITERAL(255)),
        STEP(AND, DST(Sum, 8), SRC(Tap, YYYY), LITERAL(255)),
        STEP(ISHL, DST(Sum, 8), SRC(Sum, WWWW), LITERAL(8)),
        STEP(OR, DST(Uv, 8), SRC(Uv, WWWW), SRC(Sum, WWWW)),
        STEP(USHR, DST(Sum, 8), SRC(Uv, WWWW), LITERAL(7)),
        STEP(XOR, DST(Uv, 8), SRC(Uv, WWWW), SRC(Sum, WWWW)),
        STEP(IMUL, {NULL_DEST, 0, 0}, DST(Tap, 1), SRC(Uv, WWWW), LITERAL(0x9e3779b1u)),
        STEP(USHR, DST(Uv, 8), SRC(Tap, XXXX), LITERAL(15)),
        STEP(XOR, DST(Uv, 8), SRC(Tap, XXXX), SRC(Uv, WWWW)),
        STEP(IMUL, {NULL_DEST, 0, 0}, DST(Tap, 1), SRC(Uv, WWWW), LITERAL(0x85ebca77u)),
        STEP(USHR, DST(Uv, 8), SRC(Tap, XXXX), LITERAL(13)),
        STEP(XOR, DST(Uv, 8), SRC(Tap, XXXX), SRC(Uv, WWWW)),
        STEP(FTOU, DST(Sum, 8), UNIFORM(Extra, XXXX)),
        STEP(UDIV, {NULL_DEST, 0, 0}, DST(Tap, 1), SRC(Uv, WWWW), SRC(Sum, WWWW)),
        STEP(UTOF, DST(Uv, 8), SRC(Tap, XXXX)),
        STEP(DIV, DST(Uv, 8), SRC(Uv, WWWW), LITERAL(0x437f0000)),
        STEP(ADD, DST(Uv, 7), SRC(Uv, XYZX), SRC(Uv, WWWW)),
        SAT_MOVE(Uv, 7, Uv, XYZX),
        STEP(MOV, DST(Sum, 7), SRC(Uv, XYZX)),
        END_BRANCH,
        STEP(MOV, DST(Uv, 7), SRC(Sum, XYZX)),
        STEP(MOV, DST(Uv, 7), SRC(Uv, XYZX)),
        STEP(MOV, DST(Uv, 8), LITERAL(0x3f800000)),
        STEP(MOV, {REG(OUTPUT) | MASK(15), 0, 0}, SRC(Uv, XYZW)),
        {D3D10_SB_OPCODE_RET, {{0}}},
    };
    WINDOW_FLOW Flow = {0};
    if (!MatchWindowSteps(Reader, Result, &Flow, KawaseSteps, sizeof(KawaseSteps) / sizeof(KawaseSteps[0])))
        return 0;
    Result->OriginSlot = Result->ExtentSlot = Result->FilterSlot = Result->TapsSlot = Result->ConstantSlot;
    Result->CaptureSlot = Result->ExtraSlot = Result->FlagsSlot = Result->ConstantSlot;
    Result->OriginIndex = Flow.Constants[WinOrigin] - 1;
    Result->ExtentIndex = Flow.Constants[WinExtent] - 1;
    Result->FilterIndex = Flow.Constants[WinFilter] - 1;
    Result->TapsIndex = Flow.Constants[WinTaps] - 1;
    Result->TapCapacity = TapCapacity(Reader, Result->TapsIndex);
    Result->CaptureIndex = Flow.Constants[WinCapture] - 1;
    Result->ExtraIndex = Flow.Constants[WinExtra] - 1;
    Result->FlagsIndex = Flow.Constants[WinFlags] - 1;
    Result->Kind = LG110_PS_KAWASE;
    return 1;
}

static int DecodeBackdropProgram(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result)
{
    enum { Control, Bg, Mixed, LumBg, Tint, Clip };
    enum { Half = 0x3f000000, One = 0x3f800000, Epsilon = 0x3727c5ac };
#define BLEND_LUMA VECTOR4(0x3e99999a, 0x3f170a3d, 0x3de147ae, 0)
    static const WINDOW_STEP BackdropSteps[] = {
        STEP(MOV, DST(Control, 1), LITERAL(0)),
        STEP(ADD, DST(Control, 6), INPUT_LANES(XZWX), NEG_CB(Capture, XXYX)),
        STEP(MUL, DST(Control, 6), SRC(Control, XYZX), UNIFORM(Capture, XZWX)),
        SAT_MOVE(Control, 6, Control, XYZX),
        STEP(MUL, DST(Control, 6), SRC(Control, XYZX), UNIFORM(Extent, XXYX)),
        STEP(MIN, DST(Control, 6), SRC(Control, XYZX), UNIFORM(Extent, XZWX)),
        STEP(SAMPLE_L, DST(Bg, 15), SRC(Control, YZYY), {REG(RESOURCE) | XYZW, 0, 0}, {REG(SAMPLER), 0, 0}, LITERAL(0)),

        STEP(ADD, DST(Control, 6), INPUT_LANES(XZWX), NEG_CB(Client, XXYX)),
        STEP(ADD, DST(Control, 6), MOD(Control, XYZX, ABSOLUTE), NEG_CB(Client, XZWX)),
        STEP(MAX, DST(Mixed, 3), SRC(Control, YZYY), SPLAT(0, 15)),
        STEP(DP2, DST(Control, 8), SRC(Mixed, XYXX), SRC(Mixed, XYXX)),
        STEP(SQRT, DST(Control, 8), SRC(Control, WWWW)),
        STEP(MAX, DST(Control, 2), SRC(Control, YYYY), SRC(Control, ZZZZ)),
        STEP(MIN, DST(Control, 2), SRC(Control, YYYY), LITERAL(0)),
        STEP(ADD, DST(Control, 2), SRC(Control, WWWW), SRC(Control, YYYY)),
        STEP(ADD, DST(Control, 2), SRC(Control, YYYY), NEG_CB(Size, WWWW)),
        STEP(ADD, DST(Control, 2), MOD(Control, YYYY, NEGATE), LITERAL(Half)),
        SAT_MOVE(Control, 2, Control, YYYY),
        STEP(MUL, DST(Control, 4), UNIFORM(Size, ZZZZ), UNIFORM(Extra, WWWW)),
        STEP(MUL, DST(Control, 2), SRC(Control, ZZZZ), SRC(Control, YYYY)),

        STEP(LT, DST(Control, 4), LITERAL(0), UNIFORM(Extra, XXXX)),
        BRANCH(Control, Z),
        STEP(DP3, DST(Control, 4), UNIFORM(Brush, XYZX), BLEND_LUMA),
        STEP(MOV, DST(Mixed, 7), SRC(Bg, XYZX)),
        STEP(DP3, DST(Control, 8), SRC(Bg, XYZX), BLEND_LUMA),
        STEP(ADD, DST(Control, 8), SRC(Control, ZZZZ), MOD(Control, WWWW, NEGATE)),
        STEP(ADD, DST(LumBg, 7), SRC(Bg, XYZX), SRC(Control, WWWW)),
        STEP(MOV, DST(Mixed, 7), SRC(LumBg, XYZX)),

        STEP(MIN, DST(Control, 8), SRC(LumBg, XXXX), SRC(LumBg, YYYY)),
        STEP(MIN, DST(Control, 8), SRC(Control, WWWW), SRC(LumBg, ZZZZ)),
        STEP(MAX, DST(Mixed, 8), SRC(LumBg, XXXX), SRC(LumBg, YYYY)),
        STEP(MAX, DST(Mixed, 8), SRC(Mixed, WWWW), SRC(LumBg, ZZZZ)),
        STEP(DP3, DST(LumBg, 8), SRC(LumBg, XYZX), BLEND_LUMA),
        STEP(LT, DST(Tint, 1), SRC(Control, WWWW), LITERAL(0)),
        STEP(ADD, DST(Tint, 14), SRC(LumBg, XXYZ), MOD(LumBg, WWWW, NEGATE)),
        STEP(MUL, DST(Tint, 14), SRC(Tint, XYZW), SRC(LumBg, WWWW)),
        STEP(ADD, DST(Control, 8), SRC(LumBg, WWWW), MOD(Control, WWWW, NEGATE)),
        STEP(MAX, DST(Control, 8), SRC(Control, WWWW), LITERAL(Epsilon)),
        STEP(DIV, DST(Tint, 14), SRC(Tint, XYZW), SRC(Control, WWWW)),
        STEP(ADD, DST(Tint, 14), SRC(LumBg, WWWW), SRC(Tint, XYZW)),
        STEP(MOVC, DST(LumBg, 7), SRC(Tint, XXXX), SRC(Tint, YZWY), SRC(LumBg, XYZX)),
        STEP(MOV, DST(Mixed, 7), SRC(LumBg, XYZX)),

        STEP(LT, DST(Control, 8), LITERAL(One), SRC(Mixed, WWWW)),
        BRANCH(Control, W),
        STEP(ADD, DST(LumBg, 7), SRC(LumBg, XYZX), MOD(LumBg, WWWW, NEGATE)),
        STEP(ADD, DST(Control, 8), MOD(LumBg, WWWW, NEGATE), LITERAL(One)),
        STEP(MUL, DST(LumBg, 7), SRC(LumBg, XYZX), SRC(Control, WWWW)),
        STEP(ADD, DST(Control, 8), SRC(Mixed, WWWW), MOD(LumBg, WWWW, NEGATE)),
        STEP(MAX, DST(Control, 8), SRC(Control, WWWW), LITERAL(Epsilon)),
        STEP(DIV, DST(LumBg, 7), SRC(LumBg, XYZX), SRC(Control, WWWW)),
        STEP(ADD, DST(LumBg, 7), SRC(LumBg, WWWW), SRC(LumBg, XYZX)),
        STEP(MOV, DST(Mixed, 7), SRC(LumBg, XYZX)),
        END_BRANCH,

        STEP(MOV, DST(LumBg, 7), SRC(Mixed, XYZX)),
        STEP(ADD, DST(LumBg, 7), SRC(LumBg, XYZX), MOD(Bg, XYZX, NEGATE)),
        STEP(MUL, DST(LumBg, 7), UNIFORM(Extra, XXXX), SRC(LumBg, XYZX)),
        STEP(ADD, DST(LumBg, 7), SRC(Bg, XYZX), SRC(LumBg, XYZX)),

        STEP(DP3, DST(Control, 8), SRC(LumBg, XYZX), BLEND_LUMA),
        STEP(MOV, DST(Mixed, 7), UNIFORM(Brush, XYZX)),
        STEP(ADD, DST(Control, 4), SRC(Control, WWWW), MOD(Control, ZZZZ, NEGATE)),
        STEP(ADD, DST(Tint, 7), UNIFORM(Brush, XYZX), SRC(Control, ZZZZ)),
        STEP(MOV, DST(Mixed, 7), SRC(Tint, XYZX)),

        STEP(MIN, DST(Control, 4), SRC(Tint, XXXX), SRC(Tint, YYYY)),
        STEP(MIN, DST(Control, 4), SRC(Control, ZZZZ), SRC(Tint, ZZZZ)),
        STEP(MAX, DST(Control, 8), SRC(Tint, XXXX), SRC(Tint, YYYY)),
        STEP(MAX, DST(Control, 8), SRC(Control, WWWW), SRC(Tint, ZZZZ)),
        STEP(DP3, DST(Mixed, 8), SRC(Tint, XYZX), BLEND_LUMA),
        STEP(LT, DST(LumBg, 8), SRC(Control, ZZZZ), LITERAL(0)),
        STEP(ADD, DST(Clip, 7), SRC(Tint, XYZX), MOD(Mixed, WWWW, NEGATE)),
        STEP(MUL, DST(Clip, 7), SRC(Clip, XYZX), SRC(Mixed, WWWW)),
        STEP(ADD, DST(Control, 4), SRC(Mixed, WWWW), MOD(Control, ZZZZ, NEGATE)),
        STEP(MAX, DST(Control, 4), SRC(Control, ZZZZ), LITERAL(Epsilon)),
        STEP(DIV, DST(Clip, 7), SRC(Clip, XYZX), SRC(Control, ZZZZ)),
        STEP(ADD, DST(Clip, 7), SRC(Mixed, WWWW), SRC(Clip, XYZX)),
        STEP(MOVC, DST(Tint, 7), SRC(LumBg, WWWW), SRC(Clip, XYZX), SRC(Tint, XYZX)),
        STEP(MOV, DST(Mixed, 7), SRC(Tint, XYZX)),

        STEP(LT, DST(Control, 4), LITERAL(One), SRC(Control, WWWW)),
        BRANCH(Control, Z),
        STEP(ADD, DST(Tint, 7), SRC(Tint, XYZX), MOD(Mixed, WWWW, NEGATE)),
        STEP(ADD, DST(Control, 4), MOD(Mixed, WWWW, NEGATE), LITERAL(One)),
        STEP(MUL, DST(Tint, 7), SRC(Tint, XYZX), SRC(Control, ZZZZ)),
        STEP(ADD, DST(Control, 4), SRC(Control, WWWW), MOD(Mixed, WWWW, NEGATE)),
        STEP(MAX, DST(Control, 4), SRC(Control, ZZZZ), LITERAL(Epsilon)),
        STEP(DIV, DST(Tint, 7), SRC(Tint, XYZX), SRC(Control, ZZZZ)),
        STEP(ADD, DST(Tint, 7), SRC(Mixed, WWWW), SRC(Tint, XYZX)),
        STEP(MOV, DST(Mixed, 7), SRC(Tint, XYZX)),
        END_BRANCH,

        STEP(MOV, DST(Mixed, 7), SRC(Mixed, XYZX)),
        STEP(ADD, DST(Mixed, 7), SRC(Mixed, XYZX), MOD(LumBg, XYZX, NEGATE)),
        STEP(MUL, DST(Mixed, 7), UNIFORM(Brush, WWWW), SRC(Mixed, XYZX)),
        STEP(ADD, DST(Mixed, 7), SRC(LumBg, XYZX), SRC(Mixed, XYZX)),
        STEP(MUL, DST(Mixed, 7), SRC(Mixed, XYZX), SRC(Control, YYYY)),
        STEP(MOV, DST(Mixed, 7), SRC(Mixed, XYZX)),
        STEP(MOV, DST(Mixed, 8), SRC(Control, YYYY)),
        STEP(MOV, DST(Mixed, 15), SRC(Mixed, XYZW)),
        STEP(MOV, DST(Mixed, 15), SRC(Mixed, XYZW)),
        STEP(MOV, DST(Control, 1), LITERAL(0xffffffffu)),
        END_BRANCH,

        STEP(MOV, DST(Control, 1), SRC(Control, XXXX)),
        STEP(NOT, DST(Control, 1), SRC(Control, XXXX)),
        BRANCH(Control, X),
        STEP(NE, DST(Control, 1), UNIFORM(Flags, XXXX), LITERAL(0)),
        STEP(MOVC, DST(Control, 13), SRC(Control, XXXX),
             VECTOR4(0x3e5a1cac, 0x3f370a3d, 0x3f370a3d, 0x3d9374bc),
             VECTOR4(0x3e991687, 0x3f1645a2, 0x3f1645a2, 0x3de978d5)),
        STEP(DP3, DST(Control, 1), SRC(Bg, XYZX), SRC(Control, XZWX)),
        STEP(ADD, DST(Bg, 7), SRC(Bg, XYZX), MOD(Control, XXXX, NEGATE)),
        STEP(MUL, DST(Bg, 7), SRC(Bg, XYZX), UNIFORM(Extra, YYYY)),
        STEP(ADD, DST(Bg, 7), SRC(Control, XXXX), SRC(Bg, XYZX)),
        SAT_MOVE(Bg, 7, Bg, XYZX),
        STEP(ADD, DST(Control, 13), SRC(Control, XXXX), MOD(Bg, XXYZ, NEGATE)),
        STEP(MUL, DST(Control, 13), UNIFORM(Extra, ZZZZ), SRC(Control, XXZW)),
        STEP(ADD, DST(Control, 13), SRC(Bg, XXYZ), SRC(Control, XXZW)),
        STEP(ADD, DST(Bg, 7), UNIFORM(Brush, XYZX), MOD(Control, XZWX, NEGATE)),
        STEP(MUL, DST(Bg, 7), UNIFORM(Brush, WWWW), SRC(Bg, XYZX)),
        STEP(ADD, DST(Control, 13), SRC(Control, XXZW), SRC(Bg, XXYZ)),
        STEP(MUL, DST(Control, 13), SRC(Control, XXZW), SRC(Control, YYYY)),
        STEP(MOV, DST(Bg, 7), SRC(Control, XZWX)),
        STEP(MOV, DST(Bg, 8), SRC(Control, YYYY)),
        STEP(MOV, DST(Control, 15), SRC(Bg, XYZW)),
        STEP(MOV, DST(Mixed, 15), SRC(Control, XYZW)),
        END_BRANCH,

        STEP(MOV, {REG(OUTPUT) | MASK(15), 0, 0}, SRC(Mixed, XYZW)),
        {D3D10_SB_OPCODE_RET, {{0}}},
    };
#undef BLEND_LUMA
    WINDOW_FLOW Flow = {0};
    if (!MatchWindowSteps(Reader, Result, &Flow, BackdropSteps, sizeof(BackdropSteps) / sizeof(BackdropSteps[0])))
        return 0;
    Result->CaptureSlot = Result->ExtentSlot = Result->ClientSlot = Result->SizeSlot = Result->ConstantSlot;
    Result->ExtraSlot = Result->BrushSlot = Result->FlagsSlot = Result->ConstantSlot;
    Result->CaptureIndex = Flow.Constants[WinCapture] - 1;
    Result->ExtentIndex = Flow.Constants[WinExtent] - 1;
    Result->ClientIndex = Flow.Constants[WinClient] - 1;
    Result->SizeIndex = Flow.Constants[WinSize] - 1;
    Result->ExtraIndex = Flow.Constants[WinExtra] - 1;
    Result->BrushIndex = Flow.Constants[WinBrush] - 1;
    Result->FlagsIndex = Flow.Constants[WinFlags] - 1;
    Result->Kind = LG110_PS_BACKDROP;
    return 1;
}

static int DecodeVisualProgram(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result)
{
    enum { Control, Source, Sample, Output, Corner, Radius, Distance };
    enum { Half = 0x3f000000, One = 0x3f800000, OneHalf = 0x3fc00000, MinW = 0x3727c5ac, MinRadius = 0x38d1b717 };
#define CLIP_ROW(Plane, Row, Swizzle) {CB | Swizzle, WinClipMatrix##Plane, Row}
    static const WINDOW_STEP VisualSteps[] = {
        STEP(MOV, DST(Control, 1), LITERAL(0)),
        STEP(ADD, DST(Control, 6), POSITION_LANES(XXYX), UNIFORM(Capture, XXYX)),
        STEP(MOV, DST(Control, 8), LITERAL(One)),
        STEP(LT, DST(Source, 1), LITERAL(0), UNIFORM(Extra, XXXX)),
        BRANCH(Source, X),
        STEP(MUL, DST(Source, 3), UNIFORM(SourceOrigin, ZWZZ), SPLAT(Half, 3)),
        STEP(ADD, DST(Source, 12), UNIFORM(SourceOrigin, XXXY), SRC(Source, XXXY)),
        STEP(ADD, DST(Source, 12), SRC(Control, XXYZ), MOD(Source, XXZW, NEGATE)),
        STEP(ADD, DST(Source, 3), SRC(Source, XYXX), NEG_CB(Extra, XXXX)),
        STEP(ADD, DST(Source, 3), MOD(Source, ZWZZ, ABSOLUTE), MOD(Source, XYXX, NEGATE)),
        STEP(MAX, DST(Source, 12), SRC(Source, XXXY), SPLAT(0, 15)),
        STEP(DP2, DST(Source, 4), SRC(Source, ZWZZ), SRC(Source, ZWZZ)),
        STEP(SQRT, DST(Source, 4), SRC(Source, ZZZZ)),
        STEP(MAX, DST(Source, 1), SRC(Source, XXXX), SRC(Source, YYYY)),
        STEP(MIN, DST(Source, 1), SRC(Source, XXXX), LITERAL(0)),
        STEP(ADD, DST(Source, 1), SRC(Source, ZZZZ), SRC(Source, XXXX)),
        STEP(ADD, DST(Source, 1), SRC(Source, XXXX), NEG_CB(Extra, XXXX)),
        STEP(ADD, DST(Source, 1), MOD(Source, XXXX, NEGATE), LITERAL(Half)),
        SAT_MOVE(Source, 1, Source, XXXX),
        STEP(MOV, DST(Control, 8), SRC(Source, XXXX)),
        END_BRANCH,

        STEP(LT, DST(Source, 1), LITERAL(Half), UNIFORM(Flags, YYYY)),
        BRANCH(Source, X),
        STEP(MUL, DST(Source, 15), SRC(Control, YYYY), CLIP_ROW(0, 0, XYZW)),
        STEP(MUL, DST(Sample, 15), SRC(Control, ZZZZ), CLIP_ROW(0, 1, XYZW)),
        STEP(ADD, DST(Source, 15), SRC(Source, XYZW), SRC(Sample, XYZW)),
        STEP(MUL, DST(Sample, 1), CLIP_ROW(0, 2, XXXX), LITERAL(0)),
        STEP(ADD, DST(Sample, 1), SRC(Source, XXXX), SRC(Sample, XXXX)),
        STEP(ADD, DST(Sample, 1), SRC(Sample, XXXX), CLIP_ROW(0, 3, XXXX)),
        STEP(MUL, DST(Sample, 2), CLIP_ROW(0, 2, YYYY), LITERAL(0)),
        STEP(ADD, DST(Sample, 2), SRC(Source, YYYY), SRC(Sample, YYYY)),
        STEP(ADD, DST(Sample, 2), SRC(Sample, YYYY), CLIP_ROW(0, 3, YYYY)),
        STEP(MUL, DST(Sample, 4), CLIP_ROW(0, 2, ZZZZ), LITERAL(0)),
        STEP(ADD, DST(Source, 1), SRC(Source, ZZZZ), SRC(Sample, ZZZZ)),
        STEP(ADD, DST(Source, 1), SRC(Source, XXXX), CLIP_ROW(0, 3, ZZZZ)),
        STEP(MOV, DST(Source, 2), SRC(Sample, XXXX)),
        STEP(MOV, DST(Source, 4), SRC(Sample, YYYY)),
        STEP(MOV, DST(Source, 8), SRC(Source, XXXX)),

        STEP(LT, DST(Sample, 1), LITERAL(MinW), SRC(Source, XXXX)),
        STEP(MOVC, DST(Sample, 1), SRC(Sample, XXXX), LITERAL(One), LITERAL(0)),
        STEP(MOV, DST(Sample, 14), SRC(Source, XYZW)),
        STEP(MAX, DST(Source, 1), SRC(Source, XXXX), LITERAL(MinW)),
        STEP(DIV, DST(Source, 1), LITERAL(One), SRC(Source, XXXX)),
        STEP(MUL, DST(Sample, 6), SRC(Sample, XYZX), SRC(Source, XXXX)),

        STEP(ADD, DST(Output, 3), UNIFORM(ClipRect0, ZWZZ), NEG_CB(ClipRect0, XYXX)),
        STEP(MUL, DST(Output, 3), SRC(Output, XYXX), SPLAT(Half, 3)),
        STEP(MAX, DST(Output, 3), SRC(Output, XYXX), SPLAT(0, 15)),
        STEP(LT, DST(Source, 1), LITERAL(0), SRC(Output, XXXX)),
        STEP(LT, DST(Sample, 8), LITERAL(0), SRC(Output, YYYY)),
        STEP(AND, DST(Source, 1), SRC(Source, XXXX), SRC(Sample, WWWW)),
        STEP(MOVC, DST(Source, 1), SRC(Source, XXXX), LITERAL(One), LITERAL(0)),
        STEP(ADD, DST(Output, 12), UNIFORM(ClipRect0, XXXY), SRC(Output, XXXY)),
        STEP(ADD, DST(Sample, 6), SRC(Sample, XYZX), MOD(Output, XZWX, NEGATE)),

        STEP(LT, DST(Sample, 8), SRC(Sample, YYYY), LITERAL(0)),
        STEP(LT, DST(Output, 4), SRC(Sample, ZZZZ), LITERAL(0)),
        STEP(MOVC, DST(Output, 8), SRC(Output, ZZZZ), UNIFORM(ClipRadiiX0, XXXX), UNIFORM(ClipRadiiX0, ZZZZ)),
        STEP(MOVC, DST(Corner, 1), SRC(Output, ZZZZ), UNIFORM(ClipRadiiX0, YYYY), UNIFORM(ClipRadiiX0, WWWW)),
        STEP(MOVC, DST(Output, 8), SRC(Sample, WWWW), SRC(Output, WWWW), SRC(Corner, XXXX)),
        STEP(MOVC, DST(Corner, 1), SRC(Output, ZZZZ), UNIFORM(ClipRadiiY0, XXXX), UNIFORM(ClipRadiiY0, ZZZZ)),
        STEP(MOVC, DST(Output, 4), SRC(Output, ZZZZ), UNIFORM(ClipRadiiY0, YYYY), UNIFORM(ClipRadiiY0, WWWW)),
        STEP(MOVC, DST(Sample, 8), SRC(Sample, WWWW), SRC(Corner, XXXX), SRC(Output, ZZZZ)),
        STEP(MOV, DST(Output, 4), SRC(Output, WWWW)),
        STEP(MOV, DST(Output, 8), SRC(Sample, WWWW)),

        STEP(MOV, DST(Corner, 3), SRC(Output, ZWZZ)),
        STEP(MAX, DST(Corner, 3), SRC(Corner, XYXX), SPLAT(0, 15)),
        STEP(MIN, DST(Corner, 3), SRC(Corner, XYXX), SRC(Output, XYXX)),
        STEP(ADD, DST(Corner, 12), SRC(Output, XXXY), MOD(Corner, XXXY, NEGATE)),
        STEP(ADD, DST(Corner, 12), MOD(Sample, XXYZ, ABSOLUTE), MOD(Corner, XXZW, NEGATE)),
        STEP(MAX, DST(Radius, 3), SRC(Corner, XYXX), SPLAT(MinRadius, 3)),
        STEP(DIV, DST(Radius, 3), SPLAT(One, 3), SRC(Radius, XYXX)),
        STEP(MAX, DST(Radius, 12), SRC(Corner, XXZW), SPLAT(0, 15)),
        STEP(MUL, DST(Radius, 12), SRC(Radius, XXZW), SRC(Radius, XXXY)),
        STEP(DP2, DST(Sample, 8), SRC(Radius, ZWZZ), SRC(Radius, ZWZZ)),
        STEP(SQRT, DST(Sample, 8), SRC(Sample, WWWW)),
        STEP(MUL, DST(Radius, 3), SRC(Radius, ZWZZ), SRC(Radius, XYXX)),
        STEP(DP2, DST(Radius, 1), SRC(Radius, XYXX), SRC(Radius, XYXX)),
        STEP(SQRT, DST(Radius, 1), SRC(Radius, XXXX)),

        STEP(ADD, DST(Radius, 2), SRC(Sample, WWWW), LITERAL(0xbf800000u)),
        STEP(MUL, DST(Sample, 8), SRC(Sample, WWWW), SRC(Radius, YYYY)),
        STEP(MAX, DST(Radius, 1), SRC(Radius, XXXX), LITERAL(MinRadius)),
        STEP(DIV, DST(Radius, 1), LITERAL(One), SRC(Radius, XXXX)),
        STEP(MUL, DST(Sample, 8), SRC(Sample, WWWW), SRC(Radius, XXXX)),
        STEP(ADD, DST(Sample, 6), MOD(Sample, XYZX, ABSOLUTE), MOD(Output, XXYX, NEGATE)),
        STEP(MAX, DST(Sample, 2), SRC(Sample, YYYY), SRC(Sample, ZZZZ)),
        STEP(LT, DST(Sample, 4), LITERAL(0), SRC(Corner, ZZZZ)),
        STEP(LT, DST(Output, 1), LITERAL(0), SRC(Corner, WWWW)),
        STEP(AND, DST(Sample, 4), SRC(Sample, ZZZZ), SRC(Output, XXXX)),
        STEP(LT, DST(Output, 1), LITERAL(MinRadius), SRC(Corner, XXXX)),
        STEP(AND, DST(Sample, 4), SRC(Sample, ZZZZ), SRC(Output, XXXX)),
        STEP(LT, DST(Output, 1), LITERAL(MinRadius), SRC(Corner, YYYY)),
        STEP(AND, DST(Sample, 4), SRC(Sample, ZZZZ), SRC(Output, XXXX)),
        STEP(MOVC, DST(Sample, 4), SRC(Sample, ZZZZ), LITERAL(One), LITERAL(0)),
        STEP(ADD, DST(Sample, 8), SRC(Sample, WWWW), MOD(Sample, YYYY, NEGATE)),
        STEP(MUL, DST(Sample, 4), SRC(Sample, ZZZZ), SRC(Sample, WWWW)),
        STEP(ADD, DST(Sample, 2), SRC(Sample, YYYY), SRC(Sample, ZZZZ)),
        STEP(ADD, DST(Sample, 2), MOD(Sample, YYYY, NEGATE), LITERAL(Half)),
        SAT_MOVE(Sample, 2, Sample, YYYY),
        STEP(MUL, DST(Source, 1), SRC(Sample, YYYY), SRC(Source, XXXX)),
        STEP(MUL, DST(Source, 1), SRC(Source, XXXX), SRC(Sample, XXXX)),
        STEP(MOV, DST(Sample, 1), SRC(Control, WWWW)),
        STEP(MUL, DST(Source, 1), SRC(Sample, XXXX), SRC(Source, XXXX)),
        STEP(MOV, DST(Control, 8), SRC(Source, XXXX)),
        END_BRANCH,

        STEP(LT, DST(Source, 1), LITERAL(OneHalf), UNIFORM(Flags, YYYY)),
        BRANCH(Source, X),
        STEP(MUL, DST(Sample, 15), SRC(Control, YYYY), CLIP_ROW(1, 0, XYZW)),
        STEP(MUL, DST(Corner, 15), SRC(Control, ZZZZ), CLIP_ROW(1, 1, XYZW)),
        STEP(ADD, DST(Sample, 15), SRC(Sample, XYZW), SRC(Corner, XYZW)),
        STEP(MUL, DST(Source, 1), CLIP_ROW(1, 2, XXXX), LITERAL(0)),
        STEP(ADD, DST(Source, 1), SRC(Sample, XXXX), SRC(Source, XXXX)),
        STEP(ADD, DST(Source, 1), SRC(Source, XXXX), CLIP_ROW(1, 3, XXXX)),
        STEP(MUL, DST(Output, 1), CLIP_ROW(1, 2, YYYY), LITERAL(0)),
        STEP(ADD, DST(Output, 1), SRC(Sample, YYYY), SRC(Output, XXXX)),
        STEP(ADD, DST(Output, 1), SRC(Output, XXXX), CLIP_ROW(1, 3, YYYY)),
        STEP(MUL, DST(Output, 2), CLIP_ROW(1, 2, ZZZZ), LITERAL(0)),
        STEP(ADD, DST(Sample, 1), SRC(Sample, ZZZZ), SRC(Output, YYYY)),
        STEP(ADD, DST(Sample, 1), SRC(Sample, XXXX), CLIP_ROW(1, 3, ZZZZ)),
        STEP(MOV, DST(Source, 2), SRC(Source, XXXX)),
        STEP(MOV, DST(Source, 4), SRC(Output, XXXX)),
        STEP(MOV, DST(Source, 8), SRC(Sample, XXXX)),

        STEP(LT, DST(Source, 1), LITERAL(MinW), SRC(Sample, XXXX)),
        STEP(MOVC, DST(Source, 1), SRC(Source, XXXX), LITERAL(One), LITERAL(0)),
        STEP(MOV, DST(Source, 14), SRC(Source, XYZW)),
        STEP(MAX, DST(Sample, 1), SRC(Sample, XXXX), LITERAL(MinW)),
        STEP(DIV, DST(Sample, 1), LITERAL(One), SRC(Sample, XXXX)),
        STEP(MUL, DST(Source, 6), SRC(Source, XYZX), SRC(Sample, XXXX)),

        STEP(ADD, DST(Sample, 3), UNIFORM(ClipRect1, ZWZZ), NEG_CB(ClipRect1, XYXX)),
        STEP(MUL, DST(Sample, 3), SRC(Sample, XYXX), SPLAT(Half, 3)),
        STEP(MAX, DST(Sample, 3), SRC(Sample, XYXX), SPLAT(0, 15)),
        STEP(LT, DST(Source, 8), LITERAL(0), SRC(Sample, XXXX)),
        STEP(LT, DST(Sample, 4), LITERAL(0), SRC(Sample, YYYY)),
        STEP(AND, DST(Source, 8), SRC(Source, WWWW), SRC(Sample, ZZZZ)),
        STEP(MOVC, DST(Source, 8), SRC(Source, WWWW), LITERAL(One), LITERAL(0)),
        STEP(ADD, DST(Sample, 12), UNIFORM(ClipRect1, XXXY), SRC(Sample, XXXY)),
        STEP(ADD, DST(Source, 6), SRC(Source, XYZX), MOD(Sample, XZWX, NEGATE)),

        STEP(LT, DST(Sample, 4), SRC(Source, YYYY), LITERAL(0)),
        STEP(LT, DST(Sample, 8), SRC(Source, ZZZZ), LITERAL(0)),
        STEP(MOVC, DST(Output, 1), SRC(Sample, WWWW), UNIFORM(ClipRadiiX1, XXXX), UNIFORM(ClipRadiiX1, ZZZZ)),
        STEP(MOVC, DST(Output, 2), SRC(Sample, WWWW), UNIFORM(ClipRadiiX1, YYYY), UNIFORM(ClipRadiiX1, WWWW)),
        STEP(MOVC, DST(Output, 1), SRC(Sample, ZZZZ), SRC(Output, XXXX), SRC(Output, YYYY)),
        STEP(MOVC, DST(Output, 2), SRC(Sample, WWWW), UNIFORM(ClipRadiiY1, XXXX), UNIFORM(ClipRadiiY1, ZZZZ)),
        STEP(MOVC, DST(Sample, 8), SRC(Sample, WWWW), UNIFORM(ClipRadiiY1, YYYY), UNIFORM(ClipRadiiY1, WWWW)),
        STEP(MOVC, DST(Sample, 4), SRC(Sample, ZZZZ), SRC(Output, YYYY), SRC(Sample, WWWW)),
        STEP(MOV, DST(Output, 4), SRC(Output, XXXX)),
        STEP(MOV, DST(Output, 8), SRC(Sample, ZZZZ)),

        STEP(MOV, DST(Sample, 12), SRC(Output, XXZW)),
        STEP(MAX, DST(Sample, 12), SRC(Sample, XXZW), SPLAT(0, 15)),
        STEP(MIN, DST(Sample, 12), SRC(Sample, XXZW), SRC(Sample, XXXY)),
        STEP(ADD, DST(Output, 3), SRC(Sample, XYXX), MOD(Sample, ZWZZ, NEGATE)),
        STEP(ADD, DST(Output, 3), MOD(Source, YZYY, ABSOLUTE), MOD(Output, XYXX, NEGATE)),
        STEP(MAX, DST(Output, 12), SRC(Sample, XXZW), SPLAT(MinRadius, 15)),
        STEP(DIV, DST(Output, 12), SPLAT(One, 15), SRC(Output, XXZW)),
        STEP(MAX, DST(Corner, 3), SRC(Output, XYXX), SPLAT(0, 15)),
        STEP(MUL, DST(Corner, 3), SRC(Corner, XYXX), SRC(Output, ZWZZ)),
        STEP(DP2, DST(Corner, 4), SRC(Corner, XYXX), SRC(Corner, XYXX)),
        STEP(SQRT, DST(Corner, 4), SRC(Corner, ZZZZ)),
        STEP(MUL, DST(Output, 12), SRC(Corner, XXXY), SRC(Output, XXZW)),
        STEP(DP2, DST(Output, 4), SRC(Output, ZWZZ), SRC(Output, ZWZZ)),
        STEP(SQRT, DST(Output, 4), SRC(Output, ZZZZ)),

        STEP(ADD, DST(Output, 8), SRC(Corner, ZZZZ), LITERAL(0xbf800000u)),
        STEP(MUL, DST(Output, 8), SRC(Corner, ZZZZ), SRC(Output, WWWW)),
        STEP(MAX, DST(Output, 4), SRC(Output, ZZZZ), LITERAL(MinRadius)),
        STEP(DIV, DST(Output, 4), LITERAL(One), SRC(Output, ZZZZ)),
        STEP(MUL, DST(Output, 4), SRC(Output, WWWW), SRC(Output, ZZZZ)),
        STEP(ADD, DST(Source, 6), MOD(Source, XYZX, ABSOLUTE), MOD(Sample, XXYX, NEGATE)),
        STEP(MAX, DST(Source, 2), SRC(Source, YYYY), SRC(Source, ZZZZ)),
        STEP(LT, DST(Source, 4), LITERAL(0), SRC(Output, XXXX)),
        STEP(LT, DST(Sample, 1), LITERAL(0), SRC(Output, YYYY)),
        STEP(AND, DST(Source, 4), SRC(Source, ZZZZ), SRC(Sample, XXXX)),
        STEP(LT, DST(Sample, 1), LITERAL(MinRadius), SRC(Sample, ZZZZ)),
        STEP(AND, DST(Source, 4), SRC(Source, ZZZZ), SRC(Sample, XXXX)),
        STEP(LT, DST(Sample, 1), LITERAL(MinRadius), SRC(Sample, WWWW)),
        STEP(AND, DST(Source, 4), SRC(Source, ZZZZ), SRC(Sample, XXXX)),
        STEP(MOVC, DST(Source, 4), SRC(Source, ZZZZ), LITERAL(One), LITERAL(0)),
        STEP(ADD, DST(Sample, 1), SRC(Output, ZZZZ), MOD(Source, YYYY, NEGATE)),
        STEP(MUL, DST(Source, 4), SRC(Source, ZZZZ), SRC(Sample, XXXX)),
        STEP(ADD, DST(Source, 2), SRC(Source, YYYY), SRC(Source, ZZZZ)),
        STEP(ADD, DST(Source, 2), MOD(Source, YYYY, NEGATE), LITERAL(Half)),
        SAT_MOVE(Source, 2, Source, YYYY),
        STEP(MUL, DST(Source, 2), SRC(Source, YYYY), SRC(Source, WWWW)),
        STEP(MUL, DST(Source, 1), SRC(Source, YYYY), SRC(Source, XXXX)),
        STEP(MOV, DST(Source, 2), SRC(Control, WWWW)),
        STEP(MUL, DST(Source, 1), SRC(Source, YYYY), SRC(Source, XXXX)),
        STEP(MOV, DST(Control, 8), SRC(Source, XXXX)),
        END_BRANCH,

        STEP(MOV, DST(Source, 1), SRC(Control, WWWW)),
        STEP(GE, DST(Source, 1), LITERAL(0), SRC(Source, XXXX)),
        KILL(Source, X),
        STEP(MOV, DST(Control, 8), SRC(Control, WWWW)),
        STEP(MUL, DST(Control, 8), UNIFORM(Size, ZZZZ), SRC(Control, WWWW)),

        STEP(LT, DST(Source, 1), LITERAL(0), UNIFORM(Scale, XXXX)),
        STEP(MUL, DST(Source, 6), INPUT_LANES(XXYX), UNIFORM(Scale, XXYX)),
        STEP(ADD, DST(Source, 6), UNIFORM(Origin, XXYX), SRC(Source, XYZX)),
        STEP(MOVC, DST(Source, 3), SRC(Source, XXXX), SRC(Source, YZYY), INPUT_LANES(XYXX)),
        STEP(NE, DST(Source, 4), UNIFORM(Scale, WWWW), LITERAL(0)),
        STEP(MAX, DST(Sample, 3), SRC(Source, XYXX), UNIFORM(Origin, ZWZZ)),
        STEP(MIN, DST(Sample, 3), SRC(Sample, XYXX), UNIFORM(Extent, ZWZZ)),
        STEP(MOVC, DST(Source, 3), SRC(Source, ZZZZ), SRC(Sample, XYXX), SRC(Source, XYXX)),

        STEP(NE, DST(Source, 4), UNIFORM(Flags, WWWW), LITERAL(0)),
        STEP(SAMPLE_L, DST(Sample, 15), SRC(Source, XYXX),
             {REG(RESOURCE) | XYZW, VisualSource, 0}, {REG(SAMPLER), VisualPoint, 0}, LITERAL(0)),
        STEP(SAMPLE_L, DST(Output, 15), SRC(Source, XYXX),
             {REG(RESOURCE) | XYZW, VisualSource, 0}, {REG(SAMPLER), VisualLinear, 0}, LITERAL(0)),
        STEP(MOVC, DST(Source, 15), SRC(Source, ZZZZ), SRC(Sample, XYZW), SRC(Output, XYZW)),

        STEP(MOV, DST(Sample, 15), SRC(Source, XYZW)),
        STEP(ADD, DST(Control, 6), SRC(Control, XYZX), NEG_CB(Client, XXYX)),
        STEP(MAX, DST(Output, 3), UNIFORM(Client, ZWZZ), SPLAT(One, 3)),
        STEP(DIV, DST(Output, 3), SPLAT(One, 3), SRC(Output, XYXX)),
        STEP(MUL, DST(Control, 6), SRC(Control, XYZX), SRC(Output, XXYX)),
        SAT_MOVE(Control, 6, Control, XYZX),
        STEP(MUL, DST(Control, 6), SRC(Control, XYZX), UNIFORM(Extent, XXYX)),
        STEP(MIN, DST(Control, 6), SRC(Control, XYZX), UNIFORM(Extent, XZWX)),
        STEP(SAMPLE_L, DST(Output, 15), SRC(Control, YZYY),
             {REG(RESOURCE) | XYZW, VisualBackdrop, 0}, {REG(SAMPLER), VisualLinear, 0}, LITERAL(0)),

        STEP(LT, DST(Control, 2), LITERAL(OneHalf), UNIFORM(Flags, XXXX)),
        BRANCH(Control, Y),
        STEP(NE, DST(Control, 2), UNIFORM(Flags, ZZZZ), LITERAL(0)),
        BRANCH(Control, Y),
        STEP(DP3, DST(Control, 2), SRC(Output, XYZX), VECTOR4(0x3e991687, 0x3f1645a2, 0x3de978d5, 0x00000000)),
        STEP(ADD, DST(Output, 7), SRC(Output, XYZX), MOD(Control, YYYY, NEGATE)),
        STEP(MUL, DST(Output, 7), SRC(Output, XYZX), UNIFORM(Extra, YYYY)),
        STEP(ADD, DST(Output, 7), SRC(Control, YYYY), SRC(Output, XYZX)),
        SAT_MOVE(Output, 7, Output, XYZX),
        STEP(ADD, DST(Corner, 7), UNIFORM(Brush, XYZX), MOD(Output, XYZX, NEGATE)),
        STEP(MUL, DST(Corner, 7), UNIFORM(Brush, WWWW), SRC(Corner, XYZX)),
        STEP(ADD, DST(Output, 7), SRC(Output, XYZX), SRC(Corner, XYZX)),
        STEP(MUL, DST(Output, 7), SRC(Output, XYZX), SRC(Control, WWWW)),
        STEP(MOV, DST(Output, 7), SRC(Output, XYZX)),
        STEP(MOV, DST(Output, 8), SRC(Control, WWWW)),
        STEP(MOV, DST(Output, 15), SRC(Output, XYZW)),
        STEP(MOV, DST(Output, 15), SRC(Output, XYZW)),
        STEP(MOV, DST(Control, 1), LITERAL(0xffffffffu)),
        END_BRANCH,

        STEP(MOV, DST(Control, 2), SRC(Control, XXXX)),
        STEP(NOT, DST(Control, 2), SRC(Control, YYYY)),
        BRANCH(Control, Y),
        STEP(MUL, DST(Corner, 7), UNIFORM(Brush, XYZX), UNIFORM(Brush, WWWW)),
        STEP(MUL, DST(Corner, 7), SRC(Corner, XYZX), SRC(Control, WWWW)),
        STEP(MUL, DST(Control, 2), UNIFORM(Brush, WWWW), SRC(Control, WWWW)),
        STEP(MOV, DST(Corner, 7), SRC(Corner, XYZX)),
        STEP(MOV, DST(Corner, 8), SRC(Control, YYYY)),
        STEP(MOV, DST(Corner, 15), SRC(Corner, XYZW)),
        STEP(MOV, DST(Output, 15), SRC(Corner, XYZW)),
        STEP(MOV, DST(Control, 1), LITERAL(0xffffffffu)),
        END_BRANCH,
        END_BRANCH,

        STEP(MOV, DST(Control, 2), SRC(Control, XXXX)),
        STEP(NOT, DST(Control, 2), SRC(Control, YYYY)),
        BRANCH(Control, Y),
        STEP(NE, DST(Control, 2), UNIFORM(Scale, ZZZZ), LITERAL(0)),
        BRANCH(Control, Y),
        SAT_MOVE(Corner, 7, Source, XYZX),
        STEP(MAX, DST(Radius, 7), SRC(Corner, XYZX), SPLAT(0, 15)),
        STEP(LOG, DST(Radius, 7), SRC(Radius, XYZX)),
        STEP(MUL, DST(Radius, 7), SRC(Radius, XYZX), SPLAT(0x3ed55555u, 7)),
        STEP(EXP, DST(Radius, 7), SRC(Radius, XYZX)),
        STEP(MUL, DST(Radius, 7), SRC(Radius, XYZX), SPLAT(0x3f870a3du, 7)),
        STEP(ADD, DST(Radius, 7), SRC(Radius, XYZX), SPLAT(0xbd6147aeu, 7)),
        STEP(MUL, DST(Distance, 7), SRC(Corner, XYZX), SPLAT(0x414eb852u, 7)),
        STEP(GE, DST(Corner, 7), SPLAT(0x3b4d2e1cu, 7), SRC(Corner, XYZX)),
        STEP(AND, DST(Corner, 7), SRC(Corner, XYZX), LITERAL(One)),
        STEP(ADD, DST(Distance, 7), SRC(Distance, XYZX), MOD(Radius, XYZX, NEGATE)),
        STEP(MUL, DST(Corner, 7), SRC(Corner, XYZX), SRC(Distance, XYZX)),
        STEP(ADD, DST(Corner, 7), SRC(Radius, XYZX), SRC(Corner, XYZX)),
        STEP(MOV, DST(Sample, 7), SRC(Corner, XYZX)),
        END_BRANCH,

        STEP(LT, DST(Control, 2), LITERAL(OneHalf), UNIFORM(Extra, WWWW)),
        BRANCH(Control, Y),
        STEP(MUL, DST(Control, 2), SRC(Source, WWWW), SRC(Control, WWWW)),
        STEP(MOV, DST(Source, 15), SRC(Sample, XYZW)),
        STEP(MUL, DST(Source, 7), SRC(Source, XYZX), SRC(Control, YYYY)),
        STEP(MOV, DST(Source, 7), SRC(Source, XYZX)),
        STEP(MOV, DST(Source, 8), SRC(Control, YYYY)),
        STEP(MOV, DST(Source, 15), SRC(Source, XYZW)),
        STEP(MOV, DST(Output, 15), SRC(Source, XYZW)),
        STEP(MOV, DST(Control, 1), LITERAL(0xffffffffu)),
        END_BRANCH,

        STEP(MOV, DST(Control, 2), SRC(Control, XXXX)),
        STEP(NOT, DST(Control, 2), SRC(Control, YYYY)),
        BRANCH(Control, Y),
        STEP(LT, DST(Control, 2), LITERAL(Half), UNIFORM(Extra, WWWW)),
        STEP(MOV, DST(Source, 15), SRC(Sample, XYZW)),
        STEP(MUL, DST(Source, 15), SRC(Source, XYZW), SRC(Control, WWWW)),
        STEP(MOV, DST(Corner, 15), SRC(Output, XYZW)),
        STEP(MOVC, DST(Source, 15), SRC(Control, YYYY), SRC(Source, XYZW), SRC(Corner, XYZW)),
        STEP(MOV, DST(Output, 15), SRC(Source, XYZW)),
        STEP(MOV, DST(Control, 1), SRC(Control, XXXX)),
        STEP(MOVC, DST(Control, 1), SRC(Control, YYYY), LITERAL(0xffffffffu), SRC(Control, XXXX)),
        STEP(NOT, DST(Control, 1), SRC(Control, XXXX)),

        BRANCH(Control, X),
        STEP(MOV, DST(Source, 15), SRC(Sample, XYZW)),
        STEP(MUL, DST(Control, 7), SRC(Source, XYZX), SRC(Control, WWWW)),
        STEP(MOV, DST(Source, 7), SRC(Control, XYZX)),
        STEP(MOV, DST(Source, 8), SRC(Control, WWWW)),
        STEP(MOV, DST(Control, 15), SRC(Source, XYZW)),
        STEP(MOV, DST(Output, 15), SRC(Control, XYZW)),
        END_BRANCH,
        END_BRANCH,
        END_BRANCH,
        STEP(MOV, {REG(OUTPUT) | MASK(15), 0, 0}, SRC(Output, XYZW)),
        {D3D10_SB_OPCODE_RET, {{0}}},
    };
#undef CLIP_ROW
    WINDOW_FLOW Flow = {0};
    if (!MatchWindowSteps(Reader, Result, &Flow, VisualSteps, sizeof(VisualSteps) / sizeof(VisualSteps[0])))
        return 0;
    Result->Slots.Resource = Flow.Resources[VisualSource] - 1;
    Result->BackdropResource = Flow.Resources[VisualBackdrop] - 1;
    Result->Slots.Sampler = Flow.Samplers[VisualLinear] - 1;
    Result->PointSampler = Flow.Samplers[VisualPoint] - 1;
    Result->SizeSlot = Result->ExtraSlot = Result->FlagsSlot = Result->CaptureSlot = Result->ConstantSlot;
    Result->ClientSlot = Result->BrushSlot = Result->ScaleSlot = Result->ConstantSlot;
    Result->OriginSlot = Result->ExtentSlot = Result->SourceOriginSlot = Result->ConstantSlot;
    Result->SizeIndex = Flow.Constants[WinSize] - 1;
    Result->ExtraIndex = Flow.Constants[WinExtra] - 1;
    Result->FlagsIndex = Flow.Constants[WinFlags] - 1;
    Result->CaptureIndex = Flow.Constants[WinCapture] - 1;
    Result->ClientIndex = Flow.Constants[WinClient] - 1;
    Result->BrushIndex = Flow.Constants[WinBrush] - 1;
    Result->ScaleIndex = Flow.Constants[WinScale] - 1;
    Result->OriginIndex = Flow.Constants[WinOrigin] - 1;
    Result->ExtentIndex = Flow.Constants[WinExtent] - 1;
    Result->SourceOriginIndex = Flow.Constants[WinSourceOrigin] - 1;
    for (unsigned i = 0; i < 2; ++i)
    {
        Result->ClipMatrixSlot[i] = Result->ClipRectSlot[i] = Result->ConstantSlot;
        Result->ClipRadiiXSlot[i] = Result->ClipRadiiYSlot[i] = Result->ConstantSlot;
        Result->ClipMatrixIndex[i] = Flow.Constants[WinClipMatrix0 + i] - 1;
        Result->ClipRectIndex[i] = Flow.Constants[WinClipRect0 + i] - 1;
        Result->ClipRadiiXIndex[i] = Flow.Constants[WinClipRadiiX0 + i] - 1;
        Result->ClipRadiiYIndex[i] = Flow.Constants[WinClipRadiiY0 + i] - 1;
    }
    Result->Kind = LG110_PS_VISUAL;
    return 1;
}

#undef STEP
#undef DST
#undef SRC
#undef MOD
#undef UNIFORM
#undef INDEXED_TAP
#undef NEG_CB
#undef INPUT_LANES
#undef POSITION_LANES
#undef LITERAL
#undef VECTOR4
#undef SPLAT
#undef SAT_MOVE
#undef BRANCH
#undef KILL
#undef END_BRANCH

static int SingleMipSample(const uint32_t *Op)
{
    /* The texture path exposes only mip 0 with identical minification and magnification filters. */
    return Op[0] == OP(SAMPLE, 9) ||
           (Op[0] == OP(SAMPLE_L, 11) && Op[9] == IMM(1) && Op[10] == 0);
}

static int Body(PS_PARSER *Reader, LG110_PIXEL_SHADER *Result)
{
    const uint32_t *Op = Reader->Op;
    uint32_t Source = REG(INPUT), Index = Result->Slots.Input;
    int Coordinates = Index != InputLimit;
    unsigned i;

    if (Reader->Sampled == 2)
        return DecodeVisualProgram(Reader, Result);
    if (Reader->Position != InputLimit)
    {
        if (!Reader->InputMask)
            return DecodeShadowProgram(Reader, Result);
        if (Reader->InputMask != 3)
            return 0;
        return Op[0] == OP(MUL, 8) ? DecodeKawaseProgram(Reader, Result) : DecodeProgressiveProgram(Reader, Result);
    }
    if (Reader->InputMask == 15 && Op[0] == OP(SAMPLE_L, 11))
        return DecodeChromeProgram(Reader, Result);
    if (Reader->InputMask == 15 && Op[0] == OP(MOV, 5))
        return DecodeWindowProgram(Reader, Result);
    if (Reader->InputMask == 15)
        return Op[0] == OP(MUL, 8) && ScaledCoordinates(Reader, Result, &Index) &&
               WindowPlain(Reader, Result, Index);
    if (Reader->InputMask == 12 && !Reader->Sampled)
        return DecodeBorderProgram(Reader, Result);
    if (Reader->InputMask == 12 && Op[0] == OP(MOV, 5))
        return DecodeBackdropProgram(Reader, Result);
    if (Reader->InputMask == 12 && !CaptureCoordinates(Reader, Result, &Index))
        return 0;
    if (Reader->InputMask == 3 && Op[0] == OP(LT, 8))
    {
        if (!CopyCoordinates(Reader, Result, &Index))
            return 0;
        Source = REG(TEMP);
    }
    else if (Coordinates && Op[0] == OP(MUL, 8))
    {
        if (!ScaledCoordinates(Reader, Result, &Index))
            return 0;
        if (Result->Kind == LG110_PS_FILTER_INNER || Result->Kind == LG110_PS_FILTER)
            return FilterProgram(Reader, Result, Index);
        Source = REG(TEMP);
    }
    do
    {
        if (Coordinates)
        {
            int Sample = SingleMipSample(Op);
            if ((!Sample && Op[0] != OP(MOV, 5)) ||
                (Op[3] != (Source | XYXX) && Op[3] != (Source | XYXY)) || Op[4] != Index)
                return 0;
            if (Sample)
            {
                if (Op[5] != (REG(RESOURCE) | XYZW) || Op[6] != Result->Slots.Resource ||
                    Op[7] != REG(SAMPLER) || Op[8] != Result->Slots.Sampler)
                    return 0;
                Coordinates = 0;
                if (Result->Kind == LG110_PS_SAMPLE_MODULATE)
                {
                    if (!ModulateSample(Reader, Result))
                        return 0;
                }
                else if (Reader->ConstantCount)
                {
                    if (Result->Kind == LG110_PS_COPY && !CopyColor(Reader, Result))
                        return 0;
                    if (!MergeSampleAlpha(Reader, Result, &Index))
                        return 0;
                    if (Result->Kind == LG110_PS_INVALID)
                        Result->Kind = LG110_PS_SAMPLE_ALPHA;
                    continue;
                }
                else
                    Result->Kind = LG110_PS_SAMPLE;
            }
        }
        else if (Result->Kind == LG110_PS_INVALID && Reader->ConstantCount)
        {
            if (Op[0] != OP(MOV, 6) || Op[3] != CB_XYZW || Op[4] != Result->ConstantSlot ||
                Op[5] >= Reader->ConstantCount)
                return 0;
            Result->Kind = LG110_PS_CONSTANT;
            Result->ConstantIndex = Op[5];
        }
        else if (Result->Kind == LG110_PS_INVALID)
        {
            if (Op[0] == OP(MOV, 8) && Op[3] == IMM(4))
                memcpy(Result->RgbaBits, Op + 4, sizeof(Result->RgbaBits));
            else if (Op[0] == OP(MOV, 5) && Op[3] == IMM(1))
                for (i = 0; i < 4; ++i)
                    Result->RgbaBits[i] = Op[4];
            else
                return 0;
            if (!FiniteColor(Result->RgbaBits))
                return 0;
            Result->Kind = LG110_PS_SOLID;
        }
        else if (Op[0] != OP(MOV, 5) || Op[3] != (REG(TEMP) | XYZW) || Op[4] != Index)
            return 0;

        if (!Coordinates && Op[1] == (REG(OUTPUT) | MASK(15)) && !Op[2])
            return Instruction(Reader) && Op[0] == OP(RET, 1) && !Reader->Remaining;
        if (Op[1] != (REG(TEMP) | MASK(Coordinates ? 3u : 15u)) || Op[2] >= Reader->Temps)
            return 0;
        Source = REG(TEMP);
        Index = Op[2];
    } while (Instruction(Reader));
    return 0;
}

static int TranslatePixelShader(LG110_PIXEL_SHADER *Shader, const void *Tokens, size_t TokenBytes,
                                const LG110_PS_SIGNATURE_ENTRY *Inputs, size_t InputCount,
                                const LG110_PS_SIGNATURE_ENTRY *Outputs, size_t OutputCount, const uint32_t *ReadMask)
{
    const unsigned char *Data = Tokens;
    LG110_PIXEL_SHADER Result = {0};
    PS_PARSER Reader = {0};
    if (!Shader || !Data || TokenBytes < 8 || TokenBytes % 4 || Word(Data) != 0x40 ||
        Word(Data + 4) != TokenBytes / 4)
        return 0;
    Reader.Next = Data + 8;
    Reader.Remaining = TokenBytes / 4 - 2;
    if (!Declarations(&Reader, &Result) ||
        !Signatures(Inputs, InputCount, Outputs, OutputCount, Result.Slots.Input, &Reader) ||
        !Body(&Reader, &Result))
        return 0;
    if (ReadMask)
    {
        uint32_t Used = Reader.InputMask;
        if (Result.Kind == LG110_PS_PROGRESSIVE)
            Used |= PositionYRead;
        if (Result.Kind == LG110_PS_SHADOW || Result.Kind == LG110_PS_KAWASE || Result.Kind == LG110_PS_VISUAL)
            Used |= PositionXyRead;
        if (*ReadMask != Used)
            return 0;
    }
    if (Result.Slots.Input == InputLimit)
        Result.Slots.Input = 0;
    *Shader = Result;
    return 1;
}

int Lg110TranslatePixelShader(LG110_PIXEL_SHADER *Shader, const void *Tokens, size_t TokenBytes,
                              const LG110_PS_SIGNATURE_ENTRY *Inputs, size_t InputCount,
                              const LG110_PS_SIGNATURE_ENTRY *Outputs, size_t OutputCount)
{
    return TranslatePixelShader(Shader, Tokens, TokenBytes, Inputs, InputCount, Outputs, OutputCount, NULL);
}

static int Semantic(const unsigned char *Name, size_t Available, const char *Expected)
{
    while (*Expected && Available)
    {
        unsigned char Ch = *Name++;
        if (Ch >= 'a' && Ch <= 'z')
            Ch -= 'a' - 'A';
        if (Ch != *Expected++)
            return 0;
        --Available;
    }
    return !*Expected && Available && !*Name;
}

static int ReadSignature(const unsigned char *Data, size_t Bytes, uint32_t *ReadMask,
                         LG110_PS_SIGNATURE_ENTRY *Entries, size_t *Count)
{
    size_t i, Strings;
    if (Bytes < 8 || Word(Data + 4) != 8)
        return 0;
    *Count = Word(Data);
    if (ReadMask ? *Count > SignatureLimit : *Count != 1)
        return 0;
    Strings = 8 + *Count * 24;
    if (Strings > Bytes)
        return 0;
    for (i = 0; i < *Count; ++i)
    {
        const unsigned char *Entry = Data + 8 + i * 24;
        uint32_t Offset = Word(Entry), System = Word(Entry + 8);
        uint32_t Mask = Word(Entry + 20), Index = Word(Entry + 4);
        int TexCoord = ReadMask && System == D3D10_SB_NAME_UNDEFINED;
        if (Offset < Strings || Offset >= Bytes || Word(Entry + 12) != D3D10_SB_REGISTER_COMPONENT_FLOAT32 ||
            !Semantic(Data + Offset, Bytes - Offset, !ReadMask ? "SV_TARGET" : TexCoord ? "TEXCOORD" : "SV_POSITION"))
            return 0;
        if (TexCoord)
        {
            if ((Index == 0 && Mask == 0x0303) || (Index == 1 && Mask == 0x0c0c))
            {
                if (*ReadMask & Entry[20])
                    return 0;
                *ReadMask |= Entry[20];
            }
            else if (!((Index == 0 && Mask == 3) || (Index == 1 && Mask == 12)))
                return 0;
        }
        else if (ReadMask && System == D3D10_SB_NAME_POSITION && !Index && (Mask == 0x020f || Mask == 0x030f))
            *ReadMask |= Mask == 0x020f ? PositionYRead : PositionXyRead;
        else if (Index || Mask != 15)
            return 0;
        Entries[i].SystemValue = System;
        Entries[i].Register = Word(Entry + 16);
        Entries[i].Mask = Entry[20];
        Entries[i].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
    }
    return 1;
}

int Lg110TranslateDxbcPixelShader(LG110_PIXEL_SHADER *Shader, const void *Dxbc, size_t Bytes)
{
    const unsigned char *Data = Dxbc, *Tokens = NULL;
    LG110_PS_SIGNATURE_ENTRY Inputs[SignatureLimit] = {{0}}, Output = {0};
    uint32_t ReadMask = 0;
    size_t Count, Offset, i, InputCount = 0, OutputCount = 0, TokenBytes = 0;
    unsigned Seen = 0;
    if (!Shader || !Data || Bytes < 32 || memcmp(Data, "DXBC", 4) || Word(Data + 20) != 1 || Word(Data + 24) != Bytes)
        return 0;
    Count = Word(Data + 28);
    if (Count < 3 || Count > 5 || Count > (Bytes - 32) / 4)
        return 0;
    Offset = 32 + 4 * Count;
    for (i = 0; i < Count; ++i)
    {
        const unsigned char *Chunk = Data + Offset;
        size_t Size;
        unsigned Bit;
        if (Word(Data + 32 + i * 4) != Offset || Bytes - Offset < 8)
            return 0;
        Size = Word(Chunk + 4);
        if (Size % 4 || Size > Bytes - Offset - 8)
            return 0;
        if (!memcmp(Chunk, "ISGN", 4))
        {
            Bit = 1;
            if (!ReadSignature(Chunk + 8, Size, &ReadMask, Inputs, &InputCount))
                return 0;
        }
        else if (!memcmp(Chunk, "OSGN", 4))
        {
            Bit = 2;
            if (!ReadSignature(Chunk + 8, Size, NULL, &Output, &OutputCount))
                return 0;
        }
        else if (!memcmp(Chunk, "SHDR", 4))
        {
            Bit = 4;
            Tokens = Chunk + 8;
            TokenBytes = Size;
        }
        else if (!memcmp(Chunk, "RDEF", 4))
            Bit = 8;
        else if (!memcmp(Chunk, "STAT", 4))
            Bit = 16;
        else
            return 0;
        if (Seen & Bit)
            return 0;
        Seen |= Bit;
        Offset += Size + 8;
    }
    return Offset == Bytes && (Seen & 7) == 7 &&
           TranslatePixelShader(Shader, Tokens, TokenBytes, Inputs, InputCount, &Output, OutputCount, &ReadMask);
}

int Lg110BuildSampleShaderRect(LG110_TEXTURE_DRAW *Draw, const LG110_PIXEL_SHADER *Shader,
                               const LG110_PS_SLOTS *Bound, LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                               LG110_GPU_SPAN Source, const LG110_TEXTURE_RECT *Rect)
{
    if (!Shader || Shader->Kind != LG110_PS_SAMPLE || !Bound || !Rect ||
        Rect->AlphaSource != LG110_ALPHA_TEXTURE || Rect->Kernel.Count)
        return 0;
    for (unsigned i = 0; i < sizeof(Rect->Window) / sizeof(Rect->Window[0]); ++i)
        if (Rect->Window[i])
            return 0;
    for (unsigned i = 0; i < sizeof(Rect->Capture) / sizeof(Rect->Capture[0]); ++i)
        if (Rect->Capture[i])
            return 0;
    for (unsigned i = 0; i < sizeof(Rect->Crop) / sizeof(Rect->Crop[0]); ++i)
        if (Rect->Crop[i])
            return 0;
    for (unsigned i = 0; i < sizeof(Rect->Coverage) / sizeof(Rect->Coverage[0]); ++i)
        if (Rect->Coverage[i])
            return 0;
    return !(Rect->Extent[0] | Rect->Extent[1] | Rect->Extent[2] | Rect->Extent[3]) &&
           Bound->Input < InputLimit && Bound->Input == Shader->Slots.Input &&
           Bound->Resource < ResourceLimit && Bound->Resource == Shader->Slots.Resource &&
           Bound->Sampler < SamplerLimit && Bound->Sampler == Shader->Slots.Sampler &&
           Lg110BuildTextureRect(Draw, Storage, Target, Source, Rect);
}

static uint32_t Unorm8(float Value)
{
    float Scaled, Fraction;
    uint32_t Whole;

    if (!(Value > 0.0f))
        return 0;
    if (Value >= 1.0f)
        return 255;
    Scaled = Value * 255.0f;
    Whole = (uint32_t)Scaled;
    Fraction = Scaled - (float)Whole;
    return Whole + (Fraction > 0.5f || (Fraction == 0.5f && (Whole & 1)));
}

int Lg110SolidShaderBgra(const LG110_PIXEL_SHADER *Shader, uint32_t *Bgra)
{
    float Color[4];

    if (!Shader || !Bgra || Shader->Kind != LG110_PS_SOLID || !FiniteColor(Shader->RgbaBits))
        return 0;
    memcpy(Color, Shader->RgbaBits, sizeof(Color));
    *Bgra = (Unorm8(Color[3]) << 24) | (Unorm8(Color[0]) << 16) |
            (Unorm8(Color[1]) << 8) | Unorm8(Color[2]);
    return 1;
}

int Lg110BuildSolidShaderRect(LG110_DRAW *Draw, const LG110_PIXEL_SHADER *Shader,
                              LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target,
                              LG110_TILED_LAYOUT Layout, LG110_TEX_BOX Destination)
{
    uint32_t Bgra;

    return Lg110SolidShaderBgra(Shader, &Bgra) &&
           Lg110BuildTiledRect(Draw, Storage, Target, Layout, Destination.Left, Destination.Top,
                               Destination.Right, Destination.Bottom, Bgra);
}
