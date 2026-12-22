/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Authorize private XDMA submissions against current VidMm GPUVA and VRAM ownership
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "residency.h"
#include "paging.h"

#define LG_MAP_TAG 'm01L'
#define LG_IB_TAG 'i01L'
#define LG_PTE_BYTES 4096u

typedef struct _LG110_MAP_SET
{
    LIST_ENTRY Link;
    HANDLE Process;
    ULONGLONG PublishedRoot;
    ULONG Count;
    LG110_XDMA_MAPPING Maps[ANYSIZE_ARRAY];
} LG110_MAP_SET;

C_ASSERT(FIELD_OFFSET(LG110_MAP_SET, Link) == 0);
C_ASSERT(FIELD_OFFSET(LG110_ALLOCATION, ResidentLink) == 0);

NTSTATUS
Lg110InitializeResidency(LG110_RESIDENCY *State, const LG110_COPY_ADAPTER *Adapter,
                         const volatile ULONG *Segment, LG110_EXECUTE_COPY Execute, PVOID Context)
{
    if (!State || !Adapter || !Segment || ((ULONG_PTR)Segment & 3) || !Execute ||
        Adapter->GpuPageBytes != LG_PTE_BYTES || !Adapter->DeviceHandle ||
        !Lg110ValidPlacement(&Adapter->Resources, &Adapter->Gop, &Adapter->Segment) ||
        Adapter->Segment.Cpu.Length > MAXULONG || (Adapter->Segment.Cpu.Length % LG110_LAYOUT_PAGE))
        return STATUS_INVALID_PARAMETER;
    KeInitializeMutex(&State->Mutex, 0);
    InitializeListHead(&State->Residents);
    InitializeListHead(&State->Processes);
    State->Adapter = Adapter;
    State->Segment = Segment;
    State->Execute = Execute;
    State->ExecuteRect = NULL;
    State->Read = NULL;
    State->Context = Context;
    return STATUS_SUCCESS;
}

static LG110_MAP_SET *
FindMaps(LG110_RESIDENCY *State, HANDLE Process)
{
    PLIST_ENTRY Link;
    for (Link = State->Processes.Flink; Link != &State->Processes; Link = Link->Flink)
    {
        LG110_MAP_SET *Set = (LG110_MAP_SET *)Link;
        if (Set->Process == Process)
            return Set;
    }
    return NULL;
}

static VOID
DeleteMaps(LG110_MAP_SET *Set)
{
    RemoveEntryList(&Set->Link);
    ExFreePoolWithTag(Set, LG_MAP_TAG);
}

NTSTATUS
Lg110ForgetProcess(LG110_RESIDENCY *State, HANDLE Process)
{
    LG110_MAP_SET *Set;
    if (!State || !Process || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&State->Mutex, Executive, KernelMode, FALSE, NULL);
    Set = FindMaps(State, Process);
    if (Set)
        DeleteMaps(Set);
    KeReleaseMutex(&State->Mutex, FALSE);
    return STATUS_SUCCESS;
}

static LG110_ALLOCATION *
FindResident(LG110_RESIDENCY *State, const VOID *Handle)
{
    PLIST_ENTRY Link;
    for (Link = State->Residents.Flink; Link != &State->Residents; Link = Link->Flink)
    {
        LG110_ALLOCATION *Allocation = (LG110_ALLOCATION *)Link;
        if (Allocation == Handle)
            return Allocation;
    }
    return NULL;
}

static VOID
Evict(LG110_RESIDENCY *State, LG110_ALLOCATION *Allocation)
{
    PLIST_ENTRY Link = State->Processes.Flink;
    while (Link != &State->Processes)
    {
        LG110_MAP_SET *Set = (LG110_MAP_SET *)Link;
        ULONG Index, Count = 0;
        Link = Link->Flink;
        for (Index = 0; Index < Set->Count; ++Index)
            if (Set->Maps[Index].Backing != Allocation)
                Set->Maps[Count++] = Set->Maps[Index];
        Set->Count = Count;
        if (!Count)
            DeleteMaps(Set);
    }
    RemoveEntryList(&Allocation->ResidentLink);
    Allocation->ResidentLink.Flink = Allocation->ResidentLink.Blink = NULL;
    Allocation->SegmentOffset = 0;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
Lg110DestroyResidentAllocation(LG110_RESIDENCY *State, const DXGKARG_DESTROYALLOCATION *Args)
{
    NTSTATUS Status;
    ULONG Index;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!State || !State->Adapter)
        return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&State->Mutex, Executive, KernelMode, FALSE, NULL);
    ASSERT(KeReadStateMutex(&State->Mutex) == 0);
    Status = Lg110ValidateDestroyAllocation(Args);
    if (Status != STATUS_SUCCESS)
        goto Exit;
    for (Index = 0; Index < Args->NumAllocations; ++Index)
    {
        const LG110_ALLOCATION *Allocation = Args->pAllocationList[Index];
        if (Allocation->SegmentId != LG110_COPY_SEGMENT_ID ||
            (Allocation->ResidentLink.Flink && !FindResident(State, Args->pAllocationList[Index])))
        {
            Status = STATUS_INVALID_PARAMETER;
            goto Exit;
        }
    }
    for (Index = 0; Index < Args->NumAllocations; ++Index)
    {
        LG110_ALLOCATION *Allocation = Args->pAllocationList[Index];
        if (Allocation->ResidentLink.Flink)
            Evict(State, Allocation);
        Lg110FreeAllocation(Allocation);
    }
Exit:
    KeReleaseMutex(&State->Mutex, FALSE);
    return Status;
}

static NTSTATUS
Notify(LG110_RESIDENCY *State, const DXGK_BUILDPAGINGBUFFER_NOTIFYRESIDENCY *Args)
{
    LG110_ALLOCATION *Allocation = Args->hAllocation;
    const ULONGLONG Offset = Args->PhysicalAddress.SegmentOffset;
    const ULONGLONG Limit = State->Adapter->Segment.Cpu.Length;
    PLIST_ENTRY Link;

    if (!Allocation || Allocation->Magic != LG110_ALLOCATION_TAG ||
        Allocation->SegmentId != LG110_COPY_SEGMENT_ID)
        return STATUS_INVALID_PARAMETER;
    if (Allocation->ResidentLink.Flink)
    {
        if (!FindResident(State, Allocation))
            return STATUS_INVALID_PARAMETER;
        if (Args->Resident && Args->PhysicalAddress.SegmentId == Allocation->SegmentId &&
            Allocation->SegmentOffset == Offset)
            return STATUS_SUCCESS;
        Evict(State, Allocation);
    }
    if (!Args->Resident)
        return STATUS_SUCCESS;
    if (Args->PhysicalAddress.SegmentId != Allocation->SegmentId || Offset % LG110_LAYOUT_PAGE ||
        Offset >= Limit || Allocation->Layout.Bytes > Limit - Offset)
        return STATUS_GRAPHICS_INVALID_ALLOCATION_USAGE;
    for (Link = State->Residents.Flink; Link != &State->Residents; Link = Link->Flink)
    {
        LG110_ALLOCATION *Other = (LG110_ALLOCATION *)Link;
        if (Offset < Other->SegmentOffset + Other->Layout.Bytes && Other->SegmentOffset < Offset + Allocation->Layout.Bytes)
            return STATUS_GRAPHICS_INVALID_ALLOCATION_USAGE;
    }
    Allocation->SegmentOffset = Offset;
    InsertTailList(&State->Residents, &Allocation->ResidentLink);
    return STATUS_SUCCESS;
}

static VOID
AppendMap(LG110_MAP_SET *Set, LG110_XDMA_MAPPING Map)
{
    if (Set->Count)
    {
        LG110_XDMA_MAPPING *Last = &Set->Maps[Set->Count - 1];
        if (Last->Backing == Map.Backing && Last->Writable == Map.Writable &&
            Last->GpuVa + Last->SizeBytes == Map.GpuVa &&
            Last->BackingOffset + Last->SizeBytes == Map.BackingOffset)
        {
            Last->SizeBytes += Map.SizeBytes;
            return;
        }
    }
    Set->Maps[Set->Count++] = Map;
}

static NTSTATUS
UpdateMaps(LG110_RESIDENCY *State, const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update,
           ULONG First, ULONG End)
{
    const ULONGLONG BeginVa = Update->FirstPteVirtualAddress + First * LG_PTE_BYTES;
    const ULONGLONG EndVa = Update->FirstPteVirtualAddress + End * LG_PTE_BYTES;
    LG110_MAP_SET *Old = FindMaps(State, Update->hProcess), *New;
    LG110_ALLOCATION *Allocation = Update->hAllocation ? FindResident(State, Update->hAllocation) : NULL;
    ULONG Index, Count = Old ? Old->Count : 0;
    SIZE_T Capacity;

    if (!Update->hProcess || Count > (MAXULONG - 513))
        return STATUS_INVALID_PARAMETER;
    if (!Update->hAllocation && !Old)
        return STATUS_SUCCESS;
    Capacity = Count + (Update->hAllocation ? End - First : 0) + 1;
    if (Capacity > (MAXULONG_PTR - FIELD_OFFSET(LG110_MAP_SET, Maps)) / sizeof(LG110_XDMA_MAPPING))
        return STATUS_INSUFFICIENT_RESOURCES;
    New = ExAllocatePool2(POOL_FLAG_NON_PAGED, FIELD_OFFSET(LG110_MAP_SET, Maps) +
                          Capacity * sizeof(LG110_XDMA_MAPPING), LG_MAP_TAG);
    if (!New)
        return STATUS_NO_MEMORY;
    New->Process = Update->hProcess;
    for (Index = 0; Index < Count && Old->Maps[Index].GpuVa < BeginVa; ++Index)
    {
        LG110_XDMA_MAPPING Map = Old->Maps[Index];
        Map.SizeBytes = min(Map.SizeBytes, BeginVa - Map.GpuVa);
        AppendMap(New, Map);
    }
    for (Index = First; Update->hAllocation && Index < End; ++Index)
    {
        const DXGK_PTE *Pte = &Update->pPageTableEntries[Update->Flags.Repeat ? 0 : Index];
        const ULONGLONG Delta = Index * LG_PTE_BYTES;
        const ULONGLONG Offset = Update->AllocationOffsetInBytes + Delta;
        const ULONGLONG Va = Update->FirstPteVirtualAddress + Delta;
        LG110_XDMA_MAPPING Map;
        if (!Pte->Valid || !Pte->Segment)
            continue;
        if (!Allocation || Offset < Delta || Offset % LG_PTE_BYTES || Offset >= Allocation->Layout.Bytes ||
            Va < (1ULL << 20) || Va >= (1ULL << 40) - (1ULL << 20) ||
            Pte->PageAddress * (ULONGLONG)LG_PTE_BYTES != Allocation->SegmentOffset + Offset)
        {
            DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL,
                       "LG110: rejected resident mapping VA %I64x page %I64x offset %I64x resident %u\n",
                       Va, Pte->PageAddress, Offset, Allocation != NULL);
            ExFreePoolWithTag(New, LG_MAP_TAG);
            return STATUS_GRAPHICS_INVALID_ALLOCATION_USAGE;
        }
        Map = (LG110_XDMA_MAPPING){Update->hProcess, Allocation, Offset, Va, LG_PTE_BYTES, TRUE, TRUE, !Pte->ReadOnly};
        AppendMap(New, Map);
    }
    for (Index = 0; Index < Count; ++Index)
    {
        LG110_XDMA_MAPPING Map = Old->Maps[Index];
        if (Map.GpuVa + Map.SizeBytes <= EndVa)
            continue;
        if (Map.GpuVa < EndVa)
        {
            Map.BackingOffset += EndVa - Map.GpuVa;
            Map.SizeBytes -= EndVa - Map.GpuVa;
            Map.GpuVa = EndVa;
        }
        AppendMap(New, Map);
    }
    if (Old)
        DeleteMaps(Old);
    if (New->Count)
        InsertTailList(&State->Processes, &New->Link);
    else
        ExFreePoolWithTag(New, LG_MAP_TAG);
    return STATUS_SUCCESS;
}

static BOOLEAN
TableRange(LG110_RESIDENCY *State, ULONGLONG Address, ULONG Bytes)
{
    const LG110_PLACEMENT *Segment = &State->Adapter->Segment;
    ULONGLONG Offset = Address - Segment->DcAddress;
    PLIST_ENTRY Link;
    if (Offset % LG_PTE_BYTES || Offset >= Segment->Cpu.Length || Bytes > Segment->Cpu.Length - Offset)
        return FALSE;
    for (Link = State->Residents.Flink; Link != &State->Residents; Link = Link->Flink)
    {
        LG110_ALLOCATION *Allocation = (LG110_ALLOCATION *)Link;
        if (Offset < Allocation->SegmentOffset + Allocation->Layout.Bytes && Allocation->SegmentOffset < Offset + Bytes)
            return FALSE;
    }
    return TRUE;
}

static NTSTATUS
PublishRoot(LG110_RESIDENCY *State, const DXGK_BUILDPAGINGBUFFER_FLUSHTLB *Flush)
{
    const D3DGPU_PHYSICAL_ADDRESS *Address = &Flush->RootPageTableAddress;
    ULONGLONG Root = State->Adapter->Segment.DcAddress + Address->SegmentOffset;
    LG110_MAP_SET *Set = FindMaps(State, Flush->hProcess);

    if (!Flush->hProcess || Address->SegmentId != LG110_COPY_SEGMENT_ID ||
        !TableRange(State, Root, 2 * LG_PTE_BYTES) || Flush->StartVirtualAddress > Flush->EndVirtualAddress ||
        Flush->EndVirtualAddress > (1ULL << 40))
        return STATUS_INVALID_PARAMETER;
    /* VidMm roots are CPU-walked only; each private hardware root receives its own VM flush and fence. */
    if (Set)
        Set->PublishedRoot = Root;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY
Lg110BuildResidentPagingBuffer(HANDLE Handle, DXGKARG_BUILDPAGINGBUFFER *Args)
{
    LG110_RESIDENCY *State = Handle;
    NTSTATUS Status;
    ULONG First, End;
    PVOID Cursor;

    if (!State || !Args || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&State->Mutex, Executive, KernelMode, FALSE, NULL);
    if (Args->Operation == DXGK_OPERATION_NOTIFY_RESIDENCY)
        Status = Args->MultipassOffset ? STATUS_INVALID_PARAMETER : Notify(State, &Args->NotifyResidency);
    else if (Args->Operation == DXGK_OPERATION_FLUSH_TLB)
        Status = Args->MultipassOffset ? STATUS_INVALID_PARAMETER : PublishRoot(State, &Args->FlushTlb);
    else
    {
        BOOLEAN Physical = Args->Operation == DXGK_OPERATION_UPDATE_PAGE_TABLE &&
                           Args->UpdatePageTable.UpdateMode == DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;
        if (Physical)
        {
            const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update = &Args->UpdatePageTable;
            ULONGLONG Address = State->Adapter->Segment.DcAddress + Update->PageTableAddress.GpuPhysical.SegmentOffset;
            if (!Update->hProcess || !TableRange(State, Address, Update->PageTableLevel == 2 ? 8192 : 4096))
            {
                KeReleaseMutex(&State->Mutex, FALSE);
                return STATUS_INVALID_PARAMETER;
            }
        }
        First = Args->MultipassOffset;
        Cursor = Args->pDmaBuffer;
        Status = Lg110BuildPagingBuffer((HANDLE)State->Adapter, Args);
        if (Physical &&
            (Status == STATUS_SUCCESS || Status == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER))
        {
            End = Status == STATUS_SUCCESS ? Args->UpdatePageTable.NumPageTableEntries : Args->MultipassOffset;
            if (End > First)
            {
                LG110_MAP_SET *Set = FindMaps(State, Args->UpdatePageTable.hProcess);
                NTSTATUS Result = STATUS_SUCCESS;
                if (Set)
                    Set->PublishedRoot = 0;
                if (!Args->UpdatePageTable.PageTableLevel)
                    Result = UpdateMaps(State, &Args->UpdatePageTable, First, End);
                if (Result != STATUS_SUCCESS)
                {
                    Args->pDmaBuffer = Cursor;
                    Args->MultipassOffset = First;
                    Status = Result;
                }
            }
        }
    }
    KeReleaseMutex(&State->Mutex, FALSE);
    return Status;
}

static ULONGLONG
ReadEntry(const LG110_RESIDENCY *State, ULONGLONG Table, ULONG Index)
{
    const volatile ULONG *Word = State->Segment + (SIZE_T)((Table - State->Adapter->Segment.DcAddress) / 4) + Index * 2;
    ULONG Low = Word[0];
    return Low | ((ULONGLONG)Word[1] << 32);
}

static BOOLEAN
CheckPages(LG110_RESIDENCY *State, ULONGLONG Root, const LG110_XDMA_BINDING *Binding, ULONG Bytes)
{
    const LG110_XDMA_MAPPING *Map = Binding->Mapping;
    const LG110_ALLOCATION *Allocation = Map->Backing;
    ULONGLONG Va = Map->GpuVa + Binding->Offset, End = Va + Bytes;
    ULONGLONG Physical = State->Adapter->Segment.DcAddress + Allocation->SegmentOffset + Map->BackingOffset;
    ULONGLONG Directory = 0, Leaf = 0;

    if (!Bytes || Bytes > Map->SizeBytes || Binding->Offset > Map->SizeBytes - Bytes)
        return FALSE;
    for (Va &= ~4095ULL; Va < End; Va += LG_PTE_BYTES)
    {
        if (!Directory || !(Va & ((1ULL << 30) - 1)))
        {
            Directory = ReadEntry(State, Root, (ULONG)(Va >> 30)) ^ 1;
            if (!TableRange(State, Directory, LG_PTE_BYTES))
                return FALSE;
        }
        if (!Leaf || !(Va & ((1ULL << 21) - 1)))
        {
            Leaf = ReadEntry(State, Directory, (ULONG)(Va >> 21) & 511) ^ 1;
            if (!TableRange(State, Leaf, LG_PTE_BYTES))
                return FALSE;
        }
        if (ReadEntry(State, Leaf, (ULONG)(Va >> 12) & 511) !=
            (Physical + (Va - Map->GpuVa) + (Map->Writable ? 9 : 1)))
            return FALSE;
    }
    return TRUE;
}

NTSTATUS
Lg110ReadResident(LG110_RESIDENCY *State, HANDLE Process, const LG110_READBACK *Request, PVOID Output)
{
    LG110_MAP_SET *Set;
    ULONG Index;
    NTSTATUS Status = STATUS_GRAPHICS_INVALID_ALLOCATION_USAGE;
    if (!Process || !State->Read || !Request->Bytes || Request->Bytes > LG110_READBACK_CAPACITY ||
        ((Request->GpuVa | Request->Bytes) & 7))
        return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&State->Mutex, Executive, KernelMode, FALSE, NULL);
    Set = FindMaps(State, Process);
    if (!Set || !TableRange(State, Set->PublishedRoot, 2 * LG_PTE_BYTES))
        goto Exit;
    for (Index = 0; Index < Set->Count; ++Index)
    {
        const LG110_XDMA_MAPPING *Map = &Set->Maps[Index];
        LG110_XDMA_BINDING Binding = {Map, Request->GpuVa - Map->GpuVa};
        const LG110_ALLOCATION *Allocation = Map->Backing;
        if (Binding.Offset >= Map->SizeBytes)
            continue;
        if (Map->AddressSpace != Process || !Map->Resident || !Map->Readable ||
            !FindResident(State, Allocation) || Allocation->Layout.Kind == LG110_LAYOUT_COPY_IB ||
            !CheckPages(State, Set->PublishedRoot, &Binding, Request->Bytes))
            break;
        Status = State->Read(State, (ULONG)(Allocation->SegmentOffset + Map->BackingOffset + Binding.Offset),
                             Request->Bytes, Output);
        break;
    }
Exit:
    KeReleaseMutex(&State->Mutex, FALSE);
    return Status;
}

static BOOLEAN
CheckTexture(LG110_RESIDENCY *State, ULONGLONG Root, const LG110_XDMA_BINDING *Binding,
             ULONG Bytes, ULONG Pitch, ULONG Rows)
{
    const LG110_ALLOCATION *Allocation = Binding->Mapping->Backing;
    if (Rows)
        Bytes += Pitch * (Rows - 1);
    return (Allocation->Layout.Kind == LG110_LAYOUT_BGRA8 || Allocation->Layout.Kind == LG110_LAYOUT_BGRX8 ||
            Allocation->Layout.Kind == LG110_LAYOUT_RG32_FLOAT) &&
           CheckPages(State, Root, Binding, Bytes);
}

static ULONG
DecodeNormalized(ULONG Bits, ULONG Extent)
{
    ULONG Exponent = Bits >> 23, Shift;
    ULONGLONG Product;
    if (!Bits)
        return 0;
    if (Exponent < 115 || Bits > 0x3f800000)
        return MAXULONG;
    Shift = 150 - Exponent;
    Product = (ULONGLONG)((Bits & 0x7fffff) | 0x800000) * Extent;
    return (ULONG)((Product + (1ULL << (Shift - 1))) >> Shift);
}

static const LG110_XDMA_MAPPING *
FindSurface(LG110_RESIDENCY *State, const LG110_MAP_SET *Set, ULONGLONG Root,
            const uint32_t *Address, ULONG Kind)
{
    ULONGLONG Va = Address[0] | ((ULONGLONG)(Address[1] & 0xff) << 32);
    ULONG Index;
    for (Index = 0; Index < Set->Count; ++Index)
    {
        const LG110_XDMA_MAPPING *Map = &Set->Maps[Index];
        const LG110_ALLOCATION *Allocation = Map->Backing;
        LG110_XDMA_BINDING Binding = {Map, 0};
        if (Map->GpuVa == Va && !Map->BackingOffset && Map->AddressSpace == Set->Process && Map->Resident &&
            (Kind == LG110_LAYOUT_TILED_BGRA8 ? Map->Writable : Map->Readable) &&
            (Allocation->Layout.Kind == Kind || (Kind == LG110_LAYOUT_BGRA8 && Allocation->Layout.Kind == LG110_LAYOUT_BGRX8)) &&
            CheckPages(State, Root, &Binding, Allocation->Layout.Bytes))
            return Map;
    }
    return NULL;
}

C_ASSERT(LG110_FILTER_MAX_WORDS * sizeof(uint32_t) <= LG110_CODE_PAGE);

static VOID
DecodeTransform(uint32_t *Params, const uint32_t *Pixel, ULONG Pairs)
{
    Pixel += LG110_EXTENT_WORD;
    for (ULONG i = 0; i < Pairs; ++i)
    {
        Params[2 * i] = Pixel[8 * i + 1];
        Params[2 * i + 1] = Pixel[8 * i + 3];
    }
}

static VOID
DecodeCrop(LG110_TEXTURE_RECT *Texture, const uint32_t *Pixel)
{
    DecodeTransform(Texture->Crop, Pixel, 2);
    for (ULONG i = 0; i < 4; ++i)
        Texture->Crop[4 + i] = Pixel[LG110_EXTENT_WORD + 17 + 2 * i];
}

static BOOLEAN
DecodeFilter(LG110_TEXTURE_RECT *Texture, const uint32_t *Pixel, ULONG ProgramBytes)
{
    LG110_FILTER_KERNEL *Kernel = &Texture->Kernel;
    ULONG Base = LG110_FILTER_BASE_WORDS, Pair = LG110_FILTER_PAIR_WORDS;
    if (Pixel[38] == 0xd801ff15)
    {
        Kernel->Mirror = Pixel[46] == 0xe8102009 ? LG110_MIRROR_X : LG110_MIRROR_Y;
        Base = LG110_MIRROR_BASE_WORDS;
        Pair = LG110_MIRROR_PAIR_WORDS;
    }
    if (ProgramBytes < Base * 4 + 20 || ProgramBytes > LG110_FILTER_MAX_WORDS * 4 + 20)
        return FALSE;
    ProgramBytes -= Base * 4 + 20;
    if (ProgramBytes % (Pair * 4) || ProgramBytes / (Pair * 4) >= LG110_FILTER_TAPS)
        return FALSE;
    Kernel->Count = 1 + ProgramBytes / (Pair * 4);
    Kernel->Center = Pixel[Base - 13];
    DecodeCrop(Texture, Pixel);
    Pixel += Base - 4;
    for (ULONG i = 0; i + 1 < Kernel->Count; ++i, Pixel += Pair)
    {
        Kernel->Pairs[i].Step[0] = Pixel[1];
        Kernel->Pairs[i].Step[1] = Pixel[3];
        Kernel->Pairs[i].Weight = Pixel[5];
    }
    return TRUE;
}

static NTSTATUS
ExecuteRect(LG110_RESIDENCY *State, const LG110_MAP_SET *Set, ULONGLONG Root,
            LG110_XDMA_BINDING Storage, const uint32_t *Snapshot, LG110_COPY_RESULT *Result)
{
    LG110_RESIDENT_DRAW Draw = {0};
    LG110_RECT_REQUEST *Rect = &Draw.Rect;
    LG110_TEXTURE_RECT *Texture = &Draw.Texture;
    const LG110_ALLOCATION *Target;
    ULONG Index;

    if (Snapshot[44] == LG110_BLEND_INVERT && State->Adapter->InverseBlendReady != TRUE)
    {
        DbgPrintEx(0, 0, "LG110RECT: reject blend invert ready=%lu s0=%08lx s4=%08lx s44=%08lx s96=%08lx\n",
                   State->Adapter->InverseBlendReady, Snapshot[0], Snapshot[4], Snapshot[44], Snapshot[96]);
        return STATUS_INVALID_PARAMETER;
    }
    Rect->Storage = Storage;
    Rect->Target.Mapping = FindSurface(State, Set, Root, Snapshot + 54, LG110_LAYOUT_TILED_BGRA8);
    if (!Rect->Target.Mapping)
    {
        DbgPrintEx(0, 0, "LG110RECT: reject target lookup s0=%08lx s4=%08lx s44=%08lx s96=%08lx tva=%08lx:%08lx\n",
                   Snapshot[0], Snapshot[4], Snapshot[44], Snapshot[96], Snapshot[55] & 0xff, Snapshot[54]);
        return STATUS_INVALID_PARAMETER;
    }
    Target = Rect->Target.Mapping->Backing;
    Texture->Target = (LG110_TILED_LAYOUT){Target->Layout.Width, Target->Layout.Height, Target->Layout.Pitch};
    if (Snapshot[4] == LG110_TRIANGLES)
    {
        if (Snapshot[96] != 0x1810)
        {
            DbgPrintEx(0, 0, "LG110RECT: reject triangle s96=%08lx s4=%08lx\n", Snapshot[96], Snapshot[4]);
            return STATUS_INVALID_PARAMETER;
        }
        Rect->Triangle = TRUE;
        Rect->Left = Snapshot[25] & 0xffff;
        Rect->Right = Snapshot[25] >> 16;
        Rect->Top = Snapshot[26] & 0xffff;
        Rect->Bottom = Snapshot[26] >> 16;
        RtlCopyMemory(Rect->Positions, Snapshot + 84, sizeof(Rect->Positions));
    }
    else
    {
        if (Snapshot[4] != 0x41010f00)
        {
            DbgPrintEx(0, 0, "LG110RECT: reject op s4=%08lx s96=%08lx\n", Snapshot[4], Snapshot[96]);
            return STATUS_INVALID_PARAMETER;
        }
        Rect->Left = Snapshot[84] & 0xffff;
        Rect->Top = Snapshot[84] >> 16;
        Rect->Right = Snapshot[85] & 0xffff;
        Rect->Bottom = Snapshot[85] >> 16;
    }
    Draw.Snapshot = Snapshot;
    if (Snapshot[96] == 0x1820)
    {
        const LG110_ALLOCATION *Source;
        const uint32_t *Pixel = Snapshot + 2 * LG110_CODE_PAGE / 4;
        ULONG Alpha = (Snapshot[LG110_TEXTURE_IMAGE_OFFSET / 4 + 3] >> 9) & 7;
        if (Alpha > 1 && Alpha != 7)
        {
            DbgPrintEx(0, 0, "LG110RECT: reject alpha=%lu img3=%08lx\n", Alpha, Snapshot[LG110_TEXTURE_IMAGE_OFFSET / 4 + 3]);
            return STATUS_INVALID_PARAMETER;
        }
        Texture->AlphaSource = Alpha == 7 ? LG110_ALPHA_TEXTURE : Alpha + 1;
        if (Snapshot[LG110_WINDOW_DATA_OFFSET / 4])
        {
            LG110_WINDOW_DATA Data;
            C_ASSERT(LG110_WINDOW_DATA_OFFSET + sizeof(Data) <= LG110_DRAW_STORAGE);
            RtlCopyMemory(&Data, Snapshot + LG110_WINDOW_DATA_OFFSET / 4, sizeof(Data));
            Texture->AlphaSource = LG110_ALPHA_WINDOW;
            Texture->Style = Data.Style;
            if (Data.Style.Mode == LG110_WINDOW_KAWASE)
            {
                C_ASSERT(LG110_KAWASE_DATA_OFFSET + sizeof(Texture->Kernel) <= LG110_DRAW_STORAGE);
                RtlCopyMemory(&Texture->Kernel, Snapshot + LG110_KAWASE_DATA_OFFSET / 4, sizeof(Texture->Kernel));
            }
            Texture->AlphaBits = Data.AlphaBits;
            RtlCopyMemory(Texture->Window, Data.Window, sizeof(Data.Window));
            RtlCopyMemory(Texture->Crop, Data.Crop, sizeof(Data.Crop));
            RtlCopyMemory(Texture->Coverage, Data.Coverage, sizeof(Data.Coverage));
            RtlCopyMemory(Texture->Capture, Data.Capture, sizeof(Data.Capture));
            RtlCopyMemory(Texture->Extent, Data.Extent, sizeof(Data.Extent));
        }
        else if (Pixel[LG110_EXTENT_WORD + 16] == 0xd801ff0e)
        {
            if (!DecodeFilter(Texture, Pixel, Snapshot[97] >> 16))
            {
                DbgPrintEx(0, 0, "LG110RECT: reject filter s97=%08lx\n", Snapshot[97]);
                return STATUS_INVALID_PARAMETER;
            }
        }
        else
        {
            BOOLEAN Rounded = Pixel[LG110_EXTENT_WORD] == 0xd9010210;
            if (Rounded)
                Pixel += 2;
            BOOLEAN Backdrop = Pixel[LG110_EXTENT_WORD] == 0xd801ff00 && Pixel[LG110_EXTENT_WORD + 4] == 0xe8102009;
            if (Backdrop)
            {
                DecodeTransform(Texture->Capture, Pixel, 2);
                Pixel += LG110_CAPTURE_WORDS;
            }
            if (Pixel[LG110_EXTENT_WORD] == 0xd801ff00)
            {
                BOOLEAN Window = Pixel[LG110_EXTENT_WORD + 12] == 0xe8101009;
                BOOLEAN Crop = Window && Pixel[LG110_EXTENT_WORD + 20] == 0xd801ff04;
                if (Crop)
                    DecodeCrop(Texture, Pixel);
                else
                    DecodeTransform(Window ? Texture->Window : Texture->Extent, Pixel, Window ? 3 : 2);
                Pixel += Crop ? LG110_CROP_WORDS : Window ? LG110_WINDOW_WORDS : LG110_EXTENT_WORDS;
            }
            if (Pixel[LG110_ALPHA_MOV_WORD] == 0xd801ff06)
            {
                Texture->AlphaSource = LG110_ALPHA_WINDOW;
                Texture->AlphaBits = Pixel[LG110_ALPHA_MOV_WORD + 1];
                if (Rounded)
                    for (ULONG i = 0; i < RTL_NUMBER_OF(Texture->Coverage); ++i)
                        Texture->Coverage[i] = Pixel[LG110_ALPHA_MOV_WORD + 3 + i * 2];
            }
            else if (Pixel[LG110_ALPHA_MOV_WORD] == 0xd801ff04 && Pixel[LG110_ALPHA_MOV_WORD + 2] == 0xd801ff05)
            {
                Texture->AlphaSource = LG110_ALPHA_SRGB;
                Texture->AlphaBits = Pixel[LG110_ALPHA_MOV_WORD + LG110_SRGB_WORDS + 1];
            }
            else if (Pixel[LG110_ALPHA_MOV_WORD] == 0xd801ff03 || Pixel[LG110_ALPHA_MOV_WORD] == 0xd801ff04)
            {
                Texture->AlphaSource = Backdrop ? LG110_ALPHA_BACKDROP :
                                       Pixel[LG110_ALPHA_MOV_WORD] == 0xd801ff04 ? LG110_ALPHA_MODULATE : LG110_ALPHA_LITERAL;
                Texture->AlphaBits = Pixel[LG110_ALPHA_MOV_WORD + 1];
            }
        }
        if (Texture->Style.Mode != LG110_WINDOW_BORDER)
        {
            ULONG Kind = Texture->Style.Mode == LG110_WINDOW_SHADOW ? LG110_LAYOUT_RG32_FLOAT : LG110_LAYOUT_BGRA8;
            if (Snapshot[LG110_TEXTURE_IMAGE_OFFSET / 4 + 1] & 0x80000000u)
                Kind = LG110_LAYOUT_TILED_BGRA8;
            Draw.Source.Mapping = FindSurface(State, Set, Root, Snapshot + LG110_TEXTURE_IMAGE_OFFSET / 4, Kind);
            if (!Draw.Source.Mapping)
            {
                const uint32_t *S = Snapshot + LG110_TEXTURE_IMAGE_OFFSET / 4;
                DbgPrintEx(0, 0, "LG110RECT: reject source lookup kind=%lu im[0..4]=%08lx %08lx %08lx %08lx %08lx s44=%08lx s96=%08lx style=%08lx\n",
                           Kind, S[0], S[1], S[2], S[3], S[4], Snapshot[44], Snapshot[96], Texture->Style.Mode);
                return STATUS_INVALID_PARAMETER;
            }
            Source = Draw.Source.Mapping->Backing;
            Texture->SourceTiled = Kind == LG110_LAYOUT_TILED_BGRA8;
            Texture->Bgrx8 = Source->Layout.Kind == LG110_LAYOUT_BGRX8;
            Texture->SourceWidth = Source->Layout.Width;
            Texture->SourceHeight = Source->Layout.Height;
            Texture->SourcePitchBytes = Source->Layout.Pitch;
        }
        Texture->Destination = (LG110_TEX_BOX){Rect->Left, Rect->Top, Rect->Right, Rect->Bottom};
        Texture->NormalizedSource = 1;
        Texture->Source = (LG110_TEX_BOX){Snapshot[87], Snapshot[88], Snapshot[89], Snapshot[90]};
        Texture->Filter = Snapshot[LG110_TEXTURE_SAMPLER_OFFSET / 4 + 2] == 0x20500000 ?
                          LG110_TEXTURE_LINEAR : LG110_TEXTURE_POINT;
        Texture->Blend = Snapshot[44] == LG110_BLEND_INVERT ? LG110_TEXTURE_INVERT :
                         Snapshot[44] == LG110_BLEND_PREMULTIPLIED ? LG110_TEXTURE_PREMULTIPLIED :
                         Snapshot[44] == LG110_BLEND_STRAIGHT ? LG110_TEXTURE_ALPHA : LG110_TEXTURE_OPAQUE;
    }
    else
    {
        if (Snapshot[44] == LG110_BLEND_STRAIGHT || Snapshot[44] == LG110_BLEND_PREMULTIPLIED ||
            Snapshot[44] == LG110_BLEND_INVERT)
        {
            Rect->Blend.Control = Snapshot[44];
            RtlCopyMemory(Rect->Blend.Rgba, Snapshot + 87, sizeof(Rect->Blend.Rgba));
        }
        else
        {
            for (Index = 0; Index < 4; ++Index)
            {
                ULONG Value = DecodeNormalized(Snapshot[87 + Index], 255);
                if (Value > 255)
                {
                    DbgPrintEx(0, 0, "LG110RECT: reject solid color value=%lu s87=%08lx\n", Value, Snapshot[87]);
                    return STATUS_INVALID_PARAMETER;
                }
                Rect->Bgra |= Value << (Index == 3 ? 24 : 16 - 8 * Index);
            }
        }
        if (Lg110ValidateTiledRectIb(Rect, Texture->Target, Snapshot, LG110_DRAW_STORAGE, LG110_DRAW_WORDS) != STATUS_SUCCESS)
        {
            DbgPrintEx(0, 0, "LG110RECT: reject solid validate s44=%08lx s87=%08lx s0=%08lx\n",
                       Snapshot[44], Snapshot[87], Snapshot[0]);
            return STATUS_INVALID_PARAMETER;
        }
    }
    {
        NTSTATUS Check = State->ExecuteRect(State->Context, &Draw, Result);
        if (!NT_SUCCESS(Check))
            DbgPrintEx(0, 0, "LG110RECT: ExecutePrivateRect failed status=%08lx s4=%08lx s44=%08lx s96=%08lx texmode=%lu stiled=%lu spitch=%lu\n",
                       Check, Snapshot[4], Snapshot[44], Snapshot[96], Texture->Style.Mode, Texture->SourceTiled,
                       Texture->SourcePitchBytes);
        return Check;
    }
}

static volatile LONG64 LgResReadTicks, LgResExecTicks, LgResTotalTicks;
static volatile LONG LgResCalls;

NTSTATUS
Lg110ExecuteResidentCopy(PVOID Context, const LG110_COPY_SUBMISSION *Submission, LG110_COPY_RESULT *Result)
{
    ULONGLONG LgResStart = KeQueryInterruptTime();
    LG110_RESIDENCY *State = Context;
    LG110_MAP_SET *Set;
    LG110_XDMA_REQUEST Request;
    NTSTATUS Status = STATUS_GRAPHICS_INVALID_ALLOCATION_USAGE;
    uint32_t *Snapshot;
    ULONGLONG Va, Root;
    ULONG Index, Bytes;

    if (!Result)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Result, sizeof(*Result));
    if (!State || !Submission || KeGetCurrentIrql() != PASSIVE_LEVEL || !Submission->hKmdProcess ||
        Submission->RootEntries != 1024 || Submission->RootAddress.SegmentId != LG110_COPY_SEGMENT_ID ||
        Submission->WordCount < 16 || Submission->WordCount > LG110_COPY_IB_BYTES / 4 ||
        (Submission->WordCount & 7) || Submission->IbVa % LG110_XDMA_IB_ALIGNMENT)
        return STATUS_INVALID_PARAMETER;
    Root = Submission->RootGpuAddress;
    Va = Submission->IbVa;
    Bytes = Submission->WordCount * sizeof(*Snapshot);
    Snapshot = ExAllocatePool2(POOL_FLAG_NON_PAGED,
                               Submission->WordCount == LG110_DRAW_WORDS ? LG110_DRAW_STORAGE : Bytes, LG_IB_TAG);
    if (!Snapshot)
        return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&State->Mutex, Executive, KernelMode, FALSE, NULL);
    Set = FindMaps(State, Submission->hKmdProcess);
    if (!Set || Set->PublishedRoot != Root || Root - State->Adapter->Segment.DcAddress != Submission->RootAddress.SegmentOffset ||
        !TableRange(State, Root, 2 * LG_PTE_BYTES))
    {
        DbgPrintEx(0, 0, "LG110SUBMIT: reject maps set=%p root=%I64x pub=%I64x words=%lu\n",
                   Set, Root, Set ? Set->PublishedRoot : 0, Submission->WordCount);
        goto Exit;
    }
    KeMemoryBarrier();
    for (Index = 0; Index < Set->Count; ++Index)
    {
        const LG110_XDMA_MAPPING *Map = &Set->Maps[Index];
        const LG110_ALLOCATION *Allocation = Map->Backing;
        LG110_XDMA_BINDING Binding = {Map, Va - Map->GpuVa};
        const volatile ULONG *Words;
        ULONG Word;
        if (Binding.Offset >= Map->SizeBytes)
            continue;
        if (Allocation->Layout.Kind != LG110_LAYOUT_COPY_IB || Map->Writable || !CheckPages(State, Root, &Binding, Bytes))
        {
            DbgPrintEx(0, 0, "LG110SUBMIT: reject ib allocation kind=%lu writable=%u offset=%I64x size=%I64x va=%I64x\n",
                       Allocation->Layout.Kind, Map->Writable, Binding.Offset, Map->SizeBytes, Va);
            goto Exit;
        }
        Words = State->Segment + (SIZE_T)((Allocation->SegmentOffset + Map->BackingOffset + Binding.Offset) / 4);
        Word = 0;
        if (State->Read && Submission->WordCount == LG110_DRAW_WORDS &&
            CheckPages(State, Root, &Binding, LG110_DRAW_STORAGE))
        {
            {
                ULONGLONG Rt = KeQueryInterruptTime();
                Status = State->Read(State, (ULONG)(Allocation->SegmentOffset + Map->BackingOffset + Binding.Offset),
                                     LG110_DRAW_STORAGE, Snapshot);
                LgResReadTicks += (LONG64)(KeQueryInterruptTime() - Rt);
            }
            if (Status != STATUS_SUCCESS)
            {
                DbgPrintEx(0, 0, "LG110SUBMIT: reject draw readback status=%08lx\n", Status);
                goto Exit;
            }
            Status = STATUS_GRAPHICS_INVALID_ALLOCATION_USAGE;
            Word = LG110_DRAW_STORAGE / sizeof(*Snapshot);
        }
        for (; Word < Submission->WordCount; ++Word)
            Snapshot[Word] = Words[Word];
        KeMemoryBarrier();
        if (Submission->WordCount == LG110_DRAW_WORDS && Snapshot[0] == 0x00010088)
        {
            if (!State->Adapter->GraphicsReady || !State->ExecuteRect ||
                (Word == Submission->WordCount && !CheckPages(State, Root, &Binding, LG110_DRAW_STORAGE)))
            {
                DbgPrintEx(0, 0, "LG110SUBMIT: reject draw ready=%lu rect=%p word=%lu count=%lu\n",
                           State->Adapter->GraphicsReady, State->ExecuteRect, Word, Submission->WordCount);
                goto Exit;
            }
            for (; Word < LG110_DRAW_STORAGE / sizeof(*Snapshot); ++Word)
                Snapshot[Word] = Words[Word];
            KeMemoryBarrier();
            {
                ULONGLONG Et = KeQueryInterruptTime();
                Status = ExecuteRect(State, Set, Root, Binding, Snapshot, Result);
                LgResExecTicks += (LONG64)(KeQueryInterruptTime() - Et);
            }
            break;
        }
        Status = Lg110DecodeXdmaIb(Set->Process, Set->Maps, Set->Count, Va, Snapshot, Submission->WordCount, &Request);
        if (Status != STATUS_SUCCESS)
        {
            DbgPrintEx(0, 0, "LG110SUBMIT: reject decode status=%08lx s0=%08lx\n", Status, Snapshot[0]);
            goto Exit;
        }
        if (!CheckTexture(State, Root, &Request.Destination, Request.Bytes, Request.DestinationPitch, Request.Rows) ||
            (Request.Source.Mapping && !CheckTexture(State, Root, &Request.Source, Request.Bytes, Request.SourcePitch, Request.Rows)))
        {
            DbgPrintEx(0, 0, "LG110SUBMIT: reject checktexture s0=%08lx bytes=%lu dp=%lu sp=%lu rows=%lu\n",
                       Snapshot[0], Request.Bytes, Request.DestinationPitch, Request.SourcePitch, Request.Rows);
            Status = STATUS_GRAPHICS_INVALID_ALLOCATION_USAGE;
            goto Exit;
        }
        Status = State->Execute(State->Context, &Request, Result);
        break;
    }
Exit:
    KeReleaseMutex(&State->Mutex, FALSE);
    ExFreePoolWithTag(Snapshot, LG_IB_TAG);
    LgResTotalTicks += (LONG64)(KeQueryInterruptTime() - LgResStart);
    {
        LONG C = InterlockedIncrement(&LgResCalls);
        if ((C & 63) == 0)
        {
            DbgPrintEx(0, 0, "LG110EXEC: n=%ld read=%I64d us exec=%I64d us total=%I64d us\n",
                       C, LgResReadTicks / 640, LgResExecTicks / 640, LgResTotalTicks / 640);
            InterlockedExchange64(&LgResReadTicks, 0);
            InterlockedExchange64(&LgResExecTicks, 0);
            InterlockedExchange64(&LgResTotalTicks, 0);
        }
    }
    return Status == STATUS_GRAPHICS_INVALID_ALLOCATION_USAGE ? STATUS_INVALID_PARAMETER : Status;
}

BOOLEAN
Lg110CheckPagingPages(LG110_RESIDENCY *State, const LG110_COPY_SUBMISSION *Submission)
{
    ULONGLONG Root = Submission->RootGpuAddress;
    ULONGLONG Va = Submission->IbVa;
    ULONGLONG Physical = Submission->PagingPhysical;
    ULONG Bytes = Submission->WordCount * sizeof(ULONG);
    ULONG Offset;

    if (!Submission->Paging || !TableRange(State, Root, 2 * LG_PTE_BYTES) ||
        Physical > (1ULL << State->Adapter->DmaBits) - Bytes)
        return FALSE;
    KeMemoryBarrier();
    for (Offset = 0; Offset < Bytes; Offset += LG_PTE_BYTES, Va += LG_PTE_BYTES)
    {
        ULONGLONG Directory = ReadEntry(State, Root, (ULONG)(Va >> 30)) ^ 1;
        ULONGLONG Leaf;
        if (!TableRange(State, Directory, LG_PTE_BYTES))
            return FALSE;
        Leaf = ReadEntry(State, Directory, (ULONG)(Va >> 21) & 511) ^ 1;
        if (!TableRange(State, Leaf, LG_PTE_BYTES) ||
            ReadEntry(State, Leaf, (ULONG)(Va >> 12) & 511) != Physical + Offset + 9)
            return FALSE;
    }
    return TRUE;
}
