/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Authorize captured XDMA and RECTLIST images against KMD-resolved ranges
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

#define RECT_PAGE_WORDS (LG110_CODE_PAGE / sizeof(uint32_t))
#define RECT_STORAGE_BYTES ((SIZE_T)LG110_DRAW_STORAGE)
#define RECT_STORAGE_WORDS (RECT_STORAGE_BYTES / sizeof(uint32_t))

static const LG110_TILED_LAYOUT Rect256 = {256, 256, 1024};

C_ASSERT(LG110_DRAW_TARGET == 256u * 1024u);
C_ASSERT(LG110_DRAW_STORAGE >= 3 * LG110_CODE_PAGE);
C_ASSERT(sizeof(((LG110_DRAW *)0)->Ib) <= LG110_CODE_PAGE);
C_ASSERT(sizeof(((LG110_DRAW *)0)->Vertex) <= LG110_CODE_PAGE);
C_ASSERT(sizeof(((LG110_DRAW *)0)->Pixel) <= LG110_CODE_PAGE);

static BOOLEAN
RectBuffer(const uint32_t *Words)
{
    return Words && !((ULONG_PTR)Words & (sizeof(*Words) - 1)) &&
           (ULONG_PTR)Words <= MAXULONG_PTR - (RECT_STORAGE_BYTES - 1);
}

static BOOLEAN
RectOverlaps(const uint32_t *Output, const void *Input, SIZE_T Bytes)
{
    ULONG_PTR A = (ULONG_PTR)Output, B = (ULONG_PTR)Input;
    return A < B ? B - A < RECT_STORAGE_BYTES : A - B < Bytes;
}

static BOOLEAN
ResolveRectStorage(const LG110_XDMA_BINDING *Binding, const void *Space, XDMA_RANGE *Range)
{
    return Resolve(Binding, Space, LG110_DRAW_STORAGE, LG110_CODE_PAGE, FALSE, Range) &&
           !Binding->Mapping->Writable;
}

BOOLEAN
Lg110BuildSolidDraw(const LG110_RECT_REQUEST *Request, LG110_TILED_LAYOUT Layout,
                    LG110_GPU_SPAN Storage, LG110_GPU_SPAN Target, LG110_DRAW *Draw)
{
    if (!Request || Request->Triangle > TRUE ||
        !Lg110BuildTiledRect(Draw, Storage, Target, Layout, Request->Left, Request->Top,
                             Request->Right, Request->Bottom, Request->Bgra))
        return FALSE;
    if (Request->Triangle && !Lg110ApplyTriangle(Draw, Request->Positions))
        return FALSE;
    return !Request->Blend.Control || Lg110ApplySolidBlend(Draw, &Request->Blend);
}

static BOOLEAN
BuildRect(const LG110_RECT_REQUEST *Request, LG110_TILED_LAYOUT Layout,
          const XDMA_RANGE *Storage, const XDMA_RANGE *Target, LG110_DRAW *Draw)
{
    return Lg110BuildSolidDraw(Request, Layout, (LG110_GPU_SPAN){Storage->Va, Storage->Bytes},
                               (LG110_GPU_SPAN){Target->Va, Target->Bytes}, Draw);
}

static BOOLEAN
RectSection(const uint32_t *Words, SIZE_T Capacity, const uint32_t *Expected, SIZE_T Count)
{
    SIZE_T Index;

    for (Index = 0; Index < Count; ++Index)
        if (Words[Index] != Expected[Index])
            return FALSE;
    for (; Index < Capacity; ++Index)
        if (Words[Index])
            return FALSE;
    return TRUE;
}

static BOOLEAN
MatchRect(const LG110_RECT_REQUEST *Request, LG110_TILED_LAYOUT Layout, const uint32_t *Snapshot,
          SIZE_T SnapshotBytes, SIZE_T WordCount, XDMA_RANGE *Storage, XDMA_RANGE *Target, LG110_DRAW *Draw)
{
    const void *Space;
    ULONG TargetBytes = Lg110TiledTargetBytes(Layout);

    if (!TargetBytes || !Request || !Request->Storage.Mapping || !RectBuffer(Snapshot) ||
        SnapshotBytes != RECT_STORAGE_BYTES || WordCount != LG110_DRAW_WORDS)
        return FALSE;
    Space = Request->Storage.Mapping->AddressSpace;
    if (!Space || !ResolveRectStorage(&Request->Storage, Space, Storage) ||
        !Resolve(&Request->Target, Space, TargetBytes, LG110_CODE_PAGE, TRUE, Target) ||
        Aliases(Storage, Target) || !BuildRect(Request, Layout, Storage, Target, Draw))
        return FALSE;

    return RectSection(Snapshot, RECT_PAGE_WORDS, Draw->Ib, RTL_NUMBER_OF(Draw->Ib)) &&
           RectSection(Snapshot + RECT_PAGE_WORDS, RECT_PAGE_WORDS, Draw->Vertex, RTL_NUMBER_OF(Draw->Vertex)) &&
           RectSection(Snapshot + 2 * RECT_PAGE_WORDS, RECT_STORAGE_WORDS - 2 * RECT_PAGE_WORDS,
                       Draw->Pixel, RTL_NUMBER_OF(Draw->Pixel));
}

NTSTATUS
Lg110ValidateTiledRectIb(const LG110_RECT_REQUEST *Request, LG110_TILED_LAYOUT TrustedLayout,
                         const uint32_t *Snapshot, SIZE_T SnapshotBytes, SIZE_T WordCount)
{
    XDMA_RANGE Storage, Target;
    LG110_DRAW Draw;

    return MatchRect(Request, TrustedLayout, Snapshot, SnapshotBytes, WordCount, &Storage, &Target, &Draw)
           ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS
Lg110ValidateRectIb(const LG110_RECT_REQUEST *Request, const uint32_t *Snapshot, SIZE_T SnapshotBytes,
                    SIZE_T WordCount)
{
    return Lg110ValidateTiledRectIb(Request, Rect256, Snapshot, SnapshotBytes, WordCount);
}

NTSTATUS
Lg110RebuildTiledRectIb(const LG110_RECT_REQUEST *Request, LG110_TILED_LAYOUT TrustedLayout,
                        const uint32_t *Snapshot, SIZE_T SnapshotBytes, SIZE_T WordCount,
                        const LG110_XDMA_BINDING *PrivateStorage, uint32_t *PrivateWords, SIZE_T PrivateBytes)
{
    XDMA_RANGE Storage, Target, Private;
    LG110_DRAW Draw;

    if (!PrivateStorage || !RectBuffer(PrivateWords) || PrivateBytes < RECT_STORAGE_BYTES ||
        !MatchRect(Request, TrustedLayout, Snapshot, SnapshotBytes, WordCount, &Storage, &Target, &Draw) ||
        !ResolveRectStorage(PrivateStorage, Request->Storage.Mapping->AddressSpace, &Private) ||
        Aliases(&Private, &Storage) || Aliases(&Private, &Target) ||
        RectOverlaps(PrivateWords, Snapshot, SnapshotBytes) ||
        RectOverlaps(PrivateWords, Request, sizeof(*Request)) ||
        RectOverlaps(PrivateWords, PrivateStorage, sizeof(*PrivateStorage)) ||
        RectOverlaps(PrivateWords, PrivateStorage->Mapping, sizeof(*PrivateStorage->Mapping)) ||
        RectOverlaps(PrivateWords, Request->Storage.Mapping, sizeof(*Request->Storage.Mapping)) ||
        RectOverlaps(PrivateWords, Request->Target.Mapping, sizeof(*Request->Target.Mapping)) ||
        !BuildRect(Request, TrustedLayout, &Private, &Target, &Draw))
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(PrivateWords, RECT_STORAGE_BYTES);
    RtlCopyMemory(PrivateWords, Draw.Ib, sizeof(Draw.Ib));
    RtlCopyMemory(PrivateWords + RECT_PAGE_WORDS, Draw.Vertex, sizeof(Draw.Vertex));
    RtlCopyMemory(PrivateWords + 2 * RECT_PAGE_WORDS, Draw.Pixel, sizeof(Draw.Pixel));
    return STATUS_SUCCESS;
}

NTSTATUS
Lg110RebuildRectIb(const LG110_RECT_REQUEST *Request, const uint32_t *Snapshot, SIZE_T SnapshotBytes,
                   SIZE_T WordCount, const LG110_XDMA_BINDING *PrivateStorage,
                   uint32_t *PrivateWords, SIZE_T PrivateBytes)
{
    return Lg110RebuildTiledRectIb(Request, Rect256, Snapshot, SnapshotBytes, WordCount,
                                   PrivateStorage, PrivateWords, PrivateBytes);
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

static VOID
Lg110MatchOperand(LG110_XDMA_BINDING *Binding, const LG110_XDMA_MAPPING *Mapping, ULONGLONG Va)
{
    if (Va >= Mapping->GpuVa && Va - Mapping->GpuVa < Mapping->SizeBytes)
    {
        Binding->Mapping = Mapping;
        Binding->Offset = Va - Mapping->GpuVa;
    }
}

NTSTATUS
Lg110DecodeXdmaIb(const void *AddressSpace, const LG110_XDMA_MAPPING *Mappings, ULONG MappingCount,
                  ULONGLONG IbVa, const uint32_t *Snapshot, SIZE_T WordCount, LG110_XDMA_REQUEST *Request)
{
    LG110_XDMA_REQUEST Decoded = {0};
    ULONGLONG PreviousEnd = XDMA_VA_START, Bytes = 0;
    BOOLEAN Copy;
    ULONG Index, Packets;

    if (!AddressSpace || !Mappings || !MappingCount || !Request || !Snapshot || ((ULONG_PTR)Snapshot & 3) ||
        WordCount < 16 || WordCount > 0xffffff || (WordCount & 7) ||
        (Snapshot[0] != XDMA_LINEAR && Snapshot[0] != XDMA_MEMSET))
        return STATUS_INVALID_PARAMETER;
    Copy = Snapshot[0] == XDMA_LINEAR;
    for (Index = 0; Index < MappingCount; ++Index)
    {
        const LG110_XDMA_MAPPING *Mapping = &Mappings[Index];
        if (Mapping->AddressSpace != AddressSpace || Mapping->GpuVa < PreviousEnd || Mapping->GpuVa >= XDMA_VA_END ||
            !Mapping->SizeBytes || Mapping->SizeBytes > XDMA_VA_END - Mapping->GpuVa)
            return STATUS_INVALID_PARAMETER;
        PreviousEnd = Mapping->GpuVa + Mapping->SizeBytes;
        Lg110MatchOperand(&Decoded.Ib, Mapping, IbVa);
        Lg110MatchOperand(&Decoded.Destination, Mapping, Operand(Snapshot + 4));
        if (Copy)
            Lg110MatchOperand(&Decoded.Source, Mapping, Operand(Snapshot + 2));
    }
    if (!Decoded.Ib.Mapping || !Decoded.Destination.Mapping || (Copy && !Decoded.Source.Mapping))
        return STATUS_INVALID_PARAMETER;

    Packets = (ULONG)WordCount / XDMA_PACKET_WORDS;
    for (Index = 0; Index < Packets; ++Index)
    {
        const uint32_t *Packet = Snapshot + Index * XDMA_PACKET_WORDS;
        if (Packet[0] != Snapshot[0])
            return STATUS_INVALID_PARAMETER;
        Bytes += (ULONGLONG)(Packet[1] >> 16) * (Packet[1] & 0xffff) * (Copy ? 8 : 4);
        if (Bytes > MAXULONG)
            return STATUS_INVALID_PARAMETER;
    }
    Decoded.Operation = Copy ? Lg110XdmaCopy : Lg110XdmaFill;
    Decoded.Pattern = Copy ? 0 : Snapshot[2];
    Decoded.Bytes = (ULONG)Bytes;
    if (Lg110ValidateXdmaIb(&Decoded, Snapshot, WordCount) != STATUS_SUCCESS)
    {
        ULONGLONG SourcePitch, DestinationPitch;
        if (!Copy || Packets < 2 || Packets > MAXUSHORT || (Snapshot[1] >> 16) != 1)
            return STATUS_INVALID_PARAMETER;
        SourcePitch = Operand(Snapshot + XDMA_PACKET_WORDS + 2) - Operand(Snapshot + 2);
        DestinationPitch = Operand(Snapshot + XDMA_PACKET_WORDS + 4) - Operand(Snapshot + 4);
        if (SourcePitch > MAXULONG || DestinationPitch > MAXULONG)
            return STATUS_INVALID_PARAMETER;
        Decoded.Operation = Lg110XdmaCopyRect;
        Decoded.Bytes = (Snapshot[1] & 0xffff) * 8;
        Decoded.Rows = Packets;
        Decoded.SourcePitch = (ULONG)SourcePitch;
        Decoded.DestinationPitch = (ULONG)DestinationPitch;
        if (Lg110ValidateXdmaIb(&Decoded, Snapshot, WordCount) != STATUS_SUCCESS)
            return STATUS_INVALID_PARAMETER;
    }
    *Request = Decoded;
    return STATUS_SUCCESS;
}
