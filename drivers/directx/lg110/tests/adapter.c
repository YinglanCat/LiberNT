/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise the COPY adapter's WDDM queries and UMD admission contract
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "../paging.h"
#include <hostrt.h>

static LG110_COPY_ADAPTER Adapter;
static DXGKDDI_QUERYADAPTERINFO *QueryAdapter = Lg110QueryAdapterInfo;
static DXGKDDI_GETNODEMETADATA *GetNode = Lg110GetNodeMetadata;

static NTSTATUS
Query(DXGK_QUERYADAPTERINFOTYPE Type, PVOID Input, UINT InputBytes, PVOID Output, UINT OutputBytes)
{
    DXGKARG_QUERYADAPTERINFO Args = {0};

    Args.Type = Type;
    Args.pInputData = Input;
    Args.InputDataSize = InputBytes;
    Args.pOutputData = Output;
    Args.OutputDataSize = OutputBytes;
    return QueryAdapter(&Adapter, &Args);
}

static VOID
Setup(VOID)
{
    LG110_RESOURCES *Resources = &Adapter.Resources;
    LG110_RANGE Reserved;

    RtlZeroMemory(&Adapter, sizeof(Adapter));
    Adapter.DeviceHandle = Resources;
    Resources->Bar0.Base.QuadPart = 0xe481116d000LL;
    Resources->Bar0.Length = 256;
    Resources->Bar4.Base.QuadPart = 0xe4811100000LL;
    Resources->Bar4.Length = 65536;
    Resources->Vram.Base.QuadPart = 0xe4800000000LL;
    Resources->Vram.Length = 256u << 20;
    Adapter.Gop = Resources->Vram;
    Adapter.Gop.Length = 8u << 20;
    Reserved.Base.QuadPart = Resources->Vram.Base.QuadPart + (252u << 20);
    Reserved.Length = 3u << 20;
    HOST_CHECK(Lg110FindVram(Resources, &Adapter.Gop, &Reserved, 1, 64u << 20,
                             LG110_LAYOUT_PAGE, &Adapter.Segment) == STATUS_SUCCESS);
    Adapter.DmaBits = 32;
    Adapter.PagingBufferBytes = 65536;
    Adapter.GpuPageBytes = 16384;
}

static VOID
CheckAdmission(BOOLEAN Mmu, BOOLEAN Copy)
{
    LG110_ADAPTER_INFO Request = {0}, Info;
    DXGKARG_GETNODEMETADATA Node;
    DXGK_DRIVERCAPS Driver;
    DXGK_QUERYPHYSICALADAPTERCAPSIN Input = {0};
    DXGK_PHYSICALADAPTERCAPS Physical;
    DXGK_QUERYGPUMMUCAPSIN MmuIn = {0};
    DXGK_GPUMMUCAPS Caps;
    DXGK_QUERYPAGETABLELEVELDESCIN LevelIn = {0};
    DXGK_PAGE_TABLE_LEVEL_DESC Level;
    NTSTATUS Expected = Mmu ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;

    RtlFillMemory(&Info, sizeof(Info), 0xff);
    HOST_CHECK(Query(DXGKQAITYPE_UMDRIVERPRIVATE, &Request, sizeof(Request), &Info, sizeof(Info)) == STATUS_SUCCESS);
    HOST_CHECK(!Request.LayoutSize && !Request.PageBytes && !Request.CommandBytes && !Request.CopyReady);
    HOST_CHECK(!Request.Signature && !Request.Version && !Request.GraphicsReady);
    HOST_CHECK(Info.Signature == 0x3031314c && Info.Version == 2 && Info.Size == 48);
    HOST_CHECK(Info.VendorId == 0x14 && Info.DeviceId == 0x7a25 && Info.RevisionId == 1);
    HOST_CHECK(Info.GraphicsReady == (Copy && Adapter.GraphicsReady == TRUE));
    HOST_CHECK(Info.LayoutSize == sizeof(LG110_LAYOUT) && Info.PageBytes == 16384 &&
               Info.CommandBytes == 262144 && Info.CopyReady == Copy);
    Request.CopyReady = !Copy;
    HOST_CHECK(Info.InverseBlendReady == (Info.GraphicsReady && Adapter.InverseBlendReady == TRUE));
    Request.InverseBlendReady = !Info.InverseBlendReady;
    Request.GraphicsReady = !Info.GraphicsReady;
    Request.DeviceId = 0x7a36;
    Request.Version = MAXULONG;
    HOST_CHECK(Query(DXGKQAITYPE_UMDRIVERPRIVATE, &Request, sizeof(Request), &Request, sizeof(Request)) == STATUS_SUCCESS);
    HOST_CHECK(RtlCompareMemory(&Request, &Info, sizeof(Info)) == sizeof(Info));
    RtlFillMemory(&Node, sizeof(Node), 0xff);
    HOST_CHECK(GetNode(&Adapter, 0, &Node) == STATUS_SUCCESS);
    HOST_CHECK(Node.EngineType == DXGK_ENGINE_TYPE_COPY && Node.GpuMmuSupported == Mmu &&
               !Node.IoMmuSupported && !Node.FriendlyName[0]);
    RtlFillMemory(&Driver, sizeof(Driver), 0xff);
    HOST_CHECK(Query(DXGKQAITYPE_DRIVERCAPS, NULL, 0, &Driver, sizeof(Driver)) == STATUS_SUCCESS);
    HOST_CHECK(Driver.WDDMVersion == DXGKDDI_WDDMv2 && Driver.GpuEngineTopology.NbAsymetricProcessingNodes == 1);
    HOST_CHECK(!Driver.PresentationCaps.Value && !Driver.FlipCaps.Value && Driver.SchedulingCaps.MultiEngineAware == Mmu &&
               !Driver.MaxOverlays && !Driver.MaxPointerWidth && !Driver.SupportDirectFlip && !Driver.HybridDiscrete);
    HOST_CHECK(Driver.MemoryManagementCaps.GpuMmuSupported == Mmu &&
               Driver.MemoryManagementCaps.VirtualAddressingSupported == Mmu && !Driver.MemoryManagementCaps.IoMmuSupported);
    HOST_CHECK(Driver.HighestAcceptableAddress.QuadPart == (1LL << Adapter.DmaBits) - 1);
    RtlFillMemory(&Physical, sizeof(Physical), 0xff);
    HOST_CHECK(Query(DXGKQAITYPE_PHYSICALADAPTERCAPS, &Input, sizeof(Input), &Physical, sizeof(Physical)) == STATUS_SUCCESS);
    HOST_CHECK(Physical.NumExecutionNodes == 1 && !Physical.PagingNodeIndex &&
               Physical.DxgkPhysicalAdapterHandle == Adapter.DeviceHandle && Physical.Flags.GpuMmuSupported == Mmu &&
               !Physical.Flags.IoMmuSupported);
    Physical.Flags.GpuMmuSupported = FALSE;
    HOST_CHECK(!Physical.Flags.Value);
    HOST_CHECK(Query(DXGKQAITYPE_GPUMMUCAPS, &MmuIn, sizeof(MmuIn), &Caps, sizeof(Caps)) == Expected);
    HOST_CHECK(Query(DXGKQAITYPE_PAGETABLELEVELDESC, &LevelIn, sizeof(LevelIn), &Level, sizeof(Level)) == Expected);
}

static VOID
TestReady(VOID)
{
    Setup();
    CheckAdmission(FALSE, FALSE);
    Adapter.ProcessVmReady = Adapter.PhysicalPagingReady = TRUE;
    Adapter.VirtualSubmitReady = Adapter.FenceReady = TRUE;
    CheckAdmission(FALSE, FALSE);
    Adapter.GpuPageBytes = 4096;
    Adapter.PhysicalPagingReady = FALSE;
    CheckAdmission(FALSE, FALSE);
    Adapter.PhysicalPagingReady = TRUE;
    Adapter.ProcessVmReady = FALSE;
    CheckAdmission(FALSE, FALSE);
    Adapter.ProcessVmReady = TRUE;
    Adapter.VirtualSubmitReady = FALSE;
    CheckAdmission(TRUE, FALSE);
    Adapter.VirtualSubmitReady = TRUE;
    Adapter.FenceReady = FALSE;
    CheckAdmission(TRUE, FALSE);
    Adapter.FenceReady = TRUE;
    Adapter.DmaBits = 40;
    CheckAdmission(TRUE, TRUE);
    Adapter.InverseBlendReady = TRUE;
    Adapter.GraphicsReady = 2;
    CheckAdmission(TRUE, TRUE);
    Adapter.GraphicsReady = TRUE;
    CheckAdmission(TRUE, TRUE);
    Adapter.InverseBlendReady = 2;
    CheckAdmission(TRUE, TRUE);
    Adapter.InverseBlendReady = TRUE;
    Adapter.FenceReady = 2;
    CheckAdmission(TRUE, FALSE);
}

static VOID
TestSegment(VOID)
{
    DXGK_QUERYSEGMENTIN4 Input = {0};
    DXGK_QUERYSEGMENTOUT4 Output = {0};
    struct { DXGK_SEGMENTDESCRIPTOR4 Desc; ULONG Tail; } Storage;
    DXGK_SEGMENTDESCRIPTOR4 *Desc = &Storage.Desc;

    Setup();
    RtlFillMemory(&Storage, sizeof(Storage), 0xcc);
    Output.SegmentDescriptorStride = sizeof(Storage);
    Output.PagingBufferSize = MAXULONG;
    HOST_CHECK(Query(DXGKQAITYPE_QUERYSEGMENT4, &Input, sizeof(Input), &Output, sizeof(Output)) == STATUS_SUCCESS);
    HOST_CHECK(Output.NbSegment == 1 && Output.SegmentDescriptorStride == sizeof(Storage) &&
               Output.PagingBufferSize == MAXULONG && !Output.pSegmentDescriptor);
    HOST_CHECK(Query(DXGKQAITYPE_QUERYSEGMENT4, &Input, sizeof(Input), &Output, sizeof(Output)) == STATUS_INVALID_PARAMETER);
    Output.pSegmentDescriptor = (BYTE *)Desc;
    Output.SegmentDescriptorStride = sizeof(*Desc) - 1;
    HOST_CHECK(Query(DXGKQAITYPE_QUERYSEGMENT4, &Input, sizeof(Input), &Output, sizeof(Output)) == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(Desc->Flags.Value == 0xcccccccc);
    Output.SegmentDescriptorStride = sizeof(Storage);
    Input.PhysicalAdapterIndex = 1;
    HOST_CHECK(Query(DXGKQAITYPE_QUERYSEGMENT4, &Input, sizeof(Input), &Output, sizeof(Output)) == STATUS_INVALID_PARAMETER);
    Input.PhysicalAdapterIndex = 0;
    HOST_CHECK(Query(DXGKQAITYPE_QUERYSEGMENT4, &Input, sizeof(Input), &Output, sizeof(Output)) == STATUS_SUCCESS);
    HOST_CHECK(Desc->Flags.CpuVisible && Desc->Flags.LocalBudgetGroup && !Desc->Flags.Aperture &&
               !Desc->Flags.CacheCoherent && !Desc->Flags.DirectFlip && !Desc->CommitLimit);
    HOST_CHECK(Desc->Size == (64u << 20) && Desc->BaseAddress.QuadPart == (1LL << 48) + (188u << 20));
    HOST_CHECK(Desc->CpuTranslatedAddress.QuadPart == Adapter.Resources.Vram.Base.QuadPart + (188u << 20));
    HOST_CHECK(Output.PagingBufferSegmentId == 1 && Output.PagingBufferSize == Adapter.PagingBufferBytes &&
               !Output.PagingBufferPrivateDataSize && Storage.Tail == 0xcccccccc);
    Adapter.GpuPageBytes = 4096;
    Adapter.ProcessVmReady = Adapter.PhysicalPagingReady = TRUE;
    HOST_CHECK(Query(DXGKQAITYPE_QUERYSEGMENT4, &Input, sizeof(Input), &Output, sizeof(Output)) == STATUS_SUCCESS);
    HOST_CHECK(Output.PagingBufferPrivateDataSize == sizeof(LG110_PAGING_PRIVATE));
    Adapter.Segment.Cpu.Base = Adapter.Gop.Base;
    HOST_CHECK(Query(DXGKQAITYPE_QUERYSEGMENT4, &Input, sizeof(Input), &Output, sizeof(Output)) == STATUS_DEVICE_CONFIGURATION_ERROR);
}

static VOID
TestMmu(VOID)
{
    DXGK_QUERYGPUMMUCAPSIN Input = {0};
    DXGK_GPUMMUCAPS Caps;
    DXGK_QUERYPAGETABLELEVELDESCIN In = {0};
    DXGK_PAGE_TABLE_LEVEL_DESC Desc;
    ULONG Bits = 12;

    Setup();
    Adapter.GpuPageBytes = 4096;
    Adapter.PhysicalPagingReady = Adapter.ProcessVmReady = TRUE;
    HOST_CHECK(Query(DXGKQAITYPE_GPUMMUCAPS, &Input, sizeof(Input), &Caps, sizeof(Caps)) == STATUS_SUCCESS);
    HOST_CHECK(Caps.PageTableLevelCount == 3 && Caps.VirtualAddressBitCount == 40 &&
               Caps.PageTableUpdateMode == DXGK_PAGETABLEUPDATE_GPU_PHYSICAL && Caps.PageTableUpdateRequireAddressSpaceIdle);
    HOST_CHECK(Caps.ReadOnlyMemorySupported && !Caps.NoExecuteMemorySupported);
    HOST_CHECK(!Caps.LargePageSupported && !Caps.CacheCoherentMemorySupported);
    for (In.LevelIndex = 0; In.LevelIndex < 3; ++In.LevelIndex)
    {
        HOST_CHECK(Query(DXGKQAITYPE_PAGETABLELEVELDESC, &In, sizeof(In), &Desc, sizeof(Desc)) == STATUS_SUCCESS);
        HOST_CHECK(Desc.PageTableIndexBitCount == (In.LevelIndex == 2 ? 10 : 9));
        HOST_CHECK(Desc.PageTableSizeInBytes == (In.LevelIndex == 2 ? 8192 : 4096));
        HOST_CHECK(Desc.PageTableAlignmentInBytes == 4096);
        HOST_CHECK(Desc.PageTableSegmentId == 1 && Desc.PagingProcessPageTableSegmentId == 1);
        Bits += Desc.PageTableIndexBitCount;
    }
    HOST_CHECK(Bits == Caps.VirtualAddressBitCount);
    HOST_CHECK(Query(DXGKQAITYPE_PAGETABLELEVELDESC, &In, sizeof(In), &Desc, sizeof(Desc)) == STATUS_INVALID_PARAMETER);
    In.LevelIndex = 0;
    In.PhysicalAdapterIndex = 1;
    HOST_CHECK(Query(DXGKQAITYPE_PAGETABLELEVELDESC, &In, sizeof(In), &Desc, sizeof(Desc)) == STATUS_INVALID_PARAMETER);
    Input.PhysicalAdapterIndex = 1;
    HOST_CHECK(Query(DXGKQAITYPE_GPUMMUCAPS, &Input, sizeof(Input), &Caps, sizeof(Caps)) == STATUS_INVALID_PARAMETER);
}

static VOID
TestQueries(VOID)
{
    DXGKARG_QUERYADAPTERINFO Args = {0};
    DXGKARG_GETNODEMETADATA Node;
    LG110_ADAPTER_INFO Info = {0};
    struct { DXGK_DRIVERCAPS Caps; ULONG Tail; } Driver;
    DXGK_PHYSICALADAPTERCAPS Physical;
    DXGK_QUERYPHYSICALADAPTERCAPSIN PhysicalIn = {0};
    DXGK_QUERYSEGMENTIN4 SegmentIn = {0};
    DXGK_QUERYSEGMENTOUT4 Segment = {0};
    DXGK_QUERYGPUMMUCAPSIN MmuIn = {0};
    DXGK_GPUMMUCAPS Mmu;
    DXGK_QUERYPAGETABLELEVELDESCIN LevelIn = {0};
    DXGK_PAGE_TABLE_LEVEL_DESC Level;
    ULONG Index;
    struct
    {
        DXGK_QUERYADAPTERINFOTYPE Type;
        PVOID Input;
        UINT InputBytes;
        PVOID Output;
        UINT OutputBytes;
    } Cases[] = {
        {DXGKQAITYPE_UMDRIVERPRIVATE, &Info, sizeof(Info), &Info, sizeof(Info)},
        {DXGKQAITYPE_QUERYSEGMENT4, &SegmentIn, sizeof(SegmentIn), &Segment, sizeof(Segment)},
        {DXGKQAITYPE_PHYSICALADAPTERCAPS, &PhysicalIn, sizeof(PhysicalIn), &Physical, 0x14},
        {DXGKQAITYPE_GPUMMUCAPS, &MmuIn, sizeof(MmuIn), &Mmu, sizeof(Mmu)},
        {DXGKQAITYPE_PAGETABLELEVELDESC, &LevelIn, sizeof(LevelIn), &Level, sizeof(Level)}
    };

    Setup();
    Adapter.GpuPageBytes = 4096;
    Adapter.PhysicalPagingReady = Adapter.ProcessVmReady = TRUE;
    HOST_CHECK(QueryAdapter(NULL, &Args) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(QueryAdapter(&Adapter, NULL) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(GetNode(&Adapter, 1, &Node) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(GetNode(&Adapter, 1u << 16, &Node) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(GetNode(&Adapter, 0, NULL) == STATUS_INVALID_PARAMETER);
    HostIrql = APC_LEVEL;
    HOST_CHECK(QueryAdapter(&Adapter, &Args) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(GetNode(&Adapter, 0, &Node) == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    RtlFillMemory(&Driver, sizeof(Driver), 0xaa);
    HOST_CHECK(Query(DXGKQAITYPE_DRIVERCAPS, NULL, 0, &Driver, 0x240) == STATUS_SUCCESS);
    HOST_CHECK(Driver.Caps.WDDMVersion == DXGKDDI_WDDMv2 && ((PUCHAR)&Driver)[0x240] == 0xaa);
    HOST_CHECK(Query(DXGKQAITYPE_DRIVERCAPS, NULL, 0, &Driver, 0x23f) == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(Query(DXGKQAITYPE_QUERYSEGMENT3, NULL, 0, &Driver, sizeof(Driver)) == STATUS_NOT_SUPPORTED);
    HOST_CHECK(Query(DXGKQAITYPE_UMDRIVERPRIVATE, &Info, sizeof(Info), &Driver, sizeof(Driver)) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(Query(DXGKQAITYPE_UMDRIVERPRIVATE, &Info, 16, &Info, 16) == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(!Info.Signature && !Info.Version && !Info.CopyReady && !Info.GraphicsReady);
    RtlFillMemory(&Physical, sizeof(Physical), 0xaa);
    HOST_CHECK(Query(DXGKQAITYPE_PHYSICALADAPTERCAPS, &PhysicalIn, sizeof(PhysicalIn), &Physical, 0x14) == STATUS_SUCCESS);
    HOST_CHECK(Physical.DxgkPhysicalAdapterHandle == Adapter.DeviceHandle && ((PUCHAR)&Physical)[0x14] == 0xaa);
    PhysicalIn.PhysicalAdapterIndex = 1;
    HOST_CHECK(Query(DXGKQAITYPE_PHYSICALADAPTERCAPS, &PhysicalIn, sizeof(PhysicalIn), &Physical, 0x14) == STATUS_INVALID_PARAMETER);
    PhysicalIn.PhysicalAdapterIndex = 0;
    for (Index = 0; Index < RTL_NUMBER_OF(Cases); ++Index)
    {
        Args.Type = Cases[Index].Type;
        Args.pInputData = Cases[Index].Input;
        Args.InputDataSize = Cases[Index].InputBytes;
        Args.pOutputData = Cases[Index].Output;
        Args.OutputDataSize = Cases[Index].OutputBytes - 1;
        HOST_CHECK(QueryAdapter(&Adapter, &Args) == STATUS_BUFFER_TOO_SMALL);
        ++Args.OutputDataSize;
        --Args.InputDataSize;
        HOST_CHECK(QueryAdapter(&Adapter, &Args) == STATUS_INVALID_PARAMETER);
        ++Args.InputDataSize;
        Args.pInputData = NULL;
        HOST_CHECK(QueryAdapter(&Adapter, &Args) == STATUS_INVALID_PARAMETER);
        Args.pInputData = Cases[Index].Input;
        Args.pOutputData = NULL;
        HOST_CHECK(QueryAdapter(&Adapter, &Args) == STATUS_INVALID_PARAMETER);
    }
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_2)
    Args.pOutputData = &Level;
    Args.Flags.VirtualMachineData = TRUE;
    HOST_CHECK(QueryAdapter(&Adapter, &Args) == STATUS_NOT_SUPPORTED);
#endif
    Adapter.DmaBits = 64;
    HOST_CHECK(GetNode(&Adapter, 0, &Node) == STATUS_DEVICE_CONFIGURATION_ERROR);
    Adapter.DmaBits = 32;
    Adapter.DeviceHandle = NULL;
    HOST_CHECK(GetNode(&Adapter, 0, &Node) == STATUS_DEVICE_NOT_READY);
}

int main(void)
{
    TestReady();
    TestSegment();
    TestMmu();
    TestQueries();
    return HOST_CHECK_DONE();
}
