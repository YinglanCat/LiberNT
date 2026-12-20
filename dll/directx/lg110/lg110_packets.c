/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Encode LG100-family linear copies and 32-bit fills
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#include "lg110_packets.h"

#define LG110_VA_RESERVED (1ULL << 20)
#define LG110_VA_END ((1ULL << 40) - LG110_VA_RESERVED)
#define LG110_XDMA_MAX_BYTES 0x3fffc0u
#define LG110_XDMA_COPY64 0x010801c0u
#define LG110_XDMA_FILL32 0x070800c0u
#define LG110_NOP 0x80u

static int ValidSpan(LG110_GPU_SPAN Span, uint32_t Bytes, uint32_t Unit)
{
    return Bytes && Bytes <= Span.SizeBytes && !(Bytes % Unit) && !(Span.GpuVa % Unit) &&
           Span.GpuVa >= LG110_VA_RESERVED && Span.GpuVa <= LG110_VA_END - Bytes;
}

static size_t Encode(uint32_t *Words, uint64_t Destination, uint64_t Operand, uint32_t Bytes, int Copy)
{
    const uint32_t Unit = Copy ? 8 : 4;
    size_t Count = 0;

    while (Bytes)
    {
        uint32_t Elements = (Bytes > LG110_XDMA_MAX_BYTES ? LG110_XDMA_MAX_BYTES : Bytes) / Unit;
        uint32_t Rows = 1, Pitch, Covered;
        while (Elements > 0xffff)
        {
            Elements >>= 1;
            Rows <<= 1;
        }
        Pitch = Elements * Unit;
        Covered = Pitch * Rows;
        if (Words)
        {
            uint32_t *Packet = Words + Count;
            Packet[0] = Copy ? LG110_XDMA_COPY64 : LG110_XDMA_FILL32;
            Packet[1] = (Rows << 16) | Elements;
            Packet[2] = (uint32_t)Operand;
            Packet[3] = (uint32_t)(Operand >> 32);
            Packet[4] = (uint32_t)Destination;
            Packet[5] = (uint32_t)(Destination >> 32);
            Packet[6] = Copy ? Pitch : 0;
            Packet[7] = Pitch;
            Packet[8] = 0;
        }
        Count += 9;
        Destination += Covered;
        if (Copy)
            Operand += Covered;
        Bytes -= Covered;
    }
    return Count;
}

static size_t Finish(uint32_t *Words, size_t Count)
{
    while (Count % 8)
    {
        if (Words)
            Words[Count] = LG110_NOP;
        ++Count;
    }
    return Count;
}

static size_t Build(uint32_t *Words, size_t CapacityDwords, uint64_t Destination, uint64_t Operand,
                    uint32_t Bytes, int Copy)
{
    if (!Words || Finish(NULL, Encode(NULL, Destination, Operand, Bytes, Copy)) > CapacityDwords)
        return 0;
    return Finish(Words, Encode(Words, Destination, Operand, Bytes, Copy));
}

size_t Lg110BuildXdmaCopy(uint32_t *Words, size_t CapacityDwords, LG110_GPU_SPAN Destination,
                          LG110_GPU_SPAN Source, uint32_t Bytes)
{
    if (!ValidSpan(Destination, Bytes, 8) || !ValidSpan(Source, Bytes, 8))
        return 0;
    if (Destination.GpuVa < Source.GpuVa + Bytes && Source.GpuVa < Destination.GpuVa + Bytes)
        return 0;
    return Build(Words, CapacityDwords, Destination.GpuVa, Source.GpuVa, Bytes, 1);
}

size_t Lg110BuildXdmaFill(uint32_t *Words, size_t CapacityDwords, LG110_GPU_SPAN Destination,
                          uint32_t Pattern, uint32_t Bytes)
{
    if (!ValidSpan(Destination, Bytes, 4))
        return 0;
    return Build(Words, CapacityDwords, Destination.GpuVa, Pattern, Bytes, 0);
}

size_t Lg110BuildXdmaCopyRect(uint32_t *Words, size_t CapacityDwords,
                              LG110_GPU_SPAN Destination, uint32_t DestinationPitch,
                              LG110_GPU_SPAN Source, uint32_t SourcePitch,
                              uint32_t RowBytes, uint32_t Rows)
{
    uint64_t SrcExtent, DstExtent;
    size_t Count = 0;
    uint32_t Row;

    if (!Words || !Rows || Rows > 0xffff || !RowBytes || RowBytes > 0xffff * 8 ||
        ((RowBytes | DestinationPitch | SourcePitch) & 7) ||
        DestinationPitch < RowBytes || SourcePitch < RowBytes ||
        Finish(NULL, Rows * 9) > CapacityDwords)
        return 0;
    SrcExtent = (uint64_t)(Rows - 1) * SourcePitch + RowBytes;
    DstExtent = (uint64_t)(Rows - 1) * DestinationPitch + RowBytes;
    if (SrcExtent > UINT32_MAX || DstExtent > UINT32_MAX ||
        !ValidSpan(Source, (uint32_t)SrcExtent, 8) || !ValidSpan(Destination, (uint32_t)DstExtent, 8) ||
        (Destination.GpuVa < Source.GpuVa + SrcExtent && Source.GpuVa < Destination.GpuVa + DstExtent))
        return 0;
    for (Row = 0; Row < Rows; ++Row)
    {
        Count += Encode(Words + Count, Destination.GpuVa, Source.GpuVa, RowBytes, 1);
        Source.GpuVa += SourcePitch;
        Destination.GpuVa += DestinationPitch;
    }
    return Finish(Words, Count);
}
