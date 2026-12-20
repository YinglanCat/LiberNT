/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Check LG110 XDMA indirect buffers against LG100 packet fields
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../lg110_packets.h"

#define CHECK(Condition) do { if (!(Condition)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #Condition); exit(1); } } while (0)

static const LG110_GPU_SPAN Source = {0x12fffffff8ULL, 0x100000000ULL};
static const LG110_GPU_SPAN Destination = {0x45fffffff8ULL, 0x100000000ULL};

static void TestVectors(void)
{
    static const uint32_t Copy[] = {
        0x010801c0, 0x00010200, 0xfffffff8, 0x12, 0xfffffff8, 0x45, 4096, 4096, 0,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80
    };
    static const uint32_t Fill[] = {
        0x070800c0, 0x00010400, 0xaabbccdd, 0, 0xfffffff8, 0x45, 0, 4096, 0,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80
    };
    uint32_t Words[16];
    LG110_GPU_SPAN Start = {0x100000, 0x3fffc0};

    CHECK(Lg110BuildXdmaCopy(Words, 16, Destination, Source, 4096) == 16);
    CHECK(!memcmp(Words, Copy, sizeof(Copy)));
    CHECK(Lg110BuildXdmaFill(Words, 16, Destination, 0xaabbccdd, 4096) == 16);
    CHECK(!memcmp(Words, Fill, sizeof(Fill)));
    CHECK(Lg110BuildXdmaCopy(Words, 16, Start, Source, 0x3fffc0) == 16);
    CHECK(Words[1] == 0x0008ffff && Words[6] == 0x7fff8 && Words[7] == 0x7fff8);
    CHECK(Lg110BuildXdmaFill(Words, 16, Start, 0, 0x3fffc0) == 16);
    CHECK(Words[1] == 0x0010ffff && Words[6] == 0 && Words[7] == 0x3fffc);
}

static void TestCoverage(uint32_t Bytes, int Copy)
{
    static uint32_t Words[10000];
    uint64_t Offset = 0;
    size_t Index = 0, Count;
    const uint32_t Unit = Copy ? 8 : 4;

    memset(Words, 0x55, sizeof(Words));
    Count = Copy ? Lg110BuildXdmaCopy(Words, 9999, Destination, Source, Bytes)
                 : Lg110BuildXdmaFill(Words, 9999, Destination, 0x12345678, Bytes);
    CHECK(Count && Count < 10000 && Count % 8 == 0 && Words[Count] == 0x55555555);
    while (Offset < Bytes)
    {
        const uint32_t *Packet = Words + Index;
        uint32_t Pitch, Rows;
        CHECK(Index + 9 <= Count);
        CHECK(Packet[0] == (Copy ? 0x010801c0u : 0x070800c0u));
        Pitch = (Packet[1] & 0xffff) * Unit;
        Rows = Packet[1] >> 16;
        CHECK(Pitch && Rows && (uint64_t)Pitch * Rows <= 0x3fffc0);
        CHECK(((uint64_t)Packet[3] << 32 | Packet[2]) == (Copy ? Source.GpuVa + Offset : 0x12345678));
        CHECK(((uint64_t)Packet[5] << 32 | Packet[4]) == Destination.GpuVa + Offset);
        CHECK(Packet[6] == (Copy ? Pitch : 0) && Packet[7] == Pitch && Packet[8] == 0);
        Offset += Pitch * Rows;
        Index += 9;
    }
    CHECK(Offset == Bytes && Count - Index < 8);
    while (Index < Count)
        CHECK(Words[Index++] == 0x80);
}

static void TestRejection(void)
{
    LG110_GPU_SPAN Short = {0x200000, 7};
    LG110_GPU_SPAN Unaligned = {0x200004, 32};
    LG110_GPU_SPAN End = {(1ULL << 40) - 0x100000 - 8, 8};
    LG110_GPU_SPAN Invalid[] = {{0, 16}, {0xffff8, 16}, {End.GpuVa, 16}, {0x1000000000000ULL, 16},
                                {0x2000000100000ULL, 16}, {0xfffffffffffffff8ULL, 16}, {0x100001, 16}};
    uint32_t Words[24], Saved[24];
    size_t Index;

    CHECK(Lg110BuildXdmaCopy(Words, 16, End, Source, 8) == 16);
    CHECK(Lg110BuildXdmaFill(Words, 16, Unaligned, 0, 4) == 16);
    memset(Words, 0x55, sizeof(Words));
    memcpy(Saved, Words, sizeof(Words));
    CHECK(!Lg110BuildXdmaCopy(NULL, 16, Destination, Source, 8));
    CHECK(!Lg110BuildXdmaCopy(Words, 15, Destination, Source, 8));
    CHECK(!Lg110BuildXdmaFill(Words, 23, Destination, 42, 0x40004));
    CHECK(!Lg110BuildXdmaCopy(Words, 24, Destination, Source, 0));
    CHECK(!Lg110BuildXdmaCopy(Words, 24, Destination, Source, 12));
    CHECK(!Lg110BuildXdmaFill(Words, 24, Destination, 0, 7));
    CHECK(!Lg110BuildXdmaCopy(Words, 24, Destination, Short, 8));
    CHECK(!Lg110BuildXdmaCopy(Words, 24, Short, Source, 8));
    CHECK(!Lg110BuildXdmaCopy(Words, 24, Destination, Unaligned, 8));
    CHECK(!Lg110BuildXdmaCopy(Words, 24, Source, Source, 8));
    Unaligned.GpuVa = Source.GpuVa + 8;
    CHECK(!Lg110BuildXdmaCopy(Words, 24, Unaligned, Source, 16));
    CHECK(!Lg110BuildXdmaCopy(Words, 24, Source, Unaligned, 16));
    for (Index = 0; Index < sizeof(Invalid) / sizeof(Invalid[0]); ++Index)
        CHECK(!Lg110BuildXdmaFill(Words, 24, Invalid[Index], 0, 16));
    CHECK(!memcmp(Words, Saved, sizeof(Words)));
    CHECK(Lg110BuildXdmaCopy(Words, 16, Unaligned, Source, 8) == 16);
}

int main(void)
{
    static const uint32_t Sizes[] = {8, 0x3fff8, 0x40000, 0x40008, 0x7fff8, 0x80000, 0x80008,
                                    0x3fffb8, 0x3fffc0, 0x3fffc8, 1920 * 1080 * 4, 8 * 0x3fffc0, 0xfffffff8};
    size_t Index;
    TestVectors();
    TestRejection();
    for (Index = 0; Index < sizeof(Sizes) / sizeof(Sizes[0]); ++Index)
    {
        TestCoverage(Sizes[Index], 1);
        TestCoverage(Sizes[Index], 0);
        TestCoverage(Sizes[Index] + 4, 0);
    }
    puts("LG110 XDMA packets: PASS");
    return 0;
}
