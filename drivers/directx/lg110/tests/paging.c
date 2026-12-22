/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Verify paging process bootstrap, protected XDMA writes and multipass progress
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../paging.h"
#include <hostrt.h>

static LG110_COPY_ADAPTER Adapter;
static DXGKARG_BUILDPAGINGBUFFER Args;
static DXGK_PTE Entries[512];
static ULONG Words[1024];
static DECLSPEC_ALIGN(4096) ULONGLONG CpuTable[1025];
static DXGKDDI_BUILDPAGINGBUFFER *Build = Lg110BuildPagingBuffer;
static LG110_PAGING_PRIVATE Private;
static DECLSPEC_ALIGN(4096) UCHAR Common[LG110_PAGING_WINDOW_BYTES];
static DECLSPEC_ALIGN(4096) UCHAR SystemBuffer[8194 * 4096];
static struct
{
    MDL Mdl;
    PFN_NUMBER Pages[8194];
} Backing;

static VOID
PrepareLocal(BOOLEAN Copy, SIZE_T Bytes)
{
    RtlZeroMemory(&Args, sizeof(Args));
    RtlFillMemory(Words, sizeof(Words), 0xaa);
    Args.pDmaBuffer = Words;
    Args.DmaSize = sizeof(Words);
    if (Copy)
    {
        Args.Operation = DXGK_OPERATION_TRANSFER;
        Args.Transfer.TransferSize = Bytes;
        Args.Transfer.Source.SegmentId = Args.Transfer.Destination.SegmentId = 1;
        Args.Transfer.Destination.SegmentAddress.QuadPart = 0x1000000;
        Args.Transfer.TransferOffset = 4096;
        Args.Transfer.Flags.TransferStart = Args.Transfer.Flags.TransferEnd = TRUE;
        Args.Transfer.Flags.AllocationIsIdle = TRUE;
    }
    else
    {
        Args.Operation = DXGK_OPERATION_FILL;
        Args.Fill.FillSize = Bytes;
        Args.Fill.FillPattern = 0xa5bcde01;
        Args.Fill.Destination.SegmentId = 1;
    }
}

static VOID
PrepareSystem(BOOLEAN ToSystem, ULONG Offset, ULONG Bytes)
{
    ULONG Count = (Offset + Bytes + 4095) / 4096;
    PrepareLocal(TRUE, Bytes);
    RtlZeroMemory(&Private, sizeof(Private));
    Private.Ib.Context = &Adapter;
    Args.pDmaBufferPrivateData = &Private;
    Args.DmaBufferPrivateDataSize = sizeof(Private);
    Args.Transfer.TransferOffset = 0;
    Args.Transfer.Flags.AllocationIsIdle = FALSE;
    MmInitializeMdl(&Backing.Mdl, SystemBuffer + Offset, Bytes);
    MmBuildMdlForNonPagedPool(&Backing.Mdl);
    for (ULONG Index = 0; Index < Count; ++Index)
        Backing.Pages[Index] = 0x100000 + Index * 3;
    if (ToSystem)
    {
        Args.Transfer.Destination.SegmentId = 0;
        Args.Transfer.Destination.pMdl = &Backing.Mdl;
    }
    else
    {
        Args.Transfer.Source.SegmentId = 0;
        Args.Transfer.Source.pMdl = &Backing.Mdl;
    }
}

static VOID
CheckSystem(BOOLEAN ToSystem)
{
    ULONGLONG Dma[] = {0xfffff000, 0x3000, 0x4000};
    ULONG System = ToSystem ? 4 : 2, Local = ToSystem ? 2 : 4;
    ULONG Base = (ULONG)Adapter.Segment.DcAddress + (ToSystem ? 0 : 0x1000000);

    PrepareSystem(ToSystem, 0, 3 * 4096);
    Adapter.DmaBits = 32;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Args.pDmaBuffer == Words + 16);
    HOST_CHECK(Words[0] == 0x010801c0 && Words[1] == 0x10600 && Words[6] == 12288 && Words[7] == Words[6]);
    HOST_CHECK(Words[System] == LG110_PAGING_WINDOW_VA && !Words[System + 1]);
    HOST_CHECK(Words[Local] == Base && Words[Local + 1] == 0x30000 && !Words[8] && Words[15] == 0x80);
    HOST_CHECK(Private.Ib.Context == &Adapter && Private.PageCount == 3 && Private.WriteToSystem == ToSystem);
    HOST_CHECK(Private.PhysicalPages[0] == 0x100000000ULL && Private.PhysicalPages[2] == 0x100006000ULL);
    HOST_CHECK(Private.Sources[0].Data == SystemBuffer && Private.Sources[2].Data == SystemBuffer + 8192);
    RtlFillMemory(CpuTable, sizeof(CpuTable), 0xaa);
    HOST_CHECK(Lg110StagePagingWindow(&Private, Private.PhysicalPages, 32, CpuTable) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(CpuTable[0] == 0xaaaaaaaaaaaaaaaaULL);
    HOST_CHECK(Lg110StagePagingWindow(&Private, Dma, 32, CpuTable) == STATUS_SUCCESS);
    HOST_CHECK(CpuTable[0] == (ToSystem ? 0xfffff009 : 0xfffff001) && CpuTable[2] == (ToSystem ? 0x4009 : 0x4001));
    HOST_CHECK(!CpuTable[3] && !CpuTable[511] && CpuTable[512] == 0xaaaaaaaaaaaaaaaaULL);
    HOST_CHECK(Lg110StagePagingWindow(&Private, Private.PhysicalPages, 40, CpuTable) == STATUS_SUCCESS);
    HOST_CHECK(CpuTable[1] == (ToSystem ? 0x100003009ULL : 0x100003001ULL));
    Dma[2]++;
    HOST_CHECK(Lg110StagePagingWindow(&Private, Dma, 32, CpuTable) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(CpuTable[0] == (ToSystem ? 0x100000009ULL : 0x100000001ULL));
    Adapter.DmaBits = 40;
}

static VOID
CheckWindowCopy(BOOLEAN ToSystem)
{
    struct { MDL Mdl; PFN_NUMBER Pfn; } Second;
    ULONG System = ToSystem ? 4 : 2, Local = ToSystem ? 2 : 4;
    ULONG Base = (ULONG)Adapter.Segment.DcAddress + (ToSystem ? 0 : 0x1000000);
    PUCHAR Other = SystemBuffer + 4 * 4096;
    PUCHAR Target = ToSystem ? SystemBuffer + 4096 : Common;
    PUCHAR Tail = ToSystem ? Other : Common + 8192;

    PrepareSystem(ToSystem, 4080, 4096 + 48);
    Args.Transfer.MdlOffset = 1;
    Args.Transfer.TransferOffset = 8192;
    Args.Transfer.TransferSize = 48;
    Backing.Pages[0] = 0;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Private.PageCount == 2);
    HOST_CHECK(Words[System] == LG110_PAGING_WINDOW_VA + 4080 && Words[Local] == Base + 8192);
    HOST_CHECK(Private.PhysicalPages[0] == 0x100003000ULL && Private.PhysicalPages[1] == 0x100006000ULL);
    HOST_CHECK(Private.Sources[0].Data == SystemBuffer + 8176 && Private.Sources[0].Offset == 4080 &&
               Private.Sources[0].Bytes == 16 && Private.Sources[1].Data == SystemBuffer + 8192 &&
               !Private.Sources[1].Offset && Private.Sources[1].Bytes == 32);
    MmInitializeMdl(&Second.Mdl, Other + 24, 80);
    Second.Mdl.MdlFlags = MDL_PAGES_LOCKED | MDL_MAPPED_TO_SYSTEM_VA | MDL_WRITE_OPERATION;
    Second.Mdl.MappedSystemVa = Other + 24;
    Second.Mdl.StartVa = NULL;
    Second.Pfn = 0x541;
    Args.DmaBufferWriteOffset = 64;
    Args.DmaSize -= 64;
    Args.Transfer.MdlOffset = 0;
    Args.Transfer.TransferSize = 80;
    Args.Transfer.TransferOffset = 12288;
    if (ToSystem)
        Args.Transfer.Destination.pMdl = &Second.Mdl;
    else
        Args.Transfer.Source.pMdl = &Second.Mdl;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Args.pDmaBuffer == Words + 32);
    HOST_CHECK(Words[16 + System] == LG110_PAGING_WINDOW_VA + 8192 + 24 && Words[16 + Local] == Base + 12288);
    HOST_CHECK(Private.PageCount == 3 && Private.PhysicalPages[2] == 0x541000 &&
               Private.Sources[2].Data == Other + 24 && Private.Sources[2].Bytes == 80);

    RtlFillMemory(SystemBuffer, 5 * 4096, ToSystem ? 0xaa : 0x35);
    RtlFillMemory(Common, 3 * 4096, ToSystem ? 0x35 : 0xaa);
    (ToSystem ? Common : SystemBuffer + 4096)[4100] = 0x12;
    (ToSystem ? Common + 8192 : Other)[24] = 0x67;
    HOST_CHECK(Lg110CopyPagingWindow(&Private, Common, ToSystem) == STATUS_INVALID_PARAMETER);
    Private.Sources[2].Bytes += 8;
    HOST_CHECK(Lg110CopyPagingWindow(&Private, Common, !ToSystem) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Target[4080] == 0xaa && Target[4100] == 0xaa && Tail[24] == 0xaa);
    Private.Sources[2].Bytes -= 8;
    HOST_CHECK(Lg110CopyPagingWindow(&Private, Common, !ToSystem) == STATUS_SUCCESS);
    HOST_CHECK(Target[4079] == 0xaa && Target[4080] == 0x35 && Target[4095] == 0x35 && Target[4096] == 0x35);
    HOST_CHECK(Target[4100] == 0x12 && Target[4127] == 0x35 && Target[4128] == 0xaa);
    HOST_CHECK(Tail[23] == 0xaa && Tail[24] == 0x67 && Tail[103] == 0x35 && Tail[104] == 0xaa);
}

static VOID
CheckWindowPasses(VOID)
{
    const ULONG Window = LG110_PAGING_WINDOW_BYTES;
    const ULONG Base = (ULONG)Adapter.Segment.DcAddress;
    ULONG Position, Pass;

    PrepareSystem(TRUE, 24, Window + 32);
    Args.DmaSize = 63;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !Private.PageCount &&
               !Args.MultipassOffset && Args.pDmaBuffer == Words && Words[0] == 0xaaaaaaaa);
    Args.DmaSize = 64;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && Args.pDmaBuffer == Words + 16);
    HOST_CHECK(Args.MultipassOffset == Window - 32 && Private.PageCount == 512 && Words[1] == 0x4ffff);
    HOST_CHECK(Private.Sources[511].Bytes == 4088 && Private.Sources[511].Data == SystemBuffer + Window - 4096);
    HOST_CHECK(Words[4] == LG110_PAGING_WINDOW_VA + 24 && Words[2] == Base && Words[15] == 0x80);
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && !Args.MultipassOffset && Args.pDmaBuffer == Words + 32);
    HOST_CHECK(Private.PageCount == 2 && Private.Sources[0].Offset == 4088 && Private.Sources[0].Bytes == 8 &&
               Private.Sources[0].Data == SystemBuffer + Window - 8 && Private.Sources[1].Bytes == 56);
    HOST_CHECK(Words[20] == LG110_PAGING_WINDOW_VA + 4088 && Words[18] == Base + Window - 32);
    PrepareSystem(TRUE, 24, Window + 32);
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && Args.pDmaBuffer == Words + 24);
    HOST_CHECK(Args.MultipassOffset == Window - 24 && Words[9] == Words[0] && Words[10] == 0x10001 &&
               Words[13] == LG110_PAGING_WINDOW_VA + Window - 8 && Words[23] == 0x80);
    Args.pDmaBuffer = Words;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && !Args.MultipassOffset && Private.PageCount == 1);
    HOST_CHECK(Private.Sources[0].Data == SystemBuffer + Window && Private.Sources[0].Bytes == 56);

    PrepareSystem(FALSE, 0, 8194 * 4096);
    for (Pass = 0, Position = 0; Position < 8194 * 4096; ++Pass)
    {
        ULONG Bytes = min(Window, 8194 * 4096 - Position);
        NTSTATUS Status;
        Args.pDmaBuffer = Words;
        Status = Build(&Adapter, &Args);
        HOST_CHECK(Private.PageCount == Bytes / 4096 && Private.Sources[0].Data == SystemBuffer + Position);
        HOST_CHECK(Words[4] == Base + 0x1000000 + Position && Words[2] == LG110_PAGING_WINDOW_VA);
        HOST_CHECK(Args.pDmaBuffer == Words + 16 && Words[7] * (Words[1] >> 16) == Bytes);
        Position += Bytes;
        if (Position < 8194 * 4096)
            HOST_CHECK(Status == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && Args.MultipassOffset == Position);
        else
            HOST_CHECK(Status == STATUS_SUCCESS && !Args.MultipassOffset);
    }
    HOST_CHECK(Pass == 17);
}

static VOID
CheckWindowRejection(VOID)
{
    for (ULONG Index = 0; Index < 25; ++Index)
    {
        PrepareSystem(TRUE, 0, 3 * 4096);
        switch (Index)
        {
            case 0: Args.Transfer.Destination.pMdl = NULL; break;
            case 1: Args.Transfer.Destination.pMdl = (PMDL)1; break;
            case 2: Args.Transfer.Destination.pMdl = (PMDL)(MAXULONG_PTR - 7); break;
            case 3: Backing.Mdl.Next = &Backing.Mdl; break;
            case 4: Backing.Mdl.MdlFlags = 0; break;
            case 5: Backing.Mdl.MdlFlags |= MDL_IO_SPACE; break;
            case 6: Backing.Mdl.MdlFlags = MDL_PAGES_LOCKED; break;
            case 7: Backing.Mdl.ByteOffset = 4096; break;
            case 8: Backing.Mdl.ByteOffset = 4; break;
            case 9: Backing.Mdl.ByteCount--; break;
            case 10: Backing.Mdl.Size -= sizeof(PFN_NUMBER); break;
            case 11: Backing.Pages[2] = MAXULONG_PTR; break;
            case 12: Args.Transfer.MdlOffset = MAXULONG; break;
            case 13: Args.Transfer.Source.SegmentId = 0; break;
            case 14: Args.Transfer.Source.SegmentId = 2; break;
            case 15: Args.Transfer.Flags.Swizzle = TRUE; break;
            case 16: Args.Transfer.Flags.Reserved = 1; break;
            case 17: Args.Transfer.TransferOffset = (ULONG)Adapter.Segment.Cpu.Length; break;
            case 18: Args.DmaBufferPrivateDataSize--; break;
            case 19: Args.pDmaBufferPrivateData = Words; break;
            case 20: Backing.Mdl.MappedSystemVa = NULL; break;
            case 21: Backing.Mdl.MappedSystemVa = (PVOID)(MAXULONG_PTR - 4095); break;
            case 22: Backing.Mdl.MappedSystemVa = SystemBuffer + 8; break;
            case 23: Args.Transfer.TransferSize = (SIZE_T)-8; break;
            case 24: PrepareSystem(TRUE, 0, LG110_PAGING_WINDOW_BYTES + 8); Backing.Pages[512] = 0; break;
        }
        HOST_CHECK(!NT_SUCCESS(Build(&Adapter, &Args)) && !Private.PageCount && !Args.MultipassOffset &&
                   Args.pDmaBuffer == Words && Words[0] == 0xaaaaaaaa);
    }

    PrepareSystem(FALSE, 0, 8192);
    Backing.Mdl.MdlFlags = MDL_PAGES_LOCKED;
    Backing.Mdl.MappedSystemVa = NULL;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Private.Sources[0].Data == SystemBuffer);
    HOST_CHECK(Backing.Mdl.MdlFlags & MDL_MAPPED_TO_SYSTEM_VA);
    HostIrql = APC_LEVEL;
    HOST_CHECK(Lg110CopyPagingWindow(&Private, Common, TRUE) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Lg110CopyPagingWindow(NULL, Common, TRUE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110CopyPagingWindow(&Private, Common, 2) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110CopyPagingWindow(&Private, NULL, TRUE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110CopyPagingWindow(&Private, SystemBuffer, TRUE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110CopyPagingWindow(&Private, &Private, TRUE) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110CopyPagingWindow(&Private, (PVOID)(MAXULONG_PTR - 4095), TRUE) == STATUS_INVALID_PARAMETER);
    for (ULONG Index = 0; Index < 10; ++Index)
    {
        LG110_PAGING_SOURCE *Last = &Private.Sources[1];
        PrepareSystem(TRUE, 0, 8192);
        HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS);
        switch (Index)
        {
            case 0: Private.PageCount = 0; break;
            case 1: Private.PageCount = 513; break;
            case 2: Private.WriteToSystem = 2; break;
            case 3: Last->Data = NULL; break;
            case 4: Last->Offset = 8; break;
            case 5: Last->Bytes = 0; break;
            case 6: Last->MdlBytes--; break;
            case 7: Last->MdlBase = Last->Data + 8; break;
            case 8: Last->MdlBytes += 8; Last->Bytes += 8; break;
            case 9: Last->MdlBase = Last->Data = Common; break;
        }
        SystemBuffer[0] = 0x55;
        Common[0] = 0xcc;
        HOST_CHECK(Lg110CopyPagingWindow(&Private, Common, FALSE) == STATUS_INVALID_PARAMETER);
        HOST_CHECK(SystemBuffer[0] == 0x55);
    }
}

static VOID
CheckWindowAppend(VOID)
{
    PrepareSystem(FALSE, 0, 4096);
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Private.PageCount == 1);
    Args.DmaBufferWriteOffset = 64;
    Args.DmaSize -= 64;
    Args.Transfer.Source.SegmentId = 1;
    Args.Transfer.Source.SegmentAddress.QuadPart = 0;
    Args.Transfer.Destination.SegmentId = 0;
    Args.Transfer.Destination.pMdl = &Backing.Mdl;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    HOST_CHECK(Private.PageCount == 1 && !Private.WriteToSystem && Args.pDmaBuffer == Words + 16);
    Args.Operation = DXGK_OPERATION_FILL;
    RtlZeroMemory(&Args.Fill, sizeof(Args.Fill));
    Args.Fill.Destination.SegmentId = 1;
    Args.Fill.FillSize = 4096;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Args.pDmaBuffer == Words + 32 && Private.PageCount == 1);
    Args.DmaBufferWriteOffset = 0;
    Args.pDmaBuffer = Words;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && !Private.PageCount && Private.Ib.Context == &Adapter);

    PrepareSystem(FALSE, 0, LG110_PAGING_WINDOW_BYTES);
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Private.PageCount == 512);
    Args.DmaBufferWriteOffset = 64;
    Args.DmaSize -= 64;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !Args.MultipassOffset);
    HOST_CHECK(Args.pDmaBuffer == Words + 16 && Private.PageCount == 512 && Words[16] == 0xaaaaaaaa);
}

static VOID
CheckLocal(VOID)
{
    ULONG Base = (ULONG)Adapter.Segment.DcAddress;
    ULONG Last = (ULONG)Adapter.Segment.Cpu.Length - 4096;

    PrepareLocal(FALSE, 4096);
    Args.Fill.Destination.SegmentAddress.QuadPart = Last;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Args.pDmaBuffer == Words + 16);
    HOST_CHECK(Words[0] == 0x070800c0 && Words[1] == 0x10400 && Words[2] == 0xa5bcde01 && !Words[3]);
    HOST_CHECK(Words[4] == Base + Last && Words[5] == 0x30000 && !Words[6] && Words[7] == 4096 && !Words[8]);
    HOST_CHECK(Words[9] == 0x80 && Words[15] == 0x80 && Words[16] == 0xaaaaaaaa);
    PrepareLocal(FALSE, 0x40004);
    Args.Fill.Destination.SegmentAddress.QuadPart = Adapter.Segment.DcAddress;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Args.pDmaBuffer == Words + 24);
    HOST_CHECK(Words[1] == 0x28000 && Words[4] == Base && Words[7] == 0x20000);
    HOST_CHECK(Words[10] == 0x10001 && Words[11] == 0xa5bcde01 && Words[13] == Base + 0x40000 && Words[16] == 4);
    PrepareLocal(TRUE, 4096);
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Args.pDmaBuffer == Words + 16);
    HOST_CHECK(Words[0] == 0x010801c0 && Words[1] == 0x10200 && Words[2] == Base + 4096 && Words[3] == 0x30000);
    HOST_CHECK(Words[4] == Base + 0x1001000 && Words[5] == 0x30000 && Words[6] == 4096 && Words[7] == 4096);
    HOST_CHECK(!Words[8] && Words[15] == 0x80 && Words[16] == 0xaaaaaaaa);
}

static VOID
CheckLocalPasses(BOOLEAN Copy)
{
    ULONG Base = (ULONG)Adapter.Segment.DcAddress;
    ULONG Chunk = 0x3fffc0;
    ULONG Pitch = Chunk / (Copy ? 8 : 16);

    PrepareLocal(Copy, Chunk + 64);
    if (Copy)
    {
        Args.Transfer.Source.SegmentAddress.QuadPart = Adapter.Segment.DcAddress;
        Args.Transfer.Destination.SegmentAddress.QuadPart += Adapter.Segment.DcAddress;
        Args.Transfer.Flags.Value = 0;
    }
    Args.DmaSize = 63;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    HOST_CHECK(Args.pDmaBuffer == Words && !Args.MultipassOffset && Words[0] == 0xaaaaaaaa);
    Args.DmaSize = 64;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    HOST_CHECK(Args.pDmaBuffer == Words + 16 && Args.MultipassOffset == Chunk && Words[16] == 0xaaaaaaaa);
    HOST_CHECK(Words[1] == (Copy ? 0x8ffff : 0x10ffff) && Words[7] == Pitch && Words[6] == (Copy ? Pitch : 0));
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && !Args.MultipassOffset && Args.pDmaBuffer == Words + 32);
    HOST_CHECK(Words[17] == (Copy ? 0x10008 : 0x10010) && Words[23] == 64);
    HOST_CHECK(Words[18] == (Copy ? Base + 4096 + Chunk : 0xa5bcde01) && Words[19] == (Copy ? 0x30000 : 0));
    HOST_CHECK(Words[20] == Base + (Copy ? 0x1001000 : 0) + Chunk && Words[21] == 0x30000);
    HOST_CHECK(Words[31] == 0x80 && Words[32] == 0xaaaaaaaa);
}

static VOID
CheckLocalRejection(VOID)
{
    ULONGLONG Length = Adapter.Segment.Cpu.Length;
    for (ULONG Index = 0; Index < 24; ++Index)
    {
        ULONG Offset;
        NTSTATUS Status;
        PrepareLocal(Index >= 7, 4096);
        switch (Index)
        {
            case 0: Args.Fill.Destination.SegmentId = 0; break;
            case 1: Args.Fill.Destination.SegmentAddress.QuadPart = -4; break;
            case 2: Args.Fill.Destination.SegmentAddress.QuadPart = Length - 4092; break;
            case 3: Args.Fill.Destination.SegmentAddress = Adapter.Segment.Cpu.Base; break;
            case 4: Args.Fill.FillSize = 0; break;
            case 5: Args.Fill.FillSize = 4095; break;
            case 6: Args.Fill.FillSize = (SIZE_T)-4; break;
            case 7: Args.Transfer.Source.SegmentId = 0; Args.Transfer.Source.pMdl = (PMDL)1; break;
            case 8: Args.Transfer.Destination.SegmentId = 0; Args.Transfer.Destination.pMdl = (PMDL)1; break;
            case 9: Args.Transfer.Source.SegmentId = 2; break;
            case 10: Args.Transfer.Flags.Swizzle = TRUE; break;
            case 11: Args.Transfer.Flags.Unswizzle = TRUE; break;
            case 12: Args.Transfer.Flags.Reserved = 1; break;
            case 13: Args.Transfer.Source.SegmentAddress.QuadPart = Length - 4096; break;
            case 14: Args.Transfer.Destination.SegmentAddress.QuadPart = Adapter.Segment.DcAddress + Length; break;
            case 15: Args.Transfer.Destination.SegmentAddress.QuadPart = Adapter.Segment.DcAddress + 8; break;
            case 16: Args.Transfer.TransferSize = 4092; break;
            case 17: Args.Transfer.TransferOffset = MAXULONG - 7; break;
            case 18: Args.MultipassOffset = 4096; break;
            case 19: Args.MultipassOffset = 4; break;
            case 20: Args.Transfer.MdlOffset = 1; break;
            case 21: Args.Transfer.Source.SegmentAddress.QuadPart = 4; break;
            case 22: Args.Transfer.TransferSize = (SIZE_T)-8; break;
            case 23: Args.Transfer.Destination.SegmentAddress.QuadPart = Length - 4096; break;
        }
        Offset = Args.MultipassOffset;
        Status = Build(&Adapter, &Args);
        HOST_CHECK(!NT_SUCCESS(Status) && Args.pDmaBuffer == Words && Args.MultipassOffset == Offset &&
                   Words[0] == 0xaaaaaaaa && Words[15] == 0xaaaaaaaa);
        if (Index == 7 || Index == 8 || Index == 10 || Index == 11)
            HOST_CHECK(Status == STATUS_NOT_SUPPORTED);
    }
}

static VOID
Prepare(ULONG Level, ULONG First, ULONG Count)
{
    const ULONG Shifts[] = {12, 21, 30};
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update = &Args.UpdatePageTable;
    RtlZeroMemory(&Args, sizeof(Args));
    RtlZeroMemory(Entries, sizeof(Entries));
    RtlFillMemory(Words, sizeof(Words), 0xaa);
    Args.Operation = DXGK_OPERATION_UPDATE_PAGE_TABLE;
    Args.pDmaBuffer = Words;
    Args.DmaSize = sizeof(Words);
    Update->PageTableLevel = Level;
    Update->UpdateMode = DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;
    Update->PageTableAddress.GpuPhysical.SegmentId = 1;
    Update->PageTableAddress.GpuPhysical.SegmentOffset = 0x3000;
    Update->StartIndex = First;
    Update->NumPageTableEntries = Count;
    Update->FirstPteVirtualAddress = (ULONGLONG)First << Shifts[Level];
    Update->pPageTableEntries = Entries;
}

static VOID
PrepareCpu(ULONG Level, ULONG First, ULONG Count)
{
    Prepare(Level, First, Count);
    Args.UpdatePageTable.UpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
    Args.UpdatePageTable.PageTableAddress.CpuVirtual = CpuTable;
    RtlFillMemory(CpuTable, sizeof(CpuTable), 0xcc);
}

static VOID
CheckBootstrap(VOID)
{
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update = &Args.UpdatePageTable;
    DXGK_PTE Zero = {0};
    ULONG Index;

    PrepareCpu(2, 0, 1024);
    Update->pPageTableEntries = &Zero;
    Update->Flags.Repeat = Update->Flags.InitialUpdate = TRUE;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS);
    HOST_CHECK(Args.pDmaBuffer == Words && Args.DmaSize == sizeof(Words) && !Args.MultipassOffset);
    HOST_CHECK(Words[0] == 0xaaaaaaaa && !CpuTable[0] && !CpuTable[511] && !CpuTable[512] && !CpuTable[1023]);
    HOST_CHECK(CpuTable[1024] == 0xccccccccccccccccULL);

    PrepareCpu(2, 1023, 1);
    Args.pDmaBuffer = NULL;
    Args.DmaSize = 0;
    Entries[0].Valid = Entries[0].Segment = TRUE;
    Entries[0].PageTableAddress = 5;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && !Args.pDmaBuffer);
    HOST_CHECK(CpuTable[1023] == Adapter.Segment.DcAddress + 0x5001 && CpuTable[1022] == CpuTable[1024]);

    PrepareCpu(1, 0, 3);
    Update->hProcess = &Adapter;
    for (Index = 0; Index < 3; ++Index)
    {
        Entries[Index].Valid = Entries[Index].Segment = TRUE;
        Entries[Index].PageTableAddress = Index + 6;
    }
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS);
    HOST_CHECK(CpuTable[0] == Adapter.Segment.DcAddress + 0x6001 && CpuTable[2] == Adapter.Segment.DcAddress + 0x8001);

    PrepareCpu(0, 16, 496);
    Update->hProcess = &Adapter;
    for (Index = 0; Index < 496; ++Index)
    {
        Entries[Index].Valid = TRUE;
        Entries[Index].PageAddress = (Index < 256 ? 0x100000 : 0x200000) + Index;
    }
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Args.pDmaBuffer == Words && Words[0] == 0xaaaaaaaa);
    HOST_CHECK(CpuTable[15] == 0xccccccccccccccccULL && CpuTable[512] == CpuTable[15]);
    HOST_CHECK(CpuTable[16] == 0x100000009ULL && CpuTable[271] == 0x1000ff009ULL && CpuTable[272] == 0x200100009ULL);
    HOST_CHECK(CpuTable[511] == 0x2001ef009ULL);

    PrepareCpu(0, 0, 3);
    Update->FirstPteVirtualAddress = 1u << 21;
    Entries[0].Valid = Entries[0].ReadOnly = TRUE;
    Entries[0].PageAddress = (1ULL << 28) - 1;
    Entries[2].Valid = Entries[2].Segment = TRUE;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS);
    HOST_CHECK(CpuTable[0] == 0xfffffff001ULL && !CpuTable[1] && CpuTable[2] == Adapter.Segment.DcAddress + 9);
    Adapter.DmaBits = 32;
    Entries[0].PageAddress = 0xfffff;
    Update->Flags.Repeat = TRUE;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS);
    HOST_CHECK(CpuTable[0] == 0xfffff001 && CpuTable[1] == CpuTable[0] && CpuTable[2] == CpuTable[0]);
    Adapter.DmaBits = 40;
}

static VOID
CheckBootstrapRejection(VOID)
{
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update = &Args.UpdatePageTable;
    for (ULONG Index = 0; Index < 19; ++Index)
    {
        PrepareCpu(0, 0, 2);
        Entries[0].Valid = Entries[1].Valid = TRUE;
        Entries[0].PageAddress = 0x1234;
        Entries[1].PageAddress = 0x1235;
        switch (Index)
        {
            case 0: Update->PageTableAddress.CpuVirtual = NULL; break;
            case 1: Update->PageTableAddress.CpuVirtual = (PVOID)(ULONG_PTR)4096; break;
            case 2: Update->PageTableAddress.CpuVirtual = (PUCHAR)CpuTable + 1; break;
            case 3: Update->pPageTableEntries = (DXGK_PTE *)CpuTable; break;
            case 4: Args.pDmaBuffer = CpuTable; break;
            case 5: Args.MultipassOffset = 1; break;
            case 6: Update->PageTableLevel = 1; break;
            case 7: Entries[1].PageAddress = 1ULL << 28; break;
            case 8: Adapter.DmaBits = 32; Entries[1].PageAddress = 1ULL << 20; break;
            case 9: Adapter.DmaBits = 64; break;
            case 10: Update->hAllocation = &Adapter; break;
            case 11: Entries[1].CacheCoherent = TRUE; break;
            case 12: Update->Flags.Use64KBPages = TRUE; break;
            case 13: Entries[1].Segment = 2; break;
            case 14: Entries[1].PageAddress = 0; break;
            case 15: Update->AllocationOffsetInBytes = 4096; break;
            case 16: Update->PageTableAddress.CpuVirtual = (PVOID)(MAXULONG_PTR - 4095); break;
            case 17: Update->pPageTableEntries = (DXGK_PTE *)(ULONG_PTR)4096; break;
            case 18: Update->UpdateMode = DXGK_PAGETABLEUPDATE_GPU_VIRTUAL; break;
        }
        HOST_CHECK(!NT_SUCCESS(Build(&Adapter, &Args)) && CpuTable[0] == 0xccccccccccccccccULL &&
                   CpuTable[1] == CpuTable[0] && Words[0] == 0xaaaaaaaa);
        Adapter.DmaBits = 40;
    }
    Prepare(0, 0, 1);
    Entries[0].Valid = TRUE;
    Entries[0].PageAddress = 0x1234;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_GRAPHICS_INVALID_ALLOCATION_USAGE && Words[0] == 0xaaaaaaaa);
    Args.pDmaBuffer = NULL;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_INVALID_PARAMETER);
}

static VOID
CheckPacketLengths(VOID)
{
    for (ULONG Count = 1; Count <= 16; ++Count)
    {
        ULONG Used = (Count * 9 + 7) & ~7u;
        Prepare(0, 0, Count);
        for (ULONG Index = 0; Index < Count; ++Index)
        {
            Entries[Index].Valid = Entries[Index].Segment = TRUE;
            Entries[Index].PageAddress = 2 * Index;
        }
        Args.DmaSize = Used * sizeof(ULONG);
        HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Args.pDmaBuffer == Words + Used);
        HOST_CHECK(Used >= 16 && !(Used & 7) && Words[Used] == 0xaaaaaaaa);
        for (ULONG Index = Count * 9; Index < Used; ++Index)
            HOST_CHECK(Words[Index] == 0x80);
    }
}

static VOID
CheckPackets(VOID)
{
    ULONG Base = (ULONG)Adapter.Segment.DcAddress;
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update = &Args.UpdatePageTable;

    Prepare(2, 0, 1024);
    Update->Flags.Repeat = Update->Flags.InitialUpdate = TRUE;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Args.pDmaBuffer == Words + 16);
    HOST_CHECK(Words[0] == 0x070800c0 && Words[1] == 0x10800 && !Words[2] && !Words[3]);
    HOST_CHECK(Words[4] == Base + 0x3000 && Words[5] == 0x30000 && Words[7] == 8192);
    HOST_CHECK(Words[15] == 0x80 && Words[16] == 0xaaaaaaaa);
    Prepare(2, 1023, 1);
    Entries[0].Valid = Entries[0].Segment = 1;
    Entries[0].PageTableAddress = 47;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Words[0] == 0x170801c0);
    HOST_CHECK(Words[2] == Base + 0x2f001 && Words[3] == 0x30000 && Words[4] == Base + 0x4ff8);
    Prepare(0, 4, 508);
    Update->hAllocation = &Adapter;
    Update->AllocationOffsetInBytes = 0x8000;
    Update->FirstPteVirtualAddress += 1ULL << 39;
    for (ULONG Index = 0; Index < 508; ++Index)
    {
        Entries[Index].Valid = Entries[Index].Segment = 1;
        Entries[Index].PageAddress = 0x100 + Index;
        Entries[Index].ReadOnly = Index < 256;
    }
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Args.pDmaBuffer == Words + 24);
    HOST_CHECK(Words[0] == 0x170801c0 && Words[1] == 0x10100 && Words[2] == Base + 0x100001);
    HOST_CHECK(Words[3] == 0x30000 && Words[4] == Base + 0x3020 && Words[5] == 0x30000);
    HOST_CHECK(Words[7] == 2048 && !Words[8] && Words[9] == Words[0]);
    HOST_CHECK(Words[10] == 0x100fc && Words[11] == Base + 0x200009 && Words[13] == Base + 0x3820);
    HOST_CHECK(Words[23] == 0x80 && Words[24] == 0xaaaaaaaa);
    Prepare(0, 511, 1);
    Update->PageTableAddress.GpuPhysical.SegmentOffset = Adapter.Segment.Cpu.Length - 4096;
    Entries[0].Valid = Entries[0].Segment = TRUE;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_SUCCESS && Words[2] == Base + 9);
    HOST_CHECK(Words[4] == Base + Adapter.Segment.Cpu.Length - 8 && Words[7] == 8);
    Prepare(1, 0, 3);
    Entries[0].Valid = Entries[0].Segment = 1;
    Entries[0].PageTableAddress = 0x100;
    Update->Flags.Repeat = TRUE;
    Args.DmaSize = 63;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    HOST_CHECK(!Args.MultipassOffset && Args.pDmaBuffer == Words && Words[0] == 0xaaaaaaaa);
    Args.DmaSize = 64;
    for (ULONG Index = 0; Index < 3; ++Index)
    {
        NTSTATUS Status = Build(&Adapter, &Args);
        ULONG *Packet = Words + Index * 16;
        HOST_CHECK(Status == (Index == 2 ? STATUS_SUCCESS : STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER));
        HOST_CHECK(Args.MultipassOffset == (Index + 1) % 3 && Args.pDmaBuffer == Packet + 16);
        HOST_CHECK(Packet[1] == 0x10001 && Packet[2] == Base + 0x100001);
        HOST_CHECK(Packet[4] == Base + 0x3000 + Index * 8 && Packet[15] == 0x80 && Packet[16] == 0xaaaaaaaa);
    }
}

static VOID
CheckRejection(VOID)
{
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update = &Args.UpdatePageTable;
    for (ULONG Index = 0; Index < 24; ++Index)
    {
        Prepare(0, 510, 2);
        Entries[1].Valid = Entries[1].Segment = 1;
        Entries[1].PageAddress = 512;
        switch (Index)
        {
            case 0: Update->PageTableLevel = 3; break;
            case 1: Update->PageTableAddress.GpuPhysical.SegmentId = 0; break;
            case 2: Update->PageTableAddress.GpuPhysical.SegmentOffset = Adapter.Segment.Cpu.Length; break;
            case 3: Update->PageTableAddress.GpuPhysical.SegmentOffset++; break;
            case 4: Update->NumPageTableEntries = 3; break;
            case 5: Update->FirstPteVirtualAddress += 4096; break;
            case 6: Entries[1].Segment = 0; break;
            case 7: Entries[1].Zero = 1; break;
            case 8: Entries[1].PageAddress = Adapter.Segment.Cpu.Length / 4096; break;
            case 9: Entries[1].PageAddress = MAXULONGLONG; break;
            case 10: Update->Flags.Use64KBPages = 1; break;
            case 11: Update->UpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL; break;
            case 12: Update->pPageTableEntries = NULL; break;
            case 13: Adapter.GpuPageBytes = 16384; break;
            case 14: Args.MultipassOffset = 2; break;
            case 15: Update->Flags.NotifyEviction = TRUE; break;
            case 16: Update->Flags.Reserved = 1; break;
            case 17: Update->DriverProtection = 1; break;
            case 18: Update->Reserved0 = 1; break;
            case 19: Update->pPageTableEntries64KB = Entries; break;
            case 20: Entries[1].PageTablePageSize = DXGK_PTE_PAGE_TABLE_PAGE_64KB; break;
            case 21: Update->PageTableAddress.GpuPhysical.SegmentOffset = Adapter.Segment.DcAddress; break;
            case 22: Entries[1].PageAddress = Adapter.Segment.DcAddress >> 12; break;
            case 23: Entries[1].NoExecute = TRUE; break;
        }
        HOST_CHECK(!NT_SUCCESS(Build(&Adapter, &Args)) && Args.pDmaBuffer == Words && Words[0] == 0xaaaaaaaa);
        Adapter.GpuPageBytes = 4096;
    }
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM3_1)
    Prepare(0, 0, 1);
    Update->Flags.NativeFence = TRUE;
    HOST_CHECK(!NT_SUCCESS(Build(&Adapter, &Args)) && Args.pDmaBuffer == Words && Words[0] == 0xaaaaaaaa);
#endif
    Prepare(2, 0, 1);
    Update->PageTableAddress.GpuPhysical.SegmentOffset = Adapter.Segment.Cpu.Length - 4096;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_INVALID_PARAMETER && Words[0] == 0xaaaaaaaa);
    Prepare(0, 0, 2);
    Args.pDmaBuffer = Entries;
    Args.DmaSize = sizeof(Entries);
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_INVALID_PARAMETER && !Entries[0].Flags);
    Prepare(0, 0, 1);
    HostIrql = APC_LEVEL;
    HOST_CHECK(Build(&Adapter, &Args) == STATUS_INVALID_DEVICE_STATE && Words[0] == 0xaaaaaaaa);
    HostIrql = PASSIVE_LEVEL;
}

int main(void)
{
    LG110_RESOURCES *Resources = &Adapter.Resources;
    PVOID SavedSystemStart = MmSystemRangeStart;
    Adapter.DeviceHandle = Resources;
    Resources->Bar0.Base.QuadPart = 0xe481116d000LL;
    Resources->Bar0.Length = 256;
    Resources->Bar4.Base.QuadPart = 0xe4811100000LL;
    Resources->Bar4.Length = 65536;
    Resources->Vram.Base.QuadPart = 0xe4800000000LL;
    Resources->Vram.Length = 256u << 20;
    Adapter.Gop = Resources->Vram;
    Adapter.Gop.Length = 8u << 20;
    HOST_CHECK(Lg110FindVram(Resources, &Adapter.Gop, NULL, 0, 64u << 20, 16384, &Adapter.Segment) == STATUS_SUCCESS);
    Adapter.GpuPageBytes = 4096;
    Adapter.DmaBits = 40;
    MmSystemRangeStart = (PVOID)(ULONG_PTR)0x10000;
    CheckSystem(FALSE);
    CheckSystem(TRUE);
    CheckWindowCopy(FALSE);
    CheckWindowCopy(TRUE);
    CheckWindowPasses();
    CheckWindowRejection();
    CheckWindowAppend();
    CheckBootstrap();
    CheckBootstrapRejection();
    MmSystemRangeStart = SavedSystemStart;
    CheckPacketLengths();
    CheckPackets();
    CheckRejection();
    CheckLocal();
    CheckLocalPasses(FALSE);
    CheckLocalPasses(TRUE);
    CheckLocalRejection();
    return HOST_CHECK_DONE();
}
