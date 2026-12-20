/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Validate a captured XDMA transfer against KMD-resolved ranges
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#include "validate.h"
#include "lg110.h"

#define XDMA_VA_START (1ULL << 20)
#define XDMA_VA_END ((1ULL << 40) - XDMA_VA_START)
#define XDMA_MAX_BYTES 0x3fffc0u
#define XDMA_PACKET_WORDS 9u
#define XDMA_NOP 0x80u
#define XDMA_LINEAR ((1u << 24) | (8u << 16) | (1u << 8) | 0xc0u)
#define XDMA_MEMSET ((7u << 24) | (8u << 16) | 0xc0u)

typedef struct _XDMA_RANGE
{
    ULONGLONG Va;
    const void *Backing;
    ULONGLONG Offset;
    ULONG Bytes;
} XDMA_RANGE;

static BOOLEAN
Resolve(const LG110_XDMA_BINDING *Binding, const void *AddressSpace, ULONG Bytes,
        ULONG Alignment, BOOLEAN Write, XDMA_RANGE *Range)
{
    const LG110_XDMA_MAPPING *Mapping = Binding->Mapping;

    if (!Mapping || !Mapping->Resident || !Mapping->Backing || Mapping->AddressSpace != AddressSpace ||
        !(Write ? Mapping->Writable : Mapping->Readable) ||
        Mapping->GpuVa < XDMA_VA_START || Mapping->GpuVa >= XDMA_VA_END ||
        Mapping->SizeBytes > XDMA_VA_END - Mapping->GpuVa ||
        Mapping->BackingOffset > MAXULONGLONG - Mapping->SizeBytes ||
        Bytes > Mapping->SizeBytes || Binding->Offset > Mapping->SizeBytes - Bytes)
        return FALSE;

    Range->Va = Mapping->GpuVa + Binding->Offset;
    Range->Backing = Mapping->Backing;
    Range->Offset = Mapping->BackingOffset + Binding->Offset;
    Range->Bytes = Bytes;
    return !(Range->Va & (Alignment - 1));
}

static BOOLEAN
Aliases(const XDMA_RANGE *A, const XDMA_RANGE *B)
{
    return (A->Va < B->Va + B->Bytes && B->Va < A->Va + A->Bytes) ||
           (A->Backing == B->Backing && A->Offset < B->Offset + B->Bytes && B->Offset < A->Offset + A->Bytes);
}

static ULONGLONG
Operand(const uint32_t *Pair)
{
    return ((ULONGLONG)Pair[1] << 32) | Pair[0];
}

NTSTATUS
Lg110ValidateXdmaIb(const LG110_XDMA_REQUEST *Request, const uint32_t *Words, SIZE_T WordCount)
{
    XDMA_RANGE Ib, Destination, Source;
    const void *AddressSpace;
    BOOLEAN Copy, Rect;
    ULONGLONG SourceSize, DestinationSize;
    ULONG Unit, Done = 0;

    if (!Request || !Words || ((ULONG_PTR)Words & 3) || WordCount < 16 ||
        WordCount > 0xffffff || (WordCount & 7) || !Request->Ib.Mapping ||
        !Request->Bytes || (Request->Operation != Lg110XdmaCopy && Request->Operation != Lg110XdmaFill &&
                            Request->Operation != Lg110XdmaCopyRect))
        return STATUS_INVALID_PARAMETER;

    Rect = Request->Operation == Lg110XdmaCopyRect;
    Copy = Rect || Request->Operation == Lg110XdmaCopy;
    SourceSize = DestinationSize = Request->Bytes;
    if (Rect)
    {
        if (!Request->Rows || Request->Rows > 0xffff || Request->Bytes > 0xffff * 8 ||
            Request->SourcePitch < Request->Bytes || Request->DestinationPitch < Request->Bytes ||
            ((Request->SourcePitch | Request->DestinationPitch) & 7))
            return STATUS_INVALID_PARAMETER;
        SourceSize += (ULONGLONG)(Request->Rows - 1) * Request->SourcePitch;
        DestinationSize += (ULONGLONG)(Request->Rows - 1) * Request->DestinationPitch;
        if (SourceSize > MAXULONG || DestinationSize > MAXULONG)
            return STATUS_INVALID_PARAMETER;
    }
    else if (Request->Rows || Request->SourcePitch || Request->DestinationPitch)
        return STATUS_INVALID_PARAMETER;
    Unit = Copy ? 8 : 4;
    AddressSpace = Request->Ib.Mapping->AddressSpace;
    if (!AddressSpace || Request->Ib.Mapping->Writable || (Request->Bytes & (Unit - 1)) ||
        !Resolve(&Request->Ib, AddressSpace, (ULONG)WordCount * sizeof(*Words), LG110_XDMA_IB_ALIGNMENT, FALSE, &Ib) ||
        !Resolve(&Request->Destination, AddressSpace, (ULONG)DestinationSize, Unit, TRUE, &Destination) ||
        Aliases(&Ib, &Destination))
        return STATUS_INVALID_PARAMETER;

    if (Copy)
    {
        if (Request->Pattern || !Resolve(&Request->Source, AddressSpace, (ULONG)SourceSize, Unit, FALSE, &Source) ||
            Aliases(&Ib, &Source) || Aliases(&Destination, &Source))
            return STATUS_INVALID_PARAMETER;
    }
    else if (Request->Source.Mapping || Request->Source.Offset)
        return STATUS_INVALID_PARAMETER;

    while (Done < (Rect ? Request->Rows : Request->Bytes))
    {
        ULONG Width, Rows, Pitch, Remaining = Rect ? Request->Bytes : Request->Bytes - Done;
        ULONG SourceOffset = Rect ? Done * Request->SourcePitch : Done;
        ULONG DestinationOffset = Rect ? Done * Request->DestinationPitch : Done;
        if (WordCount < XDMA_PACKET_WORDS || Words[0] != (Copy ? XDMA_LINEAR : XDMA_MEMSET))
            return STATUS_INVALID_PARAMETER;

        Width = Words[1] & 0xffff;
        Rows = Words[1] >> 16;
        Pitch = Width * Unit;
        if (!Width || !Rows || Rows > (Copy ? 8u : 16u) || (Rows & (Rows - 1)) ||
            (Rows > 1 && Width < 0x8000) || Width != min(Remaining, XDMA_MAX_BYTES) / (Unit * Rows) ||
            Operand(Words + 2) != (Copy ? Source.Va + SourceOffset : Request->Pattern) ||
            Operand(Words + 4) != Destination.Va + DestinationOffset || Words[6] != (Copy ? Pitch : 0) ||
            Words[7] != Pitch || Words[8])
            return STATUS_INVALID_PARAMETER;

        Done += Rect ? 1 : Pitch * Rows;
        WordCount -= XDMA_PACKET_WORDS;
        Words += XDMA_PACKET_WORDS;
    }
    if (WordCount >= 8)
        return STATUS_INVALID_PARAMETER;
    while (WordCount)
    {
        if (*Words++ != XDMA_NOP)
            return STATUS_INVALID_PARAMETER;
        --WordCount;
    }
    return STATUS_SUCCESS;
}
