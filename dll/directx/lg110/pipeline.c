/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Translate SM4 vertex-ID strips into validated LG110 graphics submissions
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "view.h"
#include "resource.h"
#include "gfxsubmit.h"
#include "vertex.h"
#include <string.h>

typedef struct _LG110_PROGRAM
{
    LG110_DEVICE *Owner;
    BOOL Vertex;
    union
    {
        LG110_VERTEX_SHADER Vs;
        LG110_PIXEL_SHADER Ps;
    } Code;
} LG110_PROGRAM;

static VOID
PipelineError(LG110_DEVICE *Device, HRESULT Status)
{
    if (!Device || !Device->SetError || SUCCEEDED(Status))
        return;
    if (Status == DXGI_ERROR_DEVICE_REMOVED)
        Status = D3DDDIERR_DEVICEREMOVED;
    else if (Status == DXGI_ERROR_WAS_STILL_DRAWING)
        Status = DXGI_DDI_ERR_WASSTILLDRAWING;
    else if (Status == DXGI_ERROR_UNSUPPORTED)
        Status = DXGI_DDI_ERR_UNSUPPORTED;
    Device->SetError(Device->Core, Status);
}

static SIZE_T APIENTRY
ShaderSize(D3D10DDI_HDEVICE Handle, const UINT *Tokens, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *Signatures)
{
    return Handle.pDrvPrivate && Tokens && Signatures ? sizeof(LG110_PROGRAM) : 0;
}

static VOID
CopySignature(LG110_PS_SIGNATURE_ENTRY *Dest, const D3D11_1DDIARG_SIGNATURE_ENTRY2 *Source, UINT Count)
{
    UINT Index;
    for (Index = 0; Index < Count; ++Index)
    {
        Dest[Index].SystemValue = Source[Index].SystemValue;
        Dest[Index].Register = Source[Index].Register;
        Dest[Index].Mask = Source[Index].Mask;
        Dest[Index].Stream = Source[Index].Stream;
        Dest[Index].RegisterComponentType = Source[Index].RegisterComponentType;
        Dest[Index].MinPrecision = Source[Index].MinPrecision;
    }
}

static VOID
CreateProgram(LG110_DEVICE *Device, const UINT *Tokens, LG110_PROGRAM *Program, D3D10DDI_HRTSHADER Runtime,
              const D3D11_1DDIARG_STAGE_IO_SIGNATURES *Signatures, BOOL Vertex)
{
    LG110_PS_SIGNATURE_ENTRY Inputs[32], Outputs[32];
    UINT In, Out;
    SIZE_T Bytes;
    if (Program)
        ZeroMemory(Program, sizeof(*Program));
    if (!Device || Device->Closing || !Program || !Runtime.handle || !Signatures || !Tokens ||
        Tokens[1] < 2 || Tokens[1] > MAXDWORD / sizeof(UINT))
    {
        PipelineError(Device, E_INVALIDARG);
        return;
    }
    In = Signatures->NumInputSignatureEntries;
    Out = Signatures->NumOutputSignatureEntries;
    if (In > ARRAYSIZE(Inputs) || Out > ARRAYSIZE(Outputs) ||
        (In && !Signatures->pInputSignature) || (Out && !Signatures->pOutputSignature))
    {
        PipelineError(Device, E_INVALIDARG);
        return;
    }
    CopySignature(Inputs, Signatures->pInputSignature, In);
    CopySignature(Outputs, Signatures->pOutputSignature, Out);
    Bytes = (SIZE_T)Tokens[1] * sizeof(UINT);
    if (!(Vertex ? Lg110TranslateVertexShader(&Program->Code.Vs, Tokens, Bytes, Inputs, In, Outputs, Out) :
                   Lg110TranslatePixelShader(&Program->Code.Ps, Tokens, Bytes, Inputs, In, Outputs, Out)))
    {
        PipelineError(Device, DXGI_DDI_ERR_UNSUPPORTED);
        return;
    }
    Program->Vertex = Vertex;
    Program->Owner = Device;
}

static VOID APIENTRY
CreateVs(D3D10DDI_HDEVICE Handle, const UINT *Tokens, D3D10DDI_HSHADER Shader, D3D10DDI_HRTSHADER Runtime,
         const D3D11_1DDIARG_STAGE_IO_SIGNATURES *Signatures)
{
    CreateProgram(Handle.pDrvPrivate, Tokens, Shader.pDrvPrivate, Runtime, Signatures, TRUE);
}

static VOID APIENTRY
CreatePs(D3D10DDI_HDEVICE Handle, const UINT *Tokens, D3D10DDI_HSHADER Shader, D3D10DDI_HRTSHADER Runtime,
         const D3D11_1DDIARG_STAGE_IO_SIGNATURES *Signatures)
{
    CreateProgram(Handle.pDrvPrivate, Tokens, Shader.pDrvPrivate, Runtime, Signatures, FALSE);
}

static VOID
BindProgram(LG110_DEVICE *Device, LG110_PROGRAM *Program, BOOL Vertex)
{
    if (!Device || Device->Closing || (Program && (Program->Owner != Device || Program->Vertex != Vertex)))
        PipelineError(Device, E_INVALIDARG);
    else if (Vertex)
        Device->Bindings.VertexShader = Program;
    else
        Device->Bindings.PixelShader = Program;
}

static VOID APIENTRY
SetVs(D3D10DDI_HDEVICE Handle, D3D10DDI_HSHADER Shader)
{
    BindProgram(Handle.pDrvPrivate, Shader.pDrvPrivate, TRUE);
}

static VOID APIENTRY
SetPs(D3D10DDI_HDEVICE Handle, D3D10DDI_HSHADER Shader)
{
    BindProgram(Handle.pDrvPrivate, Shader.pDrvPrivate, FALSE);
}

static VOID APIENTRY
DestroyProgram(D3D10DDI_HDEVICE Handle, D3D10DDI_HSHADER Shader)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_PROGRAM *Program = Shader.pDrvPrivate;
    if (!Device || !Program || Program->Owner != Device)
    {
        PipelineError(Device, E_INVALIDARG);
        return;
    }
    if (Device->Bindings.VertexShader == Program)
        Device->Bindings.VertexShader = NULL;
    if (Device->Bindings.PixelShader == Program)
        Device->Bindings.PixelShader = NULL;
    ZeroMemory(Program, sizeof(*Program));
}

typedef struct _LG110_INPUT_LAYOUT
{
    LG110_DEVICE *Owner;
    D3D10DDIARG_INPUT_ELEMENT_DESC Elements[32];
} LG110_INPUT_LAYOUT;

static UINT
ElementSize(DXGI_FORMAT Format)
{
    switch (Format)
    {
        case DXGI_FORMAT_R32_FLOAT: return 4;
        case DXGI_FORMAT_R32G32_FLOAT: return 8;
        case DXGI_FORMAT_R32G32B32_FLOAT: return 12;
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
        default: return 0;
    }
}

static SIZE_T APIENTRY
InputLayoutSize(D3D10DDI_HDEVICE Handle, const D3D10DDIARG_CREATEELEMENTLAYOUT *Desc)
{
    return Handle.pDrvPrivate && Desc ? sizeof(LG110_INPUT_LAYOUT) : 0;
}

static VOID APIENTRY
CreateInputLayout(D3D10DDI_HDEVICE Handle, const D3D10DDIARG_CREATEELEMENTLAYOUT *Desc,
                  D3D10DDI_HELEMENTLAYOUT Layout, D3D10DDI_HRTELEMENTLAYOUT Runtime)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_INPUT_LAYOUT *Object = Layout.pDrvPrivate;
    if (Object)
        ZeroMemory(Object, sizeof(*Object));
    if (!Device || Device->Closing || !Object || !Runtime.handle || !Desc ||
        Desc->NumElements > ARRAYSIZE(Object->Elements) || (Desc->NumElements && !Desc->pVertexElements))
    {
        PipelineError(Device, E_INVALIDARG);
        return;
    }
    for (UINT i = 0; i < Desc->NumElements; ++i)
    {
        const D3D10DDIARG_INPUT_ELEMENT_DESC *E = Desc->pVertexElements + i;
        if (E->InputSlot >= ARRAYSIZE(Device->Bindings.VertexBuffers) || E->InputRegister >= ARRAYSIZE(Object->Elements) ||
            Object->Elements[E->InputRegister].Format || (E->AlignedByteOffset & 3) ||
            (E->InputSlotClass != D3D10_DDI_INPUT_PER_VERTEX_DATA && E->InputSlotClass != D3D10_DDI_INPUT_PER_INSTANCE_DATA) ||
            (E->InputSlotClass == D3D10_DDI_INPUT_PER_VERTEX_DATA && E->InstanceDataStepRate))
        {
            PipelineError(Device, E_INVALIDARG);
            return;
        }
        if (!ElementSize(E->Format))
        {
            PipelineError(Device, DXGI_DDI_ERR_UNSUPPORTED);
            return;
        }
        for (UINT j = 0; j < i; ++j)
        {
            const D3D10DDIARG_INPUT_ELEMENT_DESC *Other = Desc->pVertexElements + j;
            if (Other->InputSlot == E->InputSlot && (Other->InputSlotClass != E->InputSlotClass ||
                Other->InstanceDataStepRate != E->InstanceDataStepRate))
            {
                PipelineError(Device, E_INVALIDARG);
                return;
            }
        }
        Object->Elements[E->InputRegister] = *E;
    }
    Object->Owner = Device;
}

static VOID APIENTRY
SetInputLayout(D3D10DDI_HDEVICE Handle, D3D10DDI_HELEMENTLAYOUT Layout)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_INPUT_LAYOUT *Object = Layout.pDrvPrivate;
    if (!Device || Device->Closing || (Object && Object->Owner != Device))
    {
        PipelineError(Device, E_INVALIDARG);
        return;
    }
    Device->Bindings.InputLayout = Object;
}

static VOID APIENTRY
DestroyInputLayout(D3D10DDI_HDEVICE Handle, D3D10DDI_HELEMENTLAYOUT Layout)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_INPUT_LAYOUT *Object = Layout.pDrvPrivate;
    if (!Device || !Object || Object->Owner != Device)
    {
        PipelineError(Device, E_INVALIDARG);
        return;
    }
    if (Device->Bindings.InputLayout == Object)
        Device->Bindings.InputLayout = NULL;
    ZeroMemory(Object, sizeof(*Object));
}

static BOOL
PixelEdge(double Value, LONG *Edge)
{
    LONG Nearest;
    if (!(Value >= -32768.0 && Value <= 32768.0))
        return FALSE;
    Nearest = (LONG)(Value + (Value < 0 ? -0.5 : 0.5));
    if (Value - Nearest < -1.0 / 512 || Value - Nearest > 1.0 / 512)
        return FALSE;
    *Edge = Nearest;
    return TRUE;
}

typedef struct _LG110_PRIMITIVES
{
    UINT Cursor, Offset, Used, Pending[3];
    BOOL Odd;
} LG110_PRIMITIVES;

static BOOL
NextTriangle(const LG110_BINDINGS *State, LG110_PRIMITIVES *Stream, UINT Count, BOOL Indexed, UINT *Ids)
{
    const LG110_RESOURCE *Buffer = State->IndexBuffer;
    BOOL Strip = State->Raster.Topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    UINT Bytes = State->IndexBytes;
    while (Stream->Cursor < Count)
    {
        UINT Id = Stream->Cursor++;
        if (Indexed)
        {
            UINT Offset = Stream->Offset;
            Stream->Offset += Bytes;
            Id = 0;
            if (Offset >= State->IndexOffset && Offset < Buffer->BufferBytes && Bytes <= Buffer->BufferBytes - Offset)
                memcpy(&Id, (const BYTE *)(Buffer + 1) + Offset, Bytes);
            if (Id == (Bytes == 2 ? 0xffffu : MAXDWORD))
            {
                Stream->Used = 0;
                Stream->Odd = FALSE;
                continue;
            }
        }
        Stream->Pending[Stream->Used++] = Id;
        if (Stream->Used < 3)
            continue;
        Ids[0] = Stream->Pending[Stream->Odd ? 1 : 0];
        Ids[1] = Stream->Pending[Stream->Odd ? 0 : 1];
        Ids[2] = Id;
        Stream->Used = Strip ? 2 : 0;
        if (Strip)
        {
            Stream->Pending[0] = Stream->Pending[1];
            Stream->Pending[1] = Id;
            Stream->Odd = !Stream->Odd;
        }
        return TRUE;
    }
    return FALSE;
}

typedef struct _LG110_DRAW_INPUT
{
    UINT Ids[6];
    UINT FirstVertex, FirstInstance, Instance;
} LG110_DRAW_INPUT;

static BOOL
FetchElement(const LG110_BINDINGS *State, const LG110_DRAW_INPUT *Input, UINT Register, UINT Vertex, FLOAT *Value)
{
    const LG110_INPUT_LAYOUT *Layout = State->InputLayout;
    if (!Layout || Register >= ARRAYSIZE(Layout->Elements))
        return FALSE;
    const D3D10DDIARG_INPUT_ELEMENT_DESC *E = Layout->Elements + Register;
    UINT Size = ElementSize(E->Format), Slot = E->InputSlot;
    if (!Size)
        return FALSE;
    const LG110_RESOURCE *Buffer = State->VertexBuffers[Slot];
    ZeroMemory(Value, 4 * sizeof(*Value));
    if (!Buffer)
        return TRUE;
    UINT Index = E->InputSlotClass == D3D10_DDI_INPUT_PER_VERTEX_DATA ? Input->FirstVertex + Vertex :
                 Input->FirstInstance + (E->InstanceDataStepRate ? Input->Instance / E->InstanceDataStepRate : 0);
    UINT Offset = State->VertexOffsets[Slot] + State->VertexStrides[Slot] * Index + E->AlignedByteOffset;
    if (Size < 16)
        Value[3] = 1;
    if (Offset >= State->VertexOffsets[Slot] && Offset < Buffer->BufferBytes && Size <= Buffer->BufferBytes - Offset)
        memcpy(Value, (const BYTE *)(Buffer + 1) + Offset, Size);
    return TRUE;
}

static BOOL
EvaluateVertex(const LG110_BINDINGS *State, const LG110_DRAW_INPUT *Input, UINT Id, LG110_VERTEX *Vertex)
{
    const LG110_VERTEX_SHADER *Shader = &State->VertexShader->Code.Vs;
    const LG110_CONSTANT_RANGE *Constants = State->VertexConstants;
    FLOAT Position[4], Uv[4] = {0};
    if (!Shader->HasInputs)
        return Lg110EvaluateVertex(Shader, Id, Constants->Data, Constants->Bytes, Vertex);
    return FetchElement(State, Input, Shader->PositionRegister, Id, Position) &&
           (Shader->UvRegister == UINT8_MAX || FetchElement(State, Input, Shader->UvRegister, Id, Uv)) &&
           Lg110EvaluateInputVertex(Shader, Position, Uv, Vertex);
}

static BOOL
BindAxes(FLOAT *Axes, UINT *Seen, UINT Corner, const FLOAT *Pair, FLOAT Low, FLOAT High)
{
    for (UINT Axis = 0; Axis < 2; ++Axis)
    {
        UINT Slot = Axis * 2 + ((Corner >> Axis) & 1);
        FLOAT Value = Pair[Axis];
        if (!(Value >= Low && Value <= High) || ((*Seen & (1u << Slot)) && Axes[Slot] != Value))
            return FALSE;
        *Seen |= 1u << Slot;
        Axes[Slot] = Value;
    }
    return TRUE;
}

static HRESULT
ClipBounds(const LG110_RASTER_BINDINGS *Raster, const RECT *Bounds, RECT *Clipped)
{
    const D3D10_DDI_VIEWPORT *Vp = Raster->Viewports;
    RECT View;
    if (!Raster->ViewportCount || !Vp->Width || !Vp->Height)
        return S_FALSE;
    if (!PixelEdge(Vp->TopLeftX, &View.left) || !PixelEdge(Vp->TopLeftY, &View.top) ||
        !PixelEdge((double)Vp->TopLeftX + Vp->Width, &View.right) ||
        !PixelEdge((double)Vp->TopLeftY + Vp->Height, &View.bottom))
        return DXGI_DDI_ERR_UNSUPPORTED;
    if (Raster->State)
    {
        const D3DWDDM2_0DDI_RASTERIZER_DESC *Desc = &Raster->State->Desc;
        if (Desc->ScissorEnable)
        {
            const RECT *Scissor = Raster->Scissors;
            if (!Raster->ScissorCount)
                return S_FALSE;
            View.left = max(View.left, Scissor->left);
            View.top = max(View.top, Scissor->top);
            View.right = min(View.right, Scissor->right);
            View.bottom = min(View.bottom, Scissor->bottom);
        }
    }
    Clipped->left = max(0, max(View.left, Bounds->left));
    Clipped->top = max(0, max(View.top, Bounds->top));
    Clipped->right = min(View.right, Bounds->right);
    Clipped->bottom = min(View.bottom, Bounds->bottom);
    return Clipped->left < Clipped->right && Clipped->top < Clipped->bottom ? S_OK : S_FALSE;
}

static HRESULT
EvaluateQuad(const LG110_BINDINGS *State, const LG110_DRAW_INPUT *Input, FLOAT *Uv, FLOAT *Screen,
             RECT *Bounds, RECT *Clipped)
{
    const LG110_RASTER_BINDINGS *Raster = &State->Raster;
    const D3D10_DDI_VIEWPORT *Vp = Raster->Viewports;
    const UINT *Ids = Input->Ids;
    LG110_VERTEX Vertex[6];
    LONG X[6], Y[6];
    UINT Corner[6], Seen = 0, ScreenSeen = 0, Triangles[2] = {0};
    BOOL Culled[2];
    if (!Raster->ViewportCount || !Vp->Width || !Vp->Height)
        return S_FALSE;
    for (UINT i = 0; i < 6; ++i)
    {
        LG110_VERTEX *V = Vertex + i;
        UINT j = 0;
        while (j < i && Ids[j] != Ids[i])
            ++j;
        if (j != i)
        {
            *V = Vertex[j];
            X[i] = X[j];
            Y[i] = Y[j];
            continue;
        }
        if (!EvaluateVertex(State, Input, Ids[i], V) ||
            V->Position[3] != 1 || !(V->Position[2] >= 0 && V->Position[2] <= 1) ||
            !PixelEdge(Vp->TopLeftX + (1.0 + V->Position[0]) * Vp->Width * 0.5, &X[i]) ||
            !PixelEdge(Vp->TopLeftY + (1.0 - V->Position[1]) * Vp->Height * 0.5, &Y[i]))
            return DXGI_DDI_ERR_UNSUPPORTED;
        Bounds->left = i ? min(Bounds->left, X[i]) : X[i];
        Bounds->right = i ? max(Bounds->right, X[i]) : X[i];
        Bounds->top = i ? min(Bounds->top, Y[i]) : Y[i];
        Bounds->bottom = i ? max(Bounds->bottom, Y[i]) : Y[i];
    }
    if (Bounds->left == Bounds->right || Bounds->top == Bounds->bottom)
        return S_FALSE;
    for (UINT i = 0; i < 6; ++i)
    {
        if ((X[i] != Bounds->left && X[i] != Bounds->right) || (Y[i] != Bounds->top && Y[i] != Bounds->bottom))
            return DXGI_DDI_ERR_UNSUPPORTED;
        Corner[i] = (X[i] == Bounds->right) | ((Y[i] == Bounds->bottom) << 1);
        if ((Uv && !BindAxes(Uv, &Seen, Corner[i], Vertex[i].Uv, 0, 1)) ||
            (Screen && !BindAxes(Screen, &ScreenSeen, Corner[i], Vertex[i].ScreenPos, -32768, 32768)))
            return DXGI_DDI_ERR_UNSUPPORTED;
    }
    for (UINT i = 0; i < 2; ++i)
    {
        UINT A = Corner[i * 3], B = Corner[i * 3 + 1], C = Corner[i * 3 + 2];
        INT Ax = A & 1, Ay = A >> 1, Bx = B & 1, By = B >> 1, Cx = C & 1, Cy = C >> 1;
        INT Winding = (Bx - Ax) * (Cy - Ay) - (By - Ay) * (Cx - Ax);
        UINT Cull = Raster->State ? Raster->State->Desc.CullMode : D3D10_DDI_CULL_BACK;
        BOOL Front = Raster->State && Raster->State->Desc.FrontCounterClockwise ? Winding < 0 : Winding > 0;
        Triangles[i] = (1u << A) | (1u << B) | (1u << C);
        Culled[i] = !Winding || Cull == (Front ? D3D10_DDI_CULL_FRONT : D3D10_DDI_CULL_BACK);
    }
    if (Culled[0] && Culled[1])
        return S_FALSE;
    if (Culled[0] || Culled[1] || ((Triangles[0] & Triangles[1]) != 6 && (Triangles[0] & Triangles[1]) != 9))
        return DXGI_DDI_ERR_UNSUPPORTED;
    return ClipBounds(Raster, Bounds, Clipped);
}

static BOOL
TextureAxis(LONG Begin, LONG End, LONG Origin, LONG Limit, const FLOAT *Uv, UINT Size,
            uint32_t *First, uint32_t *Last)
{
    LONG Low, High;
    double A = Uv[0], B = Uv[1], Extent = Limit - Origin;
    FLOAT Start, Stop;
    if (Extent <= 0 || A >= B || Begin < Origin || End > Limit || End <= Begin)
        return FALSE;
    if (Size && PixelEdge(A * Size, &Low) && PixelEdge(B * Size, &High) &&
        Uv[0] == (FLOAT)Low / Size && Uv[1] == (FLOAT)High / Size)
    {
        A = (double)Low / Size;
        B = (double)High / Size;
    }
    Start = (FLOAT)((A * (Limit - Begin) + B * (Begin - Origin)) / Extent);
    Stop = (FLOAT)((A * (Limit - End) + B * (End - Origin)) / Extent);
    if (Start >= Stop)
        return FALSE;
    memcpy(First, &Start, sizeof(Start));
    memcpy(Last, &Stop, sizeof(Stop));
    return TRUE;
}

static BOOL
PixelConstant(const LG110_BINDINGS *State, UINT Slot, UINT Index, void *Vector)
{
    const LG110_CONSTANT_RANGE *Range;
    if (Slot >= ARRAYSIZE(State->PixelConstants))
        return FALSE;
    Range = State->PixelConstants + Slot;
    if (!Range->Data || Index >= Range->Bytes / 16)
        return FALSE;
    memcpy(Vector, Range->Data + Index * 16, 16);
    return TRUE;
}

static BOOL
WindowTransform(const LG110_BINDINGS *State, const LG110_PIXEL_SHADER *Ps, LG110_TEXTURE_RECT *Rect)
{
    FLOAT Size[4], Origin[4], Params[6];
    if (!PixelConstant(State, Ps->ExtentSlot, Ps->ExtentIndex, Origin))
        return FALSE;
    if (Origin[2] <= 0)
        return TRUE;
    if (!PixelConstant(State, Ps->SizeSlot, Ps->SizeIndex, Size))
        return FALSE;
    for (UINT i = 0; i < 2; ++i)
    {
        if (!(Size[i] > 0 && Size[i] <= 4096 && Origin[i] >= 0 && Origin[i] <= 4096 &&
              Origin[2 + i] >= 1 && Origin[2 + i] <= 4096))
            return FALSE;
        Params[i] = Size[i];
        Params[2 + i] = Origin[i];
        Params[4 + i] = 1.f / Origin[2 + i];
    }
    memcpy(Rect->Window, Params, sizeof(Params));
    return TRUE;
}

static HRESULT
BindWindowCoverage(const LG110_BINDINGS *State, const FLOAT *Screen, const LG110_PIXEL_SHADER *Ps,
                   const FLOAT *Uv, BOOL Owner, LG110_TEXTURE_RECT *Rect)
{
    FLOAT Size[4], Capture[4], Params[8];
    BOOL Chrome = Ps->Kind == LG110_PS_CHROME;
    if ((!Chrome && !WindowTransform(State, Ps, Rect)) || !PixelConstant(State, Ps->SizeSlot, Ps->SizeIndex, Size))
        return DXGI_DDI_ERR_UNSUPPORTED;
    if (Size[3] <= 0)
        return S_OK;
    if (Chrome)
    {
        if (!PixelConstant(State, Ps->ClientSlot, Ps->ClientIndex, Capture))
            return DXGI_DDI_ERR_UNSUPPORTED;
        Capture[2] -= Capture[0];
        Capture[3] -= Capture[1];
        if (Capture[2] <= 0 || Capture[3] <= 0)
            return S_FALSE;
    }
    else
    {
        if (!PixelConstant(State, Ps->CaptureSlot, Ps->CaptureIndex, Capture))
            return DXGI_DDI_ERR_UNSUPPORTED;
        if (!Owner)
            Capture[2] = 0;
    }
    for (UINT i = 0; i < 2; ++i)
    {
        FLOAT Half = (Capture[2] > 0 ? Capture[2 + i] : Size[i]) * 0.5f;
        if (Half <= 0)
            return S_FALSE;
        if (!(Half > 0 && Half <= 32768 && Size[3] > 0.0001f && Size[3] <= 32768))
            return DXGI_DDI_ERR_UNSUPPORTED;
        Params[i] = Size[i];
        Params[i + 2] = -Half;
        if (Capture[2] > 0)
        {
            FLOAT Width = Uv[2 * i + 1] - Uv[2 * i];
            if (!(Width > 0))
                return DXGI_DDI_ERR_UNSUPPORTED;
            Params[i] = (Screen[2 * i + 1] - Screen[2 * i]) / Width;
            Params[i + 2] += Screen[2 * i] - Capture[i] - Uv[2 * i] * Params[i];
        }
        Params[i + 4] = Half;
        Params[i + 6] = min(Half, Size[3]);
    }
    memcpy(Rect->Coverage, Params, sizeof(Params));
    return S_OK;
}

static BOOL
CopyTransform(const LG110_BINDINGS *State, const LG110_PIXEL_SHADER *Ps, LG110_TEXTURE_RECT *Rect)
{
    FLOAT Scale[4], Origin[4], Extent[4];
    FLOAT Params[8] = {1, 1, 0, 0, 0, 0, 1, 1};
    if (!PixelConstant(State, Ps->ScaleSlot, Ps->ScaleIndex, Scale))
        return FALSE;
    if (Ps->Kind == LG110_PS_WINDOW || Ps->Kind == LG110_PS_VISUAL)
        Rect->Style.Srgb = Scale[2] != 0;
    else if (Scale[2] != 0)
        Rect->AlphaSource = LG110_ALPHA_SRGB;
    if (!(Scale[0] > 0) && Scale[3] == 0)
        return TRUE;
    if (!PixelConstant(State, Ps->OriginSlot, Ps->OriginIndex, Origin))
        return FALSE;
    if (Scale[0] > 0)
    {
        memcpy(Params, Scale, 2 * sizeof(FLOAT));
        memcpy(Params + 2, Origin, 2 * sizeof(FLOAT));
    }
    if (Scale[3] != 0)
    {
        UINT Slot = Ps->Kind == LG110_PS_WINDOW ? Ps->SampleExtentSlot : Ps->ExtentSlot;
        UINT Index = Ps->Kind == LG110_PS_WINDOW ? Ps->SampleExtentIndex : Ps->ExtentIndex;
        if (!PixelConstant(State, Slot, Index, Extent))
            return FALSE;
        memcpy(Params + 4, Origin + 2, 2 * sizeof(FLOAT));
        memcpy(Params + 6, Extent + 2, 2 * sizeof(FLOAT));
    }
    memcpy(Rect->Crop, Params, sizeof(Params));
    return TRUE;
}

static HRESULT
BindVisualClip(const LG110_BINDINGS *State, const LG110_PIXEL_SHADER *Ps, UINT Plane, LG110_CLIP_PLANE *Clip)
{
    FLOAT Edges[4], Row[4], Radii[4];
    if (!PixelConstant(State, Ps->ClipRectSlot[Plane], Ps->ClipRectIndex[Plane], Edges))
        return DXGI_DDI_ERR_UNSUPPORTED;
    for (UINT i = 0; i < 3; ++i)
    {
        if (!PixelConstant(State, Ps->ClipMatrixSlot[Plane], Ps->ClipMatrixIndex[Plane] + (i == 2 ? 3 : i), Row))
            return DXGI_DDI_ERR_UNSUPPORTED;
        memcpy(Clip->Matrix[i], Row, sizeof(Clip->Matrix[i]));
    }
    for (UINT i = 0; i < 2; ++i)
    {
        FLOAT Half = (Edges[i + 2] - Edges[i]) * 0.5f;
        FLOAT Center = Edges[i] + Half;
        if (Half <= 0)
            return S_FALSE;
        if (!PixelConstant(State, i ? Ps->ClipRadiiYSlot[Plane] : Ps->ClipRadiiXSlot[Plane],
                           i ? Ps->ClipRadiiYIndex[Plane] : Ps->ClipRadiiXIndex[Plane], Radii))
            return DXGI_DDI_ERR_UNSUPPORTED;
        for (UINT j = 0; j < 4; ++j)
            Radii[j] = min(Half, max(Radii[j], 0.f));
        memcpy(Clip->Radii[i], Radii, sizeof(Radii));
        memcpy(&Clip->Half[i], &Half, sizeof(Half));
        memcpy(&Clip->Center[i], &Center, sizeof(Center));
    }
    return S_OK;
}

static HRESULT
BindVisual(const LG110_BINDINGS *State, LG110_PIXEL_SHADER *Ps, const RECT *Bounds, const FLOAT *Uv,
           LG110_TEXTURE_RECT *Rect)
{
    LG110_VISUAL *V = &Rect->Style.Visual;
    FLOAT Extra[4], Flags[4], Capture[4];
    FLOAT Span[] = {(FLOAT)(Bounds->right - Bounds->left), (FLOAT)(Bounds->bottom - Bounds->top)};
    uint32_t Size[4];
    if (Uv[0] != 0 || Uv[1] != 1 || Uv[2] != 0 || Uv[3] != 1 ||
        !PixelConstant(State, Ps->CaptureSlot, Ps->CaptureIndex, Capture) ||
        !PixelConstant(State, Ps->SizeSlot, Ps->SizeIndex, Size) ||
        !PixelConstant(State, Ps->FlagsSlot, Ps->FlagsIndex, Flags) ||
        !PixelConstant(State, Ps->ExtraSlot, Ps->ExtraIndex, Extra))
        return DXGI_DDI_ERR_UNSUPPORTED;
    Rect->AlphaSource = LG110_ALPHA_WINDOW;
    Rect->AlphaBits = Size[2];
    Rect->Style.Mode = LG110_WINDOW_VISUAL;
    Capture[0] += Bounds->left;
    Capture[1] += Bounds->top;
    memcpy(V->Origin, Capture, sizeof(V->Origin));
    memcpy(V->Span, Span, sizeof(Span));
    if (Extra[0] > 0)
    {
        FLOAT Host[4];
        if (!PixelConstant(State, Ps->SourceOriginSlot, Ps->SourceOriginIndex, Host))
            return DXGI_DDI_ERR_UNSUPPORTED;
        for (UINT i = 0; i < 2; ++i)
        {
            FLOAT Half = Host[i + 2] * 0.5f;
            Host[i] += Half;
            Host[i + 2] = Half - Extra[0];
        }
        memcpy(&V->Radius, Extra, sizeof(V->Radius));
        memcpy(V->Host, Host, sizeof(Host));
    }
    V->Count = (Flags[1] > 0.5f) + (Flags[1] > 1.5f);
    for (UINT i = 0; i < V->Count; ++i)
    {
        HRESULT Status = BindVisualClip(State, Ps, i, &V->Clip[i]);
        if (Status != S_OK)
            return Status;
    }
    if (Flags[0] > 1.5f)
    {
        if (!PixelConstant(State, Ps->BrushSlot, Ps->BrushIndex, Rect->Style.Brush))
            return DXGI_DDI_ERR_UNSUPPORTED;
        V->Mode = LG110_VISUAL_BRUSH;
        if (Flags[2] != 0)
        {
            FLOAT Client[4];
            if (!PixelConstant(State, Ps->ClientSlot, Ps->ClientIndex, Client) ||
                !PixelConstant(State, Ps->ExtentSlot, Ps->ExtentIndex, Rect->Extent))
                return DXGI_DDI_ERR_UNSUPPORTED;
            Client[2] = 1.f / max(1.f, Client[2]);
            Client[3] = 1.f / max(1.f, Client[3]);
            memcpy(Rect->Style.Client, Client, sizeof(Client));
            memcpy(&V->Saturation, Extra + 1, sizeof(V->Saturation));
            V->Mode = LG110_VISUAL_BLUR;
            Ps->Slots.Resource = Ps->BackdropResource;
        }
    }
    else
    {
        V->Mode = Extra[3] > 1.5f ? LG110_WINDOW_STRAIGHT :
                  Extra[3] > 0.5f ? LG110_WINDOW_PREMULTIPLIED : LG110_WINDOW_OPAQUE;
        if (Flags[3] != 0)
            Ps->Slots.Sampler = Ps->PointSampler;
        if (!CopyTransform(State, Ps, Rect))
            return DXGI_DDI_ERR_UNSUPPORTED;
    }
    return S_OK;
}

static BOOL
BindWindowStyle(const LG110_BINDINGS *State, const LG110_PIXEL_SHADER *Ps, LG110_TEXTURE_RECT *Rect, BOOL *Owner)
{
    LG110_WINDOW_STYLE *Style = &Rect->Style;
    FLOAT Flags[4], Extra[4];
    uint32_t Vector[4];
    if (!PixelConstant(State, Ps->FlagsSlot, Ps->FlagsIndex, Flags) ||
        !PixelConstant(State, Ps->ExtraSlot, Ps->ExtraIndex, Extra) || !CopyTransform(State, Ps, Rect))
        return FALSE;
    *Owner = Flags[0] < 1.5f;
    if (Flags[3] != 0)
    {
        if (!PixelConstant(State, Ps->ColorKeySlot, Ps->ColorKeyIndex, Vector))
            return FALSE;
        Style->Keyed = 1;
        memcpy(Style->Key, Vector, sizeof(Style->Key));
    }
    if (Extra[3] != 0)
        Style->Mode = LG110_WINDOW_PREMULTIPLIED;
    else if (Flags[0] != 0 && Flags[1] != 0)
    {
        Style->Mode = LG110_WINDOW_GLASS;
        if (!PixelConstant(State, Ps->BrushSlot, Ps->BrushIndex, Style->Brush) ||
            !PixelConstant(State, Ps->ColorizationSlot, Ps->ColorizationIndex, Vector))
            return FALSE;
        Style->Brush[3] = 0;
        memcpy(Style->Tint, Vector, sizeof(Style->Tint));
        memcpy(&Style->Opacity, Extra, sizeof(Style->Opacity));
    }
    else
    {
        Style->Mode = Flags[2] != 0 ? LG110_WINDOW_STRAIGHT : LG110_WINDOW_OPAQUE;
        if (Extra[2] != 0)
        {
            if (!PixelConstant(State, Ps->SizeSlot, Ps->SizeIndex, Vector) ||
                !PixelConstant(State, Ps->ClientSlot, Ps->ClientIndex, Style->Interior) ||
                !PixelConstant(State, Ps->FrameClientSlot, Ps->FrameClientIndex, Style->Client) ||
                !PixelConstant(State, Ps->BrushSlot, Ps->BrushIndex, Style->Brush))
                return FALSE;
            Style->Frame = 1;
            memcpy(Style->Size, Vector, sizeof(Style->Size));
        }
    }
    return TRUE;
}

static HRESULT
BindBorder(const LG110_BINDINGS *State, const LG110_PIXEL_SHADER *Ps, LG110_TEXTURE_RECT *Rect)
{
    FLOAT Size[4], Client[4], Coverage[8], Inner[4];
    if (!PixelConstant(State, Ps->ClientSlot, Ps->ClientIndex, Client) ||
        !PixelConstant(State, Ps->SizeSlot, Ps->SizeIndex, Size) ||
        !PixelConstant(State, Ps->BrushSlot, Ps->BrushIndex, Rect->Style.Brush) ||
        !(Size[3] >= 0 && Size[3] <= 32768))
        return DXGI_DDI_ERR_UNSUPPORTED;
    for (UINT i = 0; i < 2; ++i)
    {
        FLOAT Half = Client[2 + i] * 0.5f;
        if (Half <= 0)
            return S_FALSE;
        if (!(Half > 0 && Half <= 32768))
            return DXGI_DDI_ERR_UNSUPPORTED;
        Coverage[i] = 1;
        Coverage[i + 2] = -Client[i];
        Coverage[i + 4] = Half;
        Coverage[i + 6] = min(Half, Size[3]);
        Inner[i] = Half - 1;
        Inner[i + 2] = min(Inner[i], max(Size[3] - 1, 0.f));
    }
    Rect->AlphaSource = LG110_ALPHA_WINDOW;
    Rect->Style.Mode = LG110_WINDOW_BORDER;
    memcpy(&Rect->AlphaBits, Size + 2, sizeof(FLOAT));
    memcpy(Rect->Coverage, Coverage, sizeof(Coverage));
    if (Inner[0] > 0 && Inner[1] > 0)
        memcpy(Rect->Style.Inner, Inner, sizeof(Inner));
    return S_OK;
}

static BOOL
BindBackdrop(const LG110_BINDINGS *State, const LG110_PIXEL_SHADER *Ps, LG110_TEXTURE_RECT *Rect)
{
    LG110_BACKDROP *K = &Rect->Style.Backdrop;
    FLOAT Flags[4];
    uint32_t Size[4];
    if (!PixelConstant(State, Ps->SizeSlot, Ps->SizeIndex, Size) ||
        !PixelConstant(State, Ps->FlagsSlot, Ps->FlagsIndex, Flags) ||
        !PixelConstant(State, Ps->ExtraSlot, Ps->ExtraIndex, K->Extra) ||
        !PixelConstant(State, Ps->ClientSlot, Ps->ClientIndex, Rect->Style.Client) ||
        !PixelConstant(State, Ps->BrushSlot, Ps->BrushIndex, Rect->Style.Brush) ||
        !PixelConstant(State, Ps->ExtentSlot, Ps->ExtentIndex, Rect->Extent))
        return FALSE;
    Rect->AlphaSource = LG110_ALPHA_WINDOW;
    Rect->AlphaBits = Size[2];
    Rect->Style.Mode = LG110_WINDOW_BACKDROP;
    K->Radius = Size[3];
    K->Glass = Flags[0] != 0;
    return TRUE;
}

static BOOL
BindShadow(const LG110_BINDINGS *State, const LG110_PIXEL_SHADER *Ps, const LG110_TEXTURE *Table,
           const RECT *Clip, LG110_TEXTURE_RECT *Rect)
{
    LG110_SHADOW *S = &Rect->Style.Shadow;
    FLOAT Client[4], Extra[4], Capture[4], Size[4];
    FLOAT Screen[] = {(FLOAT)Clip->left, (FLOAT)Clip->top, (FLOAT)Clip->right, (FLOAT)Clip->bottom};
    if (!Table->Rg32Float || Table->Height != 2 || !PixelConstant(State, Ps->ClientSlot, Ps->ClientIndex, Client) ||
        !PixelConstant(State, Ps->ExtraSlot, Ps->ExtraIndex, Extra) || !(Extra[0] >= 0 && Extra[0] <= 32768))
        return FALSE;
    for (UINT i = 0; i < 2; ++i)
    {
        LONG Origin;
        if (!PixelEdge(Client[i], &Origin) || Client[i] != (FLOAT)Origin || Screen[i] < Client[i] ||
            Screen[i + 2] - Client[i] > Table->Width)
            return FALSE;
    }
    if (Extra[0] > 0)
    {
        if (!PixelConstant(State, Ps->CaptureSlot, Ps->CaptureIndex, Capture) ||
            !PixelConstant(State, Ps->SizeSlot, Ps->SizeIndex, Size))
            return FALSE;
        for (UINT i = 0; i < 2; ++i)
        {
            if (!(Size[i] >= 1 && Size[i] <= 65536 && Capture[i] >= -32768 && Capture[i] <= 32768))
                return FALSE;
            Size[i] *= 0.5f;
        }
        memcpy(S->Capture, Capture, sizeof(S->Capture));
        memcpy(S->Half, Size, sizeof(S->Half));
        memcpy(&S->Radius, Extra, sizeof(FLOAT));
    }
    memcpy(S->Client, Client, sizeof(S->Client));
    memcpy(&Rect->Source, Screen, sizeof(Screen));
    Rect->AlphaSource = LG110_ALPHA_WINDOW;
    Rect->Style.Mode = LG110_WINDOW_SHADOW;
    return TRUE;
}

static BOOL
BindSampleRegion(const LG110_BINDINGS *State, const LG110_PIXEL_SHADER *Ps, LG110_TEXTURE_RECT *Rect)
{
    FLOAT Origin[4], Extent[4];
    if (!PixelConstant(State, Ps->OriginSlot, Ps->OriginIndex, Origin) ||
        !PixelConstant(State, Ps->ExtentSlot, Ps->ExtentIndex, Extent))
        return FALSE;
    memcpy(Rect->Crop, Extent, 2 * sizeof(FLOAT));
    memcpy(Rect->Crop + 2, Origin, sizeof(Origin));
    memcpy(Rect->Crop + 6, Extent + 2, 2 * sizeof(FLOAT));
    return TRUE;
}

static BOOL
BindProgressive(const LG110_BINDINGS *State, const LG110_PIXEL_SHADER *Ps, const RECT *Bounds,
                const FLOAT *Uv, LG110_TEXTURE_RECT *Rect)
{
    LG110_PROGRESSIVE *P = &Rect->Style.Progressive;
    FLOAT Extra[4], Capture[4], Flags[4];
    FLOAT Top = (FLOAT)Bounds->top, Span = (FLOAT)(Bounds->bottom - Bounds->top);
    if (Uv[2] != 0 || Uv[3] != 1 || !BindSampleRegion(State, Ps, Rect) ||
        !PixelConstant(State, Ps->CaptureSlot, Ps->CaptureIndex, Capture) ||
        !PixelConstant(State, Ps->ExtraSlot, Ps->ExtraIndex, Extra) ||
        !PixelConstant(State, Ps->FlagsSlot, Ps->FlagsIndex, Flags) || Flags[0] != 0 ||
        !(Extra[0] >= 1 && Extra[0] <= 32768 && Extra[2] >= 0 && Extra[2] <= 4) ||
        (Extra[1] != 0 && Extra[1] != 1) || (FLOAT)(UINT)Extra[2] != Extra[2])
        return FALSE;
    Rect->AlphaSource = LG110_ALPHA_WINDOW;
    Rect->Style.Mode = LG110_WINDOW_PROGRESSIVE;
    memcpy(&P->Top, &Top, sizeof(Top));
    memcpy(&P->Span, &Span, sizeof(Span));
    memcpy(&P->Offset, Capture + 1, sizeof(FLOAT));
    memcpy(&P->Height, Extra, sizeof(FLOAT));
    P->Bottom = (UINT)Extra[1];
    P->Layer = (UINT)Extra[2];
    return TRUE;
}

static BOOL
BindKawase(const LG110_BINDINGS *State, const LG110_PIXEL_SHADER *Ps, const RECT *Bounds,
           const FLOAT *Uv, LG110_TEXTURE_RECT *Rect)
{
    FLOAT Filter[4], Flags[4];
    LG110_FILTER_KERNEL *Kernel = &Rect->Kernel;
    if (!BindSampleRegion(State, Ps, Rect) || !PixelConstant(State, Ps->FilterSlot, Ps->FilterIndex, Filter) ||
        !PixelConstant(State, Ps->FlagsSlot, Ps->FlagsIndex, Flags) ||
        !(Filter[2] >= 0 && Filter[2] <= LG110_FILTER_TAPS && Filter[2] <= Ps->TapCapacity) ||
        Filter[2] != (FLOAT)(UINT)Filter[2])
        return FALSE;
    Kernel->Count = (UINT)Filter[2];
    for (UINT i = 0; i < Kernel->Count; ++i)
    {
        FLOAT Tap[4];
        if (!PixelConstant(State, Ps->TapsSlot, Ps->TapsIndex + i, Tap))
            return FALSE;
        FLOAT Step[] = {Filter[0] * Tap[0], Filter[1] * Tap[1]};
        memcpy(Kernel->Pairs[i].Step, Step, sizeof(Step));
        memcpy(&Kernel->Pairs[i].Weight, Tap + 2, sizeof(FLOAT));
    }
    if (Flags[2] != 0)
    {
        LG110_KAWASE *K = &Rect->Style.Kawase;
        FLOAT Extra[4], Capture[4];
        FLOAT Span[] = {(FLOAT)(Bounds->right - Bounds->left), (FLOAT)(Bounds->bottom - Bounds->top)};
        if (Uv[0] != 0 || Uv[1] != 1 || Uv[2] != 0 || Uv[3] != 1 ||
            !PixelConstant(State, Ps->ExtraSlot, Ps->ExtraIndex, Extra) ||
            !PixelConstant(State, Ps->CaptureSlot, Ps->CaptureIndex, Capture) || Extra[0] != 5 ||
            !(Extra[2] >= 1 && Extra[2] <= 32768) || Extra[2] != (FLOAT)(UINT)Extra[2])
            return FALSE;
        for (UINT i = 0; i < 2; ++i)
        {
            Capture[i] += i ? Bounds->top : Bounds->left;
            if (!(Capture[i] >= 0 && Capture[i] <= 32768) || Capture[i] != (FLOAT)(UINT)Capture[i])
                return FALSE;
        }
        K->Noise = (UINT)Extra[0];
        memcpy(&K->Saturation, Extra + 1, sizeof(FLOAT));
        memcpy(&K->Scale, Extra + 2, sizeof(FLOAT));
        memcpy(K->Origin, Capture, sizeof(K->Origin));
        memcpy(K->Span, Span, sizeof(Span));
    }
    Rect->AlphaSource = LG110_ALPHA_WINDOW;
    Rect->Style.Mode = LG110_WINDOW_KAWASE;
    return TRUE;
}

static BOOL
FilterTransform(const LG110_BINDINGS *State, const LG110_PIXEL_SHADER *Ps, LG110_TEXTURE_RECT *Rect)
{
    FLOAT Filter[4], Tap[4];
    LG110_FILTER_KERNEL *Kernel = &Rect->Kernel;
    if (!PixelConstant(State, Ps->FilterSlot, Ps->FilterIndex, Filter) || !BindSampleRegion(State, Ps, Rect) ||
        !(Filter[2] >= 1 && Filter[2] <= LG110_FILTER_TAPS && Filter[2] <= Ps->TapCapacity))
        return FALSE;
    if (Ps->Kind == LG110_PS_FILTER)
    {
        FLOAT Flags[4];
        if (!PixelConstant(State, Ps->FlagsSlot, Ps->FlagsIndex, Flags))
            return FALSE;
        if (Flags[0] != 0)
        {
            if (Filter[0] != 0 && Filter[1] != 0)
                return FALSE;
            Kernel->Mirror = Filter[1] != 0 ? LG110_MIRROR_Y : LG110_MIRROR_X;
        }
    }
    Kernel->Count = (UINT)Filter[2];
    if (Filter[2] != (FLOAT)Kernel->Count)
        return FALSE;
    for (UINT i = 0; i < Kernel->Count; ++i)
    {
        if (!PixelConstant(State, Ps->TapsSlot, Ps->TapsIndex + i, Tap))
            return FALSE;
        if (i == 0)
            memcpy(&Kernel->Center, Tap, sizeof(FLOAT));
        else
        {
            FLOAT Step[] = {Filter[0] * Tap[1], Filter[1] * Tap[1]};
            memcpy(Kernel->Pairs[i - 1].Step, Step, sizeof(Step));
            memcpy(&Kernel->Pairs[i - 1].Weight, Tap, sizeof(FLOAT));
        }
    }
    return TRUE;
}

static HRESULT
DrawTriangles(LG110_DEVICE *Device, const LG110_DRAW_INPUT *Input, UINT Count, LG110_PIXEL_SHADER *Ps)
{
    const LG110_BINDINGS *State = &Device->Bindings;
    const LG110_RASTER_BINDINGS *Raster = &State->Raster;
    const D3D10_DDI_VIEWPORT *Vp = Raster->Viewports;
    LG110_RESOURCE *Output = State->Output->Target;
    LG110_SOLID_BLEND Blend = {0};
    LG110_DRAW_REGION Regions[2];
    uint32_t Positions[2][3], Bgra;
    UINT Visible = 0;
    if (!Raster->ViewportCount || !Vp->Width || !Vp->Height)
        return S_FALSE;
    if (Ps->Kind == LG110_PS_CONSTANT)
    {
        if (!PixelConstant(State, Ps->ConstantSlot, Ps->ConstantIndex, Ps->RgbaBits))
            return DXGI_DDI_ERR_UNSUPPORTED;
        Ps->Kind = LG110_PS_SOLID;
    }
    if (!Lg110SolidShaderBgra(Ps, &Bgra))
        return DXGI_DDI_ERR_UNSUPPORTED;
    if (State->Blend && (State->Blend->Control & 1))
    {
        Blend.Control = State->Blend->Control;
        memcpy(Blend.Rgba, Ps->RgbaBits, sizeof(Blend.Rgba));
    }
    for (UINT i = 0; i < Count; ++i)
    {
        LONG X[3], Y[3];
        RECT Bounds = {0};
        LG110_DRAW_REGION *Region = &Regions[Visible];
        for (UINT j = 0; j < 3; ++j)
        {
            LG110_VERTEX V;
            if (!EvaluateVertex(State, Input, Input->Ids[i * 3 + j], &V) || !(V.Position[3] > 0) ||
                !(V.Position[2] >= 0 && V.Position[2] <= V.Position[3]) ||
                !PixelEdge(Vp->TopLeftX + (1.0 + (double)V.Position[0] / V.Position[3]) * Vp->Width * 0.5, &X[j]) ||
                !PixelEdge(Vp->TopLeftY + (1.0 - (double)V.Position[1] / V.Position[3]) * Vp->Height * 0.5, &Y[j]))
                return DXGI_DDI_ERR_UNSUPPORTED;
            Bounds.left = j ? min(Bounds.left, X[j]) : X[j];
            Bounds.top = j ? min(Bounds.top, Y[j]) : Y[j];
            Bounds.right = j ? max(Bounds.right, X[j]) : X[j];
            Bounds.bottom = j ? max(Bounds.bottom, Y[j]) : Y[j];
        }
        LONGLONG Winding = (LONGLONG)(X[1] - X[0]) * (Y[2] - Y[0]) - (LONGLONG)(Y[1] - Y[0]) * (X[2] - X[0]);
        UINT Cull = Raster->State ? Raster->State->Desc.CullMode : D3D10_DDI_CULL_BACK;
        BOOL Front = Raster->State && Raster->State->Desc.FrontCounterClockwise ? Winding < 0 : Winding > 0;
        if (!Winding || Cull == (Front ? D3D10_DDI_CULL_FRONT : D3D10_DDI_CULL_BACK))
            continue;
        HRESULT Status = ClipBounds(Raster, &Bounds, &Region->Bounds);
        if (FAILED(Status))
            return Status;
        if (Status == S_FALSE || Region->Bounds.left >= (LONG)Output->Texture.Width ||
            Region->Bounds.top >= (LONG)Output->Texture.Height)
            continue;
        if (Bounds.left < 0 || Bounds.top < 0 || Bounds.right > (LONG)Output->Texture.Width ||
            Bounds.bottom > (LONG)Output->Texture.Height)
            return DXGI_DDI_ERR_UNSUPPORTED;
        for (UINT j = 0; j < 3; ++j)
            Positions[Visible][j] = (uint32_t)X[j] | ((uint32_t)Y[j] << 16);
        Region->ReadDestination = TRUE;
        ++Visible;
    }
    for (UINT i = 0; i < Visible; ++i)
    {
        const LG110_TEXTURE *Target;
        HRESULT Status = Lg110PrepareDraw(Device, Output, NULL, &Regions[i], &Target, NULL);
        if (Status != S_OK)
            return Status;
        LG110_TILED_LAYOUT Layout = {Target->Width, Target->Height, Target->Pitch};
        Status = Lg110SubmitTriangle(&Device->Transfer, &Target->Buffer, Layout, &Regions[i].Bounds, Bgra,
                                     Blend.Control ? &Blend : NULL, Positions[i]);
        Status = Lg110FinishDraw(Output, &Regions[i], Status);
        if (Status != S_OK)
            return Status;
    }
    return Visible ? S_OK : S_FALSE;
}

static HRESULT
DrawBatch(LG110_DEVICE *Device, const LG110_DRAW_INPUT *Vertices, UINT Count)
{
    LG110_BINDINGS *State = &Device->Bindings;
    LG110_PIXEL_SHADER Ps;
    LG110_RESOURCE *Source = NULL;
    const LG110_TEXTURE *Target, *Input;
    LG110_TEXTURE_RECT Rect = {0};
    LG110_DRAW_REGION Region;
    LG110_SOLID_BLEND Blend = {0};
    RECT Bounds = {0}, Clip;
    FLOAT Uv[4] = {0}, ScreenPos[4] = {0};
    BOOL Sample, Screen, Border, Window;
    uint32_t Bgra = 0;
    HRESULT Status;
    Ps = State->PixelShader->Code.Ps;
    if (State->VertexShader->Code.Vs.HasInputs && State->VertexShader->Code.Vs.UvRegister == UINT8_MAX &&
        Ps.Kind != LG110_PS_CONSTANT && Ps.Kind != LG110_PS_SOLID)
        return DXGI_DDI_ERR_UNSUPPORTED;
    if (Count == 1)
        return DrawTriangles(Device, Vertices, Count, &Ps);
    if (Ps.Kind == LG110_PS_FILTER_INNER || Ps.Kind == LG110_PS_FILTER)
    {
        if (!FilterTransform(State, &Ps, &Rect))
            return DXGI_DDI_ERR_UNSUPPORTED;
        Ps.Kind = LG110_PS_SAMPLE;
    }
    if (Ps.Kind == LG110_PS_COPY)
    {
        if (!CopyTransform(State, &Ps, &Rect))
            return DXGI_DDI_ERR_UNSUPPORTED;
        Ps.Kind = LG110_PS_SAMPLE_ALPHA;
    }
    Border = Ps.Kind == LG110_PS_BORDER;
    Screen = Ps.Kind == LG110_PS_BACKDROP_PLAIN || Ps.Kind == LG110_PS_BACKDROP;
    Sample = Screen || Ps.Kind == LG110_PS_VISUAL || Ps.Kind == LG110_PS_PROGRESSIVE || Ps.Kind == LG110_PS_KAWASE ||
             Ps.Kind == LG110_PS_WINDOW_PLAIN || Ps.Kind == LG110_PS_WINDOW || Ps.Kind == LG110_PS_CHROME ||
             Ps.Kind == LG110_PS_SAMPLE || Ps.Kind == LG110_PS_SAMPLE_ALPHA ||
             Ps.Kind == LG110_PS_SAMPLE_EXTENT_ALPHA || Ps.Kind == LG110_PS_SAMPLE_MODULATE;
    Window = Ps.Kind == LG110_PS_WINDOW_PLAIN || Ps.Kind == LG110_PS_WINDOW || Ps.Kind == LG110_PS_CHROME;
    if (State->VertexShader->Code.Vs.HasInputs && (Screen || Border || Window || Ps.Kind == LG110_PS_SHADOW))
        return DXGI_DDI_ERR_UNSUPPORTED;
    Status = EvaluateQuad(State, Vertices, Sample && !Screen ? Uv : NULL, Screen || Border ? Uv : Window ? ScreenPos : NULL,
                          &Bounds, &Clip);
    if (Status == DXGI_DDI_ERR_UNSUPPORTED && (Ps.Kind == LG110_PS_SOLID || Ps.Kind == LG110_PS_CONSTANT))
        return DrawTriangles(Device, Vertices, Count, &Ps);
    if (Status != S_OK)
        return Status;
    if (Ps.Kind == LG110_PS_VISUAL)
    {
        Status = BindVisual(State, &Ps, &Bounds, Uv, &Rect);
        if (Status != S_OK)
            return Status;
    }
    if ((Ps.Kind == LG110_PS_PROGRESSIVE && !BindProgressive(State, &Ps, &Bounds, Uv, &Rect)) ||
        (Ps.Kind == LG110_PS_KAWASE && !BindKawase(State, &Ps, &Bounds, Uv, &Rect)))
        return DXGI_DDI_ERR_UNSUPPORTED;
    if (State->Blend && (State->Blend->Control & 1))
        Rect.Blend = State->Blend->Control == LG110_BLEND_PREMULTIPLIED ? LG110_TEXTURE_PREMULTIPLIED :
                     State->Blend->Control == LG110_BLEND_INVERT ? LG110_TEXTURE_INVERT : LG110_TEXTURE_ALPHA;
    if (Window)
    {
        BOOL Owner = TRUE;
        if (Ps.Kind == LG110_PS_CHROME)
            Rect.Style.Mode = LG110_WINDOW_PREMULTIPLIED;
        if (Ps.Kind == LG110_PS_WINDOW && !BindWindowStyle(State, &Ps, &Rect, &Owner))
            return DXGI_DDI_ERR_UNSUPPORTED;
        Status = BindWindowCoverage(State, ScreenPos, &Ps, Uv, Owner, &Rect);
        if (Status != S_OK)
            return Status;
        Rect.AlphaSource = LG110_ALPHA_WINDOW;
        Ps.Kind = LG110_PS_SAMPLE_ALPHA;
    }
    if (Screen && !PixelConstant(State, Ps.CaptureSlot, Ps.CaptureIndex, Rect.Capture))
        return DXGI_DDI_ERR_UNSUPPORTED;
    if (Ps.Kind == LG110_PS_BACKDROP)
    {
        if (!BindBackdrop(State, &Ps, &Rect))
            return DXGI_DDI_ERR_UNSUPPORTED;
    }
    else if (Screen || Ps.Kind == LG110_PS_SAMPLE_EXTENT_ALPHA)
    {
        if (!PixelConstant(State, Ps.ExtentSlot, Ps.ExtentIndex, Rect.Extent))
            return DXGI_DDI_ERR_UNSUPPORTED;
        for (UINT i = 0; i < ARRAYSIZE(Rect.Extent); ++i)
            if (Rect.Extent[i] < 0x00800000u || Rect.Extent[i] > 0x3f800000u)
                return DXGI_DDI_ERR_UNSUPPORTED;
        Ps.Kind = LG110_PS_SAMPLE_ALPHA;
    }
    if (Ps.Kind == LG110_PS_CONSTANT || Ps.Kind == LG110_PS_SAMPLE_ALPHA || Ps.Kind == LG110_PS_SAMPLE_MODULATE)
    {
        if (!PixelConstant(State, Ps.ConstantSlot, Ps.ConstantIndex, Ps.RgbaBits))
            return DXGI_DDI_ERR_UNSUPPORTED;
        if (Ps.Kind == LG110_PS_CONSTANT)
            Ps.Kind = LG110_PS_SOLID;
        else
        {
            uint32_t Alpha;
            if (Ps.ConstantComponent >= ARRAYSIZE(Ps.RgbaBits))
                return E_INVALIDARG;
            Alpha = Ps.RgbaBits[Ps.ConstantComponent];
            if (!(Alpha & 0x7fffffff))
                Alpha = 0;
            if ((Alpha && Alpha < 0x00800000u) || Alpha > 0x3f800000u)
                return DXGI_DDI_ERR_UNSUPPORTED;
            if (Ps.Kind == LG110_PS_SAMPLE_MODULATE)
            {
                if (!WindowTransform(State, &Ps, &Rect))
                    return DXGI_DDI_ERR_UNSUPPORTED;
                Rect.AlphaSource = LG110_ALPHA_MODULATE;
            }
            if (Screen)
                Rect.AlphaSource = LG110_ALPHA_BACKDROP;
            if (Rect.AlphaSource != LG110_ALPHA_TEXTURE)
                Rect.AlphaBits = Alpha;
            else if (Alpha == 0x3f800000)
                Rect.AlphaSource = LG110_ALPHA_ONE;
            else if (!Alpha)
                Rect.AlphaSource = LG110_ALPHA_ZERO;
            else
            {
                Rect.AlphaSource = LG110_ALPHA_LITERAL;
                Rect.AlphaBits = Alpha;
            }
        }
    }
    if (Border)
    {
        Status = BindBorder(State, &Ps, &Rect);
        if (Status != S_OK)
            return Status;
    }
    else if (Ps.Kind == LG110_PS_SHADOW)
    {
        const LG110_SRV *View = State->Resources[Ps.Slots.Resource];
        if (!View || !View->Source)
            return DXGI_DDI_ERR_UNSUPPORTED;
        Source = View->Source;
    }
    else if (Sample)
    {
        const LG110_SRV *View = State->Resources[Ps.Slots.Resource];
        const LG110_SAMPLER *Sampler = State->Samplers[Ps.Slots.Sampler];
        if (!View || !View->Source || View->Source->Texture.Rg32Float || !Sampler || Ps.Slots.Input != 1)
            return DXGI_DDI_ERR_UNSUPPORTED;
        Source = View->Source;
        Rect.Filter = Sampler->Descriptor[2] == 0x20500000u ? LG110_TEXTURE_LINEAR : LG110_TEXTURE_POINT;
    }
    else
    {
        if (!Lg110SolidShaderBgra(&Ps, &Bgra))
            return DXGI_DDI_ERR_UNSUPPORTED;
        if (Rect.Blend)
        {
            Blend.Control = State->Blend->Control;
            memcpy(Blend.Rgba, Ps.RgbaBits, sizeof(Blend.Rgba));
        }
    }
    Clip.right = min(Clip.right, (LONG)State->Output->Target->Texture.Width);
    Clip.bottom = min(Clip.bottom, (LONG)State->Output->Target->Texture.Height);
    if (Clip.left >= Clip.right || Clip.top >= Clip.bottom)
        return S_OK;
    if (Ps.Kind == LG110_PS_SHADOW && !BindShadow(State, &Ps, &Source->Texture, &Clip, &Rect))
        return DXGI_DDI_ERR_UNSUPPORTED;
    Region.Bounds = Clip;
    Region.ReadDestination = Rect.Blend != LG110_TEXTURE_OPAQUE || Rect.Coverage[0] != 0 ||
                             Rect.Style.Keyed || Rect.Style.Shadow.Radius ||
                             Rect.Style.Visual.Radius || Rect.Style.Visual.Count;
    Status = Lg110PrepareDraw(Device, State->Output->Target, Source, &Region, &Target, &Input);
    if (Status != S_OK)
        return Status;
    Rect.Target = (LG110_TILED_LAYOUT){Target->Width, Target->Height, Target->Pitch};
    if (Source || Border)
    {
        Rect.NormalizedSource = 1;
        if (Source)
        {
            Rect.Bgrx8 = Source->Bgrx8;
            Rect.SourceWidth = Input->Width;
            Rect.SourceHeight = Input->Height;
            Rect.SourcePitchBytes = Input->Pitch;
            Rect.SourceTiled = Source->Render && Input == &Source->Render->Texture;
        }
        Rect.Destination = (LG110_TEX_BOX){Clip.left, Clip.top, Clip.right, Clip.bottom};
        if (Ps.Kind != LG110_PS_SHADOW &&
            (!TextureAxis(Clip.left, Clip.right, Bounds.left, Bounds.right, Uv, Screen ? 0 : Rect.SourceWidth,
                          &Rect.Source.Left, &Rect.Source.Right) ||
             !TextureAxis(Clip.top, Clip.bottom, Bounds.top, Bounds.bottom, Uv + 2, Screen ? 0 : Rect.SourceHeight,
                          &Rect.Source.Top, &Rect.Source.Bottom)))
            return DXGI_DDI_ERR_UNSUPPORTED;
        Status = Lg110SubmitTextureRect(&Device->Transfer, &Target->Buffer, Input, &Rect);
    }
    else
        Status = Lg110SubmitSolid(&Device->Transfer, &Target->Buffer, Rect.Target, &Clip, Bgra,
                                  Blend.Control ? &Blend : NULL);
    return Lg110FinishDraw(State->Output->Target, &Region, Status);
}

static VOID
DrawInstances(D3D10DDI_HDEVICE Handle, UINT Count, UINT Instances, UINT Start, BOOL Indexed, INT Base, UINT FirstInstance)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    HRESULT Status = S_OK;
    if (!Device || Device->Closing || Device->GraphicsReady != TRUE)
        Status = E_INVALIDARG;
    else if (Device->Bindings.Blend && Device->Bindings.Blend->Control == LG110_BLEND_INVERT &&
             Device->InverseBlendReady != TRUE)
        Status = DXGI_DDI_ERR_UNSUPPORTED;
    else if (Count && Instances && (Device->Bindings.SampleMask & 1) && Device->Bindings.Output && Device->Bindings.PixelShader)
    {
        const LG110_BINDINGS *State = &Device->Bindings;
        LG110_DRAW_INPUT Input;
        Input.FirstVertex = Indexed ? (UINT)Base : Start;
        Input.FirstInstance = FirstInstance;
        if (!State->VertexShader || (State->Raster.Topology != D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
                                     State->Raster.Topology != D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP))
            Status = DXGI_DDI_ERR_UNSUPPORTED;
        else if (Indexed && (!State->IndexBuffer || !State->IndexBytes))
            return;
        for (Input.Instance = 0; Input.Instance < Instances && Status == S_OK; ++Input.Instance)
        {
            LG110_PRIMITIVES Stream = {0};
            Stream.Offset = State->IndexOffset + Start * State->IndexBytes;
            while (NextTriangle(State, &Stream, Count, Indexed, Input.Ids))
            {
                BOOL Pair = NextTriangle(State, &Stream, Count, Indexed, Input.Ids + 3);
                Status = DrawBatch(Device, &Input, Pair ? 2 : 1);
                if (FAILED(Status))
                    break;
                Status = S_OK;
            }
        }
    }
    PipelineError(Device, Status);
}

static VOID APIENTRY
Draw(D3D10DDI_HDEVICE Handle, UINT Count, UINT Start)
{
    DrawInstances(Handle, Count, 1, Start, FALSE, 0, 0);
}

static VOID APIENTRY
DrawIndexed(D3D10DDI_HDEVICE Handle, UINT Count, UINT Start, INT Base)
{
    DrawInstances(Handle, Count, 1, Start, TRUE, Base, 0);
}

static VOID APIENTRY
DrawInstanced(D3D10DDI_HDEVICE Handle, UINT Count, UINT Instances, UINT Start, UINT FirstInstance)
{
    DrawInstances(Handle, Count, Instances, Start, FALSE, 0, FirstInstance);
}

static VOID APIENTRY
DrawIndexedInstanced(D3D10DDI_HDEVICE Handle, UINT Count, UINT Instances, UINT Start, INT Base, UINT FirstInstance)
{
    DrawInstances(Handle, Count, Instances, Start, TRUE, Base, FirstInstance);
}

typedef struct _LG110_EVENT_QUERY
{
    LG110_DEVICE *Owner;
    BOOL Ended;
    HRESULT Result;
} LG110_EVENT_QUERY;

static SIZE_T APIENTRY
QuerySize(D3D10DDI_HDEVICE Handle, const D3DWDDM2_0DDIARG_CREATEQUERY *Desc)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    return Device && !Device->Closing && Desc && Desc->Query == D3D10DDI_QUERY_EVENT && !Desc->MiscFlags &&
           (Desc->ContextType == 0 || Desc->ContextType == 1 || Desc->ContextType == LG110_CONTEXT_COPY) ?
           sizeof(LG110_EVENT_QUERY) : 0;
}

static VOID APIENTRY
CreateQuery(D3D10DDI_HDEVICE Handle, const D3DWDDM2_0DDIARG_CREATEQUERY *Desc,
            D3D10DDI_HQUERY Query, D3D10DDI_HRTQUERY Runtime)
{
    LG110_EVENT_QUERY *Object = Query.pDrvPrivate;
    if (Object)
        ZeroMemory(Object, sizeof(*Object));
    if (!Object || !Runtime.handle || !QuerySize(Handle, Desc))
        PipelineError(Handle.pDrvPrivate, E_INVALIDARG);
    else
        Object->Owner = Handle.pDrvPrivate;
}

static VOID APIENTRY
QueryEnd(D3D10DDI_HDEVICE Handle, D3D10DDI_HQUERY Query)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    LG110_EVENT_QUERY *Object = Query.pDrvPrivate;
    if (!Device || Device->Closing || !Object || Object->Owner != Device)
    {
        PipelineError(Device, E_INVALIDARG);
        return;
    }
    Object->Ended = FALSE;
    Object->Result = Lg110DrainResources(Device);
    if (Object->Result == S_OK)
        Object->Result = Device->TransferError;
    Object->Ended = TRUE;
    PipelineError(Device, Object->Result);
}

static VOID APIENTRY
QueryData(D3D10DDI_HDEVICE Handle, D3D10DDI_HQUERY Query, VOID *Data, UINT Bytes, UINT Flags)
{
    LG110_DEVICE *Device = Handle.pDrvPrivate;
    const LG110_EVENT_QUERY *Object = Query.pDrvPrivate;
    const BOOL Complete = TRUE;
    if (!Device || Device->Closing || !Object || Object->Owner != Device || !Object->Ended ||
        (Bytes && (!Data || Bytes != sizeof(Complete))) || (Flags & ~D3D10_DDI_GET_DATA_DO_NOT_FLUSH))
        PipelineError(Device, E_INVALIDARG);
    else if (Object->Result != S_OK)
        PipelineError(Device, Object->Result);
    else if (Bytes)
        memcpy(Data, &Complete, sizeof(Complete));
}

static VOID APIENTRY
DestroyQuery(D3D10DDI_HDEVICE Handle, D3D10DDI_HQUERY Query)
{
    LG110_EVENT_QUERY *Object = Query.pDrvPrivate;
    if (!Handle.pDrvPrivate || !Object || Object->Owner != Handle.pDrvPrivate)
        PipelineError(Handle.pDrvPrivate, E_INVALIDARG);
    else
        ZeroMemory(Object, sizeof(*Object));
}

VOID
Lg110InstallPipeline(D3DWDDM2_0DDI_DEVICEFUNCS *Functions)
{
    Lg110InstallRaster(Functions);
    Functions->pfnCalcPrivateShaderSize = ShaderSize;
    Functions->pfnCreateVertexShader = CreateVs;
    Functions->pfnCreatePixelShader = CreatePs;
    Functions->pfnVsSetShader = SetVs;
    Functions->pfnPsSetShader = SetPs;
    Functions->pfnDestroyShader = DestroyProgram;
    Functions->pfnCalcPrivateElementLayoutSize = InputLayoutSize;
    Functions->pfnCreateElementLayout = CreateInputLayout;
    Functions->pfnDestroyElementLayout = DestroyInputLayout;
    Functions->pfnIaSetInputLayout = SetInputLayout;
    Functions->pfnDraw = Draw;
    Functions->pfnDrawIndexed = DrawIndexed;
    Functions->pfnDrawInstanced = DrawInstanced;
    Functions->pfnDrawIndexedInstanced = DrawIndexedInstanced;
    Functions->pfnCalcPrivateQuerySize = QuerySize;
    Functions->pfnCreateQuery = CreateQuery;
    Functions->pfnQueryEnd = QueryEnd;
    Functions->pfnQueryGetData = QueryData;
    Functions->pfnDestroyQuery = DestroyQuery;
}
