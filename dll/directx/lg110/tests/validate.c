/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Check user-mode XDMA builders against independent KMD authorization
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

int main(void)
{
    if (TestBuilders() || TestStream() || TestBindings() || TestAliases() || TestRectangle())
        return 1;
    puts("LG110 UMD/KMD XDMA validation: PASS");
    return 0;
}
