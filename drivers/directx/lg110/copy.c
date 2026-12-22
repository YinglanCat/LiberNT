/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Rebuild authorized XDMA commands in an isolated VRAM address space
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "copy.h"
#include "vm.h"
#include "../../../dll/directx/lg110/lg110_packets.h"

#define LG_COPY_TAG 'x01L'
#define LG_COPY_PAGE 4096u
#define LG_COPY_IB_VA (1ULL << 20)
#define LG_COPY_DST_VA (1ULL << 30)
#define LG_COPY_SRC_VA (2ULL << 30)

static BOOLEAN
LocalRun(const LG110_PLACEMENT *Segment, const LG110_XDMA_BINDING *Binding, ULONGLONG Va,
         BOOLEAN Write, LG110_VM_RUN *Run, LG110_GPU_SPAN *Span)
{
    const LG110_XDMA_MAPPING *Map = Binding->Mapping;
    const LG110_ALLOCATION *Allocation;
    if (!Map || !Map->Resident || !(Write ? Map->Writable : Map->Readable) ||
        !Map->Backing || Binding->Offset >= Map->SizeBytes || Map->SizeBytes > (1ULL << 30))
        return FALSE;
    Allocation = Map->Backing;
    /* A tiled BGRA8 allocation is a valid source: dual-use textures draw from
     * their tiled render backing and the texture descriptor selects that
     * layout. It is read-only here (Write == FALSE); the destination still
     * requires a tiled BGRA8 target checked by the caller. */
    if (Allocation->Magic != LG110_ALLOCATION_TAG ||
        (Allocation->Layout.Kind != LG110_LAYOUT_BGRA8 && Allocation->Layout.Kind != LG110_LAYOUT_BGRX8 &&
         Allocation->Layout.Kind != LG110_LAYOUT_RG32_FLOAT &&
         !(Allocation->Layout.Kind == LG110_LAYOUT_TILED_BGRA8 && !Write)) ||
        !Allocation->ResidentLink.Flink || Allocation->SegmentOffset >= Segment->Cpu.Length ||
        Allocation->Layout.Bytes > Segment->Cpu.Length - Allocation->SegmentOffset ||
        Map->BackingOffset >= Allocation->Layout.Bytes || Map->SizeBytes > Allocation->Layout.Bytes - Map->BackingOffset)
        return FALSE;
    Run->GpuVa = Va;
    Run->Dma = Segment->DcAddress + Allocation->SegmentOffset + Map->BackingOffset;
    Run->Bytes = (ULONG)Map->SizeBytes;
    Run->Writable = Write;
    Span->GpuVa = Va + Binding->Offset;
    Span->SizeBytes = Map->SizeBytes - Binding->Offset;
    return TRUE;
}

static ULONG
Rebuild(const LG110_XDMA_REQUEST *Request, LG110_GPU_SPAN Destination, LG110_GPU_SPAN Source, uint32_t *Ib)
{
    const ULONG Capacity = LG110_COPY_IB_BYTES / sizeof(*Ib);
    switch (Request->Operation)
    {
        case Lg110XdmaFill:
            return (ULONG)Lg110BuildXdmaFill(Ib, Capacity, Destination, Request->Pattern, Request->Bytes);
        case Lg110XdmaCopy:
            return (ULONG)Lg110BuildXdmaCopy(Ib, Capacity, Destination, Source, Request->Bytes);
        case Lg110XdmaCopyRect:
            return (ULONG)Lg110BuildXdmaCopyRect(Ib, Capacity, Destination, Request->DestinationPitch,
                                                 Source, Request->SourcePitch, Request->Bytes, Request->Rows);
        default:
            return 0;
    }
}

static volatile LONG64 LgPubSubmit, LgPubWaitGfx, LgPubWaitXdma;
static volatile LONG LgPubGfxCalls, LgPubXdmaCalls;

static NTSTATUS
PublishIb(LG110_COPY_QUEUE *Queue, BOOLEAN Graphics, const ULONG *Image, ULONG Words, ULONG IbWords,
            LG110_RESIDENCY *State, const LG110_COPY_SUBMISSION *Paging, LG110_COPY_RESULT *Result)
{
    LG110_XDMA_RING *Ring = Graphics ? Queue->Graphics : Queue->Ring;
    ULONG Index, Sequence;
    NTSTATUS Status;

    KeWaitForSingleObject(Queue->EngineMutex, Executive, KernelMode, FALSE, NULL);
    Status = STATUS_INVALID_DEVICE_STATE;
    if (Ring->Memory.GartBytes != (128u << 20) ||
        Ring->Resources.Vram.Base.QuadPart != Queue->Adapter->Resources.Vram.Base.QuadPart ||
        Ring->Resources.Vram.Length != Queue->Adapter->Resources.Vram.Length)
        goto Exit;
    Sequence = Ring->Sequence + 1;
    if (!Sequence)
        Sequence = 1;
    Status = Lg110CheckIbSubmission(Ring, Graphics, IbWords, Sequence);
    if (Status != STATUS_SUCCESS)
    {
        if (Ring->Phase == Lg110RingUncertain)
            goto Fault;
        goto Exit;
    }
    Status = Queue->CheckInterrupts(Queue->Owner);
    if (Status != STATUS_SUCCESS)
        goto Fault;
    if (Paging && !Lg110CheckPagingPages(State, Paging))
    {
        Status = STATUS_INVALID_PARAMETER;
        goto Exit;
    }
    for (Index = 0; Index < Words; ++Index)
        Queue->Cpu[Index] = Image[Index];
    KeMemoryBarrier();
    if (Queue->Cpu[Words - 1] != Image[Words - 1])
    {
        Status = STATUS_DEVICE_DATA_ERROR;
        goto Fault;
    }
    {
        ULONGLONG P0 = KeQueryInterruptTime();
        if (Graphics)
            Status = Lg110SubmitGfxVmIb(Ring, Queue->Vmid, Queue->Pasid, Queue->Scratch.DcAddress,
                                        LG_COPY_IB_VA, IbWords, Sequence);
        else
            Status = Lg110SubmitXdmaVmIb(Ring, Paging ? 3 : Queue->Vmid, Paging ? 3 : Queue->Pasid,
                                         Queue->Scratch.DcAddress, LG_COPY_IB_VA, IbWords, Sequence);
        LgPubSubmit += (LONG64)(KeQueryInterruptTime() - P0);
    }
    if (Status == STATUS_INVALID_PARAMETER && Ring->Phase == Lg110RingReady)
        goto Exit;
    Result->Graphics = Graphics;
    Result->Sequence = Sequence;
    if (Status == STATUS_SUCCESS)
    {
        ULONGLONG P1 = KeQueryInterruptTime();
        Status = Graphics ? Lg110WaitGfxFence(Ring, LG110_GFX_MAX_WAIT_US) : Lg110PollXdmaFence(Ring, 100000);
        if (Graphics) LgPubWaitGfx += (LONG64)(KeQueryInterruptTime() - P1);
        else LgPubWaitXdma += (LONG64)(KeQueryInterruptTime() - P1);
    }
    {
        LONG C = InterlockedIncrement(Graphics ? &LgPubGfxCalls : &LgPubXdmaCalls);
        if ((C & 63) == 0)
        {
            DbgPrintEx(0, 0, "LG110PUB: %s n=%ld submit=%I64d wait=%I64d us\n", Graphics ? "gfx" : "xdma", C,
                       LgPubSubmit / 640, (Graphics ? LgPubWaitGfx : LgPubWaitXdma) / 640);
            InterlockedExchange64(&LgPubSubmit, 0);
            if (Graphics) InterlockedExchange64(&LgPubWaitGfx, 0); else InterlockedExchange64(&LgPubWaitXdma, 0);
        }
    }
    if (Status == STATUS_SUCCESS)
        Status = Queue->CheckInterrupts(Queue->Owner);
    if (Status == STATUS_SUCCESS)
    {
        Result->FlushFence = Ring->Memory.Fence.Cpu[2];
        Result->FinalFence = Ring->Memory.Fence.Cpu[0];
        if (Result->FlushFence == Sequence && Result->FinalFence == Sequence)
            goto Exit;
        Status = STATUS_DEVICE_DATA_ERROR;
    }
Fault:
    Queue->Quiesce(Queue->Owner);
    if (Status == STATUS_INVALID_PARAMETER)
        Status = STATUS_IO_DEVICE_ERROR;
Exit:
    KeReleaseMutex(Queue->EngineMutex, FALSE);
    return Status;
}

NTSTATUS
Lg110ExecutePrivateCopy(PVOID Context, const LG110_XDMA_REQUEST *Request, LG110_COPY_RESULT *Result)
{
    LG110_COPY_QUEUE *Queue = Context;
    const LG110_PLACEMENT *Segment, *Scratch;
    LG110_VM_RUN Runs[3];
    LG110_GPU_SPAN Destination, Source = {0};
    ULONG Count = 2, Pages = 4, Bytes, IbWords, Index;
    PULONGLONG Image;
    uint32_t *Ib;
    NTSTATUS Status;

    if (!Queue || !Queue->Adapter || !Queue->Ring || !Queue->EngineMutex || !Queue->CheckInterrupts ||
        !Queue->Quiesce || !Queue->Cpu || ((ULONG_PTR)Queue->Cpu & 3) || !Request || !Result ||
        KeGetCurrentIrql() != PASSIVE_LEVEL || Queue->Adapter->GpuPageBytes != LG_COPY_PAGE)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Result, sizeof(*Result));
    Segment = &Queue->Adapter->Segment;
    Scratch = &Queue->Scratch;
    if (!Lg110ValidPlacement(&Queue->Adapter->Resources, &Queue->Adapter->Gop, Scratch) ||
        !Lg110ValidPlacement(&Queue->Adapter->Resources, &Queue->Adapter->Gop, Segment) ||
        (Scratch->Offset < Segment->Offset + Segment->Cpu.Length && Segment->Offset < Scratch->Offset + Scratch->Cpu.Length) ||
        !LocalRun(Segment, &Request->Destination, LG_COPY_DST_VA, TRUE, &Runs[1], &Destination))
        return STATUS_INVALID_PARAMETER;
    if (Request->Operation != Lg110XdmaFill)
    {
        if (!LocalRun(Segment, &Request->Source, LG_COPY_SRC_VA, FALSE, &Runs[2], &Source))
            return STATUS_INVALID_PARAMETER;
        if (Request->Source.Mapping == Request->Destination.Mapping)
            Source.GpuVa = LG_COPY_DST_VA + Request->Source.Offset;
        else
            ++Count;
    }
    for (Index = 1; Index < Count; ++Index)
        Pages += 1 + ((Runs[Index].Bytes + (1u << 21) - 1) >> 21);
    Bytes = Pages * LG_COPY_PAGE;
    if (Bytes + LG110_COPY_IB_BYTES > Scratch->Cpu.Length)
        return STATUS_INVALID_PARAMETER;
    Image = ExAllocatePool2(POOL_FLAG_NON_PAGED, Bytes + LG110_COPY_IB_BYTES, LG_COPY_TAG);
    if (!Image)
        return STATUS_INVALID_PARAMETER;
    Ib = (uint32_t *)(Image + Bytes / sizeof(*Image));
    IbWords = Rebuild(Request, Destination, Source, Ib);
    Runs[0] = (LG110_VM_RUN){LG_COPY_IB_VA, Scratch->DcAddress + Bytes,
                             ALIGN_UP_BY(IbWords * sizeof(*Ib), LG_COPY_PAGE), FALSE};
    Status = Lg110StageVramVm(Image, Bytes, Scratch->DcAddress, Runs, Count);
    if (Status == STATUS_SUCCESS)
        Status = PublishIb(Queue, FALSE, (PULONG)Image, Bytes / sizeof(ULONG) + IbWords, IbWords, NULL, NULL, Result);
    ExFreePoolWithTag(Image, LG_COPY_TAG);
    return Status;
}

static volatile LONG64 LgRectRebuild, LgRectTotal;
static volatile LONG LgRectCalls;

static BOOLEAN
RebuildTexture(PUCHAR Storage, const LG110_RESIDENT_DRAW *Draw, LG110_GPU_SPAN Source, LG110_GPU_SPAN Target)
{
    const LG110_XDMA_BINDING *Code = &Draw->Rect.Storage;
    const LG110_XDMA_MAPPING *Input = Draw->Source.Mapping;
    const LG110_XDMA_MAPPING *Output = Draw->Rect.Target.Mapping;
    LG110_GPU_SPAN Original = {Code->Mapping->GpuVa + Code->Offset, LG110_DRAW_STORAGE};
    LG110_GPU_SPAN Private = {LG_COPY_IB_VA, LG110_DRAW_STORAGE};
    LG110_GPU_SPAN OriginalSource = {0};
    if (Input)
        OriginalSource = (LG110_GPU_SPAN){Input->GpuVa, Input->SizeBytes};
    if (!Lg110PackTextureRect(Storage, LG110_DRAW_STORAGE, Original,
                              (LG110_GPU_SPAN){Output->GpuVa, Output->SizeBytes},
                              OriginalSource, &Draw->Texture))
    {
        DbgPrintEx(0, 0, "LG110TEX: reject rebuild pack1 mode=%lu stiled=%lu sw=%lu sh=%lu sp=%lu tw=%lu th=%lu tp=%lu origsrc=%I64x+%I64x\n",
                   Draw->Texture.Style.Mode, Draw->Texture.SourceTiled, Draw->Texture.SourceWidth,
                   Draw->Texture.SourceHeight, Draw->Texture.SourcePitchBytes, Draw->Texture.Target.Width,
                   Draw->Texture.Target.Height, Draw->Texture.Target.PitchBytes, OriginalSource.GpuVa,
                   OriginalSource.SizeBytes);
        return FALSE;
    }
    if (!RtlEqualMemory(Storage, Draw->Snapshot, LG110_DRAW_STORAGE))
    {
        ULONG Diff = 0;
        while (Diff < LG110_DRAW_STORAGE / 4 && Storage[Diff] == Draw->Snapshot[Diff])
            ++Diff;
        DbgPrintEx(0, 0, "LG110TEX: reject mismatch word=%lu rebuilt=%08lx snapshot=%08lx mode=%lu stiled=%lu sw=%lu sp=%lu tw=%lu tp=%lu imglk=%08lx %08lx %08lx %08lx %08lx\n",
                   Diff, Diff < LG110_DRAW_STORAGE / 4 ? Storage[Diff] : 0,
                   Diff < LG110_DRAW_STORAGE / 4 ? Draw->Snapshot[Diff] : 0,
                   Draw->Texture.Style.Mode, Draw->Texture.SourceTiled, Draw->Texture.SourceWidth,
                   Draw->Texture.SourcePitchBytes, Draw->Texture.Target.Width, Draw->Texture.Target.PitchBytes,
                   Draw->Snapshot[LG110_TEXTURE_IMAGE_OFFSET / 4 + 0], Draw->Snapshot[LG110_TEXTURE_IMAGE_OFFSET / 4 + 1],
                   Draw->Snapshot[LG110_TEXTURE_IMAGE_OFFSET / 4 + 2], Draw->Snapshot[LG110_TEXTURE_IMAGE_OFFSET / 4 + 3],
                   Draw->Snapshot[LG110_TEXTURE_IMAGE_OFFSET / 4 + 4]);
        return FALSE;
    }
    if (!Lg110PackTextureRect(Storage, LG110_DRAW_STORAGE, Private, Target, Source, &Draw->Texture))
    {
        DbgPrintEx(0, 0, "LG110TEX: reject rebuild pack2 mode=%lu stiled=%lu\n", Draw->Texture.Style.Mode, Draw->Texture.SourceTiled);
        return FALSE;
    }
    return TRUE;
}

NTSTATUS
Lg110ExecutePrivateRect(PVOID Context, const LG110_RESIDENT_DRAW *Draw, LG110_COPY_RESULT *Result)
{
    LG110_COPY_QUEUE *Queue = Context;
    const LG110_PLACEMENT *Segment, *Scratch;
    const LG110_RECT_REQUEST *Request;
    const LG110_ALLOCATION *Target;
    LG110_VM_RUN Runs[3];
    LG110_GPU_SPAN Destination, Source = {0};
    ULONG Count = 2, Pages, Tables;
    PULONGLONG Image;
    PUCHAR Storage;
    NTSTATUS Status;
    ULONGLONG DiagStart = KeQueryInterruptTime();

    if (!Queue || !Queue->Graphics || !Queue->Adapter || !Queue->Adapter->GraphicsReady ||
        !Draw || !Draw->Rect.Target.Mapping || !Result || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    if ((Draw->Rect.Blend.Control == LG110_BLEND_INVERT || Draw->Texture.Blend == LG110_TEXTURE_INVERT) &&
        Queue->Adapter->InverseBlendReady != TRUE)
        return STATUS_INVALID_PARAMETER;
    Request = &Draw->Rect;
    if (Request->Triangle && (Draw->Source.Mapping || Draw->Texture.Style.Mode == LG110_WINDOW_BORDER))
        return STATUS_INVALID_PARAMETER;
    Segment = &Queue->Adapter->Segment;
    Scratch = &Queue->Scratch;
    Target = Request->Target.Mapping->Backing;
    if (!Target || Target->Magic != LG110_ALLOCATION_TAG || !Target->ResidentLink.Flink ||
        Target->Layout.Kind != LG110_LAYOUT_TILED_BGRA8 || Target->SegmentOffset >= Segment->Cpu.Length ||
        Target->Layout.Bytes > Segment->Cpu.Length - Target->SegmentOffset ||
        !Lg110ValidPlacement(&Queue->Adapter->Resources, &Queue->Adapter->Gop, Scratch) ||
        (Scratch->Offset < Segment->Offset + Segment->Cpu.Length && Segment->Offset < Scratch->Offset + Scratch->Cpu.Length))
        return STATUS_INVALID_PARAMETER;
    Destination = (LG110_GPU_SPAN){LG_COPY_DST_VA, Target->Layout.Bytes};
    Runs[1] = (LG110_VM_RUN){LG_COPY_DST_VA, Segment->DcAddress + Target->SegmentOffset, Target->Layout.Bytes, TRUE};
    Pages = 5 + ((Runs[1].Bytes + (1u << 21) - 1) >> 21);
    if (Draw->Source.Mapping)
    {
        if (!LocalRun(Segment, &Draw->Source, LG_COPY_SRC_VA, FALSE, &Runs[2], &Source))
            return STATUS_INVALID_PARAMETER;
        Pages += 1 + ((Runs[2].Bytes + (1u << 21) - 1) >> 21);
        ++Count;
    }
    Tables = ALIGN_UP_BY(Pages * LG_COPY_PAGE, LG110_CODE_PAGE);
    if (Tables + LG110_DRAW_STORAGE > Scratch->Cpu.Length)
        return STATUS_INVALID_PARAMETER;
    Image = ExAllocatePool2(POOL_FLAG_NON_PAGED, Tables + LG110_DRAW_STORAGE, LG_COPY_TAG);
    if (!Image)
        return STATUS_INVALID_PARAMETER;
    Runs[0] = (LG110_VM_RUN){LG_COPY_IB_VA, Scratch->DcAddress + Tables, LG110_DRAW_STORAGE, FALSE};
    Status = Lg110StageVramVm(Image, Tables, Scratch->DcAddress, Runs, Count);
    Storage = (PUCHAR)Image + Tables;
    if (Status == STATUS_SUCCESS && (Draw->Source.Mapping || Draw->Texture.Style.Mode == LG110_WINDOW_BORDER))
    {
        ULONGLONG R0 = KeQueryInterruptTime();
        BOOLEAN Ok = RebuildTexture(Storage, Draw, Source, Destination);
        LgRectRebuild += (LONG64)(KeQueryInterruptTime() - R0);
        if (!Ok)
            Status = STATUS_INVALID_PARAMETER;
    }
    else if (Status == STATUS_SUCCESS)
    {
        LG110_DRAW Solid;
        LG110_TILED_LAYOUT Layout = {Target->Layout.Width, Target->Layout.Height, Target->Layout.Pitch};
        if (!Lg110BuildSolidDraw(Request, Layout, (LG110_GPU_SPAN){LG_COPY_IB_VA, LG110_DRAW_STORAGE},
                                 Destination, &Solid))
            Status = STATUS_INVALID_PARAMETER;
        else
        {
            RtlCopyMemory(Storage, Solid.Ib, sizeof(Solid.Ib));
            RtlCopyMemory(Storage + LG110_CODE_PAGE, Solid.Vertex, sizeof(Solid.Vertex));
            RtlCopyMemory(Storage + 2 * LG110_CODE_PAGE, Solid.Pixel, sizeof(Solid.Pixel));
        }
    }
    if (Status == STATUS_SUCCESS)
        Status = PublishIb(Queue, TRUE, (PULONG)Image, (Tables + LG110_DRAW_STORAGE) / sizeof(ULONG),
                           LG110_DRAW_WORDS, NULL, NULL, Result);
    ExFreePoolWithTag(Image, LG_COPY_TAG);
    LgRectTotal += (LONG64)(KeQueryInterruptTime() - DiagStart);
    {
        LONG C = InterlockedIncrement(&LgRectCalls);
        if ((C & 63) == 0)
        {
            DbgPrintEx(0, 0, "LG110RECTIME: n=%ld rebuild=%I64d us total=%I64d us\n", C,
                       LgRectRebuild / 640, LgRectTotal / 640);
            InterlockedExchange64(&LgRectRebuild, 0);
            InterlockedExchange64(&LgRectTotal, 0);
        }
    }
    return Status;
}

NTSTATUS
Lg110ReadVram(LG110_COPY_QUEUE *Queue, LG110_PAGING_DMA *Dma, ULONG Offset, ULONG Bytes, PVOID Output)
{
    const LG110_PLACEMENT *Segment = &Queue->Adapter->Segment;
    ULONG Start = ALIGN_DOWN_BY(Offset, LG_COPY_PAGE), TableBytes, Words;
    LG110_COPY_RESULT Result = {0};
    LG110_VM_RUN Runs[3];
    NTSTATUS Status;
    if (!Dma->Cpu || !Dma->Tables || !Dma->Bus || Dma->Bus % LG_COPY_PAGE ||
        Dma->Bus > (1ULL << Queue->Adapter->DmaBits) - LG110_PAGING_DMA_BYTES ||
        !Bytes || Bytes > LG110_PAGING_WINDOW_BYTES || Offset >= Segment->Cpu.Length ||
        Bytes > Segment->Cpu.Length - Offset || ((Offset | Bytes) & 7))
        return STATUS_INVALID_PARAMETER;
    Runs[0] = (LG110_VM_RUN){LG_COPY_IB_VA, Dma->Bus, LG_COPY_PAGE, FALSE};
    Runs[1] = (LG110_VM_RUN){LG110_PAGING_WINDOW_VA, Dma->Bus + LG110_PAGING_IB_BYTES,
                             ALIGN_UP_BY(Bytes, LG_COPY_PAGE), TRUE};
    Runs[2] = (LG110_VM_RUN){LG110_PAGING_LOCAL_VA, Segment->DcAddress + Start,
                             ALIGN_UP_BY(Offset - Start + Bytes, LG_COPY_PAGE), FALSE};
    Status = Lg110StagePagingVm(Dma->Tables, (ULONG)min(Dma->TableCapacity, Queue->Scratch.Cpu.Length),
                                Queue->Scratch.DcAddress, Runs, RTL_NUMBER_OF(Runs), &TableBytes);
    if (Status != STATUS_SUCCESS)
        return Status;
    Words = (ULONG)Lg110BuildXdmaCopy((uint32_t *)Dma->Cpu, LG_COPY_PAGE / sizeof(uint32_t),
                                      (LG110_GPU_SPAN){Runs[1].GpuVa, Bytes},
                                      (LG110_GPU_SPAN){Runs[2].GpuVa + (Offset - Start), Bytes}, Bytes);
    if (!Words)
        return STATUS_INVALID_PARAMETER;
    KeMemoryBarrier();
    Status = PublishIb(Queue, FALSE, (PULONG)Dma->Tables, TableBytes / sizeof(ULONG), Words, NULL, NULL, &Result);
    if (Status == STATUS_SUCCESS)
    {
        KeMemoryBarrier();
        RtlCopyMemory(Output, Dma->Cpu + LG110_PAGING_IB_BYTES, Bytes);
    }
    return Status;
}

NTSTATUS
Lg110ExecutePaging(LG110_COPY_QUEUE *Queue, LG110_RESIDENCY *State, const LG110_COPY_SUBMISSION *Submission,
                   LG110_PAGING_DMA *Dma, LG110_COPY_RESULT *Result)
{
    const LG110_PAGING_PRIVATE *Private = Submission->PagingData;
    ULONG Bytes = Submission->WordCount * sizeof(ULONG);
    const LG110_PLACEMENT *Segment = &Queue->Adapter->Segment;
    LG110_VM_RUN Runs[3];
    ULONG Count = 1, Start, End, TableBytes;
    NTSTATUS Status;

    if (!Private || Private->PageCount > LG110_PAGING_WINDOW_PAGES || !Dma || !Dma->Cpu || !Dma->Tables ||
        !Dma->Bus || Dma->Bus % LG_COPY_PAGE || Dma->Bus > (1ULL << Queue->Adapter->DmaBits) - LG110_PAGING_DMA_BYTES ||
        !Submission->WordCount || Submission->WordCount > LG110_PAGING_IB_BYTES / sizeof(ULONG) ||
        !Private->Ib.Cpu || Private->Ib.Bytes != Bytes || Private->LocalStart >= Private->LocalEnd ||
        Private->LocalEnd > Segment->Cpu.Length ||
        (ULONG_PTR)Private->Ib.Cpu < (ULONG_PTR)MM_SYSTEM_RANGE_START ||
        (ULONGLONG)MmGetPhysicalAddress(Private->Ib.Cpu).QuadPart != Submission->PagingPhysical)
        return STATUS_INVALID_PARAMETER;
    Start = ALIGN_DOWN_BY(Private->LocalStart, LG_COPY_PAGE);
    End = ALIGN_UP_BY(Private->LocalEnd, LG_COPY_PAGE);
    KeWaitForSingleObject(&State->Mutex, Executive, KernelMode, FALSE, NULL);
    Runs[0] = (LG110_VM_RUN){LG_COPY_IB_VA, Dma->Bus, ALIGN_UP_BY(Bytes, LG_COPY_PAGE), FALSE};
    if (Private->PageCount)
    {
        Runs[Count++] = (LG110_VM_RUN){LG110_PAGING_WINDOW_VA, Dma->Bus + LG110_PAGING_IB_BYTES,
                                      Private->PageCount * LG_COPY_PAGE, Private->WriteToSystem};
    }
    Runs[Count++] = (LG110_VM_RUN){LG110_PAGING_LOCAL_VA + Start, Segment->DcAddress + Start, End - Start, TRUE};
    Status = Lg110StagePagingVm(Dma->Tables, (ULONG)min(Dma->TableCapacity, Queue->Scratch.Cpu.Length),
                                Queue->Scratch.DcAddress, Runs, Count, &TableBytes);
    if (Status == STATUS_SUCCESS && Private->PageCount && !Private->WriteToSystem)
        Status = Lg110CopyPagingWindow(Private, Dma->Cpu + LG110_PAGING_IB_BYTES, TRUE);
    if (Status == STATUS_SUCCESS)
    {
        RtlCopyMemory(Dma->Cpu, Private->Ib.Cpu, Bytes);
        Status = PublishIb(Queue, FALSE, (PULONG)Dma->Tables, TableBytes / sizeof(ULONG),
                           Submission->WordCount, State, Submission, Result);
    }
    if (Status == STATUS_SUCCESS && Private->PageCount && Private->WriteToSystem)
    {
        KeMemoryBarrier();
        Status = Lg110CopyPagingWindow(Private, Dma->Cpu + LG110_PAGING_IB_BYTES, FALSE);
    }
    KeReleaseMutex(&State->Mutex, FALSE);
    return Status;
}
