/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Match LS7A2000 PCI apertures and place display allocations
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "lg110.h"

#define LG110_VBIOS_TAIL 0x100000u
#define LG110_DC_WINDOW (1ULL << 48)

static BOOLEAN
Lg110AlignedRange(ULONGLONG Base, ULONGLONG Length)
{
    return Base && Length && !(Length & (Length - 1)) &&
           !(Base & (Length - 1)) && Base <= MAXLONGLONG - Length;
}

static BOOLEAN
Lg110Disjoint(const LG110_RANGE *A, const LG110_RANGE *B)
{
    ULONGLONG Left = A->Base.QuadPart;
    ULONGLONG Right = B->Base.QuadPart;

    return Left + A->Length <= Right || Right + B->Length <= Left;
}

static BOOLEAN
Lg110ValidLayout(const LG110_RESOURCES *Layout)
{
    return Layout->Bar0.Length == 0x100 && Layout->Bar4.Length == 0x10000 &&
           Layout->Vram.Length > LG110_VBIOS_TAIL && Layout->Vram.Length <= MAXULONG &&
           Lg110AlignedRange(Layout->Bar0.Base.QuadPart, Layout->Bar0.Length) &&
           Lg110AlignedRange(Layout->Bar4.Base.QuadPart, Layout->Bar4.Length) &&
           Lg110AlignedRange(Layout->Vram.Base.QuadPart, Layout->Vram.Length) &&
           Lg110Disjoint(&Layout->Bar0, &Layout->Vram) &&
           Lg110Disjoint(&Layout->Bar4, &Layout->Vram) &&
           Lg110Disjoint(&Layout->Bar0, &Layout->Bar4);
}

NTSTATUS
Lg110ParseResources(const PCI_COMMON_HEADER *Config,
                    const CM_RESOURCE_LIST *Raw,
                    const CM_RESOURCE_LIST *Translated,
                    LG110_RESOURCES *Resources)
{
    LG110_RESOURCES Bus = {0}, Cpu = {0};
    LG110_RANGE *Bars[] = {&Bus.Bar0, &Bus.Vram, &Bus.Bar4};
    LG110_RANGE *Targets[] = {&Cpu.Bar0, &Cpu.Vram, &Cpu.Bar4};
    const CM_PARTIAL_RESOURCE_LIST *Input, *Output;
    ULONG Index;
    SIZE_T Slot;

    if (!Resources)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Resources, sizeof(*Resources));
    if (!Config || !Raw || !Translated)
        return STATUS_INVALID_PARAMETER;
    if (Config->VendorID != 0x0014 || Config->DeviceID != 0x7a25 ||
        Config->RevisionID != 1 || PCI_CONFIGURATION_TYPE(Config) != PCI_DEVICE_TYPE)
        return STATUS_NOT_SUPPORTED;
    if (!(Config->Command & PCI_ENABLE_MEMORY_SPACE) || Raw->Count != 1 || Translated->Count != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    for (Slot = 0; Slot < RTL_NUMBER_OF(Bars); ++Slot)
    {
        const ULONG *Pair = &Config->u.type0.BaseAddresses[Slot * 2];

        if ((Pair[0] & (PCI_ADDRESS_IO_SPACE | PCI_ADDRESS_MEMORY_TYPE_MASK)) != PCI_TYPE_64BIT)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        Bars[Slot]->Base.LowPart = Pair[0] & PCI_ADDRESS_MEMORY_ADDRESS_MASK;
        Bars[Slot]->Base.HighPart = (LONG)Pair[1];
    }

    Input = &Raw->List[0].PartialResourceList;
    Output = &Translated->List[0].PartialResourceList;
    if (Input->Count != Output->Count)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (Index = 0; Index < Input->Count; ++Index)
    {
        const CM_PARTIAL_RESOURCE_DESCRIPTOR *BusDesc = &Input->PartialDescriptors[Index];
        const CM_PARTIAL_RESOURCE_DESCRIPTOR *CpuDesc = &Output->PartialDescriptors[Index];

        if (BusDesc->Type != CpuDesc->Type || BusDesc->Type == CmResourceTypeMemoryLarge ||
            BusDesc->Type == CmResourceTypePort ||
            (BusDesc->Type == CmResourceTypeDeviceSpecific && Index != Input->Count - 1))
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (CpuDesc->Type == CmResourceTypeInterrupt)
        {
            if (Cpu.Vector || (CpuDesc->Flags & (CM_RESOURCE_INTERRUPT_MESSAGE | CM_RESOURCE_INTERRUPT_LATCHED)) ||
                !CpuDesc->u.Interrupt.Vector || !CpuDesc->u.Interrupt.Affinity ||
                CpuDesc->u.Interrupt.Level <= DISPATCH_LEVEL || CpuDesc->u.Interrupt.Level > HIGH_LEVEL)
            {
                Cpu.UnsupportedInterrupt = TRUE;
                continue;
            }
            Cpu.Vector = CpuDesc->u.Interrupt.Vector;
            Cpu.Affinity = CpuDesc->u.Interrupt.Affinity;
            Cpu.Irql = (KIRQL)CpuDesc->u.Interrupt.Level;
            Cpu.Shared = CpuDesc->ShareDisposition == CmResourceShareShared;
            continue;
        }
        if (BusDesc->Type != CmResourceTypeMemory)
            continue;
        if (BusDesc->ShareDisposition == CmResourceShareShared ||
            CpuDesc->ShareDisposition == CmResourceShareShared ||
            !BusDesc->u.Memory.Length || BusDesc->u.Memory.Length != CpuDesc->u.Memory.Length ||
            ((BusDesc->Flags | CpuDesc->Flags) & (CM_RESOURCE_MEMORY_READ_ONLY |
                                                 CM_RESOURCE_MEMORY_WRITE_ONLY |
                                                 CM_RESOURCE_MEMORY_WINDOW_DECODE |
                                                 CM_RESOURCE_MEMORY_LARGE)))
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        for (Slot = 0; Slot < RTL_NUMBER_OF(Bars); ++Slot)
        {
            if (Bars[Slot]->Base.QuadPart == BusDesc->u.Memory.Start.QuadPart)
                break;
        }
        if (Slot == RTL_NUMBER_OF(Bars) || Bars[Slot]->Length)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        Bars[Slot]->Length = BusDesc->u.Memory.Length;
        Targets[Slot]->Base = CpuDesc->u.Memory.Start;
        Targets[Slot]->Length = CpuDesc->u.Memory.Length;
    }
    if (!Lg110ValidLayout(&Bus) || !Lg110ValidLayout(&Cpu))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    *Resources = Cpu;
    return STATUS_SUCCESS;
}

static BOOLEAN
Lg110Contained(const LG110_RANGE *Vram, const LG110_RANGE *Range)
{
    return Range->Base.QuadPart >= Vram->Base.QuadPart && Range->Length &&
           Range->Length <= Vram->Length &&
           (ULONGLONG)(Range->Base.QuadPart - Vram->Base.QuadPart) <= Vram->Length - Range->Length;
}

NTSTATUS
Lg110FindVram(const LG110_RESOURCES *Resources,
              const LG110_RANGE *Gop,
              const LG110_RANGE *Reserved,
              ULONG Count,
              ULONG Bytes,
              ULONG Alignment,
              LG110_PLACEMENT *Placement)
{
    LG110_RANGE Candidate;
    ULONGLONG Base, Limit, Offset, Next;
    ULONG Index;

    if (!Placement)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Placement, sizeof(*Placement));
    if (!Resources || !Gop || (!Reserved && Count) || !Bytes || !Alignment ||
        (Alignment & (Alignment - 1)) || !Lg110ValidLayout(Resources) ||
        Alignment > Resources->Vram.Length || !Lg110Contained(&Resources->Vram, Gop))
        return STATUS_INVALID_PARAMETER;
    for (Index = 0; Index < Count; ++Index)
    {
        if (!Lg110Contained(&Resources->Vram, &Reserved[Index]))
            return STATUS_INVALID_PARAMETER;
    }

    Base = Resources->Vram.Base.QuadPart;
    Limit = Resources->Vram.Length - LG110_VBIOS_TAIL;
    Candidate.Length = Bytes;
    while (Limit >= Bytes)
    {
        Offset = (Limit - Bytes) & ~((ULONGLONG)Alignment - 1);
        Candidate.Base.QuadPart = Base + Offset;
        Next = Limit;
        if (!Lg110Disjoint(Gop, &Candidate))
            Next = Gop->Base.QuadPart - Base;
        for (Index = 0; Index < Count; ++Index)
        {
            ULONGLONG Start = Reserved[Index].Base.QuadPart - Base;
            if (Start < Next && !Lg110Disjoint(&Reserved[Index], &Candidate))
                Next = Start;
        }
        if (Next == Limit)
        {
            Placement->Cpu = Candidate;
            Placement->Offset = Offset;
            Placement->DcAddress = LG110_DC_WINDOW | Offset;
            return STATUS_SUCCESS;
        }
        Limit = Next;
    }
    return STATUS_INSUFFICIENT_RESOURCES;
}

BOOLEAN
Lg110ValidPlacement(const LG110_RESOURCES *Resources,
                    const LG110_RANGE *Gop,
                    const LG110_PLACEMENT *Placement)
{
    const LG110_RANGE *Vram;

    if (!Resources || !Gop || !Placement || !Lg110ValidLayout(Resources))
        return FALSE;
    Vram = &Resources->Vram;
    return Lg110Contained(Vram, Gop) && Lg110Contained(Vram, &Placement->Cpu) &&
           Lg110Disjoint(Gop, &Placement->Cpu) &&
           Placement->Offset == (ULONGLONG)(Placement->Cpu.Base.QuadPart - Vram->Base.QuadPart) &&
           Placement->Offset + Placement->Cpu.Length <= Vram->Length - LG110_VBIOS_TAIL &&
           Placement->DcAddress == (LG110_DC_WINDOW | Placement->Offset);
}
