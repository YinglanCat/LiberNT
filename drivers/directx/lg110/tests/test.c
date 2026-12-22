/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise LG110 resource, placement, firmware and XDMA preparation
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../lg110.h"
#include <stdio.h>

#define CHECK(Test) do { if (!(Test)) return __LINE__; } while (0)
#define VRAM 0xe4800000000LL
#define BLOCK 16384u
#define TOP 0xff00000u

typedef union _TEST_LIST
{
    CM_RESOURCE_LIST List;
    struct
    {
        UCHAR Header[FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors)];
        CM_PARTIAL_RESOURCE_DESCRIPTOR Descriptors[4];
    } Storage;
} TEST_LIST;

C_ASSERT(FIELD_OFFSET(TEST_LIST, Storage.Descriptors) ==
         FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors));

static int
TestResources(LG110_RESOURCES *Layout)
{
    const LONGLONG Bases[] = {0xe481116d000LL, VRAM, 0xe4811100000LL};
    const ULONG Sizes[] = {256, 0x10000000, 65536};
    const ULONG Slot[] = {2, 0, 3};
    PCI_COMMON_HEADER Config = {0};
    TEST_LIST Raw = {0}, Cpu;
    CM_PARTIAL_RESOURCE_DESCRIPTOR *Desc = Raw.Storage.Descriptors;
    LG110_RESOURCES Other;
    SIZE_T Index;

    Config.VendorID = 0x14;
    Config.DeviceID = 0x7a25;
    Config.RevisionID = 1;
    Config.HeaderType = PCI_MULTIFUNCTION;
    Config.Command = PCI_ENABLE_MEMORY_SPACE;
    Raw.List.Count = 1;
    Raw.List.List[0].PartialResourceList.Count = 4;
    Desc[1].Type = CmResourceTypeInterrupt;
    for (Index = 0; Index < 3; ++Index)
    {
        Config.u.type0.BaseAddresses[2 * Index] = (ULONG)Bases[Index] | PCI_TYPE_64BIT;
        Config.u.type0.BaseAddresses[2 * Index + 1] = (ULONG)(Bases[Index] >> 32);
        Desc[Slot[Index]].Type = CmResourceTypeMemory;
        Desc[Slot[Index]].u.Memory.Start.QuadPart = Bases[Index];
        Desc[Slot[Index]].u.Memory.Length = Sizes[Index];
    }
    Cpu = Raw;
    CHECK(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, Layout) == STATUS_SUCCESS);
    CHECK(Layout->Vram.Base.QuadPart == VRAM && Layout->Vram.Length == Sizes[1]);
    CHECK(Layout->Bar0.Base.QuadPart == Bases[0] && Layout->Bar4.Base.QuadPart == Bases[2]);
    Desc = Cpu.Storage.Descriptors;
    CHECK(Layout->UnsupportedInterrupt && !Layout->Vector);
    Desc[1].u.Interrupt.Level = DISPATCH_LEVEL + 1;
    Desc[1].u.Interrupt.Vector = 51;
    Desc[1].u.Interrupt.Affinity = 3;
    Desc[1].ShareDisposition = CmResourceShareShared;
    CHECK(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, Layout) == STATUS_SUCCESS);
    CHECK(!Layout->UnsupportedInterrupt && Layout->Vector == 51 && Layout->Affinity == 3 &&
          Layout->Shared && Layout->Irql == DISPATCH_LEVEL + 1);
    Desc[1].Flags = CM_RESOURCE_INTERRUPT_MESSAGE;
    CHECK(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other) == STATUS_SUCCESS);
    CHECK(Other.UnsupportedInterrupt && !Other.Vector);
    Desc[1].Flags = 0;
    Desc[0].u.Memory.Start.QuadPart += 1LL << 32;
    CHECK(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other) == STATUS_SUCCESS);
    CHECK(Other.Vram.Base.QuadPart == VRAM + (1LL << 32));
    Desc[0].u.Memory.Start.QuadPart = VRAM + 1;
    CHECK(!NT_SUCCESS(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other)));
    CHECK(!Other.Vram.Length);
    Cpu = Raw;
    Desc[2].u.Memory.Start.QuadPart = VRAM + BLOCK;
    CHECK(!NT_SUCCESS(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other)));
    Cpu = Raw;
    Desc[0].u.Memory.Length /= 2;
    CHECK(!NT_SUCCESS(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other)));
    Cpu = Raw;
    Desc[0].ShareDisposition = CmResourceShareShared;
    CHECK(!NT_SUCCESS(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other)));
    Cpu = Raw;
    Desc[0].Flags = CM_RESOURCE_MEMORY_READ_ONLY;
    CHECK(!NT_SUCCESS(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other)));
    Cpu = Raw;
    Desc[0].Type = CmResourceTypeMemoryLarge;
    CHECK(!NT_SUCCESS(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other)));
    Cpu = Raw;
    Cpu.List.List[0].PartialResourceList.Count--;
    CHECK(!NT_SUCCESS(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other)));
    Cpu = Raw;
    Config.DeviceID = 0x7a36;
    CHECK(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other) == STATUS_NOT_SUPPORTED);
    Config.DeviceID = 0x7a25;
    Config.Command = 0;
    CHECK(!NT_SUCCESS(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other)));
    Config.Command = PCI_ENABLE_MEMORY_SPACE;
    Config.u.type0.BaseAddresses[3]++;
    CHECK(!NT_SUCCESS(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other)));
    Config.u.type0.BaseAddresses[3]--;
    Config.u.type0.BaseAddresses[2] |= PCI_ADDRESS_IO_SPACE;
    CHECK(!NT_SUCCESS(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other)));
    Config.u.type0.BaseAddresses[2] &= ~PCI_ADDRESS_IO_SPACE;
    Raw.Storage.Descriptors[3] = Desc[0];
    Cpu = Raw;
    CHECK(!NT_SUCCESS(Lg110ParseResources(&Config, &Raw.List, &Cpu.List, &Other)));
    return 0;
}

static int
TestPlacement(const LG110_RESOURCES *Layout, LG110_RANGE Gop)
{
    LG110_RANGE Reserved[8];
    LG110_PLACEMENT Place;
    ULONG Mask, Count, Slots, Index;
    NTSTATUS Status;

    CHECK(!Lg110FindVram(Layout, &Gop, NULL, 0, 2 * BLOCK, BLOCK, &Place));
    CHECK(Place.Offset == 0xfef8000 && Place.Cpu.Base.QuadPart == VRAM + 0xfef8000);
    CHECK(Place.Cpu.Length == 32768 && Place.DcAddress == 0x100000fef8000ULL);
    CHECK(Lg110ValidPlacement(Layout, &Gop, &Place));
    CHECK(!NT_SUCCESS(Lg110FindVram(Layout, &Gop, NULL, 0, 0, BLOCK, &Place)));
    CHECK(!Place.Cpu.Length && !Place.DcAddress);
    CHECK(!NT_SUCCESS(Lg110FindVram(Layout, &Gop, NULL, 0, BLOCK, 3, &Place)));
    CHECK(!NT_SUCCESS(Lg110FindVram(Layout, &Gop, NULL, 0, BLOCK, 1u << 31, &Place)));
    CHECK(!NT_SUCCESS(Lg110FindVram(Layout, &Gop, NULL, 1, BLOCK, BLOCK, &Place)));
    Reserved[0] = Gop;
    Reserved[0].Length = MAXULONGLONG;
    CHECK(!NT_SUCCESS(Lg110FindVram(Layout, &Gop, Reserved, 1, BLOCK, BLOCK, &Place)));
    Gop.Base.QuadPart--;
    CHECK(!NT_SUCCESS(Lg110FindVram(Layout, &Gop, NULL, 0, BLOCK, BLOCK, &Place)));
    Gop.Base.QuadPart++;
    Gop.Length = 0;
    CHECK(!NT_SUCCESS(Lg110FindVram(Layout, &Gop, NULL, 0, BLOCK, BLOCK, &Place)));
    Gop.Length = Layout->Vram.Length;
    CHECK(Lg110FindVram(Layout, &Gop, NULL, 0, BLOCK, BLOCK, &Place) == STATUS_INSUFFICIENT_RESOURCES);
    Gop.Length = TOP - 8 * BLOCK;
    for (Mask = 0; Mask < 256; ++Mask)
    {
        Count = 0;
        for (Index = 0; Index < 8; ++Index)
        {
            if (Mask & (1u << Index))
            {
                Reserved[Count].Base.QuadPart = VRAM + Gop.Length + (ULONGLONG)BLOCK * Index + 7;
                Reserved[Count++].Length = 1;
            }
        }
        for (Slots = 1; Slots <= 8; ++Slots)
        {
            ULONG Expected = 0;
            for (Index = 0; Index + Slots <= 8; ++Index)
            {
                if (!(Mask & (((1u << Slots) - 1) << Index)))
                    Expected = (ULONG)Gop.Length + BLOCK * Index;
            }
            Status = Lg110FindVram(Layout, &Gop, Reserved, Count, Slots * BLOCK, BLOCK, &Place);
            CHECK(Status == (Expected ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES));
            CHECK(Place.Offset == Expected);
        }
    }
    return 0;
}

static int
TestCopy(const LG110_RESOURCES *Layout, const LG110_RANGE *Gop)
{
    LG110_XDMA_QUEUE Queue = {0x10000000, 0x4000, 1024, 256, 1008, 0x8000, 0xc000, 23};
    LG110_XDMA_PLAN Plan;
    LG110_PLACEMENT A, B;
    ULONG Bytes, Index;

    CHECK(!Lg110FindVram(Layout, Gop, NULL, 0, 0x400000, BLOCK, &A));
    CHECK(!Lg110FindVram(Layout, Gop, &A.Cpu, 1, 0x400000, BLOCK, &B));
    CHECK(!Lg110PlanCopy(Layout, Gop, &A, &B, BLOCK, &Queue, &Plan));
    CHECK(Plan.NextWriteIndex == 0 && Plan.Ib[0] == 0x010801c0 && Plan.Ib[1] == 0x10800);
    CHECK(Plan.Ib[2] == A.Offset && Plan.Ib[3] == 0x30000);
    CHECK(Plan.Ib[4] == B.Offset && Plan.Ib[5] == 0x30000);
    CHECK(Plan.Ib[6] == BLOCK && Plan.Ib[7] == BLOCK && !Plan.Ib[8]);
    CHECK(Plan.Ring[0] == 0x30082 && Plan.Ring[1] == 0x8000 && !Plan.Ring[2] && Plan.Ring[3] == 16);
    CHECK(Plan.Ring[4] == 0x30083 && Plan.Ring[5] == 0xc000 && !Plan.Ring[6] && Plan.Ring[7] == 23);
    CHECK(Plan.Ring[8] == 0x80);
    for (Index = 9; Index < 16; ++Index)
        CHECK(Plan.Ib[Index] == 0x80 && Plan.Ring[Index] == 0x80);
    for (Bytes = 64; Bytes <= 0x3fffc0; Bytes += 64)
    {
        CHECK(!Lg110PlanCopy(Layout, Gop, &A, &B, Bytes, &Queue, &Plan));
        CHECK((Plan.Ib[1] >> 16) * (Plan.Ib[1] & 0xffff) * 8 == Bytes);
    }
    CHECK(!NT_SUCCESS(Lg110PlanCopy(Layout, Gop, &A, &B, Bytes, &Queue, &Plan)));
    CHECK(!NT_SUCCESS(Lg110PlanCopy(Layout, Gop, &A, &B, 65, &Queue, &Plan)));
    CHECK(!NT_SUCCESS(Lg110PlanCopy(Layout, Gop, &A, &A, BLOCK, &Queue, &Plan)));
    Queue.ReadIndex = 0;
    CHECK(Lg110PlanCopy(Layout, Gop, &A, &B, BLOCK, &Queue, &Plan) == STATUS_DEVICE_BUSY);
    CHECK(!Plan.Ib[0] && !Plan.Ring[0]);
    Queue.ReadIndex = 1;
    CHECK(!Lg110PlanCopy(Layout, Gop, &A, &B, BLOCK, &Queue, &Plan));
    Queue.IbAddress += 64;
    CHECK(Lg110PlanCopy(Layout, Gop, &A, &B, BLOCK, &Queue, &Plan) == STATUS_INVALID_PARAMETER);
    Queue.IbAddress -= 64;
    Queue.FenceAddress = Queue.IbAddress;
    CHECK(!NT_SUCCESS(Lg110PlanCopy(Layout, Gop, &A, &B, BLOCK, &Queue, &Plan)));
    Queue.FenceAddress = Queue.GartBytes;
    CHECK(!NT_SUCCESS(Lg110PlanCopy(Layout, Gop, &A, &B, BLOCK, &Queue, &Plan)));
    Queue.FenceAddress -= 4;
    CHECK(!Lg110PlanCopy(Layout, Gop, &A, &B, BLOCK, &Queue, &Plan));
    Queue.RingWords = MAXULONG;
    CHECK(!NT_SUCCESS(Lg110PlanCopy(Layout, Gop, &A, &B, BLOCK, &Queue, &Plan)));
    Queue.RingWords = 1024;
    A.DcAddress ^= 1ULL << 48;
    CHECK(!NT_SUCCESS(Lg110PlanCopy(Layout, Gop, &A, &B, BLOCK, &Queue, &Plan)));
    A.Cpu = *Gop;
    A.DcAddress = 1ULL << 48;
    A.Offset = 0;
    CHECK(!Lg110ValidPlacement(Layout, Gop, &A));
    A.Cpu.Base.QuadPart = VRAM + TOP;
    A.Cpu.Length = BLOCK;
    A.Offset = TOP;
    A.DcAddress += TOP;
    CHECK(!Lg110ValidPlacement(Layout, Gop, &A));
    return 0;
}

static int
TestCp(const UCHAR *Image, SIZE_T Bytes)
{
    static ULONG Words[LG110_CP_WORDS];
    static UCHAR Blob[65540];
    ULONG Count, Index;

    CHECK(Lg110PrepareCp(Blob, 0, Words, LG110_CP_WORDS, &Count) == STATUS_INVALID_IMAGE_FORMAT);
    CHECK(Lg110PrepareCp(Blob, 65540, Words, LG110_CP_WORDS, &Count) == STATUS_INVALID_IMAGE_FORMAT);
    CHECK(Lg110PrepareCp(Blob, LG110_CP_BYTES, Words, 1, &Count) == STATUS_BUFFER_TOO_SMALL);
    CHECK(Lg110PrepareCp(Blob, LG110_CP_BYTES, Words, LG110_CP_WORDS, &Count) == STATUS_INVALID_IMAGE_HASH);
    CHECK(!Count);
    if (!Image)
        return 0;
    CHECK(Bytes == LG110_CP_BYTES);
    RtlCopyMemory(Blob + 1, Image, Bytes);
    CHECK(!Lg110PrepareCp(Blob + 1, Bytes, Words, LG110_CP_WORDS, &Count));
    CHECK(Count == 10400);
    for (Index = 0; Index < Bytes; ++Index)
        CHECK(((Words[Index / 4] >> (8 * (Index % 4))) & 0xff) == Image[Index]);
    Blob[Bytes] ^= 1;
    CHECK(Lg110PrepareCp(Blob + 1, Bytes, Words, LG110_CP_WORDS, &Count) == STATUS_INVALID_IMAGE_HASH);
    CHECK(!Count);
    for (Index = 0; Index < LG110_CP_WORDS; ++Index)
        CHECK(!Words[Index]);
    return 0;
}

static int
Lg110Tests(const UCHAR *Image, SIZE_T Bytes)
{
    LG110_RESOURCES Layout;
    LG110_RANGE Gop;
    int Error;

    Gop.Base.QuadPart = VRAM;
    Gop.Length = 8294400;
    Error = TestResources(&Layout);
    if (!Error)
        Error = TestPlacement(&Layout, Gop);
    if (!Error)
        Error = TestCopy(&Layout, &Gop);
    return Error ? Error : TestCp(Image, Bytes);
}

int
main(int Argc, char **Argv)
{
    static UCHAR Image[LG110_CP_BYTES + 1];
    SIZE_T Bytes = 0;
    int Error;

    if (Argc == 2)
    {
        FILE *File = fopen(Argv[1], "rb");
        if (!File)
            return 1;
        Bytes = fread(Image, 1, sizeof(Image), File);
        Error = ferror(File);
        if (fclose(File) || Error)
            return 1;
    }
    Error = Lg110Tests(Argc == 2 ? Image : NULL, Bytes);
    if (Error)
        fprintf(stderr, "LG110: failed at %s:%d\n", __FILE__, Error);
    return Error != 0;
}
