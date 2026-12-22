/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise VidMm notification, page-table readback and captured XDMA authorization
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../render.h"
#include "../../../../dll/directx/lg110/lg110_packets.h"
#include "../../../../dll/directx/lg110/texture.h"
#include <hostrt.h>

#define IB_VA 0x100000ULL
#define DST_VA 0x3ffff000ULL
#define SRC_VA 0x200000000ULL
#define IB_OFFSET 0x40000u
#define DST_OFFSET 0x100000u
#define SRC_OFFSET 0x900000u
#define IMAGE_BYTES 8306688u

static LG110_RENDER Render;
static DRIVER_INITIALIZATION_DATA Ddi;
#define State Render.Residency
static LG110_COPY_ADAPTER Adapter;
#define SYSTEM_ROOT 0x30000u
#define SYSTEM_VA 0x100000000ULL
#define SYSTEM_PA 0x300000000ULL
static DECLSPEC_ALIGN(4096) ULONG PagingWords[1024];
static DECLSPEC_ALIGN(4096) ULONGLONG Vram[(28u << 20) / 8];
static LG110_COPY_SUBMISSION Copy;
static LG110_COPY_RESULT Result;
static HANDLE MapProcess = &Copy;
static DXGK_ALLOCATIONINFO Infos[5];
static ULONG Calls;
static uint32_t *Ib;
static ULONG NextTable = 8192;

static NTSTATUS
Run(PVOID Context, const LG110_XDMA_REQUEST *Request, LG110_COPY_RESULT *Completion)
{
    HOST_CHECK(Context == &Calls && Completion == &Result);
    HOST_CHECK(Request->Destination.Mapping->Backing == Infos[1].hAllocation);
    HOST_CHECK(Request->Ib.Mapping->Backing == Infos[0].hAllocation);
    HOST_CHECK(Request->Bytes == 8294400);
    HOST_CHECK(Request->Destination.Mapping->GpuVa == DST_VA);
    if (Request->Operation == Lg110XdmaCopy)
        HOST_CHECK(Request->Source.Mapping->Backing == Infos[2].hAllocation);
    else
        HOST_CHECK(Request->Operation == Lg110XdmaFill && Request->Pattern == 0xff236781);
    ++Calls;
    return STATUS_SUCCESS;
}

static NTSTATUS
Notify(ULONG Slot, ULONG Offset, BOOLEAN Resident)
{
    DXGKARG_BUILDPAGINGBUFFER Args = {0};
    Args.Operation = DXGK_OPERATION_NOTIFY_RESIDENCY;
    Args.NotifyResidency.hAllocation = Infos[Slot].hAllocation;
    Args.NotifyResidency.Resident = Resident;
    Args.NotifyResidency.PhysicalAddress.SegmentId = Resident;
    Args.NotifyResidency.PhysicalAddress.SegmentOffset = Offset;
    return Ddi.DxgkDdiBuildPagingBuffer(&Render, &Args);
}

static PULONGLONG
Leaf(ULONGLONG Va)
{
    PULONGLONG Table = Vram;
    for (ULONG Shift = 30; Shift > 12; Shift -= 9)
    {
        PULONGLONG Entry = Table + ((Va >> Shift) & (Shift == 30 ? 1023 : 511));
        if (!*Entry)
        {
            HOST_CHECK(NextTable < IB_OFFSET);
            *Entry = Adapter.Segment.DcAddress + NextTable + 1;
            NextTable += 4096;
        }
        Table = Vram + (SIZE_T)((*Entry - 1 - Adapter.Segment.DcAddress) / 8);
    }
    return Table;
}

static NTSTATUS
Map(ULONG Slot, ULONGLONG Va, ULONG Offset, ULONG Start, ULONG Count, BOOLEAN Write, BOOLEAN Valid)
{
    DXGK_PTE Entries[512] = {0};
    ULONG Words[16];
    while (Count)
    {
        DXGKARG_BUILDPAGINGBUFFER Args = {0};
        DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update = &Args.UpdatePageTable;
        ULONG First = (ULONG)(Va >> 12) & 511, Pages = min(Count, 512 - First);
        PULONGLONG Table = Leaf(Va);
        NTSTATUS Status;
        Args.Operation = DXGK_OPERATION_UPDATE_PAGE_TABLE;
        Args.pDmaBuffer = Words;
        Args.DmaSize = sizeof(Words);
        Update->hProcess = MapProcess;
        Update->hAllocation = Valid ? Infos[Slot].hAllocation : NULL;
        Update->PageTableAddress.GpuPhysical.SegmentId = 1;
        Update->PageTableAddress.GpuPhysical.SegmentOffset = (Table - Vram) * 8;
        Update->FirstPteVirtualAddress = Va;
        Update->AllocationOffsetInBytes = Start;
        Update->UpdateMode = DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;
        Update->StartIndex = First;
        Update->pPageTableEntries = Entries;
        Update->NumPageTableEntries = Pages;
        for (ULONG Index = 0; Index < Pages && Valid; ++Index)
        {
            Entries[Index].Valid = Entries[Index].Segment = 1;
            Entries[Index].ReadOnly = !Write;
            Entries[Index].PageAddress = (Offset + Start) / 4096 + Index;
        }
        Status = Ddi.DxgkDdiBuildPagingBuffer(&Render, &Args);
        if (Status != STATUS_SUCCESS)
        {
            HOST_CHECK(Args.pDmaBuffer == Words && !Args.MultipassOffset);
            return Status;
        }
        HOST_CHECK(Args.pDmaBuffer == Words + 16);
        for (ULONG Index = 0; Index < Pages; ++Index)
            Table[First + Index] = Valid ? Adapter.Segment.DcAddress + Offset + Start + Index * 4096 + (Write ? 9 : 1) : 0;
        Count -= Pages;
        Va += Pages * 4096;
        Start += Pages * 4096;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
Flush(ULONG Offset)
{
    DXGKARG_BUILDPAGINGBUFFER Args = {0};
    Args.Operation = DXGK_OPERATION_FLUSH_TLB;
    Args.FlushTlb.hProcess = MapProcess;
    Args.FlushTlb.RootPageTableAddress.SegmentId = 1;
    Args.FlushTlb.RootPageTableAddress.SegmentOffset = Offset;
    return Ddi.DxgkDdiBuildPagingBuffer(&Render, &Args);
}

static LG110_COPY_QUEUE Queue;
#define TARGET_VA 0x300000000ULL
#define TARGET_OFFSET 0x1200000u
#define TARGET_BYTES (8192u * 1080u)
static LG110_XDMA_RING Ring, Graphics;
static ULONG GraphicsBuffer[512], GraphicsFence[3], GraphicsIb[16], GraphicsWptr;
static ULONG Buffer[512], SystemIb[16], Fence[3], Wptr, Faults, Completions, Dpcs;
static ULONGLONG Private[(1u << 20) / 8];
static BOOLEAN DropFlush;
static ULONG PagingDma[LG110_PAGING_DMA_BYTES / 4];
static ULONGLONG PagingTables[LG110_PAGING_TABLE_BYTES / 8];

PHYSICAL_ADDRESS NTAPI
MmGetPhysicalAddress(PVOID Address)
{
    PHYSICAL_ADDRESS Physical;
    HOST_CHECK(Address == PagingWords);
    Physical.QuadPart = SYSTEM_PA;
    return Physical;
}

static NTSTATUS NTAPI
Read32(PVOID Owner, ULONG Offset, PULONG Value)
{
    if (Offset == 0x24)
    {
        *Value = GraphicsWptr;
        return STATUS_SUCCESS;
    }
    HOST_CHECK(Owner == &Queue && Offset == 0x38);
    *Value = Wptr;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
Write32(PVOID Owner, ULONG Offset, ULONG Value)
{
    const ULONG *Block = Buffer + Wptr;
    const ULONG *Words = (const ULONG *)(Private + 14 * 512);
    ULONGLONG Base = Queue.Scratch.DcAddress;
    if (Offset == 0x24)
    {
        ULONG_PTR CodeOffset = (ULONG_PTR)(Private[3 * 512 + 256] - Base - 1);
        Block = GraphicsBuffer + GraphicsWptr;
        HOST_CHECK(Owner == &Queue && Value == (GraphicsWptr + 32) % RTL_NUMBER_OF(GraphicsBuffer));
        HOST_CHECK(Block[0] == 0x3008a && !Block[1] && Block[2] == 2 && Block[3] == 5);
        HOST_CHECK(Block[18] == IB_VA && !Block[19] && Block[20] == (0x2000000 | LG110_DRAW_WORDS));
        HOST_CHECK(Private[5 * 512] == Adapter.Segment.DcAddress + TARGET_OFFSET + 9);
        HOST_CHECK(!(CodeOffset % LG110_CODE_PAGE) && CodeOffset <= sizeof(Private) - LG110_DRAW_STORAGE);
        if (CodeOffset <= sizeof(Private) - LG110_DRAW_STORAGE)
        {
            Words = (const ULONG *)((PUCHAR)Private + CodeOffset);
            HOST_CHECK(Words[54] == 0x40000000 && Words[55] == 0xc60000 && Ib[55] == 0xc60003);
            HOST_CHECK(Words[74] == IB_VA + LG110_CODE_PAGE && Words[98] == IB_VA + 2 * LG110_CODE_PAGE);
            HOST_CHECK(Words[53] == (1080u << 16 | 1920) && Words[42] == (2048u << 16));
            if (Ib[44] == 0x78622551u)
            {
                static uint32_t Expected[LG110_DRAW_STORAGE / 4];
                HOST_CHECK(Adapter.InverseBlendReady == TRUE && Words[44] == 0x78622551u);
                RtlCopyMemory(Expected, Ib, sizeof(Expected));
                Expected[54] = 0x40000000;
                Expected[55] = 0xc60000;
                if (Ib[96] == 0x1820)
                {
                    Expected[LG110_TEXTURE_IMAGE_OFFSET / 4] = 0x80000000;
                    Expected[LG110_TEXTURE_IMAGE_OFFSET / 4 + 1] = 0x00a00000;
                    HOST_CHECK(Private[11 * 512] == Adapter.Segment.DcAddress + SRC_OFFSET + 1);
                }
                HOST_CHECK(RtlEqualMemory(Words, Expected, sizeof(Expected)));
            }
            else if (Words[LG110_WINDOW_DATA_OFFSET / 4] == LG110_WINDOW_BORDER)
            {
                HOST_CHECK(!Words[LG110_TEXTURE_IMAGE_OFFSET / 4] && !Words[LG110_TEXTURE_SAMPLER_OFFSET / 4]);
                HOST_CHECK(RtlEqualMemory(Words + 4096, Ib + 4096, LG110_DRAW_STORAGE - LG110_CODE_PAGE));
            }
            else if (Words[LG110_WINDOW_DATA_OFFSET / 4])
            {
                HOST_CHECK(Words[LG110_TEXTURE_IMAGE_OFFSET / 4] == 0x80000000);
                ULONG Mode = Words[LG110_WINDOW_DATA_OFFSET / 4];
                if (Mode == LG110_WINDOW_SHADOW)
                {
                    HOST_CHECK(Words[LG110_TEXTURE_IMAGE_OFFSET / 4 + 1] == 0x1cb00000);
                    HOST_CHECK(Words[LG110_TEXTURE_IMAGE_OFFSET / 4 + 4] == 0x200001);
                }
                else if (Mode == LG110_WINDOW_VISUAL && Ib[LG110_TEXTURE_IMAGE_OFFSET / 4 + 1] == 0x00a00004)
                {
                    const ULONG Image = LG110_TEXTURE_IMAGE_OFFSET / 4;
                    HOST_CHECK(!Ib[Image] && Words[Image + 1] == 0x00a00000 && Words[Image + 3] == 0x9000032e);
                    HOST_CHECK(Private[11 * 512] == Adapter.Segment.DcAddress + 0x1100000 + 1);
                    HOST_CHECK(RtlEqualMemory(Words + Image + 2, Ib + Image + 2, 6 * sizeof(ULONG)));
                }
                else if (Mode == LG110_WINDOW_KAWASE || Mode == LG110_WINDOW_BACKDROP || Mode == LG110_WINDOW_VISUAL)
                {
                    const ULONG Image = LG110_TEXTURE_IMAGE_OFFSET / 4;
                    HOST_CHECK(Ib[Image] == (ULONG)SRC_VA && Ib[Image + 1] == 0x00a00002);
                    HOST_CHECK(Words[Image + 1] == 0x00a00000 && Private[11 * 512] == Adapter.Segment.DcAddress + SRC_OFFSET + 1);
                    HOST_CHECK(RtlEqualMemory(Words + Image + 2, Ib + Image + 2, LG110_WINDOW_DATA_OFFSET - LG110_TEXTURE_IMAGE_OFFSET - 8));
                    HOST_CHECK(Words[44] == Ib[44] && Words[97] == Ib[97] && RtlEqualMemory(Words + 87, Ib + 87, 16));
                    if (Mode == LG110_WINDOW_KAWASE)
                        HOST_CHECK(RtlEqualMemory(Words + LG110_KAWASE_DATA_OFFSET / 4,
                                                  Ib + LG110_KAWASE_DATA_OFFSET / 4, sizeof(LG110_FILTER_KERNEL)));
                }
                else
                    HOST_CHECK(Mode == (GraphicsWptr == 416 ? LG110_WINDOW_PROGRESSIVE : LG110_WINDOW_STRAIGHT));
                HOST_CHECK(RtlEqualMemory(Words + 4096, Ib + 4096, 2 * LG110_CODE_PAGE));
                HOST_CHECK(RtlEqualMemory(Words + LG110_WINDOW_DATA_OFFSET / 4,
                                          Ib + LG110_WINDOW_DATA_OFFSET / 4, sizeof(LG110_WINDOW_DATA)));
            }
            else if (GraphicsWptr >= 32 && GraphicsWptr <= 320)
            {
                const ULONG *Descriptor = Words + LG110_TEXTURE_IMAGE_OFFSET / 4;
                HOST_CHECK(Words[87] == (GraphicsWptr == 128 ? 0xc1200000 : 0x3e000001));
                HOST_CHECK(Descriptor[0] == 0x80000000 && Descriptor[1] == 0x00a00000);
                const ULONG AlphaWord[] = {34, 51, 58, 71, 141, 61, 85, 85, 34, 60};
                HOST_CHECK(Descriptor[3] == 0x90000f2e && Words[8192 + AlphaWord[GraphicsWptr / 32 - 1]] == 0x3ec00000);
                if (GraphicsWptr == 64)
                    HOST_CHECK(Words[8192 + 12] == 0x3e800000 && Words[8192 + 22] == 0x3ec00000);
                if (GraphicsWptr == 96)
                    HOST_CHECK(Words[8192 + 23] == 0xe8101009 && Words[8192 + 57] == 0xd801ff04);
                HOST_CHECK(Private[11 * 512] == Adapter.Segment.DcAddress + SRC_OFFSET + 1);
                HOST_CHECK(Words[44] == 0x7cc22611 && Words[LG110_TEXTURE_SAMPLER_OFFSET / 4 + 2] == 0x20500000);
                HOST_CHECK(RtlEqualMemory(Words + 4096, Ib + 4096, 2 * LG110_CODE_PAGE));
            }
            else
            {
                HOST_CHECK(RtlEqualMemory(Words + 4096, Ib + 4096, LG110_DRAW_STORAGE - LG110_CODE_PAGE));
                HOST_CHECK(Words[44] == Ib[44] && RtlEqualMemory(Words + 87, Ib + 87, 16));
            }
        }
        GraphicsWptr = Value;
        GraphicsFence[2] = Block[16];
        GraphicsFence[0] = Block[24];
        return STATUS_SUCCESS;
    }
    HOST_CHECK(Owner == &Queue && Offset == 0x38 && Value == Wptr + 32);
    if (!Wptr)
    {
        HOST_CHECK(Block[0] == 0x3008a && Block[1] == 4 && Block[2] == 3 && Block[3] == 3);
        HOST_CHECK(Block[6] == (ULONG)Base && Block[9] == 0x10000);
        HOST_CHECK(Block[18] == IB_VA && !Block[19] && Block[20] == 0x3000020);
        HOST_CHECK(Private[3 * 512 + 256] == 0x80000001 && !Private[3 * 512 + 257]);
        HOST_CHECK(RtlEqualMemory(PagingDma, PagingWords, 128));
        HOST_CHECK(PagingWords[0] == 0x170801c0 && PagingWords[16] == 0x070800c0);
        HOST_CHECK(PagingWords[4] == (ULONG)Adapter.Segment.DcAddress + (Leaf(DST_VA) + 511 - Vram) * 8);
        Leaf(DST_VA)[511] = PagingWords[2] | ((ULONGLONG)(PagingWords[3] & 0x1ffff) << 32);
    }
    else
    {
        HOST_CHECK(Block[0] == 0x3008a && Block[1] == 4 && Block[2] == 2 && Block[3] == 5);
        HOST_CHECK(Block[6] == (ULONG)Base && Block[9] == 0x10000);
        HOST_CHECK(Block[18] == IB_VA && !Block[19] && Block[20] == 0x2000018);
        HOST_CHECK(Private[0] == Base + 8193 && Private[3 * 512 + 256] == Base + 14 * 4096 + 1);
        HOST_CHECK(Private[5 * 512] == Adapter.Segment.DcAddress + DST_OFFSET + 9);
        HOST_CHECK(Private[10 * 512] == Adapter.Segment.DcAddress + SRC_OFFSET + 1);
        HOST_CHECK(Words[0] == 0x010801c0 && Words[2] == 0x80000000 && Words[4] == 0x40000000);
        HOST_CHECK(Ib[2] == 0 && Ib[3] == 2 && Ib[4] == 0x3ffff000);
    }
    HOST_CHECK(!KeReadStateMutex(Queue.EngineMutex) && !KeReadStateMutex(&State.Mutex));
    Wptr = Value;
    if (!DropFlush)
        Fence[2] = Block[16];
    Fence[0] = Block[24];
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
Delay(PVOID Owner, ULONG Us)
{
    HOST_CHECK(Owner == &Queue && Us == 5);
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS
CheckInterrupts(PVOID Owner)
{
    HOST_CHECK(Owner == &Queue);
    return STATUS_SUCCESS;
}

static VOID
Quiesce(PVOID Owner)
{
    HOST_CHECK(Owner == &Queue && Ring.Phase == Lg110RingDraining);
    ++Faults;
    Ring.Phase = Lg110RingStopped;
}

static NTSTATUS APIENTRY
Synchronize(HANDLE Handle, PKSYNCHRONIZE_ROUTINE Routine, PVOID Data, ULONG Message, PBOOLEAN Delivered)
{
    HOST_CHECK(Handle == &Queue && Message == 0);
    HostIrql = DISPATCH_LEVEL + 1;
    *Delivered = Routine(Data);
    HostIrql = PASSIVE_LEVEL;
    return STATUS_SUCCESS;
}

static VOID APIENTRY
Complete(HANDLE Handle, IN_CONST_PDXGKARGCB_NOTIFY_INTERRUPT_DATA Event)
{
    HOST_CHECK(Handle == &Queue && Event->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED);
    HOST_CHECK(Event->DmaCompleted.SubmissionFenceId == 70 + Completions);
    if (Completions >= 2)
        HOST_CHECK(GraphicsFence[0] == Graphics.Sequence && GraphicsFence[2] == GraphicsFence[0]);
    else
        HOST_CHECK(Fence[0] == 1 + Completions && Fence[2] == Fence[0]);
    ++Completions;
}

static BOOLEAN APIENTRY
QueueDpc(HANDLE Handle)
{
    HOST_CHECK(Handle == &Queue && Completions == Dpcs + 1);
    return TRUE;
}

static VOID APIENTRY
NotifyDpc(HANDLE Handle)
{
    HOST_CHECK(Handle == &Queue && HostIrql == DISPATCH_LEVEL);
    ++Dpcs;
}

static PVOID APIENTRY
GetHandleData(const DXGKARGCB_GETHANDLEDATA *Request)
{
    HOST_CHECK(Request->Type == DXGK_HANDLE_ALLOCATION);
    return Request->hObject == 71 ? Infos[0].hAllocation : NULL;
}

typedef struct _PAGING_TRANSFER_TEST
{
    LG110_XDMA_RING Ring;
    ULONG Buffer[LG110_XDMA_RING_WORDS], Fence[3], Wptr;
    PUCHAR SystemData;
    UCHAR Local[88];
    BOOLEAN ToSystem, DropFlush;
} PAGING_TRANSFER_TEST;

static BOOLEAN
TransferBytesEqual(const UCHAR *Data, ULONG Bytes, UCHAR Pattern)
{
    for (ULONG i = 0; i < Bytes; ++i)
        if (Data[i] != Pattern)
            return FALSE;
    return TRUE;
}

static NTSTATUS NTAPI
ReadTransferWptr(PVOID Owner, ULONG Offset, PULONG Value)
{
    PAGING_TRANSFER_TEST *Test = Owner;
    HOST_CHECK(Offset == 0x38);
    *Value = Test->Wptr;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
WriteTransferWptr(PVOID Owner, ULONG Offset, ULONG Value)
{
    PAGING_TRANSFER_TEST *Test = Owner;
    const ULONG *Block = Test->Buffer + Test->Wptr;
    const ULONGLONG *Window = Private + 4ULL * 512;
    PUCHAR Common = Render.PagingDma.Cpu + LG110_PAGING_IB_BYTES;
    ULONG System = Test->ToSystem ? 4 : 2, Local = Test->ToSystem ? 2 : 4;
    ULONGLONG Pte = Test->ToSystem ? 0x80100009 : 0x80100001;

    HOST_CHECK(Offset == 0x38 && Value == Test->Wptr + 32);
    HOST_CHECK(Block[2] == 3 && Block[3] == 3 && Block[6] == (ULONG)Queue.Scratch.DcAddress);
    HOST_CHECK(Block[18] == IB_VA && !Block[19] && Block[20] == 0x3000010);
    HOST_CHECK(Private[3 * 512 + 256] == 0x80000001);
    HOST_CHECK(Window[0] == Pte && Window[1] == Pte + 4096 && !Window[2]);
    HOST_CHECK(RtlEqualMemory(PagingDma, PagingWords, 64));
    HOST_CHECK(PagingDma[0] == 0x010801c0 && PagingDma[1] == 0x1000b && PagingDma[15] == 0x80);
    HOST_CHECK(PagingDma[System] == LG110_PAGING_WINDOW_VA + 4072 && !PagingDma[System + 1]);
    HOST_CHECK(PagingDma[Local] == (ULONG)Adapter.Segment.DcAddress + DST_OFFSET && PagingDma[Local + 1] == 0x30000);
    HOST_CHECK(PagingDma[6] == sizeof(Test->Local) && PagingDma[7] == sizeof(Test->Local));
    HOST_CHECK(TransferBytesEqual(Common, 4072, 0xa5));
    HOST_CHECK(TransferBytesEqual(Common + 4160, 8192 - 4160, 0xa5));
    if (Test->ToSystem)
        RtlCopyMemory(Common + 4072, Test->Local, sizeof(Test->Local));
    else
        RtlCopyMemory(Test->Local, Common + 4072, sizeof(Test->Local));
    Test->Wptr = Value;
    if (!Test->DropFlush)
        Test->Fence[2] = Block[16];
    Test->Fence[0] = Block[24];
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
TransferTimeout(PVOID Owner, ULONG Us)
{
    PAGING_TRANSFER_TEST *Test = Owner;
    HOST_CHECK(Test->DropFlush && Us == 5 && Test->Fence[0] == Test->Ring.Sequence);
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS
CheckTransferInterrupts(PVOID Owner)
{
    PAGING_TRANSFER_TEST *Test = Owner;
    HOST_CHECK(Test->Ring.Phase == Lg110RingReady && !KeReadStateMutex(&State.Mutex));
    if (Test->ToSystem)
        HOST_CHECK(TransferBytesEqual(Test->SystemData, sizeof(Test->Local), 0xcc));
    return STATUS_SUCCESS;
}

static VOID
QuiesceTransfer(PVOID Owner)
{
    PAGING_TRANSFER_TEST *Test = Owner;
    HOST_CHECK(Test->DropFlush && Test->Ring.Phase == Lg110RingDraining);
    Test->Ring.Phase = Lg110RingStopped;
}

static VOID
CheckPagingTransfers(DXGKARG_SUBMITCOMMANDVIRTUAL Args)
{
    static DECLSPEC_ALIGN(4096) UCHAR System[8192];
    PAGING_TRANSFER_TEST Test = {0};
    LG110_CP_IO Io = *Ring.Io;
    LG110_COPY_QUEUE Transfer = Queue;
    LG110_PAGING_PRIVATE *Packet = Args.pDmaBufferPrivateData;
    UCHAR Expected[sizeof(Test.Local)];
    PMDL Mdl = IoAllocateMdl(System + 4072, sizeof(Expected), FALSE, FALSE, NULL);

    HOST_CHECK(Mdl != NULL);
    if (!Mdl)
        return;
    MmBuildMdlForNonPagedPool(Mdl);
    Test.SystemData = System + 4072;
    MmGetMdlPfnArray(Mdl)[0] = 0x100005;
    MmGetMdlPfnArray(Mdl)[1] = 0x1ffff9;
    for (ULONG i = 0; i < sizeof(Expected); ++i)
        Expected[i] = (UCHAR)(i + 1);
    Io.Context = &Test;
    Io.Read32 = ReadTransferWptr;
    Io.Write32 = WriteTransferWptr;
    Io.DelayUs = TransferTimeout;
    Test.Ring = Ring;
    Test.Ring.Io = &Io;
    Test.Ring.Context = &Test;
    Test.Ring.WriteIndex = Test.Ring.Sequence = 0;
    Test.Ring.Memory.Ring.Cpu = Test.Buffer;
    Test.Ring.Memory.Fence.Cpu = Test.Fence;
    Transfer.Ring = &Test.Ring;
    Transfer.Owner = &Test;
    Transfer.CheckInterrupts = CheckTransferInterrupts;
    Transfer.Quiesce = QuiesceTransfer;
    Args.DmaBufferSize = 64;
    for (ULONG Pass = 0; Pass < 3; ++Pass)
    {
        DXGKARG_BUILDPAGINGBUFFER Build = {0};
        LG110_COPY_SUBMISSION Submission;
        LG110_COPY_RESULT Completion = {0};
        NTSTATUS Status;
        Test.ToSystem = Pass != 0;
        Test.DropFlush = Pass == 2;
        RtlFillMemory(System, sizeof(System), 0xcc);
        RtlFillMemory(Render.PagingDma.Cpu + LG110_PAGING_IB_BYTES, sizeof(System), 0xa5);
        Build.hSystemContext = Args.hContext;
        Build.DmaBufferGpuVirtualAddress = Args.DmaBufferVirtualAddress;
        Build.pDmaBuffer = PagingWords;
        Build.DmaSize = sizeof(PagingWords);
        Build.pDmaBufferPrivateData = Packet;
        Build.DmaBufferPrivateDataSize = sizeof(*Packet);
        Build.Operation = DXGK_OPERATION_TRANSFER;
        Build.Transfer.TransferSize = sizeof(Expected);
        Build.Transfer.Flags.TransferStart = Build.Transfer.Flags.TransferEnd = TRUE;
        if (Test.ToSystem)
        {
            Build.Transfer.Source.SegmentId = 1;
            Build.Transfer.Source.SegmentAddress.QuadPart = DST_OFFSET;
            Build.Transfer.Destination.pMdl = Mdl;
        }
        else
        {
            RtlCopyMemory(Test.SystemData, Expected, sizeof(Expected));
            Build.Transfer.Source.pMdl = Mdl;
            Build.Transfer.Destination.SegmentId = 1;
            Build.Transfer.Destination.SegmentAddress.QuadPart = DST_OFFSET;
        }
        Status = Ddi.DxgkDdiBuildPagingBuffer(&Render, &Build);
        HOST_CHECK(Status == STATUS_SUCCESS);
        if (Status != STATUS_SUCCESS)
            break;
        HOST_CHECK(Build.pDmaBuffer == PagingWords + 16 && !Build.MultipassOffset && Packet->Ib.Bytes == 64);
        HOST_CHECK(Packet->PageCount == 2 && Packet->WriteToSystem == Test.ToSystem);
        HOST_CHECK(Packet->PhysicalPages[0] == 0x100005000ULL && Packet->PhysicalPages[1] == 0x1ffff9000ULL);
        HOST_CHECK(Packet->Sources[0].Offset == 4072 && Packet->Sources[0].Bytes == 24);
        HOST_CHECK(!Packet->Sources[1].Offset && Packet->Sources[1].Bytes == 64);
        ++Args.SubmissionFenceId;
        Status = Lg110ReferenceCopySubmission(&Render.Objects, &Args, &Submission);
        HOST_CHECK(Status == STATUS_SUCCESS);
        if (Status != STATUS_SUCCESS)
            break;
        Status = Lg110ExecutePaging(&Transfer, &State, &Submission, &Render.PagingDma, &Completion);
        Lg110ReleaseCopySubmission(&Submission);
        HOST_CHECK(Test.Wptr == 32 * (Pass + 1) && Completion.Sequence == Pass + 1);
        HOST_CHECK(RtlEqualMemory(Test.Local, Expected, sizeof(Expected)));
        HOST_CHECK(TransferBytesEqual(System, 4072, 0xcc));
        HOST_CHECK(TransferBytesEqual(System + 4160, sizeof(System) - 4160, 0xcc));
        if (Test.DropFlush)
        {
            HOST_CHECK(Status == STATUS_IO_TIMEOUT && Test.Ring.Phase == Lg110RingStopped);
            HOST_CHECK(Test.Fence[0] == Completion.Sequence && Test.Fence[2] != Completion.Sequence);
            HOST_CHECK(TransferBytesEqual(Test.SystemData, sizeof(Expected), 0xcc));
        }
        else
        {
            HOST_CHECK(Status == STATUS_SUCCESS && Test.Ring.Phase == Lg110RingReady);
            HOST_CHECK(Completion.FlushFence == Completion.Sequence && Completion.FinalFence == Completion.Sequence);
            HOST_CHECK(RtlEqualMemory(Test.SystemData, Expected, sizeof(Expected)));
        }
    }
    IoFreeMdl(Mdl);
}

static VOID
CheckPaging(VOID)
{
    DXGKARG_CREATEPROCESS Process = {0};
    DXGKARG_CREATEDEVICE Device = {0};
    DXGKARG_CREATECONTEXT Context = {0};
    DXGKARG_SETROOTPAGETABLE Root = {0};
    DXGKARG_SUBMITCOMMANDVIRTUAL Args = {0};
    DXGKARG_BUILDPAGINGBUFFER Build = {0};
    static LG110_PAGING_PRIVATE Packet;
    DXGK_PTE Entry = {0};
    PULONGLONG Table = Vram + SYSTEM_ROOT / 8;
    PULONGLONG Destination = Leaf(DST_VA) + 511;
    ULONGLONG Value = *Destination;

    Process.hDxgkProcess = &Process;
    Process.Flags.SystemProcess = 1;
    HOST_CHECK(Ddi.DxgkDdiCreateProcess(&Render, &Process) == STATUS_SUCCESS);
    Device.hKmdProcess = Process.hKmdProcess;
    Device.Flags.SystemDevice = 1;
    HOST_CHECK(Ddi.DxgkDdiCreateDevice(&Render, &Device) == STATUS_SUCCESS);
    Context.Flags.SystemContext = Context.Flags.VirtualAddressing = TRUE;
    Context.EngineAffinity = 1;
    HOST_CHECK(Ddi.DxgkDdiCreateContext(Device.hDevice, &Context) == STATUS_SUCCESS);
    Root.hContext = Context.hContext;
    Root.Address.SegmentId = 1;
    Root.Address.SegmentOffset = SYSTEM_ROOT;
    Root.NumEntries = 1024;
    Ddi.DxgkDdiSetRootPageTable(&Render, &Root);
    Build.Operation = DXGK_OPERATION_UPDATE_PAGE_TABLE;
    Build.hSystemContext = Context.hContext;
    Build.UpdatePageTable.hProcess = Process.hKmdProcess;
    Build.UpdatePageTable.UpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
    Build.UpdatePageTable.NumPageTableEntries = 1;
    Build.UpdatePageTable.pPageTableEntries = &Entry;
    Build.UpdatePageTable.FirstPteVirtualAddress = SYSTEM_VA;
    Entry.Valid = 1;
    for (ULONG Level = 3; Level--;)
    {
        Build.UpdatePageTable.PageTableLevel = Level;
        Build.UpdatePageTable.StartIndex = Level == 2 ? 4 : 0;
        Build.UpdatePageTable.PageTableAddress.CpuVirtual = Table;
        Entry.Segment = Level ? 1 : 0;
        Entry.PageAddress = Level ? SYSTEM_ROOT / 4096 + 4 - Level : SYSTEM_PA / 4096;
        HOST_CHECK(Ddi.DxgkDdiBuildPagingBuffer(&Render, &Build) == STATUS_SUCCESS);
        if (Level)
            Table += Level == 2 ? 1024 : 512;
    }
    HOST_CHECK(Table[0] == SYSTEM_PA + 9);
    Build.DmaBufferGpuVirtualAddress = SYSTEM_VA;
    Build.pDmaBuffer = PagingWords;
    Build.DmaSize = sizeof(PagingWords);
    Build.pDmaBufferPrivateData = &Packet;
    Build.DmaBufferPrivateDataSize = sizeof(Packet);
    Build.UpdatePageTable.UpdateMode = DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;
    Build.UpdatePageTable.hProcess = MapProcess;
    Build.UpdatePageTable.hAllocation = Infos[1].hAllocation;
    Build.UpdatePageTable.StartIndex = 511;
    Build.UpdatePageTable.FirstPteVirtualAddress = DST_VA;
    Build.UpdatePageTable.PageTableAddress.GpuPhysical.SegmentId = 1;
    Build.UpdatePageTable.PageTableAddress.GpuPhysical.SegmentOffset = (Leaf(DST_VA) - Vram) * 8;
    Entry.Segment = 1;
    Entry.PageAddress = DST_OFFSET / 4096;
    *Destination = 0;
    HOST_CHECK(Ddi.DxgkDdiBuildPagingBuffer(&Render, &Build) == STATUS_SUCCESS);
    HOST_CHECK(Packet.Ib.Context == Context.hContext && Packet.Ib.Physical == SYSTEM_PA && Packet.Ib.Bytes == 64);
    Build.DmaBufferWriteOffset = 64;
    Build.DmaSize -= 64;
    Build.Operation = DXGK_OPERATION_FILL;
    RtlZeroMemory(&Build.Fill, sizeof(Build.Fill));
    Build.Fill.Destination.SegmentId = 1;
    Build.Fill.Destination.SegmentAddress.QuadPart = DST_OFFSET;
    Build.Fill.FillSize = 4096;
    HOST_CHECK(Ddi.DxgkDdiBuildPagingBuffer(&Render, &Build) == STATUS_SUCCESS);
    HOST_CHECK(Packet.Ib.Bytes == 128 && Packet.Ib.Va == SYSTEM_VA);
    Args.hContext = Context.hContext;
    Args.Flags.Paging = 1;
    Args.DmaBufferVirtualAddress = SYSTEM_VA;
    Args.DmaBufferSize = 128;
    Args.SubmissionFenceId = 70;
    Args.pDmaBufferPrivateData = &Packet;
    Args.DmaBufferPrivateDataSize = sizeof(Packet);
    Table[0] ^= 4096;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, &Args) == STATUS_INVALID_PARAMETER && !Wptr);
    Table[0] ^= 4096;
    Packet.Ib.Bytes -= 64;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, &Args) == STATUS_INVALID_PARAMETER && !Wptr);
    Packet.Ib.Bytes += 64;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, &Args) == STATUS_SUCCESS);
    HOST_CHECK(Wptr == 32 && Completions == 1 && Render.Submit.CompletedFence == 70 && *Destination == Value);
    HostIrql = DISPATCH_LEVEL;
    Ddi.DxgkDdiDpcRoutine(&Render);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Dpcs == 1);
    CheckPagingTransfers(Args);
    HOST_CHECK(Ddi.DxgkDdiDestroyContext(Context.hContext) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiDestroyDevice(Device.hDevice) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiDestroyProcess(&Render, Process.hKmdProcess) == STATUS_SUCCESS);
}

static VOID
CheckShadowTable(DXGKARG_SUBMITCOMMANDVIRTUAL *Args)
{
    const ULONGLONG Va = 0x400000000ULL;
    const ULONG Offset = 0x1100000;
    const LG110_GPU_SPAN Storage = {IB_VA, LG110_DRAW_STORAGE}, Target = {TARGET_VA, TARGET_BYTES};
    const LG110_GPU_SPAN Source = {Va, LG110_LAYOUT_PAGE};
    LG110_TEXTURE_RECT Texture = {0};
    LG110_LAYOUT Table = {LG110_LAYOUT_RG32_FLOAT, 256, 2, 2048, LG110_LAYOUT_PAGE};
    DXGKARG_CREATEALLOCATION Create = {0};
    DXGKARG_DESTROYALLOCATION Destroy = {0};
    Create.NumAllocations = 1;
    Create.pAllocationInfo = Infos + 4;
    Infos[4].pPrivateDriverData = &Table;
    Infos[4].PrivateDriverDataSize = sizeof(Table);
    HOST_CHECK(Ddi.DxgkDdiCreateAllocation(&Render, &Create) == STATUS_SUCCESS);
    HOST_CHECK(Notify(4, Offset, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Map(4, Va, Offset, 0, 4, FALSE, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Flush(0) == STATUS_SUCCESS);
    Texture.Target = (LG110_TILED_LAYOUT){1920, 1080, 8192};
    Texture.Destination = (LG110_TEX_BOX){0, 0, 256, 128};
    Texture.Source = (LG110_TEX_BOX){0, 0, 0x43800000, 0x43000000};
    Texture.NormalizedSource = 1;
    Texture.SourceWidth = Table.Width;
    Texture.SourceHeight = Table.Height;
    Texture.SourcePitchBytes = Table.Pitch;
    Texture.AlphaSource = LG110_ALPHA_WINDOW;
    Texture.Blend = LG110_TEXTURE_ALPHA;
    Texture.Style.Mode = LG110_WINDOW_SHADOW;
    Texture.Style.Shadow.Half[0] = Texture.Style.Shadow.Half[1] = 0x42000000;
    Texture.Style.Shadow.Radius = 0x41000000;
    ++Args->SubmissionFenceId;
    HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, Storage, Target,
                                   (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, &Texture));
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, Storage, Target, Source, &Texture));
    const ULONG Changes[] = {LG110_TEXTURE_IMAGE_OFFSET / 4 + 1, LG110_TEXTURE_IMAGE_OFFSET / 4 + 3,
                             LG110_TEXTURE_IMAGE_OFFSET / 4 + 4, 8192 + 23, 8192 + 68,
                             (LG110_WINDOW_DATA_OFFSET + FIELD_OFFSET(LG110_WINDOW_STYLE, Shadow.Radius)) / 4};
    for (ULONG i = 0; i < RTL_NUMBER_OF(Changes); ++i)
    {
        Ib[Changes[i]] ^= 1;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[Changes[i]] ^= 1;
    }
    HOST_CHECK(!GraphicsWptr && Completions == 18);
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
    HOST_CHECK(GraphicsWptr == 32 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
    HostIrql = DISPATCH_LEVEL;
    Ddi.DxgkDdiDpcRoutine(&Render);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Dpcs == 19);
    Destroy.pAllocationList = &Infos[4].hAllocation;
    Destroy.NumAllocations = 1;
    HOST_CHECK(Ddi.DxgkDdiDestroyAllocation(&Render, &Destroy) == STATUS_SUCCESS);
    HOST_CHECK(Flush(0) == STATUS_SUCCESS);
}

#define WINDOW_WORD(Field) ((LG110_WINDOW_DATA_OFFSET + FIELD_OFFSET(LG110_WINDOW_DATA, Field)) / 4)
#define KERNEL_WORD(Field) ((LG110_KAWASE_DATA_OFFSET + FIELD_OFFSET(LG110_FILTER_KERNEL, Field)) / 4)

static VOID
CheckEffectSubmission(DXGKARG_SUBMITCOMMANDVIRTUAL *Args, const LG110_TEXTURE_RECT *Texture,
                      const ULONG *Fields, ULONG Count)
{
    const ULONG Before = GraphicsWptr, Completed = Completions;
    const LONG LastFence = Render.Submit.CompletedFence;
    const ULONG Sequence = Graphics.Sequence;
    const ULONG Pixel = 2 * LG110_CODE_PAGE / 4;
    ++Args->SubmissionFenceId;
    HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
               (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, Texture));
    const ULONG Words = (Ib[97] >> 18) - 5;
    HOST_CHECK(Words > LG110_EXTENT_WORD && Words < LG110_CODE_PAGE / 4);
    if (Words <= LG110_EXTENT_WORD || Words >= LG110_CODE_PAGE / 4)
        return;
    HOST_CHECK(Ib[Pixel + Words - 1] == 0xe0000001 && !Ib[Pixel + Words]);
    const ULONG Changes[] = {97, LG110_TEXTURE_IMAGE_OFFSET / 4 + 1, LG110_TEXTURE_SAMPLER_OFFSET / 4 + 2,
                             Pixel + LG110_EXTENT_WORD, Pixel + Words / 2, Pixel + Words - 1, Pixel + Words};
    for (ULONG i = 0; i < RTL_NUMBER_OF(Changes) + Count; ++i)
    {
        ULONG Word = i < RTL_NUMBER_OF(Changes) ? Changes[i] : Fields[i - RTL_NUMBER_OF(Changes)];
        Ib[Word] ^= 1;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[Word] ^= 1;
        HOST_CHECK(GraphicsWptr == Before && Completions == Completed && Dpcs == Completed &&
                   Render.Submit.CompletedFence == LastFence && Graphics.Sequence == Sequence &&
                   GraphicsFence[0] == Sequence && GraphicsFence[2] == Sequence && !Faults);
    }
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
    HOST_CHECK(GraphicsWptr == (Before + 32) % RTL_NUMBER_OF(GraphicsBuffer) && !Faults &&
               Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId && Completions == Completed + 1);
    HostIrql = DISPATCH_LEVEL;
    Ddi.DxgkDdiDpcRoutine(&Render);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Dpcs == Completed + 1);
}

static VOID
CheckBgrx(DXGKARG_SUBMITCOMMANDVIRTUAL *Args, LG110_TEXTURE_RECT Texture)
{
    const ULONGLONG Va = 0x400000000ULL;
    const ULONG Offset = 0x1100000, Alpha = LG110_TEXTURE_IMAGE_OFFSET / 4 + 3;
    const ULONG Before = GraphicsWptr, Completed = Completions, Sequence = Graphics.Sequence;
    const LONG LastFence = Render.Submit.CompletedFence;
    LG110_LAYOUT Layout = {LG110_LAYOUT_BGRX8, 256, 2, 1024, LG110_LAYOUT_PAGE};
    DXGKARG_CREATEALLOCATION Create = {0};
    DXGKARG_DESTROYALLOCATION Destroy = {0};
    Create.NumAllocations = 1;
    Create.pAllocationInfo = Infos + 4;
    RtlZeroMemory(&Infos[4], sizeof(Infos[4]));
    Infos[4].pPrivateDriverData = &Layout;
    Infos[4].PrivateDriverDataSize = sizeof(Layout);
    HOST_CHECK(Ddi.DxgkDdiCreateAllocation(&Render, &Create) == STATUS_SUCCESS);
    HOST_CHECK(Notify(4, Offset, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Map(4, Va, Offset, 0, 4, FALSE, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Flush(0) == STATUS_SUCCESS);
    Texture.SourceWidth = Layout.Width;
    Texture.SourceHeight = Layout.Height;
    Texture.SourcePitchBytes = Layout.Pitch;
    Texture.Bgrx8 = 1;
    ++Args->SubmissionFenceId;
    HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
               (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){Va, Layout.Bytes}, &Texture));
    HOST_CHECK(Ib[Alpha] == 0x9000032e);
    Ib[Alpha] = 0x90000f2e;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(GraphicsWptr == Before && Completions == Completed && Dpcs == Completed &&
               Render.Submit.CompletedFence == LastFence && Graphics.Sequence == Sequence &&
               GraphicsFence[0] == Sequence && GraphicsFence[2] == Sequence && !Faults);
    Ib[Alpha] = 0x9000032e;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
    HOST_CHECK(GraphicsWptr == (Before + 32) % RTL_NUMBER_OF(GraphicsBuffer) && !Faults &&
               Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId && Completions == Completed + 1);
    HostIrql = DISPATCH_LEVEL;
    Ddi.DxgkDdiDpcRoutine(&Render);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Dpcs == Completed + 1);
    Destroy.pAllocationList = &Infos[4].hAllocation;
    Destroy.NumAllocations = 1;
    HOST_CHECK(Ddi.DxgkDdiDestroyAllocation(&Render, &Destroy) == STATUS_SUCCESS);
    HOST_CHECK(Flush(0) == STATUS_SUCCESS);
}

static VOID
CheckEffects(DXGKARG_SUBMITCOMMANDVIRTUAL *Args)
{
    const ULONG Kawase[] = {KERNEL_WORD(Count), KERNEL_WORD(Pairs[0].Step[0]), KERNEL_WORD(Pairs[4].Weight),
                            KERNEL_WORD(Pairs[LG110_FILTER_TAPS - 1].Weight), WINDOW_WORD(Crop[0]),
                            WINDOW_WORD(Style.Kawase.Noise), WINDOW_WORD(Style.Kawase.Scale),
                            WINDOW_WORD(Style.Kawase.Origin[0]), WINDOW_WORD(Style.Kawase.Saturation)};
    const ULONG Backdrop[] = {WINDOW_WORD(Capture[0]), WINDOW_WORD(Capture[2]), WINDOW_WORD(Extent[3]),
                              WINDOW_WORD(Style.Client[2]), WINDOW_WORD(Style.Brush[3]), WINDOW_WORD(AlphaBits),
                              WINDOW_WORD(Style.Backdrop.Radius), WINDOW_WORD(Style.Backdrop.Extra[0]),
                              WINDOW_WORD(Style.Backdrop.Extra[3])};
    const ULONG Visual[] = {WINDOW_WORD(Style.Visual.Mode), WINDOW_WORD(Style.Visual.Count),
                            WINDOW_WORD(Style.Visual.Span[0]), WINDOW_WORD(Style.Visual.Radius),
                            WINDOW_WORD(Style.Visual.Host[2]), WINDOW_WORD(Style.Visual.Clip[0].Matrix[0][0]),
                            WINDOW_WORD(Style.Visual.Clip[1].Radii[1][2]), WINDOW_WORD(Style.Visual.Saturation),
                            WINDOW_WORD(Style.Client[2]), WINDOW_WORD(Extent[2])};
    LG110_TEXTURE_RECT Texture = {0};
    LG110_WINDOW_STYLE *Style = &Texture.Style;
    LG110_VISUAL *V = &Style->Visual;
    Texture.Target = (LG110_TILED_LAYOUT){1920, 1080, 8192};
    Texture.SourceWidth = 1920;
    Texture.SourceHeight = 1080;
    Texture.SourcePitchBytes = 7680;
    Texture.Destination = (LG110_TEX_BOX){0, 0, 128, 128};
    Texture.Source = (LG110_TEX_BOX){0, 0, 0x3f800000, 0x3f800000};
    Texture.NormalizedSource = 1;
    Texture.Filter = LG110_TEXTURE_LINEAR;
    Texture.AlphaSource = LG110_ALPHA_WINDOW;
    Style->Mode = LG110_WINDOW_KAWASE;
    Texture.Crop[0] = Texture.Crop[1] = Texture.Crop[6] = Texture.Crop[7] = 0x3f800000;
    Texture.Kernel.Count = 5;
    Texture.Kernel.Pairs[0].Weight = 0x3f000000;
    for (ULONG i = 1; i < Texture.Kernel.Count; ++i)
    {
        Texture.Kernel.Pairs[i].Step[0] = (i - 1) & 1 ? 0x3c000000 : 0xbc000000;
        Texture.Kernel.Pairs[i].Step[1] = (i - 1) & 2 ? 0x3c000000 : 0xbc000000;
        Texture.Kernel.Pairs[i].Weight = 0x3e000000;
    }
    CheckEffectSubmission(Args, &Texture, Kawase, RTL_NUMBER_OF(Kawase));
    Style->Kawase = (LG110_KAWASE){{0x43fa8000, 0x43fe8000}, {0x43000000, 0x43000000},
                                   0x40000000, 0x3fc00000, 5};
    Texture.Kernel.Count = LG110_FILTER_TAPS;
    for (ULONG i = 0; i < Texture.Kernel.Count; ++i)
        Texture.Kernel.Pairs[i].Weight = 0x3cf83e10;
    CheckEffectSubmission(Args, &Texture, Kawase, RTL_NUMBER_OF(Kawase));

    RtlZeroMemory(&Texture.Kernel, sizeof(Texture.Kernel));
    RtlZeroMemory(Texture.Crop, sizeof(Texture.Crop));
    RtlZeroMemory(Style, sizeof(*Style));
    Texture.Blend = LG110_TEXTURE_PREMULTIPLIED;
    Texture.AlphaBits = 0x3f400000;
    Texture.Source = (LG110_TEX_BOX){0xc2000000, 0, 0x42c00000, 0x43000000};
    Texture.Capture[0] = 0xc2000000;
    Texture.Capture[2] = Texture.Capture[3] = 0x3c000000;
    for (ULONG i = 0; i < 4; ++i)
        Texture.Extent[i] = 0x3f600000;
    Style->Mode = LG110_WINDOW_BACKDROP;
    Style->Client[0] = 0x42000000;
    Style->Client[1] = Style->Client[2] = Style->Client[3] = 0x42800000;
    Style->Brush[0] = Style->Brush[3] = 0x3f000000;
    Style->Backdrop = (LG110_BACKDROP){0x41000000, {0, 0x3fc00000, 0, 0x3f800000}, 1};
    CheckEffectSubmission(Args, &Texture, Backdrop, RTL_NUMBER_OF(Backdrop));
    Style->Backdrop.Glass = 0;
    Style->Backdrop.Extra[0] = 0x3f000000;
    CheckEffectSubmission(Args, &Texture, Backdrop, RTL_NUMBER_OF(Backdrop));

    RtlZeroMemory(Style, sizeof(*Style));
    RtlZeroMemory(Texture.Capture, sizeof(Texture.Capture));
    RtlZeroMemory(Texture.Extent, sizeof(Texture.Extent));
    Texture.Source = (LG110_TEX_BOX){0, 0, 0x3f800000, 0x3f800000};
    Style->Mode = LG110_WINDOW_VISUAL;
    Style->Srgb = 1;
    V->Mode = LG110_WINDOW_STRAIGHT;
    V->Span[0] = V->Span[1] = 0x43000000;
    V->Radius = 0x41000000;
    V->Host[0] = V->Host[1] = V->Host[2] = V->Host[3] = 0x42800000;
    V->Count = 2;
    for (ULONG i = 0; i < V->Count; ++i)
    {
        LG110_CLIP_PLANE *Clip = &V->Clip[i];
        Clip->Matrix[0][0] = Clip->Matrix[1][1] = Clip->Matrix[2][2] = 0x3f800000;
        Clip->Center[0] = Clip->Center[1] = Clip->Half[0] = Clip->Half[1] = 0x42800000;
        Clip->Radii[0][2] = Clip->Radii[1][2] = i ? 0x41000000 : 0x40800000;
    }
    CheckEffectSubmission(Args, &Texture, Visual, RTL_NUMBER_OF(Visual));
    CheckBgrx(Args, Texture);
    Style->Srgb = 0;
    V->Mode = LG110_VISUAL_BLUR;
    V->Saturation = 0x3fc00000;
    Style->Brush[2] = Style->Brush[3] = 0x3f000000;
    Style->Client[2] = Style->Client[3] = 0x3c000000;
    for (ULONG i = 0; i < 4; ++i)
        Texture.Extent[i] = 0x3f600000;
    CheckEffectSubmission(Args, &Texture, Visual, RTL_NUMBER_OF(Visual));
}

#undef KERNEL_WORD
#undef WINDOW_WORD

static BOOLEAN RevokeValue;
static ULONG InvertCalls;

static NTSTATUS
RevokeInvert(PVOID Context, const LG110_RESIDENT_DRAW *Draw, LG110_COPY_RESULT *Completion)
{
    ++InvertCalls;
    HOST_CHECK(Adapter.InverseBlendReady == TRUE);
    HOST_CHECK(Draw->Source.Mapping ? Draw->Texture.Blend == 3u : Draw->Rect.Blend.Control == 0x78622551u);
    Adapter.InverseBlendReady = RevokeValue;
    return Lg110ExecutePrivateRect(Context, Draw, Completion);
}

static VOID
RejectInvert(DXGKARG_SUBMITCOMMANDVIRTUAL *Args)
{
    const ULONG Before = GraphicsWptr, Sequence = Graphics.Sequence, Completed = Completions, Xdma = Wptr;
    const LONG LastFence = Render.Submit.CompletedFence;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(GraphicsWptr == Before && Graphics.WriteIndex == Before && Wptr == Xdma &&
               Graphics.Phase == Lg110RingReady && !Graphics.VmFlushPending);
    HOST_CHECK(Graphics.Sequence == Sequence && GraphicsFence[0] == Sequence && GraphicsFence[2] == Sequence &&
               Render.Submit.LastGraphicsSequence == Sequence && Render.Submit.CompletedFence == LastFence);
    HOST_CHECK(Completions == Completed && Dpcs == Completed && !Render.Submit.DpcPending &&
               Render.Submit.Phase == Lg110SubmitReady && !Faults);
}

static VOID
CheckInvertSubmission(DXGKARG_SUBMITCOMMANDVIRTUAL *Args, PULONGLONG Entry, BOOLEAN Textured)
{
    const ULONG Before = GraphicsWptr, Sequence = Graphics.Sequence, Completed = Completions;
    const ULONG Tamper[] = {54, 4096, 8192, LG110_DRAW_STORAGE / 4 - 1,
                            LG110_TEXTURE_IMAGE_OFFSET / 4 + 4, LG110_TEXTURE_SAMPLER_OFFSET / 4 + 2};
    const BOOLEAN Denied[] = {FALSE, 2};
    ++Args->SubmissionFenceId;
    HOST_CHECK(Ib[44] == 0x78622551u && (Ib[96] == 0x1820) == Textured);
    HOST_CHECK(State.ExecuteRect == Lg110ExecutePrivateRect);
    State.ExecuteRect = RevokeInvert;
    for (ULONG i = 0; i < RTL_NUMBER_OF(Denied); ++i)
    {
        InvertCalls = 0;
        Adapter.InverseBlendReady = RevokeValue = Denied[i];
        RejectInvert(Args);
        HOST_CHECK(!InvertCalls);
        Adapter.InverseBlendReady = TRUE;
        RejectInvert(Args);
        HOST_CHECK(InvertCalls == 1 && Adapter.InverseBlendReady == Denied[i]);
    }
    State.ExecuteRect = Lg110ExecutePrivateRect;
    Adapter.InverseBlendReady = TRUE;
    *Entry ^= 8;
    RejectInvert(Args);
    *Entry ^= 8;
    for (ULONG Bit = 0; Bit < 32; ++Bit)
    {
        Ib[44] ^= 1u << Bit;
        RejectInvert(Args);
        Ib[44] ^= 1u << Bit;
    }
    for (ULONG i = 0; i < RTL_NUMBER_OF(Tamper); ++i)
    {
        Ib[Tamper[i]] ^= 1;
        RejectInvert(Args);
        Ib[Tamper[i]] ^= 1;
    }
    if (!Textured)
    {
        const uint32_t Alpha = Ib[90];
        Ib[90] = 0x7fc00000;
        RejectInvert(Args);
        Ib[90] = Alpha;
    }
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
    HOST_CHECK(GraphicsWptr == (Before + 32) % RTL_NUMBER_OF(GraphicsBuffer) && Graphics.WriteIndex == GraphicsWptr);
    HOST_CHECK(Graphics.Sequence == Sequence + 1 && GraphicsFence[0] == Sequence + 1 &&
               GraphicsFence[2] == Sequence + 1 && Render.Submit.LastGraphicsSequence == Sequence + 1);
    HOST_CHECK(Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId && Completions == Completed + 1 &&
               Dpcs == Completed && Render.Submit.DpcPending && !Faults);
    HostIrql = DISPATCH_LEVEL;
    Ddi.DxgkDdiDpcRoutine(&Render);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Dpcs == Completed + 1 && !Render.Submit.DpcPending);
    Adapter.InverseBlendReady = FALSE;
}

static VOID
CheckGraphics(DXGKARG_SUBMITCOMMANDVIRTUAL *Args)
{
    const LG110_TILED_LAYOUT Layout = {1920, 1080, 8192};
    const ULONG Corrupt[] = {42, 53, 55, 74, 85, 87, 98, 4096, 8192, LG110_DRAW_STORAGE / 4 - 1};
    LG110_LAYOUT Data = {LG110_LAYOUT_TILED_BGRA8, 1920, 1080, 8192, TARGET_BYTES};
    DXGKARG_CREATEALLOCATION Create = {0};
    DXGKARG_DESTROYALLOCATION Destroy = {0};
    LG110_DRAW Draw;
    ULONG Saved[24];
    ULONGLONG Last = TARGET_VA + TARGET_BYTES - 4096;
    PULONGLONG Entry = Leaf(Last) + ((Last >> 12) & 511);
    PULONGLONG Code = Leaf(IB_VA) + ((IB_VA >> 12) & 511) + LG110_DRAW_STORAGE / 4096 - 1;
    Create.NumAllocations = 1;
    Create.pAllocationInfo = Infos + 3;
    Infos[3].pPrivateDriverData = &Data;
    Infos[3].PrivateDriverDataSize = sizeof(Data);
    HOST_CHECK(Ddi.DxgkDdiCreateAllocation(&Render, &Create) == STATUS_SUCCESS);
    HOST_CHECK(Notify(3, TARGET_OFFSET, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Map(3, TARGET_VA, TARGET_OFFSET, 0, TARGET_BYTES / 4096, TRUE, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Flush(0) == STATUS_SUCCESS);
    RtlCopyMemory(Saved, Ib, sizeof(Saved));
    HOST_CHECK(Lg110BuildTiledRect(&Draw, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
               (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, Layout, 31, 19, 1920, 1080, 0xff236781));
    RtlZeroMemory(Ib, LG110_DRAW_STORAGE);
    RtlCopyMemory(Ib, Draw.Ib, sizeof(Draw.Ib));
    RtlCopyMemory(Ib + 4096, Draw.Vertex, sizeof(Draw.Vertex));
    RtlCopyMemory(Ib + 8192, Draw.Pixel, sizeof(Draw.Pixel));
    ++Args->SubmissionFenceId;
    Args->DmaBufferSize = sizeof(Draw.Ib);
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
    Adapter.GraphicsReady = TRUE;
    for (ULONG i = 0; i < RTL_NUMBER_OF(Corrupt); ++i)
    {
        Ib[Corrupt[i]] ^= 1;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[Corrupt[i]] ^= 1;
    }
    *Entry ^= 8;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
    *Entry ^= 8;
    *Code ^= 4096;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
    *Code ^= 4096;
    HOST_CHECK(!GraphicsWptr && !Faults);
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
    HOST_CHECK(GraphicsWptr == 32 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
    HostIrql = DISPATCH_LEVEL;
    Ddi.DxgkDdiDpcRoutine(&Render);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Dpcs == 3);
    {
        LG110_TEXTURE_RECT Texture = {Layout, 1920, 1080, 7680, {31, 19, 1920, 1080},
                                      {1, 21, 1833, 1031}, LG110_TEXTURE_LINEAR, LG110_TEXTURE_PREMULTIPLIED, LG110_ALPHA_LITERAL, 0x3ec00000, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0};
        const ULONG Tamper[] = {44, 86, 97, 110, 4096 + 24, 8192 + 11, 8192 + 33, 8192 + 35,
                                LG110_TEXTURE_IMAGE_OFFSET / 4 + 3,
                                LG110_TEXTURE_IMAGE_OFFSET / 4 + 4,
                                LG110_TEXTURE_SAMPLER_OFFSET / 4 + 2, LG110_DRAW_STORAGE / 4 - 1};
        PULONGLONG Source = Leaf(SRC_VA);
        ++Args->SubmissionFenceId;
        HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
                   (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, &Texture));
        for (ULONG i = 0; i < RTL_NUMBER_OF(Tamper); ++i)
        {
            Ib[Tamper[i]] ^= 1;
            HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
            Ib[Tamper[i]] ^= 1;
        }
        Ib[87] = 0x7fc00000;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[87] = Ib[89];
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[87] = 0x3e000001;
        Ib[8192 + 34] = 0x7fc00000;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[8192 + 34] = Texture.AlphaBits;
        *Source ^= 4096;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        *Source ^= 4096;
        HOST_CHECK(GraphicsWptr == 32);
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
        HOST_CHECK(GraphicsWptr == 64 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
        HostIrql = DISPATCH_LEVEL;
        Ddi.DxgkDdiDpcRoutine(&Render);
        HostIrql = PASSIVE_LEVEL;
        HOST_CHECK(Dpcs == 4);
        ++Args->SubmissionFenceId;
        Texture.Extent[0] = 0x3e800000;
        Texture.Extent[1] = 0x3f000000;
        Texture.Extent[2] = 0x3e000000;
        Texture.Extent[3] = 0x3ec00000;
        HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
                   (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, &Texture));
        Ib[87] = 0x3e000001;
        Ib[8192 + 12] = 0x7f800000;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[8192 + 12] = Texture.Extent[0];
        Ib[8192 + 15] ^= 0x100;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[8192 + 15] ^= 0x100;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
        HOST_CHECK(GraphicsWptr == 96 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
        HostIrql = DISPATCH_LEVEL;
        Ddi.DxgkDdiDpcRoutine(&Render);
        HostIrql = PASSIVE_LEVEL;
        HOST_CHECK(Dpcs == 5);
        ++Args->SubmissionFenceId;
        RtlZeroMemory(Texture.Extent, sizeof(Texture.Extent));
        Texture.Window[0] = Texture.Window[1] = 0x42800000;
        Texture.Window[2] = 0x41000000;
        Texture.Window[4] = Texture.Window[5] = 0x3c000000;
        Texture.AlphaSource = LG110_ALPHA_MODULATE;
        HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
                   (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, &Texture));
        Ib[87] = 0x3e000001;
        Ib[8192 + 30] = 0;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[8192 + 30] = Texture.Window[5];
        Ib[8192 + 58] = 0x7fc00000;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[8192 + 58] = Texture.AlphaBits;
        Ib[8192 + 60] ^= 0x100;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[8192 + 60] ^= 0x100;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
        HOST_CHECK(GraphicsWptr == 128 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
        HostIrql = DISPATCH_LEVEL;
        Ddi.DxgkDdiDpcRoutine(&Render);
        HostIrql = PASSIVE_LEVEL;
        HOST_CHECK(Dpcs == 6);
        ++Args->SubmissionFenceId;
        RtlZeroMemory(Texture.Window, sizeof(Texture.Window));
        Texture.NormalizedSource = 1;
        Texture.Source = (LG110_TEX_BOX){0xc1200000, 0, 0x44f00000, 0x44870000};
        Texture.Capture[0] = 0xc1000000;
        Texture.Capture[2] = Texture.Capture[3] = 0x3a800000;
        Texture.Extent[0] = Texture.Extent[1] = 0x3f800000;
        Texture.Extent[2] = Texture.Extent[3] = 0x3f000000;
        Texture.AlphaSource = LG110_ALPHA_BACKDROP;
        HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
                   (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, &Texture));
        Ib[8192 + 20] = 0;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[8192 + 20] = Texture.Capture[2];
        Ib[8192 + 27] ^= 0x40;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[8192 + 27] ^= 0x40;
        Ib[8192 + 73] ^= 0x100;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[8192 + 73] ^= 0x100;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
        HOST_CHECK(GraphicsWptr == 160 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
        HostIrql = DISPATCH_LEVEL;
        Ddi.DxgkDdiDpcRoutine(&Render);
        HostIrql = PASSIVE_LEVEL;
        HOST_CHECK(Dpcs == 7);
        ++Args->SubmissionFenceId;
        RtlZeroMemory(Texture.Capture, sizeof(Texture.Capture));
        RtlZeroMemory(Texture.Extent, sizeof(Texture.Extent));
        Texture.Source = (LG110_TEX_BOX){0x3e000001, 0, 0x3f800000, 0x3f800000};
        Texture.Crop[0] = Texture.Crop[1] = 0x3f000000;
        Texture.Crop[2] = Texture.Crop[3] = 0x3e000000;
        Texture.Crop[4] = Texture.Crop[5] = 0x3e800000;
        Texture.Crop[6] = Texture.Crop[7] = 0x3f000000;
        Texture.AlphaSource = LG110_ALPHA_SRGB;
        HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
                   (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, &Texture));
        Ib[8192 + 32] = 0;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[8192 + 32] = Texture.Crop[6];
        Ib[8192 + 62] ^= 1;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[8192 + 62] ^= 1;
        Ib[8192 + 86] ^= 0x100;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[8192 + 86] ^= 0x100;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
        HOST_CHECK(GraphicsWptr == 192 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
        HostIrql = DISPATCH_LEVEL;
        Ddi.DxgkDdiDpcRoutine(&Render);
        HostIrql = PASSIVE_LEVEL;
        HOST_CHECK(Dpcs == 8);
        ++Args->SubmissionFenceId;
        Texture.AlphaSource = LG110_ALPHA_TEXTURE;
        Texture.AlphaBits = 0;
        Texture.Kernel.Count = 33;
        Texture.Kernel.Center = 0x3ec00000;
        for (ULONG i = 0; i < 32; ++i)
        {
            Texture.Kernel.Pairs[i].Step[i & 1] = 0x3a800000 + (i << 16);
            Texture.Kernel.Pairs[i].Weight = 0x3c200000;
        }
        HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
                   (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, &Texture));
        const ULONG Changes[] = {97, 8192 + 28, 8192 + 61, 8192 + 71, 8192 + 75,
                                 8192 + 70 + 31 * 82 + 5, 8192 + 2696, 8192 + 2698};
        for (ULONG i = 0; i < RTL_NUMBER_OF(Changes); ++i)
        {
            ULONG Old = Ib[Changes[i]];
            Ib[Changes[i]] = 0x7fc00000;
            HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
            Ib[Changes[i]] = Old;
        }
        Ib[97] += LG110_FILTER_PAIR_WORDS << 18;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[97] -= LG110_FILTER_PAIR_WORDS << 18;
        HOST_CHECK(GraphicsWptr == 192);
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
        HOST_CHECK(GraphicsWptr == 224 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
        HostIrql = DISPATCH_LEVEL;
        Ddi.DxgkDdiDpcRoutine(&Render);
        HostIrql = PASSIVE_LEVEL;
        HOST_CHECK(Dpcs == 9);
        for (ULONG Axis = 0; Axis < 2; ++Axis)
        {
            ++Args->SubmissionFenceId;
            Texture.Kernel.Mirror = LG110_MIRROR_X + Axis;
            for (ULONG i = 0; i < 32; ++i)
            {
                Texture.Kernel.Pairs[i].Step[Axis] = 0x3a800000 + (i << 16);
                Texture.Kernel.Pairs[i].Step[1 - Axis] = 0;
            }
            HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
                       (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, &Texture));
            const ULONG Invalid[] = {38, 39, 41, 46, 48, 85, 95, 97, 99, 3745, 3746};
            for (ULONG i = 0; i < RTL_NUMBER_OF(Invalid); ++i)
            {
                ULONG *Word = &Ib[8192 + Invalid[i]], Old = *Word;
                *Word = 0x7fc00000;
                HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
                *Word = Old;
            }
            HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
            HOST_CHECK(GraphicsWptr == 256 + Axis * 32 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
            HostIrql = DISPATCH_LEVEL;
            Ddi.DxgkDdiDpcRoutine(&Render);
            HostIrql = PASSIVE_LEVEL;
            HOST_CHECK(Dpcs == 10 + Axis);
        }
        RtlZeroMemory(&Texture.Kernel, sizeof(Texture.Kernel));
        RtlZeroMemory(Texture.Crop, sizeof(Texture.Crop));
        Texture.AlphaSource = LG110_ALPHA_WINDOW;
        Texture.AlphaBits = 0x3ec00000;
        for (ULONG Round = 0; Round < 2; ++Round)
        {
            ++Args->SubmissionFenceId;
            if (Round)
            {
                Texture.Window[0] = Texture.Window[1] = 0x42800000;
                Texture.Window[4] = Texture.Window[5] = 0x3c000000;
                Texture.Coverage[0] = Texture.Coverage[1] = 0x42800000;
                Texture.Coverage[2] = Texture.Coverage[3] = 0xc2000000;
                Texture.Coverage[4] = Texture.Coverage[5] = 0x42000000;
                Texture.Coverage[6] = Texture.Coverage[7] = 0x41000000;
            }
            HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
                       (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, &Texture));
            const ULONG Invalid[] = {11, 34, 36, 60, 62, 74, 76, 110, (Ib[97] >> 18) - 18};
            for (ULONG i = 0; i < RTL_NUMBER_OF(Invalid); ++i)
            {
                ULONG *Word = &Ib[8192 + Invalid[i]], Old = *Word;
                *Word = 0x7fc00000;
                HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
                *Word = Old;
            }
            HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
            HOST_CHECK(GraphicsWptr == 320 + Round * 32 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
            HostIrql = DISPATCH_LEVEL;
            Ddi.DxgkDdiDpcRoutine(&Render);
            HostIrql = PASSIVE_LEVEL;
            HOST_CHECK(Dpcs == 12 + Round);
        }
        ++Args->SubmissionFenceId;
        Texture.Style.Mode = LG110_WINDOW_STRAIGHT;
        Texture.Style.Frame = Texture.Style.Keyed = 1;
        Texture.Style.Size[0] = Texture.Style.Size[1] = 0x42800000;
        Texture.Style.Key[0] = Texture.Style.Brush[3] = 0x3f800000;
        Texture.Style.Interior[2] = Texture.Style.Interior[3] = 0x42000000;
        HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
                   (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, &Texture));
        for (ULONG i = 0; i < sizeof(LG110_WINDOW_DATA) / sizeof(ULONG); ++i)
        {
            ULONG *Word = &Ib[LG110_WINDOW_DATA_OFFSET / 4 + i], Old = *Word;
            *Word = 0x7fc00000;
            HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
            *Word = Old;
        }
        const ULONG WindowChanges[] = {11, 72, 131, (Ib[97] >> 18) - 6, (Ib[97] >> 18) - 5};
        for (ULONG i = 0; i < RTL_NUMBER_OF(WindowChanges); ++i)
        {
            Ib[8192 + WindowChanges[i]] ^= 1;
            HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
            Ib[8192 + WindowChanges[i]] ^= 1;
        }
        Ib[LG110_WINDOW_DATA_OFFSET / 4] = LG110_WINDOW_OPAQUE;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[LG110_WINDOW_DATA_OFFSET / 4] = LG110_WINDOW_STRAIGHT;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
        HOST_CHECK(GraphicsWptr == 384 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
        HostIrql = DISPATCH_LEVEL;
        Ddi.DxgkDdiDpcRoutine(&Render);
        HostIrql = PASSIVE_LEVEL;
        HOST_CHECK(Dpcs == 14);
        ++Args->SubmissionFenceId;
        Texture = (LG110_TEXTURE_RECT){0};
        Texture.Target = Layout;
        Texture.Destination = (LG110_TEX_BOX){31, 19, 1920, 1080};
        Texture.NormalizedSource = 1;
        Texture.Source = (LG110_TEX_BOX){0x41f80000, 0x41980000, 0x44f00000, 0x44870000};
        Texture.Style.Mode = LG110_WINDOW_BORDER;
        Texture.Style.Brush[2] = Texture.Style.Brush[3] = 0x3f800000;
        Texture.Style.Inner[0] = Texture.Style.Inner[1] = 0x41f80000;
        Texture.Style.Inner[2] = Texture.Style.Inner[3] = 0x40e00000;
        Texture.AlphaSource = LG110_ALPHA_WINDOW;
        Texture.AlphaBits = 0x3ec00000;
        Texture.Coverage[0] = Texture.Coverage[1] = 0x3f800000;
        Texture.Coverage[4] = Texture.Coverage[5] = 0x42000000;
        Texture.Coverage[6] = Texture.Coverage[7] = 0x41000000;
        HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
                       (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){0}, &Texture));
        const ULONG BorderChanges[] = {97, 8192 + 11, 8192 + 137, LG110_TEXTURE_IMAGE_OFFSET / 4,
                                       LG110_TEXTURE_SAMPLER_OFFSET / 4, (LG110_WINDOW_DATA_OFFSET + FIELD_OFFSET(LG110_WINDOW_STYLE, Inner)) / 4};
        for (ULONG i = 0; i < RTL_NUMBER_OF(BorderChanges); ++i)
        {
            Ib[BorderChanges[i]] ^= 1;
            HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
            Ib[BorderChanges[i]] ^= 1;
        }
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
        HOST_CHECK(GraphicsWptr == 416 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
        HostIrql = DISPATCH_LEVEL;
        Ddi.DxgkDdiDpcRoutine(&Render);
        HostIrql = PASSIVE_LEVEL;
        HOST_CHECK(Dpcs == 15);
        ++Args->SubmissionFenceId;
        Texture = (LG110_TEXTURE_RECT){0};
        Texture.Target = Layout;
        Texture.Destination = (LG110_TEX_BOX){0, 0, 1920, 1080};
        Texture.NormalizedSource = 1;
        Texture.Source = (LG110_TEX_BOX){0, 0, 0x3f800000, 0x3f800000};
        Texture.SourceWidth = 1920;
        Texture.SourceHeight = 1080;
        Texture.SourcePitchBytes = 7680;
        Texture.Filter = LG110_TEXTURE_LINEAR;
        Texture.Crop[0] = Texture.Crop[1] = Texture.Crop[6] = Texture.Crop[7] = 0x3f800000;
        Texture.AlphaSource = LG110_ALPHA_WINDOW;
        Texture.Style.Mode = LG110_WINDOW_PROGRESSIVE;
        Texture.Style.Progressive = (LG110_PROGRESSIVE){0, 0x44870000, 0, 0x44870000, 1, 2};
        HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
                   (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, &Texture));
        const ULONG ProgressiveChanges[] = {97, 8192 + 11, 8192 + 62, 8192 + (Ib[97] >> 18) - 6,
            (LG110_WINDOW_DATA_OFFSET + FIELD_OFFSET(LG110_WINDOW_STYLE, Progressive.Layer)) / 4,
            (LG110_WINDOW_DATA_OFFSET + FIELD_OFFSET(LG110_WINDOW_STYLE, Progressive.Bottom)) / 4};
        for (ULONG i = 0; i < RTL_NUMBER_OF(ProgressiveChanges); ++i)
        {
            Ib[ProgressiveChanges[i]] ^= 1;
            HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
            Ib[ProgressiveChanges[i]] ^= 1;
        }
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
        HOST_CHECK(GraphicsWptr == 448 && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
        HostIrql = DISPATCH_LEVEL;
        Ddi.DxgkDdiDpcRoutine(&Render);
        HostIrql = PASSIVE_LEVEL;
        HOST_CHECK(Dpcs == 16);
    }
    RtlZeroMemory(Ib, LG110_DRAW_STORAGE);
    RtlCopyMemory(Ib, Draw.Ib, sizeof(Draw.Ib));
    RtlCopyMemory(Ib + 4096, Draw.Vertex, sizeof(Draw.Vertex));
    RtlCopyMemory(Ib + 8192, Draw.Pixel, sizeof(Draw.Pixel));
    for (ULONG Mode = 0; Mode < 2; ++Mode)
    {
        ++Args->SubmissionFenceId;
        Ib[44] = Mode ? 0x7cc22611 : 0x7cc22631;
        Ib[90] = 0x7fc00000;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[90] = 0x3ec00000;
        Ib[44] ^= 0x400;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_INVALID_PARAMETER);
        Ib[44] ^= 0x400;
        HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, Args) == STATUS_SUCCESS);
        HOST_CHECK(GraphicsWptr == (480 + 32 * Mode) % RTL_NUMBER_OF(GraphicsBuffer) && !Faults && Render.Submit.CompletedFence == (LONG)Args->SubmissionFenceId);
        HostIrql = DISPATCH_LEVEL;
        Ddi.DxgkDdiDpcRoutine(&Render);
        HostIrql = PASSIVE_LEVEL;
        HOST_CHECK(Dpcs == 17 + Mode);
    }
    CheckShadowTable(Args);
    CheckEffects(Args);
    {
        const LG110_SOLID_BLEND Blend = {LG110_BLEND_INVERT, {0x3f800000, 0x3e800000, 0, 0x3f000000}};
        LG110_TEXTURE_RECT Texture = {Layout, 1920, 1080, 7680, {31, 19, 1920, 1080},
                                      {1, 21, 1833, 1031}, LG110_TEXTURE_LINEAR, LG110_TEXTURE_INVERT,
                                      LG110_ALPHA_TEXTURE, 0, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0};
        HOST_CHECK(Lg110ApplySolidBlend(&Draw, &Blend));
        RtlZeroMemory(Ib, LG110_DRAW_STORAGE);
        RtlCopyMemory(Ib, Draw.Ib, sizeof(Draw.Ib));
        RtlCopyMemory(Ib + 4096, Draw.Vertex, sizeof(Draw.Vertex));
        RtlCopyMemory(Ib + 8192, Draw.Pixel, sizeof(Draw.Pixel));
        CheckInvertSubmission(Args, Entry, FALSE);
        HOST_CHECK(Lg110PackTextureRect(Ib, LG110_DRAW_STORAGE, (LG110_GPU_SPAN){IB_VA, LG110_DRAW_STORAGE},
                   (LG110_GPU_SPAN){TARGET_VA, TARGET_BYTES}, (LG110_GPU_SPAN){SRC_VA, IMAGE_BYTES}, &Texture));
        CheckInvertSubmission(Args, Entry, TRUE);
    }
    RtlZeroMemory(Ib, LG110_DRAW_STORAGE);
    RtlCopyMemory(Ib, Saved, sizeof(Saved));
    Args->DmaBufferSize = sizeof(Saved);
    Destroy.pAllocationList = &Infos[3].hAllocation;
    Destroy.NumAllocations = 1;
    HOST_CHECK(Ddi.DxgkDdiDestroyAllocation(&Render, &Destroy) == STATUS_SUCCESS);
    HOST_CHECK(Flush(0) == STATUS_SUCCESS);
}

static VOID
CheckQueue(VOID)
{
    LG110_CP_IO Io = {&Queue, Read32, Write32, Delay, Adapter.Resources.Bar0, PowerDeviceD0, TRUE, TRUE, FALSE};
    DXGKARG_GETROOTPAGETABLESIZE RootSize = {1024, 0};
    DXGKARG_CREATEPROCESS Process = {0};
    DXGKARG_CREATEDEVICE Device = {0};
    DXGKARG_CREATECONTEXT Context = {0};
    DXGKARG_SETROOTPAGETABLE Root = {0};
    DXGKARG_SUBMITCOMMANDVIRTUAL Args = {0};
    DXGKRNL_INTERFACE Dxgk = {0};
    KMUTEX Mutex;
    PVOID SavedSystemStart = MmSystemRangeStart;
    MmSystemRangeStart = (PVOID)(ULONG_PTR)0x10000;
    KeInitializeMutex(&Mutex, 0);
    Queue.Adapter = &Adapter;
    Queue.Ring = &Ring;
    Queue.Graphics = &Graphics;
    Queue.EngineMutex = &Mutex;
    Queue.Owner = &Queue;
    Queue.Cpu = (volatile ULONG *)Private;
    Queue.Vmid = 2;
    Queue.Pasid = 5;
    Queue.CheckInterrupts = CheckInterrupts;
    Queue.Quiesce = Quiesce;
    HOST_CHECK(Lg110FindVram(&Adapter.Resources, &Adapter.Gop, &Adapter.Segment.Cpu, 1, sizeof(Private),
                            4096, &Queue.Scratch) == STATUS_SUCCESS);
    Ring.Phase = Lg110RingReady;
    Ring.Io = &Io;
    Ring.Context = &Queue;
    Ring.Resources = Adapter.Resources;
    Ring.Memory.Ring = (LG110_XDMA_BUFFER){Buffer, 0x1000, sizeof(Buffer)};
    Ring.Memory.Ib = (LG110_XDMA_BUFFER){SystemIb, 0x2000, sizeof(SystemIb)};
    Ring.Memory.Fence = (LG110_XDMA_BUFFER){Fence, 0x3000, sizeof(Fence)};
    Ring.Memory.GartBytes = 128u << 20;
    Ring.Memory.GartFlushed = Ring.Memory.BusMasterEnabled = Ring.Memory.DmaCoherent = TRUE;
    Graphics = Ring;
    Graphics.Graphics = Graphics.GfxVerified = TRUE;
    Graphics.Memory.Ring = (LG110_XDMA_BUFFER){GraphicsBuffer, 0x4000, sizeof(GraphicsBuffer)};
    Graphics.Memory.Ib = (LG110_XDMA_BUFFER){GraphicsIb, 0x5000, sizeof(GraphicsIb)};
    Graphics.Memory.Fence = (LG110_XDMA_BUFFER){GraphicsFence, 0x6000, sizeof(GraphicsFence)};
    Graphics.Sequence = GraphicsFence[0] = 1;
    Adapter.DmaBits = 40;
    Adapter.PagingBufferBytes = 65536;
    Adapter.ProcessVmReady = Adapter.PhysicalPagingReady = TRUE;
    Adapter.VirtualSubmitReady = Adapter.FenceReady = TRUE;
    Dxgk.Size = sizeof(Dxgk);
    Dxgk.Version = DXGKDDI_INTERFACE_VERSION_WDDM2_0;
    Dxgk.DeviceHandle = &Queue;
    Dxgk.DxgkCbNotifyInterrupt = Complete;
    Dxgk.DxgkCbQueueDpc = QueueDpc;
    Dxgk.DxgkCbNotifyDpc = NotifyDpc;
    Dxgk.DxgkCbSynchronizeExecution = Synchronize;
    Dxgk.DxgkCbGetHandleData = GetHandleData;
    Adapter.DeviceHandle = &Queue;
    HOST_CHECK(Lg110ForgetProcess(&State, &Copy) == STATUS_SUCCESS);
    for (ULONG Slot = 0; Slot < 3; ++Slot)
        HOST_CHECK(Notify(Slot, 0, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Lg110InitializeRender(&Render, &Queue, (volatile ULONG *)Vram, &Dxgk, 0) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiGetRootPageTableSize(&Render, &RootSize) == 8192);
    HOST_CHECK(Notify(0, IB_OFFSET, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Notify(1, DST_OFFSET, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Notify(2, SRC_OFFSET, TRUE) == STATUS_SUCCESS);
    Process.hDxgkProcess = &Process;
    HOST_CHECK(Ddi.DxgkDdiCreateProcess(&Render, &Process) == STATUS_SUCCESS);
    Device.hKmdProcess = Process.hKmdProcess;
    Device.hDevice = &Device;
    HOST_CHECK(Ddi.DxgkDdiCreateDevice(&Render, &Device) == STATUS_SUCCESS);
    Context.hContext = &Context;
    Context.Flags.VirtualAddressing = TRUE;
    Context.EngineAffinity = 1;
    HOST_CHECK(Ddi.DxgkDdiCreateContext(Device.hDevice, &Context) == STATUS_SUCCESS);
    Root.hContext = Context.hContext;
    Root.Address.SegmentId = 1;
    Root.NumEntries = 1024;
    Ddi.DxgkDdiSetRootPageTable(&Render, &Root);
    Args.hContext = Context.hContext;
    Args.DmaBufferVirtualAddress = IB_VA;
    Args.DmaBufferSize = 96;
    Args.SubmissionFenceId = 71;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, &Args) == STATUS_INVALID_PARAMETER && !Wptr);
    MapProcess = Process.hKmdProcess;
    HOST_CHECK(Map(0, IB_VA, IB_OFFSET, 0, 64, FALSE, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Map(1, DST_VA, DST_OFFSET, 0, IMAGE_BYTES / 4096, TRUE, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Map(2, SRC_VA, SRC_OFFSET, 0, IMAGE_BYTES / 4096, FALSE, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, &Args) == STATUS_INVALID_PARAMETER && !Wptr);
    Render.PagingDma = (LG110_PAGING_DMA){(PUCHAR)PagingDma, 0x80000000, PagingTables};
    CheckPaging();
    HOST_CHECK(Flush(IB_OFFSET) != STATUS_SUCCESS);
    HOST_CHECK(Flush(0) == STATUS_SUCCESS);
    Private[0] = 0xabcdef012345ULL;
    Io.PowerState = PowerDeviceD3;
    HOST_CHECK(Lg110ExecuteResidentCopy(&State, &(LG110_COPY_SUBMISSION){.hKmdProcess = MapProcess,
               .RootEntries = 1024, .RootAddress.SegmentId = 1, .RootGpuAddress = Adapter.Segment.DcAddress,
               .IbVa = IB_VA, .WordCount = 24}, &Result) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(Private[0] == 0xabcdef012345ULL && Wptr == 32);
    Io.PowerState = PowerDeviceD0;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, &Args) == STATUS_SUCCESS);
    HOST_CHECK(Wptr == 64 && Completions == 2 && !Faults && Render.Submit.CompletedFence == 71);
    HostIrql = DISPATCH_LEVEL;
    Ddi.DxgkDdiDpcRoutine(&Render);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(Dpcs == 2);
    CheckGraphics(&Args);
    DropFlush = TRUE;
    ++Args.SubmissionFenceId;
    HOST_CHECK(Ddi.DxgkDdiSubmitCommandVirtual(&Render, &Args) == STATUS_SUCCESS);
    HOST_CHECK(Wptr == 96 && Faults == 1 && Completions == 28 && Dpcs == 28 &&
               Render.Submit.Phase == Lg110SubmitNeedsReset);
    HOST_CHECK(Lg110StopSubmitStateAfterQuiesce(&Render.Submit) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiDestroyContext(Context.hContext) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiDestroyDevice(Device.hDevice) == STATUS_SUCCESS);
    HOST_CHECK(Ddi.DxgkDdiDestroyProcess(&Render, Process.hKmdProcess) == STATUS_SUCCESS);
    HOST_CHECK(IsListEmpty(&State.Processes));
    MapProcess = &Copy;
    HOST_CHECK(Map(0, IB_VA, IB_OFFSET, 0, 64, FALSE, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Map(1, DST_VA, DST_OFFSET, 0, IMAGE_BYTES / 4096, TRUE, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Map(2, SRC_VA, SRC_OFFSET, 0, IMAGE_BYTES / 4096, FALSE, TRUE) == STATUS_SUCCESS);
    State.Context = &Calls;
    State.Execute = Run;
    MmSystemRangeStart = SavedSystemStart;
}

static VOID
CheckSubmission(VOID)
{
    const LG110_GPU_SPAN Destination = {DST_VA, IMAGE_BYTES}, Source = {SRC_VA, IMAGE_BYTES};
    PULONGLONG Last = Leaf(DST_VA + 8294400 - 1) + (((DST_VA + 8294400 - 1) >> 12) & 511);
    ULONGLONG Saved;
    Ib = (uint32_t *)(Vram + IB_OFFSET / 8);
    Copy.hKmdProcess = &Copy;
    Copy.RootEntries = 1024;
    Copy.RootAddress.SegmentId = 1;
    Copy.RootGpuAddress = Adapter.Segment.DcAddress;
    Copy.IbVa = IB_VA;
    Copy.WordCount = Lg110BuildXdmaCopy(Ib, 64, Destination, Source, 8294400);
    HOST_CHECK(Copy.WordCount == 24);
    CheckQueue();
    HOST_CHECK(Flush(0) == STATUS_SUCCESS);
    HOST_CHECK(Lg110ExecuteResidentCopy(&State, &Copy, &Result) == STATUS_SUCCESS && Calls == 1);
    *Last ^= 8;
    HOST_CHECK(Lg110ExecuteResidentCopy(&State, &Copy, &Result) != STATUS_SUCCESS);
    *Last ^= 8;
    Saved = Vram[0];
    Vram[0] = Adapter.Segment.DcAddress + IB_OFFSET + 1;
    HOST_CHECK(Lg110ExecuteResidentCopy(&State, &Copy, &Result) != STATUS_SUCCESS);
    Vram[0] = Saved;
    Copy.hKmdProcess = &Adapter;
    HOST_CHECK(Lg110ExecuteResidentCopy(&State, &Copy, &Result) != STATUS_SUCCESS);
    Copy.hKmdProcess = &Copy;
    Ib[4] ^= 8;
    HOST_CHECK(Lg110ExecuteResidentCopy(&State, &Copy, &Result) != STATUS_SUCCESS);
    Ib[4] ^= 8;
    HOST_CHECK(Map(1, DST_VA + 4096, DST_OFFSET, 4096, 1, TRUE, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Lg110ExecuteResidentCopy(&State, &Copy, &Result) != STATUS_SUCCESS);
    HOST_CHECK(Map(1, DST_VA + 4096, DST_OFFSET, 4096, 1, TRUE, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Lg110ExecuteResidentCopy(&State, &Copy, &Result) != STATUS_SUCCESS);
    HOST_CHECK(Flush(0) == STATUS_SUCCESS);
    HOST_CHECK(Lg110ExecuteResidentCopy(&State, &Copy, &Result) == STATUS_SUCCESS && Calls == 2);
    HOST_CHECK(Notify(2, 0, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Notify(2, SRC_OFFSET, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Lg110ExecuteResidentCopy(&State, &Copy, &Result) != STATUS_SUCCESS);
    Copy.WordCount = Lg110BuildXdmaFill(Ib, 64, Destination, 0xff236781, 8294400);
    HOST_CHECK(Lg110ExecuteResidentCopy(&State, &Copy, &Result) == STATUS_SUCCESS && Calls == 3);
    HOST_CHECK(Notify(1, SRC_OFFSET, TRUE) != STATUS_SUCCESS);
    HOST_CHECK(Lg110ExecuteResidentCopy(&State, &Copy, &Result) != STATUS_SUCCESS && Calls == 3);
    HOST_CHECK(Lg110ForgetProcess(&State, &Copy) == STATUS_SUCCESS && IsListEmpty(&State.Processes));
}

int main(void)
{
    LG110_RESOURCES *Resources = &Adapter.Resources;
    LG110_LAYOUT Layouts[] = {{LG110_LAYOUT_COPY_IB, 0, 0, 0, LG110_COPY_IB_BYTES},
                              {LG110_LAYOUT_BGRA8, 1920, 1080, 7680, IMAGE_BYTES},
                              {LG110_LAYOUT_BGRA8, 1920, 1080, 7680, IMAGE_BYTES}};
    DXGKARG_CREATEALLOCATION Create = {0};
    DXGKARG_DESTROYALLOCATION Destroy = {0};
    HANDLE Handles[3];
    Lg110InstallRenderCallbacks(&Ddi);
    Adapter.DeviceHandle = Resources;
    Resources->Bar0.Base.QuadPart = 0xe481116d000LL;
    Resources->Bar0.Length = 256;
    Resources->Bar4.Base.QuadPart = 0xe4811100000LL;
    Resources->Bar4.Length = 65536;
    Resources->Vram.Base.QuadPart = 0xe4800000000LL;
    Resources->Vram.Length = 256u << 20;
    Adapter.Gop = Resources->Vram;
    Adapter.Gop.Length = 8u << 20;
    Adapter.GpuPageBytes = 4096;
    HOST_CHECK(Lg110FindVram(Resources, &Adapter.Gop, NULL, 0, sizeof(Vram), 16384, &Adapter.Segment) == STATUS_SUCCESS);
    HOST_CHECK(Lg110InitializeResidency(&State, &Adapter, (volatile ULONG *)Vram, Run, &Calls) == STATUS_SUCCESS);
    Create.NumAllocations = 3;
    Create.pAllocationInfo = Infos;
    for (ULONG Index = 0; Index < 3; ++Index)
    {
        Infos[Index].pPrivateDriverData = Layouts + Index;
        Infos[Index].PrivateDriverDataSize = sizeof(LG110_LAYOUT);
    }
    Render.Objects.SegmentBytes = sizeof(Vram);
    HOST_CHECK(Ddi.DxgkDdiCreateAllocation(&Render, &Create) == STATUS_SUCCESS);
    for (ULONG Index = 0; Index < 3; ++Index)
        Handles[Index] = Infos[Index].hAllocation;
    Destroy.pAllocationList = Handles;
    Destroy.NumAllocations = 3;
    HOST_CHECK(Notify(0, IB_OFFSET, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Notify(1, DST_OFFSET, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Notify(2, SRC_OFFSET, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Map(0, IB_VA, IB_OFFSET, 0, 64, TRUE, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Map(0, IB_VA, IB_OFFSET, 0, 64, FALSE, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Map(1, DST_VA, SRC_OFFSET, 0, 1, TRUE, TRUE) != STATUS_SUCCESS);
    HOST_CHECK(Map(1, DST_VA, DST_OFFSET, 0, IMAGE_BYTES / 4096, TRUE, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Map(2, SRC_VA, SRC_OFFSET, 0, IMAGE_BYTES / 4096, FALSE, TRUE) == STATUS_SUCCESS);
    CheckSubmission();
    HOST_CHECK(Ddi.DxgkDdiDestroyAllocation(&Render, &Destroy) == STATUS_SUCCESS);
    HOST_CHECK(IsListEmpty(&State.Residents));
    return HOST_CHECK_DONE();
}
