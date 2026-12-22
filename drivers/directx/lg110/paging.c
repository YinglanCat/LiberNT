/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Bootstrap the paging process and encode physical VidMm operations for LG100 XDMA
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "paging.h"

#define LG110_PAGING_PAGE 4096u
#define LG110_XDMA_PTE4K 0x170801c0u
#define LG110_XDMA_FILL32 0x070800c0u
#define LG110_XDMA_COPY64 0x010801c0u
#define LG110_XDMA_MAX_BYTES 0x3fffc0u
#define LG110_XDMA_PADDING 0x80u
#define LG110_PAGING_WORDS 9u

C_ASSERT(PAGE_SIZE == LG110_PAGING_PAGE);
C_ASSERT(LG110_PAGING_WINDOW_PAGES * sizeof(ULONGLONG) == LG110_PAGING_PAGE);
C_ASSERT((LG110_PAGING_WINDOW_VA % LG110_PAGING_WINDOW_BYTES) == 0);
C_ASSERT(LG110_PAGING_WINDOW_VA + LG110_PAGING_WINDOW_BYTES <= LG110_PAGING_LOCAL_VA);
C_ASSERT(((LG110_PAGING_WORDS + 7) & ~7u) == LG110_XDMA_WORDS);

static BOOLEAN
Lg110RangesOverlap(ULONG_PTR Left, SIZE_T LeftBytes, ULONG_PTR Right, SIZE_T RightBytes)
{
    return Left < Right ? Right - Left < LeftBytes : Left - Right < RightBytes;
}

static BOOLEAN
Lg110ValidWindow(const LG110_PAGING_PRIVATE *Private)
{
    return Private && (ULONG_PTR)Private >= (ULONG_PTR)MM_SYSTEM_RANGE_START &&
           (ULONG_PTR)Private % TYPE_ALIGNMENT(LG110_PAGING_PRIVATE) == 0 &&
           (ULONG_PTR)Private <= MAXULONG_PTR - sizeof(*Private) && Private->PageCount &&
           Private->PageCount <= LG110_PAGING_WINDOW_PAGES && Private->WriteToSystem <= TRUE;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110CopyPagingWindow(const LG110_PAGING_PRIVATE *Private, PVOID CommonCpu, BOOLEAN ToCommon)
{
    ULONG_PTR Common = (ULONG_PTR)CommonCpu;
    ULONG Index;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Lg110ValidWindow(Private) || ToCommon > TRUE || ToCommon == Private->WriteToSystem ||
        !Common || Common < (ULONG_PTR)MM_SYSTEM_RANGE_START || Common > MAXULONG_PTR - LG110_PAGING_WINDOW_BYTES ||
        Lg110RangesOverlap(Common, LG110_PAGING_WINDOW_BYTES, (ULONG_PTR)Private, sizeof(*Private)))
        return STATUS_INVALID_PARAMETER;
    for (Index = 0; Index < Private->PageCount; ++Index)
    {
        const LG110_PAGING_SOURCE *Source = &Private->Sources[Index];
        ULONG_PTR Base = (ULONG_PTR)Source->MdlBase, Data = (ULONG_PTR)Source->Data;

        if (!Base || Base < (ULONG_PTR)MM_SYSTEM_RANGE_START || Base > MAXULONG_PTR - Source->MdlBytes ||
            !Source->Bytes || Source->Bytes > Source->MdlBytes || Data < Base ||
            Data - Base > Source->MdlBytes - Source->Bytes || (Data & (PAGE_SIZE - 1)) != Source->Offset ||
            ((Source->Offset | Source->Bytes) & 7) || Source->Bytes > PAGE_SIZE - Source->Offset ||
            Lg110RangesOverlap(Data, Source->Bytes, Common, LG110_PAGING_WINDOW_BYTES) ||
            Lg110RangesOverlap(Data, Source->Bytes, (ULONG_PTR)Private, sizeof(*Private)))
            return STATUS_INVALID_PARAMETER;
    }
    if (!ToCommon)
        KeMemoryBarrier();
    for (Index = 0; Index < Private->PageCount; ++Index)
    {
        const LG110_PAGING_SOURCE *Source = &Private->Sources[Index];
        PUCHAR Slice = (PUCHAR)CommonCpu + Index * PAGE_SIZE + Source->Offset;

        if (ToCommon)
            RtlCopyMemory(Slice, Source->Data, Source->Bytes);
        else
            RtlCopyMemory(Source->Data, Slice, Source->Bytes);
    }
    KeMemoryBarrier();
    return STATUS_SUCCESS;
}

static BOOLEAN
Lg110ValidDmaPfn(ULONGLONG Pfn, ULONG DmaBits)
{
    return (DmaBits == 32 || DmaBits == 40) && Pfn && Pfn < (1ULL << (DmaBits - PAGE_SHIFT));
}

NTSTATUS
Lg110StagePagingWindow(const LG110_PAGING_PRIVATE *Private, const ULONGLONG *DmaPages,
                       ULONG DmaBits, PULONGLONG Leaf)
{
    ULONG Index;

    if (!Lg110ValidWindow(Private) || !Leaf || !DmaPages || (((ULONG_PTR)Leaf | (ULONG_PTR)DmaPages) & 7) ||
        (ULONG_PTR)Leaf < (ULONG_PTR)MM_SYSTEM_RANGE_START || (ULONG_PTR)DmaPages < (ULONG_PTR)MM_SYSTEM_RANGE_START ||
        (ULONG_PTR)Leaf > MAXULONG_PTR - PAGE_SIZE ||
        (ULONG_PTR)DmaPages > MAXULONG_PTR - Private->PageCount * sizeof(*DmaPages) ||
        Lg110RangesOverlap((ULONG_PTR)Private, sizeof(*Private), (ULONG_PTR)Leaf, LG110_PAGING_PAGE) ||
        Lg110RangesOverlap((ULONG_PTR)DmaPages, Private->PageCount * sizeof(*DmaPages),
                           (ULONG_PTR)Leaf, LG110_PAGING_PAGE))
        return STATUS_INVALID_PARAMETER;
    for (Index = 0; Index < Private->PageCount; ++Index)
    {
        if ((DmaPages[Index] & (PAGE_SIZE - 1)) || !Lg110ValidDmaPfn(DmaPages[Index] >> PAGE_SHIFT, DmaBits))
            return STATUS_INVALID_PARAMETER;
    }
    for (Index = 0; Index < Private->PageCount; ++Index)
        Leaf[Index] = DmaPages[Index] | (Private->WriteToSystem ? 9 : 1);
    RtlZeroMemory(Leaf + Index, (LG110_PAGING_WINDOW_PAGES - Index) * sizeof(*Leaf));
    return STATUS_SUCCESS;
}

static BOOLEAN
Lg110PacketFits(const DXGKARG_BUILDPAGINGBUFFER *Args, ULONG Used)
{
    return Used + LG110_PAGING_WORDS <= (Args->DmaSize / sizeof(ULONG) & ~7u);
}

static ULONG
Lg110PagingPacket(const DXGKARG_BUILDPAGINGBUFFER *Args, ULONG Used, ULONG Opcode,
                  ULONGLONG Destination, ULONGLONG Operand, ULONG Bytes)
{
    ULONG *Packet = (PULONG)Args->pDmaBuffer + Used;
    LG110_PAGING_PRIVATE *Private = Args->pDmaBufferPrivateData;
    ULONG Unit = Opcode == LG110_XDMA_FILL32 ? 4 : 8;
    ULONG Width = min(Bytes, LG110_XDMA_MAX_BYTES) / Unit;
    ULONG Rows = 1;

    while (Width > MAXUSHORT)
    {
        Width >>= 1;
        Rows <<= 1;
    }
    if (Private && Args->DmaBufferPrivateDataSize == sizeof(*Private))
    {
        ULONGLONG Start = Destination, Last = Destination;
        if (Opcode == LG110_XDMA_COPY64 && Operand >= LG110_PAGING_LOCAL_VA)
        {
            Start = Destination < LG110_PAGING_LOCAL_VA ? Operand : min(Destination, Operand);
            Last = max(Destination, Operand);
        }
        Start -= LG110_PAGING_LOCAL_VA;
        Last = Last - LG110_PAGING_LOCAL_VA + Rows * Width * Unit;
        if (!Args->DmaBufferWriteOffset && !Used)
        {
            Private->LocalStart = (ULONG)Start;
            Private->LocalEnd = (ULONG)Last;
        }
        else
        {
            Private->LocalStart = min(Private->LocalStart, (ULONG)Start);
            Private->LocalEnd = max(Private->LocalEnd, (ULONG)Last);
        }
    }
    Packet[0] = Opcode;
    Packet[1] = (Rows << 16) | Width;
    Packet[2] = (ULONG)Operand;
    Packet[3] = Opcode == LG110_XDMA_FILL32 ? 0 : (ULONG)(Operand >> 32);
    Packet[4] = (ULONG)Destination;
    Packet[5] = (ULONG)(Destination >> 32);
    Packet[6] = Opcode == LG110_XDMA_COPY64 ? Width * Unit : 0;
    Packet[7] = Width * Unit;
    Packet[8] = 0;
    return Rows * Width * Unit;
}

static NTSTATUS
Lg110FinishPaging(DXGKARG_BUILDPAGINGBUFFER *Args, ULONG Used, ULONG Position, ULONG Limit)
{
    ULONG *Output = Args->pDmaBuffer;

    while (Used & 7)
        Output[Used++] = LG110_XDMA_PADDING;
    Args->pDmaBuffer = Output + Used;
    Args->MultipassOffset = Position == Limit ? 0 : Position;
    return Position == Limit ? STATUS_SUCCESS : STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
}

static BOOLEAN
Lg110LocalAddress(const LG110_PLACEMENT *Segment, ULONGLONG Address, ULONG Offset,
                  SIZE_T Bytes, ULONG Unit, PULONGLONG Result)
{
    /* VidMm supplies a segment offset; WDK SegmentAddress includes the GPU segment base. */
    if (Address >= Segment->DcAddress)
        Address -= Segment->DcAddress;
    if ((Address | Offset) & (Unit - 1) || Address >= Segment->Cpu.Length ||
        Offset > Segment->Cpu.Length - Address || Bytes > Segment->Cpu.Length - Address - Offset)
        return FALSE;
    *Result = LG110_PAGING_LOCAL_VA + Address + Offset;
    return TRUE;
}

static NTSTATUS
Lg110MapBacking(const DXGKARG_BUILDPAGINGBUFFER *Args, PMDL Mdl, BOOLEAN ToSystem,
                PUCHAR *Mapping, const PFN_NUMBER **Pages, PULONG Offset)
{
    const ULONG Skip = Args->Transfer.MdlOffset;
    const ULONG_PTR Ib = (ULONG_PTR)Args->pDmaBuffer - Args->DmaBufferWriteOffset;
    const ULONG IbBytes = Args->DmaBufferWriteOffset + Args->DmaSize;
    ULONGLONG Span;
    ULONG MdlBytes, Count, Index;
    PUCHAR Base;

    if (!Mdl || (ULONG_PTR)Mdl < (ULONG_PTR)MM_SYSTEM_RANGE_START || (ULONG_PTR)Mdl % TYPE_ALIGNMENT(MDL) ||
        (ULONG_PTR)Mdl > MAXULONG_PTR - sizeof(MDL) || Mdl->Next ||
        !(Mdl->MdlFlags & (MDL_SOURCE_IS_NONPAGED_POOL | MDL_PAGES_LOCKED)) || (Mdl->MdlFlags & MDL_IO_SPACE) ||
        (ToSystem && !(Mdl->MdlFlags & (MDL_SOURCE_IS_NONPAGED_POOL | MDL_WRITE_OPERATION))) ||
        MmGetMdlByteOffset(Mdl) >= PAGE_SIZE || (MmGetMdlByteOffset(Mdl) & 7) ||
        (ULONGLONG)Skip * PAGE_SIZE + Args->Transfer.TransferSize > MmGetMdlByteCount(Mdl))
        return STATUS_INVALID_PARAMETER;

    Span = (ULONGLONG)MmGetMdlByteOffset(Mdl) + MmGetMdlByteCount(Mdl);
    MdlBytes = sizeof(MDL) + (ULONG)((Span + PAGE_SIZE - 1) >> PAGE_SHIFT) * sizeof(PFN_NUMBER);
    /* IoAllocateMdl allocates the full PFN array; MmInitializeMdl stores its byte size in a CSHORT. */
    if (Mdl->Size != (CSHORT)MdlBytes || (ULONG_PTR)Mdl > MAXULONG_PTR - MdlBytes ||
        Lg110RangesOverlap((ULONG_PTR)Mdl, MdlBytes, (ULONG_PTR)Args->pDmaBufferPrivateData,
                           sizeof(LG110_PAGING_PRIVATE)) ||
        Lg110RangesOverlap((ULONG_PTR)Mdl, MdlBytes, Ib, IbBytes))
        return STATUS_INVALID_PARAMETER;

    Span = (ULONGLONG)MmGetMdlByteOffset(Mdl) + Args->MultipassOffset;
    *Offset = (ULONG)Span & (PAGE_SIZE - 1);
    *Pages = MmGetMdlPfnArray(Mdl) + Skip + (ULONG)(Span >> PAGE_SHIFT);
    Span = (ULONGLONG)*Offset + Args->Transfer.TransferSize - Args->MultipassOffset;
    Count = (ULONG)((Span + PAGE_SIZE - 1) >> PAGE_SHIFT);
    if (Args->MultipassOffset)
        Count = min(Count, LG110_PAGING_WINDOW_PAGES);
    for (Index = 0; Index < Count; ++Index)
    {
        ULONGLONG Pfn = (*Pages)[Index];
        if (!Pfn || Pfn == MAXULONG_PTR || Pfn > (MAXLONGLONG >> PAGE_SHIFT))
            return STATUS_INVALID_PARAMETER;
    }

    Base = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority | MdlMappingNoExecute);
    if (!Base)
        return STATUS_INSUFFICIENT_RESOURCES;
    if ((ULONG_PTR)Base < (ULONG_PTR)MM_SYSTEM_RANGE_START || BYTE_OFFSET(Base) != MmGetMdlByteOffset(Mdl) ||
        (ULONG_PTR)Base > MAXULONG_PTR - MmGetMdlByteCount(Mdl) ||
        Lg110RangesOverlap((ULONG_PTR)Base, MmGetMdlByteCount(Mdl), (ULONG_PTR)Mdl, MdlBytes) ||
        Lg110RangesOverlap((ULONG_PTR)Base, MmGetMdlByteCount(Mdl), Ib, IbBytes) ||
        Lg110RangesOverlap((ULONG_PTR)Base, MmGetMdlByteCount(Mdl), (ULONG_PTR)Args->pDmaBufferPrivateData,
                           sizeof(LG110_PAGING_PRIVATE)))
        return STATUS_INVALID_PARAMETER;
    *Mapping = Base;
    return STATUS_SUCCESS;
}

static NTSTATUS
Lg110SystemTransfer(const LG110_COPY_ADAPTER *Adapter, DXGKARG_BUILDPAGINGBUFFER *Args)
{
    const BOOLEAN ToSystem = !Args->Transfer.Destination.SegmentId;
    const PMDL Mdl = ToSystem ? Args->Transfer.Destination.pMdl : Args->Transfer.Source.pMdl;
    const ULONGLONG Address = ToSystem ? Args->Transfer.Source.SegmentAddress.QuadPart :
                                         Args->Transfer.Destination.SegmentAddress.QuadPart;
    const SIZE_T Bytes = Args->Transfer.TransferSize;
    const ULONG Start = Args->MultipassOffset;
    LG110_PAGING_PRIVATE *Private = Args->pDmaBufferPrivateData;
    const PFN_NUMBER *Pages;
    PUCHAR Mapping, Data;
    ULONGLONG Local, System;
    ULONG First, Offset, Limit, Used = 0, Position = Start, Index = 0, Remaining;
    NTSTATUS Status;

    if ((ToSystem ? Args->Transfer.Source.SegmentId : Args->Transfer.Destination.SegmentId) != LG110_COPY_SEGMENT_ID ||
        Args->Transfer.Flags.Swizzle || Args->Transfer.Flags.Unswizzle ||
        !Private || Args->DmaBufferPrivateDataSize != sizeof(*Private))
        return STATUS_NOT_SUPPORTED;
    if (Args->Transfer.Flags.Reserved || Start >= Bytes || ((Bytes | Start) & 7) ||
        !Lg110LocalAddress(&Adapter->Segment, Address, Args->Transfer.TransferOffset, Bytes, 8, &Local) ||
        (Adapter->DmaBits != 32 && Adapter->DmaBits != 40))
        return STATUS_INVALID_PARAMETER;

    First = Args->DmaBufferWriteOffset ? Private->PageCount : 0;
    if (First && !Lg110ValidWindow(Private))
        return STATUS_INVALID_PARAMETER;
    if ((First && Private->WriteToSystem != ToSystem) || First == LG110_PAGING_WINDOW_PAGES ||
        !Lg110PacketFits(Args, 0))
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    Status = Lg110MapBacking(Args, Mdl, ToSystem, &Mapping, &Pages, &Offset);
    if (!NT_SUCCESS(Status))
        return Status;

    Limit = Start + min((ULONG)Bytes - Start, (LG110_PAGING_WINDOW_PAGES - First) * PAGE_SIZE - Offset);
    System = LG110_PAGING_WINDOW_VA + First * PAGE_SIZE + Offset;
    while (Position < Limit && Lg110PacketFits(Args, Used))
    {
        ULONGLONG Va = System + (Position - Start);
        ULONG Covered = Lg110PagingPacket(Args, Used, LG110_XDMA_COPY64, ToSystem ? Va : Local + Position,
                                         ToSystem ? Local + Position : Va, Limit - Position);
        Position += Covered;
        Used += LG110_PAGING_WORDS;
    }
    Data = Mapping + Args->Transfer.MdlOffset * PAGE_SIZE + Start;
    Remaining = Position - Start;
    while (Remaining)
    {
        LG110_PAGING_SOURCE *Source = &Private->Sources[First + Index];
        ULONG Size = min(Remaining, PAGE_SIZE - Offset);

        Private->PhysicalPages[First + Index] = (ULONGLONG)Pages[Index] << PAGE_SHIFT;
        Source->MdlBase = Mapping;
        Source->MdlBytes = MmGetMdlByteCount(Mdl);
        Source->Data = Data;
        Source->Offset = (USHORT)Offset;
        Source->Bytes = (USHORT)Size;
        Data += Size;
        Remaining -= Size;
        Offset = 0;
        ++Index;
    }
    Private->WriteToSystem = ToSystem;
    Private->PageCount = First + Index;
    return Lg110FinishPaging(Args, Used, Position, (ULONG)Bytes);
}

static NTSTATUS
Lg110LocalPaging(const LG110_PLACEMENT *Segment, DXGKARG_BUILDPAGINGBUFFER *Args)
{
    const BOOLEAN Copy = Args->Operation == DXGK_OPERATION_TRANSFER;
    const ULONG Unit = Copy ? 8 : 4;
    const SIZE_T Bytes = Copy ? Args->Transfer.TransferSize : Args->Fill.FillSize;
    ULONG Position = Args->MultipassOffset, Used = 0;
    ULONGLONG Source, Destination;

    if (Copy)
    {
        if (Args->Transfer.Source.SegmentId != LG110_COPY_SEGMENT_ID ||
            Args->Transfer.Destination.SegmentId != LG110_COPY_SEGMENT_ID ||
            Args->Transfer.Flags.Swizzle || Args->Transfer.Flags.Unswizzle)
            return STATUS_NOT_SUPPORTED;
        if (Args->Transfer.Flags.Reserved || Args->Transfer.MdlOffset ||
            !Lg110LocalAddress(Segment, Args->Transfer.Source.SegmentAddress.QuadPart,
                               Args->Transfer.TransferOffset, Bytes, Unit, &Source) ||
            !Lg110LocalAddress(Segment, Args->Transfer.Destination.SegmentAddress.QuadPart,
                               Args->Transfer.TransferOffset, Bytes, Unit, &Destination) ||
            (Source < Destination + Bytes && Destination < Source + Bytes))
            return STATUS_INVALID_PARAMETER;
    }
    else
    {
        if (Args->Fill.Destination.SegmentId != LG110_COPY_SEGMENT_ID)
            return STATUS_NOT_SUPPORTED;
        if (!Lg110LocalAddress(Segment, Args->Fill.Destination.SegmentAddress.QuadPart,
                               0, Bytes, Unit, &Destination))
            return STATUS_INVALID_PARAMETER;
        Source = Args->Fill.FillPattern;
    }
    if (Position >= Bytes || ((Bytes | Position) & (Unit - 1)))
        return STATUS_INVALID_PARAMETER;

    while (Position < Bytes && Lg110PacketFits(Args, Used))
    {
        ULONG Covered = Lg110PagingPacket(Args, Used, Copy ? LG110_XDMA_COPY64 : LG110_XDMA_FILL32,
                                         Destination + Position, Copy ? Source + Position : Source,
                                         (ULONG)Bytes - Position);
        Position += Covered;
        Used += LG110_PAGING_WORDS;
    }
    return Lg110FinishPaging(Args, Used, Position, (ULONG)Bytes);
}

static BOOLEAN
Lg110PageEntry(const LG110_COPY_ADAPTER *Adapter, const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update,
               ULONG Index, PULONGLONG Value)
{
    const DXGK_PTE *Pte = &Update->pPageTableEntries[Update->Flags.Repeat ? 0 : Index];
    const BOOLEAN Leaf = Update->PageTableLevel == 0;
    DXGK_PTE Allowed = {0};
    ULONGLONG Base;

    *Value = 0;
    if (!Pte->Valid)
        return !Pte->Flags;
    Allowed.Valid = TRUE;
    Allowed.ReadOnly = Leaf && Pte->ReadOnly;
    if (Pte->Segment == LG110_COPY_SEGMENT_ID)
    {
        if (Pte->PageAddress >= Adapter->Segment.Cpu.Length / LG110_PAGING_PAGE)
            return FALSE;
        Allowed.Segment = LG110_COPY_SEGMENT_ID;
        Base = Adapter->Segment.DcAddress;
    }
    else
    {
        if (!Leaf || Pte->Segment || Update->hAllocation || Update->AllocationOffsetInBytes ||
            (Update->UpdateMode == DXGK_PAGETABLEUPDATE_GPU_PHYSICAL && !Update->hProcess) ||
            !Lg110ValidDmaPfn(Pte->PageAddress, Adapter->DmaBits))
            return FALSE;
        Base = 0;
    }
    if (Pte->Flags != Allowed.Flags)
        return FALSE;
    *Value = (Base + Pte->PageAddress * LG110_PAGING_PAGE) | 1;
    if (Leaf && !Pte->ReadOnly)
        *Value |= 8;
    return TRUE;
}

static NTSTATUS
Lg110ValidateUpdate(const LG110_COPY_ADAPTER *Adapter, const DXGKARG_BUILDPAGINGBUFFER *Args)
{
    static const ULONG Shifts[] = {12, 21, 30};
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update = &Args->UpdatePageTable;
    const ULONG Entries = Update->PageTableLevel == 2 ? 1024 : 512;
    const ULONG TableBytes = Entries * sizeof(ULONGLONG);
    const ULONG_PTR Input = (ULONG_PTR)Update->pPageTableEntries;
    const ULONG_PTR Dma = (ULONG_PTR)Args->pDmaBuffer;
    SIZE_T InputBytes;
    ULONG Shift, Index;
    ULONGLONG Value;

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM3_1)
    if (Update->Flags.NativeFence)
        return STATUS_NOT_SUPPORTED;
#endif
    if (Update->PageTableLevel >= RTL_NUMBER_OF(Shifts) || !Update->pPageTableEntries ||
        Update->pPageTableEntries64KB ||
        Update->Flags.Use64KBPages || Update->Flags.NotifyEviction || Update->Flags.Reserved ||
        Update->DriverProtection || Update->Reserved0 || !Update->NumPageTableEntries ||
        Update->StartIndex >= Entries || Update->NumPageTableEntries > Entries - Update->StartIndex ||
        Args->MultipassOffset >= Update->NumPageTableEntries || Adapter->Segment.Cpu.Length < TableBytes)
        return STATUS_INVALID_PARAMETER;

    InputBytes = (Update->Flags.Repeat ? 1 : Update->NumPageTableEntries) * sizeof(DXGK_PTE);
    if (Input % TYPE_ALIGNMENT(DXGK_PTE) || Input > MAXULONG_PTR - InputBytes)
        return STATUS_INVALID_PARAMETER;

    if (Update->UpdateMode == DXGK_PAGETABLEUPDATE_CPU_VIRTUAL)
    {
        ULONG_PTR Table = (ULONG_PTR)Update->PageTableAddress.CpuVirtual;

        if (Args->MultipassOffset || Update->hAllocation || Update->AllocationOffsetInBytes ||
            !Table || Table < (ULONG_PTR)MM_SYSTEM_RANGE_START || Table % LG110_PAGING_PAGE ||
            Table > MAXULONG_PTR - TableBytes || Input < (ULONG_PTR)MM_SYSTEM_RANGE_START ||
            Lg110RangesOverlap(Table, TableBytes, Input, InputBytes) ||
            Lg110RangesOverlap(Table, TableBytes, (ULONG_PTR)Args, sizeof(*Args)) ||
            Lg110RangesOverlap(Table, TableBytes, (ULONG_PTR)Adapter, sizeof(*Adapter)) ||
            (Dma && Args->DmaSize && Lg110RangesOverlap(Table, TableBytes, Dma, Args->DmaSize)))
            return STATUS_INVALID_PARAMETER;
    }
    else if (Update->UpdateMode == DXGK_PAGETABLEUPDATE_GPU_PHYSICAL)
    {
        const D3DGPU_PHYSICAL_ADDRESS *Table = &Update->PageTableAddress.GpuPhysical;

        if (Table->SegmentId != LG110_COPY_SEGMENT_ID || Table->SegmentOffset % LG110_PAGING_PAGE ||
            Table->SegmentOffset > Adapter->Segment.Cpu.Length - TableBytes ||
            Lg110RangesOverlap(Input, InputBytes, Dma, Args->DmaSize))
            return STATUS_INVALID_PARAMETER;
    }
    else
        return STATUS_NOT_SUPPORTED;

    Shift = Shifts[Update->PageTableLevel];
    if (Update->FirstPteVirtualAddress >= (1ULL << 40) ||
        (Update->FirstPteVirtualAddress & ((1ULL << Shift) - 1)) ||
        ((Update->FirstPteVirtualAddress >> Shift) & (Entries - 1)) != Update->StartIndex)
        return STATUS_INVALID_PARAMETER;

    for (Index = Args->MultipassOffset; Index < Update->NumPageTableEntries; ++Index)
    {
        if (!Lg110PageEntry(Adapter, Update, Index, &Value))
        {
            const DXGK_PTE *Pte = &Update->pPageTableEntries[Update->Flags.Repeat ? 0 : Index];
            DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL,
                       "LG110: rejected PTE level %u index %u flags %I64x page %I64x DMA %u mode %u allocation %u offset %I64x\n",
                       Update->PageTableLevel, Update->StartIndex + Index, Pte->Flags, Pte->PageAddress,
                       Adapter->DmaBits, Update->UpdateMode, Update->hAllocation != NULL, Update->AllocationOffsetInBytes);
            return STATUS_GRAPHICS_INVALID_ALLOCATION_USAGE;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
Lg110UpdateTable(const LG110_COPY_ADAPTER *Adapter, DXGKARG_BUILDPAGINGBUFFER *Args)
{
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update = &Args->UpdatePageTable;
    ULONG Index = Args->MultipassOffset, Limit = Update->NumPageTableEntries, Used = 0;
    ULONGLONG Destination, Value = 0;
    NTSTATUS Status = Lg110ValidateUpdate(Adapter, Args);

    if (!NT_SUCCESS(Status))
        return Status;
    if (Update->UpdateMode == DXGK_PAGETABLEUPDATE_CPU_VIRTUAL)
    {
        volatile ULONGLONG *Table = Update->PageTableAddress.CpuVirtual;

        for (; Index < Limit; ++Index)
        {
            if (!Lg110PageEntry(Adapter, Update, Index, &Value))
                return STATUS_GRAPHICS_INVALID_ALLOCATION_USAGE;
            Table[Update->StartIndex + Index] = Value;
        }
        KeMemoryBarrier();
        return Table[Update->StartIndex + Limit - 1] == Value ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
    }

    Destination = LG110_PAGING_LOCAL_VA + Update->PageTableAddress.GpuPhysical.SegmentOffset +
                  Update->StartIndex * sizeof(ULONGLONG);
    while (Index < Limit && Lg110PacketFits(Args, Used))
    {
        ULONG Count = 1;
        ULONGLONG Address = Destination + Index * sizeof(ULONGLONG);
        if (!Lg110PageEntry(Adapter, Update, Index, &Value))
            return STATUS_GRAPHICS_INVALID_ALLOCATION_USAGE;
        while (Index + Count < Limit)
        {
            ULONGLONG Next;
            if (!Lg110PageEntry(Adapter, Update, Index + Count, &Next) ||
                Next != (Value ? Value + Count * LG110_PAGING_PAGE : 0))
                break;
            ++Count;
        }
        Lg110PagingPacket(Args, Used, Value ? LG110_XDMA_PTE4K : LG110_XDMA_FILL32,
                          Address, Value, Count * sizeof(ULONGLONG));
        Used += LG110_PAGING_WORDS;
        Index += Count;
    }
    return Lg110FinishPaging(Args, Used, Index, Limit);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS APIENTRY
Lg110BuildPagingBuffer(HANDLE Handle, DXGKARG_BUILDPAGINGBUFFER *Args)
{
    const LG110_COPY_ADAPTER *Adapter = Handle;
    LG110_PAGING_PRIVATE *Private;
    PVOID Cursor;
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Adapter || !Args || ((ULONG_PTR)Args->pDmaBuffer & 3) ||
        (ULONG_PTR)Args->pDmaBuffer > MAXULONG_PTR - Args->DmaSize)
        return STATUS_INVALID_PARAMETER;
    if (!Args->pDmaBuffer && (Args->Operation != DXGK_OPERATION_UPDATE_PAGE_TABLE ||
                              Args->UpdatePageTable.UpdateMode != DXGK_PAGETABLEUPDATE_CPU_VIRTUAL))
        return STATUS_INVALID_PARAMETER;
    if (!Adapter->DeviceHandle || Adapter->GpuPageBytes != LG110_PAGING_PAGE ||
        !Lg110ValidPlacement(&Adapter->Resources, &Adapter->Gop, &Adapter->Segment) ||
        ((Adapter->Segment.Offset | Adapter->Segment.Cpu.Length) & (LG110_PAGING_PAGE - 1)))
        return STATUS_DEVICE_NOT_READY;
    Cursor = Args->pDmaBuffer;
    Private = Args->DmaBufferPrivateDataSize == sizeof(*Private) ? Args->pDmaBufferPrivateData : NULL;
    if (Private && (Args->DmaBufferWriteOffset > (ULONG_PTR)Cursor || Args->DmaBufferWriteOffset % 32 ||
                    Args->DmaBufferWriteOffset > MAXULONG - Args->DmaSize ||
                    (ULONG_PTR)Private < (ULONG_PTR)MM_SYSTEM_RANGE_START ||
                    (ULONG_PTR)Private % TYPE_ALIGNMENT(LG110_PAGING_PRIVATE) ||
                    (ULONG_PTR)Private > MAXULONG_PTR - sizeof(*Private) ||
                    Lg110RangesOverlap((ULONG_PTR)Private, sizeof(*Private),
                                       (ULONG_PTR)Cursor - Args->DmaBufferWriteOffset,
                                       Args->DmaBufferWriteOffset + Args->DmaSize) ||
                    Lg110RangesOverlap((ULONG_PTR)Private, sizeof(*Private), (ULONG_PTR)Args, sizeof(*Args)) ||
                    Lg110RangesOverlap((ULONG_PTR)Private, sizeof(*Private), (ULONG_PTR)Adapter, sizeof(*Adapter))))
        return STATUS_INVALID_PARAMETER;
    if (Args->Operation == DXGK_OPERATION_TRANSFER &&
        (!Args->Transfer.Source.SegmentId || !Args->Transfer.Destination.SegmentId))
        return Lg110SystemTransfer(Adapter, Args);
    if (Args->Operation == DXGK_OPERATION_UPDATE_PAGE_TABLE)
        Status = Lg110UpdateTable(Adapter, Args);
    else if (Args->Operation == DXGK_OPERATION_FILL || Args->Operation == DXGK_OPERATION_TRANSFER)
        Status = Lg110LocalPaging(&Adapter->Segment, Args);
    else
        return STATUS_NOT_SUPPORTED;
    if (Private && !Args->DmaBufferWriteOffset && Args->pDmaBuffer != Cursor)
    {
        Private->PageCount = 0;
        Private->WriteToSystem = FALSE;
    }
    return Status;
}
