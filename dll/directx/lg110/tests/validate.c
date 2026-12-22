/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Check XDMA authorization and KMD-private RECTLIST reconstruction
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#include "../lg110_packets.h"
#include "../../../../drivers/directx/lg110/validate.h"
#include <stdio.h>
#include <string.h>

#define CHECK(Test) do { if (!(Test)) { fprintf(stderr, "validate.c:%d: %s\n", __LINE__, #Test); return 1; } } while (0)
#define REJECT(Request, Words, Count) CHECK(Lg110ValidateXdmaIb(Request, Words, Count) == STATUS_INVALID_PARAMETER)

static int Space, IbObject, SourceObject, DestinationObject;
static const LG110_XDMA_MAPPING Ib = {&Space, &IbObject, 0, 0x100000, 65536, TRUE, TRUE, FALSE};
static const LG110_XDMA_MAPPING Src = {&Space, &SourceObject, 0, 0x12fffff000ULL, 1ULL << 33, TRUE, TRUE, FALSE};
static const LG110_XDMA_MAPPING Dst = {&Space, &DestinationObject, 0, 0x45fffff000ULL, 1ULL << 33, TRUE, FALSE, TRUE};
static const LG110_XDMA_REQUEST Copy = {
    Lg110XdmaCopy, {&Ib, 256}, {&Dst, 512}, {&Src, 1024}, 4096, 0, 0, 0, 0
};
static const LG110_XDMA_REQUEST Fill = {
    Lg110XdmaFill, {&Ib, 256}, {&Dst, 512}, {NULL, 0}, 4096, 0xaabbccdd, 0, 0, 0
};
static uint32_t Buffer[10000];

static LG110_GPU_SPAN
Span(LG110_XDMA_BINDING Binding)
{
    LG110_GPU_SPAN Result = {Binding.Mapping->GpuVa + Binding.Offset,
                             Binding.Mapping->SizeBytes - Binding.Offset};
    return Result;
}

static size_t
Build(const LG110_XDMA_REQUEST *Request)
{
    if (Request->Operation == Lg110XdmaCopy)
        return Lg110BuildXdmaCopy(Buffer, RTL_NUMBER_OF(Buffer), Span(Request->Destination),
                                  Span(Request->Source), Request->Bytes);
    return Lg110BuildXdmaFill(Buffer, RTL_NUMBER_OF(Buffer), Span(Request->Destination),
                              Request->Pattern, Request->Bytes);
}

static int
TestBuilders(void)
{
    static const uint32_t CopyIb[16] = {
        0x010801c0, 0x00010200, 0xfffff400, 0x12, 0xfffff200, 0x45, 4096, 4096, 0,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80
    };
    static const uint32_t FillIb[16] = {
        0x070800c0, 0x00010400, 0xaabbccdd, 0, 0xfffff200, 0x45, 0, 4096, 0,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80
    };
    static const ULONG Sizes[] = {4, 8, 4096, 0x3fffc, 0x40000, 0x40004, 0x7fff8, 0x80000, 0x80008,
                                  0x3fffc0, 0x3fffc8, 1920 * 1080 * 4, 8 * 0x3fffc0, 0xfffffff8, 0xfffffffc};
    SIZE_T Index, Word, Count;
    ULONG Kind, Bit;

    CHECK(Build(&Copy) == 16 && !memcmp(Buffer, CopyIb, sizeof(CopyIb)));
    CHECK(Build(&Fill) == 16 && !memcmp(Buffer, FillIb, sizeof(FillIb)));
    for (Kind = 0; Kind < 2; ++Kind)
    {
        LG110_XDMA_REQUEST Request = Kind ? Fill : Copy;
        ULONG Unit = Kind ? 4 : 8;
        for (Request.Bytes = Unit; Request.Bytes <= 0x3fffc0; Request.Bytes += Unit)
        {
            Count = Build(&Request);
            CHECK(Count && Lg110ValidateXdmaIb(&Request, Buffer, Count) == STATUS_SUCCESS);
        }
        for (Index = 0; Index < RTL_NUMBER_OF(Sizes); ++Index)
        {
            Request.Bytes = Sizes[Index];
            if (!Kind && (Request.Bytes & 7))
                continue;
            Count = Build(&Request);
            CHECK(Count && Lg110ValidateXdmaIb(&Request, Buffer, Count) == STATUS_SUCCESS);
            if (Count > 72)
                continue;
            for (Word = 0; Word < Count; ++Word)
            {
                for (Bit = 0; Bit < 32; ++Bit)
                {
                    Buffer[Word] ^= 1u << Bit;
                    REJECT(&Request, Buffer, Count);
                    Buffer[Word] ^= 1u << Bit;
                }
            }
        }
    }
    return 0;
}

static int
TestStream(void)
{
    LG110_XDMA_REQUEST Request = Copy;
    SIZE_T Index, Count;

    CHECK(Build(&Copy) == 16);
    REJECT(NULL, Buffer, 16);
    REJECT(&Copy, NULL, 16);
    for (Index = 0; Index < 16; ++Index)
        REJECT(&Copy, Buffer, Index);
    REJECT(&Copy, Buffer, 0x1000000);
    REJECT(&Copy, Buffer, (SIZE_T)-1);
    REJECT(&Fill, Buffer, 16);
    for (Index = 16; Index < 24; ++Index)
        Buffer[Index] = 0x80;
    REJECT(&Copy, Buffer, 24);
    memcpy(Buffer + 9, Buffer, 9 * sizeof(*Buffer));
    REJECT(&Copy, Buffer, 24);
    CHECK(Build(&Copy) == 16);
    Buffer[0] = 0x00030082;
    REJECT(&Copy, Buffer, 16);
    CHECK(Build(&Copy) == 16);
    Buffer[3] |= 0x20000;
    Buffer[5] |= 0x20000;
    REJECT(&Copy, Buffer, 16);
    CHECK(Build(&Copy) == 16);
    Buffer[1] = 0x00020100;
    Buffer[6] = Buffer[7] = 2048;
    REJECT(&Copy, Buffer, 16);
    Buffer[1] = 0xffffffff;
    Buffer[6] = Buffer[7] = 0x7fff8;
    REJECT(&Copy, Buffer, 16);
    Request.Bytes = 0x400000;
    Count = Build(&Request);
    CHECK(Count == 24);
    REJECT(&Request, Buffer, 16);
    Buffer[1] = 0x00108000;
    Buffer[6] = Buffer[7] = 0x40000;
    REJECT(&Request, Buffer, Count);
    CHECK(Build(&Request) == Count);
    Buffer[11] = Buffer[2];
    Buffer[12] = Buffer[3];
    REJECT(&Request, Buffer, Count);
    CHECK(Build(&Request) == Count);
    Buffer[9] = 0x80;
    REJECT(&Request, Buffer, Count);
    CHECK(Build(&Request) == Count);
    Request.Bytes = 0x3fffc0;
    REJECT(&Request, Buffer, Count);
    Request.Bytes = 0x400008;
    REJECT(&Request, Buffer, Count);
    return 0;
}

static int
TestBindings(void)
{
    LG110_XDMA_REQUEST Request = Copy;
    LG110_XDMA_MAPPING Mapping;
    CHECK(Build(&Copy) == 16);
    Request.Operation = (LG110_XDMA_OPERATION)99;
    REJECT(&Request, Buffer, 16);
    Request = Copy;
    Request.Bytes = 0;
    REJECT(&Request, Buffer, 16);
    Request.Bytes = 4095;
    REJECT(&Request, Buffer, 16);
    Request = Copy;
    Request.Pattern = 1;
    REJECT(&Request, Buffer, 16);
    Request = Copy;
    Request.Source.Mapping = NULL;
    REJECT(&Request, Buffer, 16);
    Request.Source.Mapping = &Mapping;
    Mapping = Src;
    Mapping.Readable = FALSE;
    REJECT(&Request, Buffer, 16);
    Mapping = Src;
    Mapping.Resident = FALSE;
    REJECT(&Request, Buffer, 16);
    Mapping = Src;
    Mapping.AddressSpace = &IbObject;
    REJECT(&Request, Buffer, 16);
    Mapping = Src;
    Mapping.SizeBytes = Request.Bytes + Request.Source.Offset;
    CHECK(Lg110ValidateXdmaIb(&Request, Buffer, 16) == STATUS_SUCCESS);
    --Mapping.SizeBytes;
    REJECT(&Request, Buffer, 16);
    Mapping = Src;
    Mapping.BackingOffset = (ULONGLONG)-1;
    REJECT(&Request, Buffer, 16);
    Mapping = Src;
    Mapping.Backing = NULL;
    REJECT(&Request, Buffer, 16);
    Request = Copy;
    Request.Destination.Mapping = &Mapping;
    Mapping = Dst;
    Mapping.Writable = FALSE;
    REJECT(&Request, Buffer, 16);
    Mapping = Dst;
    Mapping.Resident = FALSE;
    REJECT(&Request, Buffer, 16);
    Mapping = Dst;
    Request.Destination.Offset += 8;
    REJECT(&Request, Buffer, 16);
    Request.Destination.Offset = (ULONGLONG)-8;
    REJECT(&Request, Buffer, 16);
    Request = Copy;
    Request.Ib.Mapping = &Mapping;
    Mapping = Ib;
    Mapping.Readable = FALSE;
    REJECT(&Request, Buffer, 16);
    Mapping = Ib;
    Mapping.Resident = FALSE;
    REJECT(&Request, Buffer, 16);
    Mapping = Ib;
    Mapping.SizeBytes = Request.Ib.Offset + 63;
    REJECT(&Request, Buffer, 16);
    Mapping = Ib;
    Mapping.Writable = TRUE;
    REJECT(&Request, Buffer, 16);
    Mapping = Ib;
    ++Request.Ib.Offset;
    REJECT(&Request, Buffer, 16);
    Request = Fill;
    CHECK(Build(&Request) == 16);
    Request.Source = Copy.Source;
    REJECT(&Request, Buffer, 16);
    Request = Fill;
    ++Request.Pattern;
    REJECT(&Request, Buffer, 16);
    return 0;
}

static int
TestAliases(void)
{
    LG110_XDMA_REQUEST Request = Copy;
    LG110_XDMA_MAPPING Mapping = Dst;
    ULONGLONG End = (1ULL << 40) - (1ULL << 20);

    Request.Destination.Mapping = &Mapping;
    CHECK(Build(&Request) == 16);
    Mapping.Backing = Src.Backing;
    Mapping.BackingOffset = 512;
    REJECT(&Request, Buffer, 16);
    Mapping.BackingOffset += Request.Bytes - 1;
    REJECT(&Request, Buffer, 16);
    ++Mapping.BackingOffset;
    CHECK(Lg110ValidateXdmaIb(&Request, Buffer, 16) == STATUS_SUCCESS);
    Mapping.Backing = Ib.Backing;
    Mapping.BackingOffset = 0;
    Request.Ib.Offset = 512;
    REJECT(&Request, Buffer, 16);
    Request = Copy;
    Request.Source.Mapping = &Mapping;
    Mapping = Src;
    Mapping.Backing = Ib.Backing;
    Request.Ib.Offset = Request.Source.Offset;
    REJECT(&Request, Buffer, 16);
    Request = Copy;
    Request.Destination.Mapping = &Mapping;
    Mapping = Dst;
    Mapping.GpuVa = Src.GpuVa;
    Buffer[5] = Buffer[3];
    REJECT(&Request, Buffer, 16);
    Request = Fill;
    Request.Destination.Mapping = &Mapping;
    Request.Destination.Offset = 0;
    Mapping = Dst;
    Mapping.GpuVa = Ib.GpuVa;
    CHECK(Build(&Request) == 16);
    REJECT(&Request, Buffer, 16);
    Mapping.GpuVa = 0xffffc;
    Buffer[4] = 0xffffc;
    REJECT(&Request, Buffer, 16);
    Mapping.GpuVa = 0x200002;
    Buffer[4] = 0x200002;
    REJECT(&Request, Buffer, 16);
    Mapping.GpuVa = End - Request.Bytes;
    Mapping.SizeBytes = Request.Bytes;
    CHECK(Build(&Request) == 16);
    CHECK(Lg110ValidateXdmaIb(&Request, Buffer, 16) == STATUS_SUCCESS);
    Mapping.GpuVa += 4;
    Buffer[4] += 4;
    REJECT(&Request, Buffer, 16);
    Mapping.GpuVa = 0x1000000000000ULL;
    Buffer[4] = 0;
    Buffer[5] = 0x10000;
    REJECT(&Request, Buffer, 16);
    Mapping.GpuVa = 0x2000000100000ULL;
    Buffer[4] = 0x100000;
    Buffer[5] = 0x20000;
    REJECT(&Request, Buffer, 16);
    return 0;
}

static int
TestRectangle(void)
{
    LG110_XDMA_REQUEST R = Copy;
    LG110_XDMA_MAPPING Mapping = Dst;
    LG110_GPU_SPAN D = Span(R.Destination), S = Span(R.Source);
    SIZE_T Count, Index;
    R.Operation = Lg110XdmaCopyRect;
    R.Bytes = 640 * 4;
    R.Rows = 359;
    R.SourcePitch = 4096;
    R.DestinationPitch = 7680;
    Count = Lg110BuildXdmaCopyRect(Buffer, RTL_NUMBER_OF(Buffer), D, R.DestinationPitch,
                                   S, R.SourcePitch, R.Bytes, R.Rows);
    CHECK(Count == 3232);
    CHECK(Lg110ValidateXdmaIb(&R, Buffer, Count) == STATUS_SUCCESS);
    CHECK(Buffer[1] == 0x10140 && Buffer[9 + 2] == 0x400 && Buffer[9 + 3] == 0x13);
    for (Index = 0; Index < Count; ++Index)
    {
        Buffer[Index] ^= 1;
        REJECT(&R, Buffer, Count);
        Buffer[Index] ^= 1;
    }
    REJECT(&R, Buffer, Count - 8);
    REJECT(&R, Buffer, Count + 8);
    R.Destination.Mapping = &Mapping;
    Mapping.SizeBytes = R.Destination.Offset + (R.Rows - 1) * R.DestinationPitch + R.Bytes;
    CHECK(Lg110ValidateXdmaIb(&R, Buffer, Count) == STATUS_SUCCESS);
    --Mapping.SizeBytes;
    REJECT(&R, Buffer, Count);
    D = Span(R.Destination);
    memset(Buffer, 0x55, sizeof(Buffer));
    CHECK(!Lg110BuildXdmaCopyRect(Buffer, Count, D, 7680, S, 4096, 2560, 359));
    ++Mapping.SizeBytes;
    D = Span(R.Destination);
    CHECK(!Lg110BuildXdmaCopyRect(Buffer, Count - 1, D, 7680, S, 4096, 2560, 359));
    CHECK(!Lg110BuildXdmaCopyRect(Buffer, Count, D, 7680, S, 4096, 2560, 0));
    CHECK(!Lg110BuildXdmaCopyRect(Buffer, Count, D, 7680, S, 4096, 2564, 359));
    CHECK(!Lg110BuildXdmaCopyRect(Buffer, Count, D, 7680, S, 2552, 2560, 359));
    CHECK(!Lg110BuildXdmaCopyRect(Buffer, Count, D, 7684, S, 4096, 2560, 359));
    CHECK(!Lg110BuildXdmaCopyRect(Buffer, Count, D, 7680, S, 0xfffffff8, 2560, 359));
    CHECK(!Lg110BuildXdmaCopyRect(Buffer, Count, D, 7680, D, 4096, 2560, 359));
    CHECK(Buffer[0] == 0x55555555);
    R.Destination.Mapping = &Dst;
    R.Rows = 0xffffffff;
    REJECT(&R, Buffer, Count);
    R.Rows = 359;
    R.SourcePitch = 0xfffffff8;
    REJECT(&R, Buffer, Count);
    return 0;
}

#define DRAW_PAGE_WORDS (LG110_CODE_PAGE / sizeof(uint32_t))

static int PrivateObject;
static uint32_t Snapshot[8 * DRAW_PAGE_WORDS];
static uint32_t Rebuilt[RTL_NUMBER_OF(Snapshot) + 1];
static uint32_t Expected[RTL_NUMBER_OF(Snapshot)];
static const LG110_XDMA_MAPPING Storage = {
    &Space, &IbObject, 0, 0x1ffff8000ULL, LG110_CODE_PAGE + sizeof(Snapshot), TRUE, TRUE, FALSE
};
static const LG110_XDMA_MAPPING Target = {
    &Space, &DestinationObject, 0, 0x300000000ULL, 256ULL * 256 * 4, TRUE, FALSE, TRUE
};
static const LG110_XDMA_MAPPING Private = {
    &Space, &PrivateObject, 0, 0x400000000ULL, sizeof(Snapshot), TRUE, TRUE, FALSE
};
static const LG110_RECT_REQUEST Rect = {
    {&Storage, LG110_CODE_PAGE}, {&Target, 0}, 17, 29, 198, 116, 0xff336699, {0}
};

static int
MakeImage(const LG110_RECT_REQUEST *Request, uint32_t *Image)
{
    LG110_DRAW Draw;

    if (!Lg110BuildRect(&Draw, Span(Request->Storage), Span(Request->Target), Request->Left,
                        Request->Top, Request->Right, Request->Bottom, Request->Bgra))
        return 0;
    memset(Image, 0, sizeof(Snapshot));
    memcpy(Image, Draw.Ib, sizeof(Draw.Ib));
    memcpy(Image + DRAW_PAGE_WORDS, Draw.Vertex, sizeof(Draw.Vertex));
    memcpy(Image + 2 * DRAW_PAGE_WORDS, Draw.Pixel, sizeof(Draw.Pixel));
    return 1;
}

static NTSTATUS
ValidateRect(const LG110_RECT_REQUEST *Request)
{
    return Lg110ValidateRectIb(Request, Snapshot, sizeof(Snapshot), LG110_DRAW_WORDS);
}

static NTSTATUS
RebuildRect(const LG110_XDMA_BINDING *Binding, uint32_t *Output, SIZE_T Capacity)
{
    return Lg110RebuildRectIb(&Rect, Snapshot, sizeof(Snapshot), LG110_DRAW_WORDS, Binding, Output, Capacity);
}

static int
TestRectImage(void)
{
    LG110_RECT_REQUEST R = Rect;
    LG110_XDMA_BINDING Binding = {&Private, 0};
    SIZE_T Index;

    CHECK(MakeImage(&Rect, Snapshot));
    CHECK(ValidateRect(&Rect) == STATUS_SUCCESS);
    CHECK(ValidateRect(NULL) == STATUS_INVALID_PARAMETER);
    CHECK(Lg110ValidateRectIb(&Rect, NULL, sizeof(Snapshot), 144) == STATUS_INVALID_PARAMETER);
    CHECK(Lg110ValidateRectIb(&Rect, (const uint32_t *)((UCHAR *)Snapshot + 1), sizeof(Snapshot), 144)
          == STATUS_INVALID_PARAMETER);
    CHECK(Lg110ValidateRectIb(&Rect, Snapshot, sizeof(Snapshot) - 1, 144) == STATUS_INVALID_PARAMETER);
    CHECK(Lg110ValidateRectIb(&Rect, Snapshot, sizeof(Snapshot) + 1, 144) == STATUS_INVALID_PARAMETER);
    CHECK(Lg110ValidateRectIb(&Rect, Snapshot, sizeof(Snapshot), 143) == STATUS_INVALID_PARAMETER);
    CHECK(Lg110ValidateRectIb(&Rect, Snapshot, sizeof(Snapshot), 145) == STATUS_INVALID_PARAMETER);
    CHECK(Lg110ValidateRectIb(&Rect, Snapshot, sizeof(Snapshot), (SIZE_T)-1) == STATUS_INVALID_PARAMETER);
    for (Index = 0; Index < RTL_NUMBER_OF(Snapshot); ++Index)
    {
        Snapshot[Index] ^= 1u << (Index % 32);
        CHECK(ValidateRect(&Rect) == STATUS_INVALID_PARAMETER);
        Snapshot[Index] ^= 1u << (Index % 32);
    }
    R.Left++;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    R = Rect;
    R.Bgra ^= 0x01000000;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    R = Rect;
    R.Right = 257;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    R.Right = R.Left;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    R.Left = R.Top = 255;
    R.Bottom = R.Right = 256;
    CHECK(MakeImage(&R, Snapshot) && ValidateRect(&R) == STATUS_SUCCESS);
    CHECK(MakeImage(&Rect, Snapshot));
    R = Rect;
    R.Storage = Binding;
    CHECK(MakeImage(&R, Expected));
    memset(Rebuilt, 0xa5, sizeof(Rebuilt));
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Rebuilt)) == STATUS_SUCCESS);
    CHECK(Rebuilt[RTL_NUMBER_OF(Snapshot)] == 0xa5a5a5a5);
    CHECK(Snapshot[74] == 0 && Snapshot[75] == 2 && Snapshot[98] == 0x4000);
    CHECK(Rebuilt[74] == 0x4000 && Rebuilt[75] == 4 && Rebuilt[98] == 0x8000);
    CHECK(Rebuilt[80] == 0x10000 && Rebuilt[104] == 0x10080 && Rebuilt[110] == 0x12000);
    CHECK(Rebuilt[54] == Snapshot[54] && Rebuilt[55] == Snapshot[55]);
    memset(Snapshot, 0xff, sizeof(Snapshot));
    CHECK(!memcmp(Expected, Rebuilt, sizeof(Expected)));
    CHECK(MakeImage(&Rect, Snapshot));
    Snapshot[4 * DRAW_PAGE_WORDS] = 1;
    memset(Rebuilt, 0x5a, sizeof(Rebuilt));
    memset(Expected, 0x5a, sizeof(Expected));
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    CHECK(!memcmp(Expected, Rebuilt, sizeof(Expected)));
    return 0;
}

static int
TestRectMappings(void)
{
    LG110_RECT_REQUEST R = Rect;
    LG110_XDMA_MAPPING M = Storage;
    LG110_XDMA_BINDING Binding = {&M, 0};

    CHECK(MakeImage(&Rect, Snapshot));
    R.Storage.Mapping = &M;
    M.Writable = TRUE;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    M = Storage;
    M.Readable = FALSE;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    M = Storage;
    --M.SizeBytes;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    M = Storage;
    M.BackingOffset = MAXULONGLONG;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    M = Storage;
    R.Storage.Offset = 0;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    R = Rect;
    R.Target.Mapping = &M;
    M = Target;
    M.Writable = FALSE;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    M = Target;
    M.AddressSpace = &PrivateObject;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    M = Target;
    --M.SizeBytes;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    M = Target;
    M.GpuVa += LG110_CODE_PAGE;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    M = Target;
    M.Backing = Storage.Backing;
    M.BackingOffset = Storage.SizeBytes - 1;
    CHECK(ValidateRect(&R) == STATUS_INVALID_PARAMETER);
    ++M.BackingOffset;
    CHECK(ValidateRect(&R) == STATUS_SUCCESS);

    M = Private;
    memset(Rebuilt, 0x5a, sizeof(Rebuilt));
    CHECK(RebuildRect(NULL, Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    CHECK(RebuildRect(&Binding, NULL, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Snapshot) - 1) == STATUS_INVALID_PARAMETER);
    CHECK(RebuildRect(&Binding, Snapshot, sizeof(Snapshot)) == STATUS_INVALID_PARAMETER);
    CHECK(RebuildRect(&Binding, Snapshot + 1, sizeof(Snapshot)) == STATUS_INVALID_PARAMETER);
    CHECK(RebuildRect(&Binding, (uint32_t *)&M, sizeof(Snapshot)) == STATUS_INVALID_PARAMETER);
    CHECK(RebuildRect(&Binding, (uint32_t *)((UCHAR *)Rebuilt + 1), sizeof(Snapshot)) == STATUS_INVALID_PARAMETER);
    M.Resident = FALSE;
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    M = Private;
    M.Writable = TRUE;
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    M = Private;
    M.AddressSpace = &PrivateObject;
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    M = Private;
    --M.SizeBytes;
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    M = Private;
    M.GpuVa += 4;
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    M.GpuVa = Target.GpuVa - LG110_CODE_PAGE;
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    M.GpuVa = Storage.GpuVa + sizeof(Snapshot);
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    M = Private;
    M.Backing = Storage.Backing;
    M.BackingOffset = Storage.SizeBytes - 1;
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    M.Backing = Target.Backing;
    M.BackingOffset = Target.SizeBytes - 1;
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    memset(Expected, 0x5a, sizeof(Expected));
    CHECK(!memcmp(Expected, Rebuilt, sizeof(Expected)) && Rebuilt[RTL_NUMBER_OF(Snapshot)] == 0x5a5a5a5a);

    M = Private;
    M.SizeBytes += LG110_CODE_PAGE;
    M.GpuVa = (1ULL << 40) - (1ULL << 20) - M.SizeBytes;
    Binding.Offset = LG110_CODE_PAGE;
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Snapshot)) == STATUS_SUCCESS);
    CHECK(Rebuilt[74] == 0xffee4000 && Rebuilt[75] == 0xff);
    ++M.SizeBytes;
    CHECK(RebuildRect(&Binding, Rebuilt, sizeof(Snapshot)) == STATUS_INVALID_PARAMETER);
    return 0;
}

static int
TestDecode(void)
{
    LG110_XDMA_MAPPING Maps[] = {Ib, Src, Dst};
    LG110_XDMA_REQUEST Result = {0}, Input = Fill;
    SIZE_T Count;
    ULONGLONG Address = Ib.GpuVa + 256;

    for (ULONG Pass = 0; Pass < 2; ++Pass)
    {
        Input = Pass ? Copy : Fill;
        Input.Bytes = 8294400;
        Count = Build(&Input);
        CHECK(Count == 24);
        CHECK(Lg110DecodeXdmaIb(&Space, Maps, 3, Address, Buffer, Count, &Result) == STATUS_SUCCESS);
        CHECK(Result.Operation == Input.Operation && Result.Bytes == Input.Bytes && Result.Pattern == Input.Pattern);
        CHECK(Result.Ib.Mapping == Maps && Result.Ib.Offset == 256 && Result.Destination.Mapping == Maps + 2);
        CHECK(Result.Destination.Offset == 512 && Result.Source.Mapping == (Pass ? Maps + 1 : NULL));
        CHECK(Result.Source.Offset == (Pass ? 1024 : 0));
    }
    Count = Lg110BuildXdmaCopyRect(Buffer, RTL_NUMBER_OF(Buffer), Span(Copy.Destination), 7680,
                                   Span(Copy.Source), 4096, 2560, 359);
    CHECK(Count == 3232);
    CHECK(Lg110DecodeXdmaIb(&Space, Maps, 3, Address, Buffer, Count, &Result) == STATUS_SUCCESS);
    CHECK(Result.Operation == Lg110XdmaCopyRect && Result.Rows == 359 && Result.Bytes == 2560);
    CHECK(Result.SourcePitch == 4096 && Result.DestinationPitch == 7680);
    for (SIZE_T Word = 0; Word < Count; ++Word)
    {
        Buffer[Word] ^= 0x80000000u;
        CHECK(Lg110DecodeXdmaIb(&Space, Maps, 3, Address, Buffer, Count, &Result) == STATUS_INVALID_PARAMETER);
        Buffer[Word] ^= 0x80000000u;
    }
    CHECK(Lg110DecodeXdmaIb(&Space, Maps, 2, Address, Buffer, Count, &Result) == STATUS_INVALID_PARAMETER);
    CHECK(Lg110DecodeXdmaIb(&Space, Maps, 3, Address + 4, Buffer, Count, &Result) == STATUS_INVALID_PARAMETER);
    CHECK(Lg110DecodeXdmaIb(&Space, Maps, 3, Address, Buffer, Count - 8, &Result) == STATUS_INVALID_PARAMETER);
    Maps[1].Resident = FALSE;
    CHECK(Lg110DecodeXdmaIb(&Space, Maps, 3, Address, Buffer, Count, &Result) == STATUS_INVALID_PARAMETER);
    Maps[1] = Src;
    Maps[2].AddressSpace = &DestinationObject;
    CHECK(Lg110DecodeXdmaIb(&Space, Maps, 3, Address, Buffer, Count, &Result) == STATUS_INVALID_PARAMETER);
    Maps[2] = Dst;
    Maps[2].GpuVa = Src.GpuVa + Src.SizeBytes - 1;
    CHECK(Lg110DecodeXdmaIb(&Space, Maps, 3, Address, Buffer, Count, &Result) == STATUS_INVALID_PARAMETER);
    CHECK(Result.Operation == Lg110XdmaCopyRect && Result.Rows == 359 && Result.Bytes == 2560);
    return 0;
}

int main(void)
{
    if (TestDecode() || TestBuilders() || TestStream() || TestBindings() || TestAliases() || TestRectangle())
        return 1;
    if (TestRectImage() || TestRectMappings())
        return 1;
    puts("LG110 UMD/KMD XDMA and RECTLIST validation: PASS");
    return 0;
}
