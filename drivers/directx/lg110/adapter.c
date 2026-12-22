/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Describe a single LG110 COPY node and its private VidMm segment
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "paging.h"

#define LG110_VA_BITS 40u
#define LG110_WDDM_PAGE 4096u

static const ULONG Lg110IndexBits[] = {9, 9, 10};

C_ASSERT(sizeof(LG110_ADAPTER_INFO) == 48);

static NTSTATUS
Lg110CheckAdapter(const LG110_COPY_ADAPTER *Adapter)
{
    if (!Adapter)
        return STATUS_INVALID_PARAMETER;
    if (!Adapter->DeviceHandle)
        return STATUS_DEVICE_NOT_READY;
    if ((Adapter->DmaBits != 32 && Adapter->DmaBits != 40) ||
        (Adapter->GpuPageBytes != LG110_WDDM_PAGE && Adapter->GpuPageBytes != LG110_LAYOUT_PAGE) ||
        !Lg110ValidPlacement(&Adapter->Resources, &Adapter->Gop, &Adapter->Segment) ||
        ((Adapter->Segment.Offset | Adapter->Segment.Cpu.Length) & (LG110_LAYOUT_PAGE - 1)) ||
        !Adapter->PagingBufferBytes || Adapter->PagingBufferBytes > Adapter->Segment.Cpu.Length)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

static BOOLEAN
Lg110GpuMmuReady(const LG110_COPY_ADAPTER *Adapter)
{
    /* VidMm indexes 4 KiB leaves; the 16 KiB VMID 0 GART cannot satisfy this contract. */
    return Adapter->GpuPageBytes == LG110_WDDM_PAGE && Adapter->ProcessVmReady == TRUE &&
           Adapter->PhysicalPagingReady == TRUE;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS APIENTRY
Lg110GetNodeMetadata(HANDLE Handle, UINT NodeOrdinalAndAdapterIndex, DXGKARG_GETNODEMETADATA *Metadata)
{
    const LG110_COPY_ADAPTER *Adapter = Handle;
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Metadata || NodeOrdinalAndAdapterIndex)
        return STATUS_INVALID_PARAMETER;
    Status = Lg110CheckAdapter(Adapter);
    if (Status != STATUS_SUCCESS)
        return Status;
    RtlZeroMemory(Metadata, sizeof(*Metadata));
    Metadata->EngineType = DXGK_ENGINE_TYPE_COPY;
    Metadata->GpuMmuSupported = Lg110GpuMmuReady(Adapter);
    return STATUS_SUCCESS;
}

static NTSTATUS
Lg110QuerySegment(const LG110_COPY_ADAPTER *Adapter, DXGK_QUERYSEGMENTOUT4 *Output)
{
    DXGK_SEGMENTDESCRIPTOR4 Descriptor;

    if (!Output->NbSegment)
    {
        Output->NbSegment = 1;
        return STATUS_SUCCESS;
    }
    if (Output->NbSegment != 1 || !Output->pSegmentDescriptor)
        return STATUS_INVALID_PARAMETER;
    if (Output->SegmentDescriptorStride < sizeof(Descriptor))
        return STATUS_BUFFER_TOO_SMALL;

    RtlZeroMemory(&Descriptor, sizeof(Descriptor));
    Descriptor.Flags.CpuVisible = TRUE;
    Descriptor.Flags.LocalBudgetGroup = TRUE;
    Descriptor.BaseAddress.QuadPart = Adapter->Segment.DcAddress;
    Descriptor.CpuTranslatedAddress = Adapter->Segment.Cpu.Base;
    Descriptor.Size = (SIZE_T)Adapter->Segment.Cpu.Length;
    RtlCopyMemory(Output->pSegmentDescriptor, &Descriptor, sizeof(Descriptor));
    Output->PagingBufferSegmentId = LG110_COPY_SEGMENT_ID;
    Output->PagingBufferSize = Adapter->PagingBufferBytes;
    Output->PagingBufferPrivateDataSize = Lg110GpuMmuReady(Adapter) ? sizeof(LG110_PAGING_PRIVATE) : 0;
    return STATUS_SUCCESS;
}

static NTSTATUS
Lg110QueryCaps(const LG110_COPY_ADAPTER *Adapter, const DXGKARG_QUERYADAPTERINFO *Args)
{
    DXGK_DRIVERCAPS *Caps = Args->pOutputData;
    BOOLEAN GpuMmu = Lg110GpuMmuReady(Adapter);

    if (Args->InputDataSize || Args->pInputData)
        return STATUS_INVALID_PARAMETER;
    if (Args->OutputDataSize < ALIGN_UP_BY(RTL_SIZEOF_THROUGH_FIELD(DXGK_DRIVERCAPS, SupportSurpriseRemoval),
                                          TYPE_ALIGNMENT(DXGK_DRIVERCAPS)))
        return STATUS_BUFFER_TOO_SMALL;
    RtlZeroMemory(Caps, min(Args->OutputDataSize, sizeof(*Caps)));
    Caps->HighestAcceptableAddress.QuadPart = (1ULL << Adapter->DmaBits) - 1;
    Caps->WDDMVersion = DXGKDDI_WDDMv2;
    Caps->GpuEngineTopology.NbAsymetricProcessingNodes = 1;
    Caps->SchedulingCaps.MultiEngineAware = GpuMmu;
    Caps->MemoryManagementCaps.VirtualAddressingSupported = GpuMmu;
    Caps->MemoryManagementCaps.GpuMmuSupported = GpuMmu;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS APIENTRY
Lg110QueryAdapterInfo(HANDLE Handle, const DXGKARG_QUERYADAPTERINFO *Args)
{
    const LG110_COPY_ADAPTER *Adapter = Handle;
    NTSTATUS Status;
    BOOLEAN GpuMmu;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Args)
        return STATUS_INVALID_PARAMETER;
    Status = Lg110CheckAdapter(Adapter);
    if (Status != STATUS_SUCCESS)
        return Status;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_2)
    if (Args->Flags.Value)
        return STATUS_NOT_SUPPORTED;
#endif
    if (!Args->pOutputData)
        return STATUS_INVALID_PARAMETER;
    GpuMmu = Lg110GpuMmuReady(Adapter);
    switch (Args->Type)
    {
        case DXGKQAITYPE_UMDRIVERPRIVATE:
        {
            LG110_ADAPTER_INFO Info = {
                .LayoutSize = sizeof(LG110_LAYOUT),
                .PageBytes = LG110_LAYOUT_PAGE,
                .CommandBytes = LG110_COPY_IB_BYTES,
                .Signature = LG110_ADAPTER_SIGNATURE,
                .Version = LG110_ADAPTER_VERSION,
                .Size = sizeof(LG110_ADAPTER_INFO),
                .VendorId = LG110_VENDOR_ID,
                .DeviceId = LG110_DEVICE_ID,
                .RevisionId = LG110_REVISION_ID
            };

            if (Args->OutputDataSize < sizeof(Info))
                return STATUS_BUFFER_TOO_SMALL;
            if (Args->OutputDataSize != sizeof(Info) || !Args->pInputData || Args->InputDataSize != sizeof(Info))
                return STATUS_INVALID_PARAMETER;
            Info.CopyReady = GpuMmu && Adapter->VirtualSubmitReady == TRUE && Adapter->FenceReady == TRUE &&
                             Adapter->Segment.Cpu.Length >= LG110_COPY_IB_BYTES;
            Info.GraphicsReady = Info.CopyReady && Adapter->GraphicsReady == TRUE;
            Info.InverseBlendReady = Info.GraphicsReady && Adapter->InverseBlendReady == TRUE;
            ASSERT(!Info.GraphicsReady || Info.CopyReady);
            RtlCopyMemory(Args->pOutputData, &Info, sizeof(Info));
            return STATUS_SUCCESS;
        }
        case DXGKQAITYPE_DRIVERCAPS:
            return Lg110QueryCaps(Adapter, Args);

        case DXGKQAITYPE_PHYSICALADAPTERCAPS:
        {
            const DXGK_QUERYPHYSICALADAPTERCAPSIN *Input = Args->pInputData;
            DXGK_PHYSICALADAPTERCAPS *Caps = Args->pOutputData;

            if (!Input || Args->InputDataSize != sizeof(*Input) || Input->PhysicalAdapterIndex)
                return STATUS_INVALID_PARAMETER;
            if (Args->OutputDataSize < RTL_SIZEOF_THROUGH_FIELD(DXGK_PHYSICALADAPTERCAPS, Flags))
                return STATUS_BUFFER_TOO_SMALL;
            RtlZeroMemory(Caps, min(Args->OutputDataSize, sizeof(*Caps)));
            Caps->NumExecutionNodes = 1;
            Caps->DxgkPhysicalAdapterHandle = Adapter->DeviceHandle;
            Caps->Flags.GpuMmuSupported = GpuMmu;
            return STATUS_SUCCESS;
        }
        case DXGKQAITYPE_QUERYSEGMENT4:
        {
            const DXGK_QUERYSEGMENTIN4 *Input = Args->pInputData;

            if (!Input || Args->InputDataSize != sizeof(*Input) || Input->PhysicalAdapterIndex)
                return STATUS_INVALID_PARAMETER;
            if (Args->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT4))
                return STATUS_BUFFER_TOO_SMALL;
            return Lg110QuerySegment(Adapter, Args->pOutputData);
        }
        case DXGKQAITYPE_GPUMMUCAPS:
        {
            const DXGK_QUERYGPUMMUCAPSIN *Input = Args->pInputData;
            DXGK_GPUMMUCAPS *Caps = Args->pOutputData;

            if (!Input || Args->InputDataSize != sizeof(*Input) || Input->PhysicalAdapterIndex)
                return STATUS_INVALID_PARAMETER;
            if (!GpuMmu)
                return STATUS_NOT_SUPPORTED;
            if (Args->OutputDataSize < sizeof(*Caps))
                return STATUS_BUFFER_TOO_SMALL;
            RtlZeroMemory(Caps, sizeof(*Caps));
            Caps->ReadOnlyMemorySupported = TRUE;
            Caps->PageTableUpdateMode = DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;
            Caps->PageTableUpdateRequireAddressSpaceIdle = TRUE;
            Caps->VirtualAddressBitCount = LG110_VA_BITS;
            Caps->PageTableLevelCount = RTL_NUMBER_OF(Lg110IndexBits);
            return STATUS_SUCCESS;
        }
        case DXGKQAITYPE_PAGETABLELEVELDESC:
        {
            const DXGK_QUERYPAGETABLELEVELDESCIN *Input = Args->pInputData;
            DXGK_PAGE_TABLE_LEVEL_DESC *Level = Args->pOutputData;
            ULONG Bits, Index;

            if (!Input || Args->InputDataSize != sizeof(*Input) || Input->PhysicalAdapterIndex ||
                Input->LevelIndex >= RTL_NUMBER_OF(Lg110IndexBits))
                return STATUS_INVALID_PARAMETER;
            if (!GpuMmu)
                return STATUS_NOT_SUPPORTED;
            if (Args->OutputDataSize < sizeof(*Level))
                return STATUS_BUFFER_TOO_SMALL;
            Index = Input->LevelIndex;
            Bits = Lg110IndexBits[Index];
            RtlZeroMemory(Level, sizeof(*Level));
            Level->PageTableIndexBitCount = Bits;
            Level->PageTableSegmentId = LG110_COPY_SEGMENT_ID;
            Level->PagingProcessPageTableSegmentId = LG110_COPY_SEGMENT_ID;
            Level->PageTableSizeInBytes = (1u << Bits) * sizeof(ULONGLONG);
            Level->PageTableAlignmentInBytes = LG110_WDDM_PAGE;
            return STATUS_SUCCESS;
        }
        default:
            return STATUS_NOT_SUPPORTED;
    }
}
