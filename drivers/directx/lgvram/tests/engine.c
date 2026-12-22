/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise the cold handoff from the verified CP image through DMA readback
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "../engine.h"
#include "../../lg110/copy.h"
#include <hostrt.h>
#include <stdlib.h>

static LG_ENGINE Engine;
static LG110_COPY_QUEUE Queue;
static LG110_COPY_ADAPTER CopyAdapter;
static LG110_PLACEMENT Scratch;
static ULONG Workspace[(1u << 20) / sizeof(ULONG)];
static KMUTEX Mutex;
static ULONG Pixels[LG_PAGE / sizeof(ULONG)], Slots[2][LG_PAGE / sizeof(ULONG)];
static BOOLEAN DropUpload, GfxFault, BusyQueue, GfxDelay;
static LG110_RESOURCES Resources;
static ULONG Firmware[LG110_CP_WORDS];
static ULONGLONG Table[LG110_MMU_VRAM_BYTES_4K / sizeof(ULONGLONG)];
static ULONG PageBytes, Directories;
static ULONG StagingBytes = LG110_MMU_VRAM_BYTES_16K;
static ULONGLONG Bus = 0x201000;
static DECLSPEC_ALIGN(8) ULONG Local[LG_LOCAL_BYTES / sizeof(ULONG)];
static UCHAR Common[LG_DRAW_BYTES];
static BOOLEAN DrawRequested, LostFlush, FaultDraw, CorruptDraw, CorruptGuard, DropDraw, LateDraw;
static BOOLEAN InverseRequested, StaleInverse;
static enum
{
    InverseOk, InverseBackground, InverseRgb, InverseAlpha, InverseOutside,
    InverseBefore, InverseAfter, InverseIb, InverseIrq, InverseLateIrq, InverseFlush, InverseFence
} InverseFault;
static ULONG InverseIhReads;
static ULONG DrawCount, Settles, VmCopies;
static BOOLEAN DropVmFlush, DropVmFinal, BadVmData, RejectStop;
static LG110_XDMA_RING *LateRing;
static ULONG LateSlot;
static ULONG Registers[64], Writes, Blanks, Restores, Submissions;
static BOOLEAN FailBlank, FailBoot, Corrupt, FailRestore, Fault, DropWrite;

static PKSERVICE_ROUTINE Service;
static BOOLEAN FailConnect, BadStaging, FailIh;
static ULONG StagedUploads, HostAcks;

VOID NTAPI
IoDisconnectInterrupt(PKINTERRUPT Object)
{
    HOST_CHECK(Object == (PKINTERRUPT)&Engine && Engine.HaltAttempted);
    Service = NULL;
}

NTSTATUS NTAPI
IoConnectInterrupt(PKINTERRUPT *Object, PKSERVICE_ROUTINE Routine, PVOID Context, PKSPIN_LOCK Lock,
                   ULONG Vector, KIRQL Irql, KIRQL Sync, KINTERRUPT_MODE Mode, BOOLEAN Shared,
                   KAFFINITY Affinity, BOOLEAN Save)
{
    HOST_CHECK(Context == &Engine && !Lock && Vector == 51 && Irql == DISPATCH_LEVEL + 1 && Sync == Irql);
    HOST_CHECK(Mode == LevelSensitive && Shared && Affinity == 1 && !Save && Engine.Vectors);
    if (FailConnect)
        return STATUS_INSUFFICIENT_RESOURCES;
    Service = Routine;
    *Object = (PKINTERRUPT)&Engine;
    HOST_CHECK(!Service(*Object, Context));
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
Blank(PVOID Context)
{
    HOST_CHECK(Context == &Engine && !Writes && !Blanks && !Restores);
    ++Blanks;
    return FailBlank ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

static NTSTATUS NTAPI
Restore(PVOID Context)
{
    HOST_CHECK(Context == &Engine && Blanks == 1 && !Restores);
    ++Restores;
    return FailRestore ? STATUS_IO_DEVICE_ERROR : STATUS_SUCCESS;
}

static NTSTATUS NTAPI
Read(PVOID Context, ULONG Offset, PULONG Value)
{
    HOST_CHECK(Context == &Engine && Offset < sizeof(Registers) && !(Offset & 3));
    if (Offset >= sizeof(Registers) || (Offset & 3))
        return STATUS_INVALID_PARAMETER;
    if (Offset == 0x4c && DrawCount == 4 && InverseFault == InverseLateIrq && ++InverseIhReads == 3)
    {
        ((PULONG)Engine.Vectors)[0] = 0x93;
        Registers[0x4c / 4] = 4;
    }
    *Value = Registers[Offset / 4];
    return STATUS_SUCCESS;
}

static ULONG
InvertPixel(ULONG Source, ULONG Destination)
{
    ULONG Result = Destination & 0xff000000u, Shift;
    for (Shift = 0; Shift < 24; Shift += 8)
    {
        ULONG S = (Source >> Shift) & 255, D = (Destination >> Shift) & 255;
        Result |= ((S * (255 - D) + D * (255 - S) + 127) / 255) << Shift;
    }
    return Result;
}

static NTSTATUS NTAPI
Write(PVOID Context, ULONG Offset, ULONG Value)
{
    HOST_CHECK(Context == &Engine && Blanks == 1 && (!Restores || Offset == 0x24 || Offset == 0x38 || Offset == 0x50 || Offset == 0x88 || Offset == 0x80));
    if (Offset >= sizeof(Registers) || (Offset & 3))
        return STATUS_INVALID_PARAMETER;
    ++Writes;
    if (Offset == 0x84 && (Registers[0] & 0xffff) == 0x408)
    {
        ULONG Id = Registers[0] >> 16;
        HOST_CHECK(Id == Directories && !Registers[3]);
        HOST_CHECK(Registers[2] == (PageBytes == 4096 ? (Id ? 0x29e9564c : 0x380e03cc)
                                                     : (Id ? 0x124b66ce : 0x380e038e)));
        ++Directories;
    }
    if (Offset == 0x88)
        ++HostAcks;
    if (Offset == 0x44 && FailIh)
        return STATUS_IO_DEVICE_ERROR;
    Registers[Offset / 4] = Value;
    if (Offset == 0x84 && Registers[0] == 0x208)
        HOST_CHECK(Registers[2] == Engine.Local.Offset && Registers[3] == 0x10000);
    if (Offset == 0x84 && Registers[0] == 0x308)
        HOST_CHECK(Registers[2] == 0x204000 && !Registers[3]);
    if (Offset == 0xf0)
        Registers[0xf4 / 4] += 4;
    if (Offset == 0x84 || (Offset == 0x80 && (Value & 1)))
        Registers[1] = 0xd02ed02e;
    if (Offset == 0x18)
        HOST_CHECK(GfxDelay && Value == 0x14000 && Registers[0] == 0x10a);
    if (Offset == 0x24 && Value)
    {
        ULONG *Ring = (PULONG)(Common + 0x1b000);
        ULONG *Ib = Ring + 1024;
        ULONG *Wb = Ring + 2048;
        HOST_CHECK(Registers[0x18 / 4] == 0x14000 && !Registers[0x1c / 4]);
        if (Value == 16)
        {
            HOST_CHECK(Ring[0] == 0x38181 && Ring[1] == 0x16000 && !Ring[2]);
            Wb[0] = Ring[3];
        }
        else if (Value == 32)
        {
            HOST_CHECK(Value == 32 && Ring[16] == 0x30082 && Ring[17] == 0x15000 && Ring[19] == 4);
            HOST_CHECK(Ib[0] == 0x38181 && Ib[1] == 0x16004 && !Ib[2]);
            HOST_CHECK(Ring[20] == 0x30083 && Ring[21] == 0x16000 && !Ring[22]);
            if (!GfxFault)
                Wb[1] = Ib[3];
            Wb[0] = Ring[23];
        }
        else if (Engine.Online && Engine.Copy.Queue)
        {
            PULONG Prefix = Ring + Value - 32;
            HOST_CHECK(!KeReadStateMutex(&Mutex) && Queue.Graphics == &Engine.Graphics);
            HOST_CHECK(Prefix[0] == 0x3008a && !Prefix[1] && Prefix[2] == 2 && Prefix[3] == Queue.Pasid);
            HOST_CHECK(Prefix[6] == (ULONG)Queue.Scratch.DcAddress && Prefix[12] == 0x201);
            HOST_CHECK(Prefix[16] == Prefix[24] && Prefix[24] == Engine.Graphics.Sequence);
            Wb[2] = Prefix[16];
            if (!DropVmFinal)
                Wb[0] = Prefix[24];
        }
        else
        {
            PULONG Packet;
            PULONG Code = (PULONG)(Common + 0x1f000);
            PULONG Output = (PULONG)(Common + 0x43000);
            BOOLEAN Probe = InverseRequested && DrawCount >= 2 && DrawCount < 4;
            BOOLEAN Invert = Probe && DrawCount == 3;
            BOOLEAN Rect = Probe ? Invert : DrawCount != 0;
            ULONG Index;
            HOST_CHECK(DrawRequested && Restores == 1 && Engine.Online == (DrawCount >= (InverseRequested ? 4 : 2)));
            if (Probe)
                HOST_CHECK(Engine.VerifyInverseBlend && Engine.DrawVerified && !Engine.InverseBlendVerified);
            HOST_CHECK(Engine.VmVerified && VmCopies == 2 && !Engine.Ring.VmFlushPending);
            HOST_CHECK(Engine.Graphics.Memory.GartBytes == (PageBytes == 4096 ? 0x8000000 : 0x10000000));
            HOST_CHECK(Engine.Graphics.VmFlushPending && Engine.Graphics.Phase == Lg110RingDraining);
            {
                ULONGLONG Root = Engine.Local.DcAddress + (PageBytes == 4096 ? 0x58000 : LG_VM_OFFSET);
                PULONG Prefix = Ring + Value - 32;
                HOST_CHECK(Value == 64 + DrawCount * 32);
                HOST_CHECK(Prefix[0] == 0x3008a && !Prefix[1] && Prefix[2] == 1 && Prefix[3] == 1);
                HOST_CHECK(Prefix[4] == 0x28081 && Prefix[5] == 0x10028 && Prefix[6] == (ULONG)Root);
                HOST_CHECK(Prefix[7] == 0x28081 && Prefix[8] == 0x1002c && Prefix[9] == (Root >> 32));
                HOST_CHECK(Prefix[10] == 0x28081 && Prefix[11] == 0x10018 && Prefix[12] == 0x101);
                HOST_CHECK(Prefix[13] == 0x30083 && Prefix[14] == 0x16008 && !Prefix[15]);
                HOST_CHECK(Prefix[16] == 2 + DrawCount && Prefix[16] == Prefix[24]);
                HOST_CHECK(Wb[0] == 1 + DrawCount && Wb[1] == 0xdeadbeef && Wb[2] == ~Prefix[16]);
                if (!LostFlush && !(Invert && InverseFault == InverseFlush))
                    Wb[2] = Prefix[16];
                Packet = Prefix + 17;
                HOST_CHECK(Packet[0] == 0x30082 && Packet[1] == 0x100000 && Packet[2] == 1 && Packet[3] == 0x1000090);
                HOST_CHECK(Ib[0] == 0x38181);
                Ib = Code;
            }
            HOST_CHECK(Packet[4] == 0x30083 && Packet[5] == 0x16000 && !Packet[6] && Packet[7] == 2 + DrawCount);
            HOST_CHECK(Ib[0] == 0x10088 && Ib[2] == 0x810089 && Ib[54] == 0x200000 && Ib[55] == 0xc60001);
            HOST_CHECK(Ib[74] == 0x104000 && Ib[98] == 0x108000 && Ib[80] == 0x110000);
            HOST_CHECK(Ib[75] == 1 && Ib[99] == 1 && Ib[81] == 1 && Ib[105] == 1 && Ib[111] == 1);
            HOST_CHECK(Code[4096] == 0xd8010401 && Code[8192] == 0xd400097c);
            HOST_CHECK(Ib[84] == (Rect ? 0x001d0011 : 0) && Ib[85] == (Rect ? 0x007400c6 : 0x01000100));
            HOST_CHECK(Ib[44] == (Invert ? 0x78622551u : 0x78000000u));
            if (Probe)
            {
                static const ULONG Background[] = {0x3ec8c8c9, 0x3eb4b4b5, 0x3e0c8c8d, 0x3ebababb};
                static const ULONG Source[] = {0x3e4ccccd, 0x3eaaaaab, 0x3f4ccccd, 0x3f2cacad};
                HOST_CHECK(!memcmp(Ib + 87, Invert ? Source : Background, sizeof(Source)));
            }
            ++DrawCount;
            if (DropDraw || (Invert && InverseFault == InverseFence))
                return STATUS_SUCCESS;
            for (Index = 0; Index < 65536; ++Index)
            {
                ULONG X = ((Index >> 4) & 63) * 4 + (Index & 1) + ((Index >> 1) & 2);
                ULONG Y = (Index >> 10) * 4 + ((Index >> 1) & 1) + ((Index >> 2) & 2);
                if (!Rect)
                    Output[Index] = Probe ? 0x5d645a23 : 0xff336699;
                else if (X >= 17 && X < 198 && Y >= 29 && Y < 116)
                    Output[Index] = Invert ? InvertPixel(0xac3355cc, Output[Index]) : 0xffd47126;
            }
            if (Probe && !Invert && InverseFault == InverseBackground)
                Output[0] ^= 1;
            if (Invert && InverseFault == InverseRgb)
                Output[8320] ^= 1;
            if (Invert && (InverseFault == InverseAlpha || InverseFault == InverseLateIrq))
                Output[8320] ^= 0x01000000;
            if (Invert && InverseFault == InverseBefore)
                Output[-1] ^= 1;
            if (Invert && InverseFault == InverseIb)
                Ib[44] ^= 1;
            if (CorruptGuard || (Invert && InverseFault == InverseAfter))
                Output[65536] ^= 1;
            if (CorruptDraw || LateDraw || (Invert && InverseFault == InverseOutside))
                Output[65535] ^= 1;
            if (FaultDraw || (Invert && InverseFault == InverseIrq))
            {
                ((PULONG)(Common + 0x13000))[0] = 0x93;
                Registers[0x4c / 4] = 4;
            }
            Wb[0] = Packet[7];
        }
        Registers[0x28 / 4] = Value;
    }
    if (Offset == 0x38 && Value)
    {
        LG110_XDMA_MEMORY *Memory = &Engine.Ring.Memory;
        volatile ULONG *Ib = Memory->Ib.Cpu;
        ULONG Scratch = PageBytes == 4096 ? 0x50000 : 0x30000;
        ULONG *Source = Local + Scratch / 4;
        ULONG *Destination = Source + LG_PAGE / 4;
        volatile ULONG *Packet = Memory->Ring.Cpu + Value - 16;
        HOST_CHECK(Registers[0x48 / 4] == 1024 && Registers[0x40 / 4] == 0x214000);
        HOST_CHECK(Registers[0x44 / 4] == 0 && Registers[0x50 / 4] == Engine.Ih.ReadIndex);
        if (Value == 16)
        {
            HOST_CHECK(Packet[0] == 0x38181 && Packet[1] == Memory->Fence.GpuAddress && !Packet[2]);
            if (!DropWrite)
                *Memory->Fence.Cpu = Packet[3];
            return STATUS_SUCCESS;
        }
        if (Value == 48)
        {
            ++StagedUploads;
            HOST_CHECK(!Restores && Ib[2] == 0x10000 && Ib[3] == 0 && Ib[5] == 0x30000);
            HOST_CHECK(Ib[4] == Engine.Local.Offset + Scratch + LG_PAGE);
            memcpy(Destination, Common + 0x17000, LG_PAGE);
            if (BadStaging)
                Destination[4095] ^= 1;
            *Memory->Fence.Cpu = Packet[7];
            return STATUS_SUCCESS;
        }
        if ((DrawRequested || PageBytes == 4096) && (Value == 80 || Value == 112))
        {
            volatile ULONG *Block = Memory->Ring.Cpu + Value - 32;
            const ULONG *Body = (const ULONG *)(Common + 0x1f000);
            PULONG Target = (PULONG)(Common + 0x43000);
            ULONGLONG Root = Engine.Local.DcAddress + (PageBytes == 4096 ? 0x58000 : LG_VM_OFFSET);
            ULONG Index;
            HOST_CHECK(Restores == 1 && !DrawCount && !Engine.Online);
            HOST_CHECK(Block[0] == 0x3008a && Block[1] == 4 && Block[2] == 1 && Block[3] == 1);
            HOST_CHECK(Block[5] == 0x10028 && Block[6] == (ULONG)Root && Block[9] == (Root >> 32));
            HOST_CHECK(Block[11] == 0x10018 && Block[12] == 0x101 && Block[14] == 0xc008);
            HOST_CHECK(Block[17] == 0x30082 && Block[18] == 0x100000 && Block[19] == 1);
            HOST_CHECK(Block[21] == 0x30083 && Block[22] == 0xc000 && Block[24] == 3 + VmCopies);
            HOST_CHECK(Block[16] == Block[24]);
            if (Value == 80)
            {
                HOST_CHECK(Block[20] == 0x1000010 && Body[0] == 0x070800c0 && Body[1] == 0x28000);
                HOST_CHECK(Body[2] == 0xff2751ad && !Body[3] && Body[4] == 0x200000 && Body[5] == 1);
                for (Index = 0; Index < 65536; ++Index)
                    Target[Index] = Body[2];
            }
            else
            {
                HOST_CHECK(Block[20] == 0x1000090);
                for (Index = 0; Index < 16; ++Index)
                {
                    const ULONG *Row = Body + Index * 9;
                    HOST_CHECK(Row[0] == 0x010801c0 && Row[1] == 0x10020);
                    HOST_CHECK(Row[2] == 0x104000 + Index * 512 && Row[3] == 1);
                    HOST_CHECK(Row[4] == 0x200080 + Index * 1024 && Row[5] == 1);
                    memcpy(Target + 32 + Index * 256, Common + 0x23000 + Index * 512, 256);
                }
                if (BadVmData)
                    Target[31] ^= 1;
            }
            ++VmCopies;
            if (!DropVmFlush)
                Memory->Fence.Cpu[2] = Block[16];
            Memory->Fence.Cpu[0] = Block[24];
            Registers[0x3c / 4] = Value;
            return STATUS_SUCCESS;
        }
        if (Engine.Online && Engine.Ring.VmFlushPending)
        {
            volatile ULONG *Block = Memory->Ring.Cpu + Value - 32;
            HOST_CHECK(!KeReadStateMutex(&Mutex) && Queue.Ring == &Engine.Ring);
            HOST_CHECK(Block[0] == 0x3008a && Block[1] == 4 && Block[9] == 0x10000);
            if (Block[2] == 3)
            {
                HOST_CHECK(Block[3] == 3 && Block[6] == (ULONG)CopyAdapter.Segment.DcAddress);
                HOST_CHECK(Block[12] == 0x301 && !Block[18] && Block[19] == 1);
            }
            else
            {
                HOST_CHECK(Block[2] == 2 && Block[3] == Queue.Pasid && Block[6] == (ULONG)Queue.Scratch.DcAddress);
                HOST_CHECK(Block[12] == 0x201 && Block[18] == 0x100000 && !Block[19]);
            }
            HOST_CHECK(Block[16] == Block[24] && (Block[20] >> 24) == Block[2] && Block[24] == Engine.Ring.Sequence);
            if (!DropVmFlush)
                Memory->Fence.Cpu[2] = Block[16];
            if (!DropVmFinal)
                Memory->Fence.Cpu[0] = Block[24];
            Registers[0x3c / 4] = Value;
            return STATUS_SUCCESS;
        }
        if (Value > 48)
        {
            ULONG Slot = (Ib[4] - 0xfef8000) / LG_PAGE;
            HOST_CHECK(Restores == 1 && !Engine.Io.BothCrtcsDisabled && Slot < 2);
            HOST_CHECK(Ib[2] == 0x10000 && Ib[3] == 0 && Ib[5] == 0x30000);
            HOST_CHECK(Ib[4] == 0xfef8000 + Slot * LG_PAGE && Packet[7] == (Value / 16) - 1 - VmCopies);
            if (Slot < 2 && !DropUpload)
            {
                memcpy(Slots[Slot], Common + 0x17000, LG_PAGE);
                *Memory->Fence.Cpu = Packet[7];
            }
            return STATUS_SUCCESS;
        }
        HOST_CHECK(Value == 32);
        HOST_CHECK(Ib[0] == 0x010801c0 && Ib[2] == Engine.Local.Offset + Scratch);
        HOST_CHECK(Ib[3] == 0x30000 && Ib[4] == Ib[2] + LG_PAGE && Ib[5] == Ib[3]);
        HOST_CHECK((Ib[1] >> 16) * (Ib[1] & 65535) * 8 == LG_PAGE);
        HOST_CHECK(Packet[1] == Memory->Ib.GpuAddress);
        HOST_CHECK(Packet[5] == Memory->Fence.GpuAddress);
        memcpy(Destination, Source, LG_PAGE);
        if (Corrupt)
            Destination[LG_PAGE / 4 - 1] ^= 1;
        *Memory->Fence.Cpu = Packet[7];
        Registers[0x3c / 4] = Value;
        if (Fault)
        {
            ((PULONG)(Common + 0x13000))[0] = 0x92;
            Registers[0x4c / 4] = 4;
        }
        ++Submissions;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
Delay(PVOID Context, ULONG Us)
{
    HOST_CHECK(Context == &Engine && Us);
    if (Us == 100000 && LateRing)
    {
        HOST_CHECK(Engine.HaltAttempted && !Engine.Online && !Engine.Halted && !(Registers[0x80 / 4] & 1));
        HOST_CHECK(LateRing->Phase == Lg110RingDraining && LateRing->VmFlushPending);
        HOST_CHECK(LateRing->Memory.Fence.Cpu[LateSlot] != LateRing->Sequence);
        LateRing->Memory.Fence.Cpu[LateSlot] = LateRing->Sequence;
        LateRing = NULL;
        if (RejectStop)
            Registers[0x80 / 4] |= 1;
    }
    if (Us == 1000)
    {
        GfxDelay = TRUE;
        if (InverseRequested && DrawCount >= 3 && InverseFault >= InverseBackground && InverseFault <= InverseOutside)
            ++Settles;
        if (DrawCount && LateDraw)
        {
            ++Settles;
            ((PULONG)(Common + 0x43000))[65535] = 0xff336699;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
Run(VOID)
{
    LG110_ENGINE_REQUEST Request = {&Engine, Blank, Restore, NULL};
    LG110_RANGE Cursor = {0};
    RtlZeroMemory(&Engine, sizeof(Engine));
    RtlZeroMemory(Registers, sizeof(Registers));
    memset(Common, 0xa5, sizeof(Common));
    memset(Local, 0xa5, sizeof(Local));
    GfxDelay = FALSE;
    Registers[0x24 / 4] = BusyQueue ? 16 : 0;
    StagedUploads = HostAcks = Blanks = Restores = Writes = Submissions = 0;
    Registers[0x8c / 4] = FailBoot ? 0x210 : 0x110;
    Resources.Bar0.Base.QuadPart = 0xe481116d000ULL;
    Resources.Bar0.Length = 256;
    Resources.Bar4.Base.QuadPart = 0xe4811100000ULL;
    Resources.Bar4.Length = 65536;
    Resources.Vram.Base.QuadPart = 0xe4800000000ULL;
    Resources.Vram.Length = LG_GART_BYTES;
    Engine.Config.Gop.Base = Resources.Vram.Base;
    Engine.Config.Gop.Length = 8294400;
    Cursor.Base.QuadPart = Resources.Vram.Base.QuadPart + 0xfef8000;
    Cursor.Length = 32768;
    Engine.Cursor = Cursor;
    HOST_CHECK(Lg110FindVram(&Resources, &Engine.Config.Gop, &Cursor, 1,
                             LG_LOCAL_BYTES, LG_PAGE, &Engine.Local) == STATUS_SUCCESS);
    Engine.Io.Context = &Engine;
    Engine.Io.Read32 = Read;
    Engine.Io.Write32 = Write;
    Engine.Io.DelayUs = Delay;
    Engine.Io.Mapping = Resources.Bar0;
    Engine.Io.PowerState = PowerDeviceD0;
    Engine.Io.ExclusiveColdStart = TRUE;
    Directories = DrawCount = Settles = VmCopies = InverseIhReads = 0;
    Engine.Config.GpuPageBytes = PageBytes;
    Engine.VerifyGraphics = DrawRequested;
    Engine.VerifyInverseBlend = InverseRequested;
    Engine.InverseBlendVerified = StaleInverse;
    Engine.CommonBytes = (DrawRequested || PageBytes == 4096) ? LG_DRAW_BYTES : LG_COMMON_BYTES;
    Engine.Common = Common;
    Engine.Logical.QuadPart = Bus;
    Engine.Vram = Local;
    return LgRunEngine(&Engine, &Resources, &Request, Firmware, Table, StagingBytes);
}

static VOID
Check4kTables(VOID)
{
    PULONGLONG Gart = (PULONGLONG)Local;
    PULONGLONG Process;
    ULONGLONG Root;
    ULONG Index;

    for (Index = 0; Index < 0x50000 / 8; ++Index)
    {
        ULONGLONG Expected = 0;
        if (Index == 4 || Index == 8 || Index == 12)
            Expected = 0x204009 + 4096 * Index;
        else if (Index >= 16 && Index < 20)
            Expected = 0x218001 + 4096 * (Index - 16);
        else if (Index >= 20 && Index < 23)
            Expected = 0x21c009 + 4096 * (Index - 20);
        HOST_CHECK_MSG(Gart[Index] == Expected, "4K GART entry %u", Index);
    }
    Root = Engine.Local.DcAddress + 0x58000;
    Process = Gart + 0x58000 / 8;
    for (Index = 0; Index < 5 * 512; ++Index)
    {
        ULONGLONG Expected = 0;
        if (Index == 4)
            Expected = Root + 0x2001;
        else if (Index == 1024 || Index == 1025)
            Expected = Root + 0x3001 + (Index - 1024) * 4096;
        else if (Index >= 1792 && Index < 1824)
            Expected = 0x220001 + (Index - 1792) * 4096;
        else if (Index >= 2048 && Index < 2112)
            Expected = 0x244009 + (Index - 2048) * 4096;
        HOST_CHECK_MSG(Process[Index] == Expected, "4K process entry %u", Index);
    }
}

static VOID
Check4k(VOID)
{
    LG110_PLACEMENT Cursor;
    ULONG Index;

    Resources.Vector = 51;
    Resources.Affinity = 1;
    Resources.Irql = DISPATCH_LEVEL + 1;
    Resources.Shared = TRUE;
    PageBytes = 8192;
    HOST_CHECK(Run() == STATUS_INVALID_PARAMETER && !Blanks && !Writes);
    PageBytes = 4096;
    HOST_CHECK(Run() == STATUS_BUFFER_TOO_SMALL && !Blanks && !Writes);
    StagingBytes = LG110_MMU_VRAM_BYTES_4K;
    Bus = (1ULL << 32) - LG_DRAW_BYTES + 4;
    HOST_CHECK(Run() == STATUS_DEVICE_CONFIGURATION_ERROR && !Blanks && !Writes);
    Bus = 0x201002;
    HOST_CHECK(Run() == STATUS_DEVICE_CONFIGURATION_ERROR && !Blanks && !Writes);
    Bus = 0x201000;
    HOST_CHECK(Run() == STATUS_SUCCESS && Engine.Online && Restores == 1 && Directories == 4);
    HOST_CHECK(Engine.Config.GpuPageBytes == 4096 && Engine.Config.Table.Cpu.Length == 0x50000);
    HOST_CHECK(Engine.Ring.Memory.GartBytes == 0x8000000 && Engine.Graphics.Memory.GartBytes == 0x8000000);
    HOST_CHECK(Engine.Graphics.GfxVerified && Engine.WriteVerified && Engine.Config.SafePageDma == 0x204000);
    HOST_CHECK(Engine.Ring.Memory.Fence.Bytes == 4096 && Engine.Upload.Bytes == 16384);
    HOST_CHECK(VmCopies == 2 && Engine.VmVerified && !DrawCount && Engine.Ring.Sequence == 4);
    HOST_CHECK(!Engine.Ring.VmFlushPending && Engine.Local.Cpu.Length >= 0x5d000);
    HOST_CHECK(Service && Engine.Interrupt && Engine.Vectors == (PULONG)(Common + 0x13000));
    if (!Engine.Online)
        return;
    Check4kTables();
    HOST_CHECK(Lg110FindVram(&Resources, &Engine.Config.Gop, NULL, 0,
                             LG110_CURSOR_BYTES, LG_PAGE, &Cursor) == STATUS_SUCCESS);
    for (Index = 0; Index < RTL_NUMBER_OF(Pixels); ++Index)
        Pixels[Index] = 0xaa120000 | Index;
    HOST_CHECK(LgUploadCursor(&Engine, &Cursor, 0, Pixels) == STATUS_SUCCESS && Engine.Ring.Sequence == 5);
    Pixels[3072] ^= 0x100;
    HOST_CHECK(LgUploadCursor(&Engine, &Cursor, 1, Pixels) == STATUS_SUCCESS && Engine.Ring.Sequence == 6);
    HOST_CHECK(!memcmp(Slots[1], Pixels, sizeof(Pixels)) && Slots[0][3072] == 0xaa120c00);
    LgQuiesceEngine(&Engine, TRUE);
    HOST_CHECK(Engine.Halted && !Service);
    Resources.Vector = 0;
    GfxFault = TRUE;
    HOST_CHECK(Run() == STATUS_DEVICE_DATA_ERROR && Restores == 1 && !VmCopies && !Engine.Online);
    GfxFault = FALSE;
    DropVmFlush = TRUE;
    HOST_CHECK(Run() == STATUS_IO_TIMEOUT && VmCopies == 1 && !Engine.Online && !Engine.Halted);
    DropVmFlush = FALSE;
    BadVmData = TRUE;
    HOST_CHECK(Run() == STATUS_DEVICE_DATA_ERROR && VmCopies == 2 && !Engine.Online && Engine.Halted);
    BadVmData = FALSE;
    BadStaging = TRUE;
    HOST_CHECK(Run() == STATUS_DEVICE_DATA_ERROR && !VmCopies && Restores == 1 && Engine.Halted);
    BadStaging = FALSE;
}

static VOID
CheckInverseFallback(VOID)
{
    LG110_XDMA_MAPPING Image = {&Engine, Table, 0, 0x100300000ULL, LG110_DRAW_STORAGE, TRUE, TRUE, FALSE};
    LG110_XDMA_MAPPING Target = {&Engine, Common, 0x40000, 0x100200000ULL, LG110_DRAW_TARGET, TRUE, TRUE, TRUE};
    LG110_RECT_REQUEST Request = {{&Image, 0}, {&Target, 0}, 17, 29, 198, 116, 0xac3355ccu, {0}};
    LG110_GPU_SPAN Storage = {Image.GpuVa, Image.SizeBytes}, Surface = {Target.GpuVa, Target.SizeBytes};
    LG110_DRAW Draw;
    uint32_t *Words = (uint32_t *)Table;
    ULONG Previous = Writes;

    Request.Blend.Control = LG110_BLEND_INVERT;
    RtlCopyMemory(Request.Blend.Rgba, Words + 87, sizeof(Request.Blend.Rgba));
    HOST_CHECK(Lg110ValidateRectIb(&Request, Words, LG110_DRAW_STORAGE, LG110_DRAW_WORDS) == STATUS_SUCCESS);
    HOST_CHECK(LgExecuteRect(&Engine, &Request, Words, LG110_DRAW_STORAGE, LG110_DRAW_WORDS) == STATUS_NOT_SUPPORTED);
    HOST_CHECK(Previous == Writes && Engine.Online && DrawCount == 4);
    RtlZeroMemory(&Request.Blend, sizeof(Request.Blend));
    Request.Bgra = 0xffd47126u;
    HOST_CHECK(Lg110BuildRect(&Draw, Storage, Surface, 17, 29, 198, 116, Request.Bgra));
    RtlCopyMemory(Words, Draw.Ib, sizeof(Draw.Ib));
    HOST_CHECK(LgExecuteRect(&Engine, &Request, Words, LG110_DRAW_STORAGE, LG110_DRAW_WORDS) == STATUS_SUCCESS);
    HOST_CHECK(Engine.Online && Engine.DrawVerified && !Engine.InverseBlendVerified && Engine.Graphics.Sequence == 6);
}

static VOID
CheckInverseBlend(VOID)
{
    PULONG Output = (PULONG)(Common + 0x43000);
    StaleInverse = TRUE;
    InverseRequested = TRUE;
    HOST_CHECK(Run() == STATUS_SUCCESS && Engine.Online && !DrawCount && !Engine.InverseBlendVerified);
    DrawRequested = TRUE;
    CorruptDraw = TRUE;
    HOST_CHECK(Run() == STATUS_DEVICE_DATA_ERROR && DrawCount == 1 && Engine.Halted);
    HOST_CHECK(!Engine.DrawVerified && !Engine.InverseBlendVerified);
    CorruptDraw = FALSE;
    HOST_CHECK(Run() == STATUS_SUCCESS && DrawCount == 4 && Engine.Online && Engine.DrawVerified);
    HOST_CHECK(Engine.InverseBlendVerified && Engine.Graphics.Sequence == 5 && Engine.Ring.Sequence == 4);
    HOST_CHECK(Engine.Graphics.Memory.Fence.Cpu[0] == 5 && Engine.Graphics.Memory.Fence.Cpu[2] == 5);
    HOST_CHECK(!Engine.Graphics.VmFlushPending && Output[8320] == 0x5d6f73b7 && Output[0] == 0x5d645a23);
    LgQuiesceEngine(&Engine, TRUE);
    HOST_CHECK(Engine.Halted && !Engine.InverseBlendVerified);

    for (InverseFault = InverseBackground; InverseFault <= InverseOutside; ++InverseFault)
    {
        HOST_CHECK(Run() == STATUS_SUCCESS && DrawCount == (InverseFault == InverseBackground ? 3 : 4));
        HOST_CHECK(Engine.Online && Engine.DrawVerified && !Engine.InverseBlendVerified && !Engine.HaltAttempted);
        HOST_CHECK(Engine.Graphics.Phase == Lg110RingReady && !Engine.Graphics.VmFlushPending && !Settles);
        if (InverseFault != InverseBackground)
            CheckInverseFallback();
    }
    for (InverseFault = InverseBefore; InverseFault <= InverseIb; ++InverseFault)
    {
        HOST_CHECK(Run() == STATUS_DEVICE_DATA_ERROR && DrawCount == 4 && Engine.Halted);
        HOST_CHECK(!Engine.Online && !Engine.InverseBlendVerified);
    }
    if (PageBytes == LG_PAGE_4K)
        Resources.Vector = 51;
    for (InverseFault = InverseIrq; InverseFault <= InverseLateIrq; ++InverseFault)
    {
        HOST_CHECK(Run() == STATUS_IO_DEVICE_ERROR && DrawCount == 4 && Engine.Ih.FaultCount == 1);
        HOST_CHECK(Engine.Halted && !Engine.Online && !Engine.InverseBlendVerified && !Service);
    }
    Resources.Vector = 0;
    for (InverseFault = InverseFlush; InverseFault <= InverseFence; ++InverseFault)
    {
        HOST_CHECK(Run() == STATUS_IO_TIMEOUT && DrawCount == 4 && !Engine.Online && !Engine.InverseBlendVerified);
        HOST_CHECK(Engine.HaltAttempted && !Engine.Halted && Engine.Graphics.VmFlushPending);
        HOST_CHECK(Engine.Graphics.Phase == Lg110RingDraining && Engine.Graphics.Sequence == 5);
        HOST_CHECK((Engine.Graphics.Memory.Fence.Cpu[0] == 5) == (InverseFault == InverseFlush));
        HOST_CHECK((Engine.Graphics.Memory.Fence.Cpu[2] == 5) == (InverseFault == InverseFence));
    }
    InverseFault = InverseOk;
    InverseRequested = FALSE;
    HOST_CHECK(Run() == STATUS_SUCCESS && DrawCount == 2 && Engine.DrawVerified && !Engine.InverseBlendVerified);
    StaleInverse = DrawRequested = FALSE;
}

static VOID
CheckGraphics(ULONG GpuPageBytes)
{
    PageBytes = GpuPageBytes;
    StagingBytes = GpuPageBytes == 4096 ? LG110_MMU_VRAM_BYTES_4K : LG110_MMU_VRAM_BYTES_16K;
    DrawRequested = TRUE;
    BadVmData = TRUE;
    HOST_CHECK(Run() == STATUS_DEVICE_DATA_ERROR && VmCopies == 2 && !DrawCount && Engine.Halted);
    BadVmData = FALSE;
    DropVmFlush = TRUE;
    HOST_CHECK(Run() == STATUS_IO_TIMEOUT && VmCopies == 1 && !DrawCount && !Engine.Halted);
    DropVmFlush = FALSE;
    LateDraw = TRUE;
    HOST_CHECK(Run() == STATUS_SUCCESS && DrawCount == 2 && Settles == 2 && Engine.DrawVerified);
    HOST_CHECK(VmCopies == 2 && Engine.Ring.Sequence == 4 && !Engine.Ring.VmFlushPending);
    LateDraw = FALSE;
    CorruptDraw = TRUE;
    HOST_CHECK(Run() == STATUS_DEVICE_DATA_ERROR && DrawCount == 1 && !Engine.DrawVerified && Engine.Halted);
    CorruptDraw = FALSE;
    CorruptGuard = TRUE;
    HOST_CHECK(Run() == STATUS_DEVICE_DATA_ERROR && DrawCount == 1 && !Engine.Online && Engine.Halted);
    CorruptGuard = FALSE;
    FaultDraw = TRUE;
    HOST_CHECK(Run() == STATUS_IO_DEVICE_ERROR && DrawCount == 1 && Engine.Ih.FaultCount == 1 && Engine.Halted);
    FaultDraw = FALSE;
    DropDraw = TRUE;
    HOST_CHECK(Run() == STATUS_IO_TIMEOUT && DrawCount == 1 && !Engine.Online && !Engine.Halted);
    DropDraw = FALSE;
    HOST_CHECK(Run() == STATUS_SUCCESS && DrawCount == 2 && Engine.DrawVerified && Engine.Online);
    HOST_CHECK(Engine.VerifyGraphics && Engine.VmVerified && VmCopies == 2 && Restores == 1 && Directories == 4);
    HOST_CHECK(Engine.Config.GpuPageBytes == GpuPageBytes && Engine.Graphics.Sequence == 3);
    HOST_CHECK(Engine.Graphics.Phase == Lg110RingReady && !Engine.Graphics.VmFlushPending);
    HOST_CHECK(Engine.Graphics.Memory.Fence.Cpu[0] == 3 && Engine.Graphics.Memory.Fence.Cpu[2] == 3);
    HOST_CHECK(Engine.Ring.Memory.Fence.Cpu[0] == 4 && Engine.Ring.Memory.Fence.Cpu[2] == 4);
    if (GpuPageBytes == 4096)
    {
        LG110_PLACEMENT Cursor;

        HOST_CHECK(Lg110FindVram(&Resources, &Engine.Config.Gop, NULL, 0,
                                 LG110_CURSOR_BYTES, LG_PAGE, &Cursor) == STATUS_SUCCESS);
        RtlFillMemory(Pixels, sizeof(Pixels), 0x37);
        HOST_CHECK(LgUploadCursor(&Engine, &Cursor, 1, Pixels) == STATUS_SUCCESS && Engine.Ring.Sequence == 5);
        HOST_CHECK(!memcmp(Slots[1], Pixels, sizeof(Pixels)) && Engine.Graphics.Sequence == 3);
        Check4kTables();
    }
    else
    {
        ULONGLONG Root = Engine.Local.DcAddress + LG_VM_OFFSET;
        PULONGLONG Kernel = (PULONGLONG)Local;
        PULONGLONG Process = Kernel + LG_VM_OFFSET / 8;
        HOST_CHECK(!Kernel[64] && !Kernel[128]);
        HOST_CHECK(Process[0] == Root + 0x4001 && !Process[2048] && Process[2048 + 128] == Root + 0x8001);
        HOST_CHECK(Process[4096 + 64] == 0x220001 && Process[4096 + 71] == 0x23c001);
        HOST_CHECK(Process[4096 + 128] == 0x244009 && Process[4096 + 143] == 0x280009);
        HOST_CHECK(!Process[4096 + 5] && !Process[4096 + 72] && !Process[4096 + 127] && !Process[4096 + 144]);
    }
    {
        LG110_XDMA_MAPPING Image = {&Engine, Table, 0, 0x100300000ULL, LG110_DRAW_STORAGE, TRUE, TRUE, FALSE};
        LG110_XDMA_MAPPING Target = {&Engine, Common, 0x40000, 0x100200000ULL, LG110_DRAW_TARGET, TRUE, TRUE, TRUE};
        LG110_RECT_REQUEST Request = {{&Image, 0}, {&Target, 0}, 17, 29, 198, 116, 0xffd47126u, {0}};
        uint32_t *Words = (uint32_t *)Table;
        ULONG Previous = Writes;
        HOST_CHECK(Words[74] == 0x304000 && Words[98] == 0x308000);
        Words[LG_PAGE / 4] ^= 1;
        HOST_CHECK(LgExecuteRect(&Engine, &Request, Words, LG110_DRAW_STORAGE, 144) == STATUS_INVALID_PARAMETER);
        Words[LG_PAGE / 4] ^= 1;
        Target.BackingOffset -= LG_PAGE;
        HOST_CHECK(LgExecuteRect(&Engine, &Request, Words, LG110_DRAW_STORAGE, 144) == STATUS_INVALID_PARAMETER);
        Target.BackingOffset += LG_PAGE;
        HOST_CHECK(LgExecuteRect(&Engine, &Request, Words, LG110_DRAW_STORAGE - 4, 144) == STATUS_INVALID_PARAMETER);
        HOST_CHECK(LgExecuteRect(&Engine, &Request, Words, LG110_DRAW_STORAGE, 142) == STATUS_INVALID_PARAMETER);
        Request.Blend.Control = LG110_BLEND_INVERT;
        HOST_CHECK(LgExecuteRect(&Engine, &Request, Words, LG110_DRAW_STORAGE, 144) == STATUS_NOT_SUPPORTED);
        Request.Blend.Control = 0;
        HOST_CHECK(Previous == Writes && Engine.Online && DrawCount == 2);
        HOST_CHECK(LgExecuteRect(&Engine, &Request, Words, LG110_DRAW_STORAGE, 144) == STATUS_SUCCESS);
        HOST_CHECK(Engine.Graphics.Sequence == 4 && DrawCount == 3 && Engine.Online);
        FaultDraw = TRUE;
        HOST_CHECK(LgExecuteRect(&Engine, &Request, Words, LG110_DRAW_STORAGE, 144) == STATUS_IO_DEVICE_ERROR);
        HOST_CHECK(!Engine.Online && Engine.Halted && DrawCount == 4);
        HOST_CHECK(LgExecuteRect(&Engine, &Request, Words, LG110_DRAW_STORAGE, 144) == STATUS_INVALID_DEVICE_STATE);
        FaultDraw = FALSE;
    }
    LostFlush = TRUE;
    HOST_CHECK(Run() == STATUS_IO_TIMEOUT && DrawCount == 1 && !Engine.Online && !Engine.DrawVerified);
    HOST_CHECK(Engine.Graphics.VmFlushPending && Engine.Graphics.Phase == Lg110RingDraining && !Engine.Halted);
    HOST_CHECK(Engine.Graphics.Memory.Fence.Cpu[0] == 2 && Engine.Graphics.Memory.Fence.Cpu[2] != 2);
    LostFlush = DrawRequested = FALSE;
    CheckInverseBlend();
}

static NTSTATUS
Bind(VOID)
{
    return LgBindCopyQueue(&Engine, &Queue, &CopyAdapter, &Mutex, &Scratch, Workspace, 5);
}

static VOID
CheckStalledQueues(VOID)
{
    HOST_CHECK(Run() == STATUS_SUCCESS && Bind() == STATUS_SUCCESS);
    DropVmFlush = TRUE;
    HOST_CHECK(Lg110SubmitXdmaVmIb(Queue.Ring, 2, 5, Scratch.DcAddress, 0x100000, 16, 5) == STATUS_SUCCESS);
    HOST_CHECK(Lg110PollXdmaFence(Queue.Ring, 5) == STATUS_IO_TIMEOUT);
    LateRing = Queue.Ring;
    LateSlot = 2;
    Queue.Quiesce(Queue.Owner);
    HOST_CHECK(!LateRing && !Engine.Online && Engine.Halted && !Engine.Ring.VmFlushPending);
    HOST_CHECK(Engine.Ring.Phase == Lg110RingStopped && Engine.Graphics.Phase == Lg110RingStopped);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, FALSE) == STATUS_SUCCESS);
    DropVmFlush = FALSE;

    HOST_CHECK(Run() == STATUS_SUCCESS && Bind() == STATUS_SUCCESS);
    DropVmFinal = TRUE;
    HOST_CHECK(Lg110SubmitXdmaVmIb(Queue.Ring, 3, 3, CopyAdapter.Segment.DcAddress,
                                    1ULL << 32, 32, 7) == STATUS_SUCCESS);
    HOST_CHECK(Lg110PollXdmaFence(Queue.Ring, 5) == STATUS_IO_TIMEOUT);
    LateRing = Queue.Ring;
    LateSlot = 0;
    RejectStop = TRUE;
    Queue.Quiesce(Queue.Owner);
    RejectStop = FALSE;
    HOST_CHECK(!LateRing && !Engine.Online && !Engine.Halted && Engine.Ring.VmFlushPending);
    HOST_CHECK(Engine.Ring.Memory.Fence.Cpu[0] == 7 && Engine.Ring.Memory.Fence.Cpu[2] == 7);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, FALSE) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, TRUE) == STATUS_SUCCESS);

    HOST_CHECK(Run() == STATUS_SUCCESS && Bind() == STATUS_SUCCESS);
    HOST_CHECK(Lg110SubmitGfxVmIb(Queue.Graphics, 2, 5, Scratch.DcAddress, 0x100000, 16, 5) == STATUS_SUCCESS);
    HOST_CHECK(Queue.CheckInterrupts(Queue.Owner) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(Lg110WaitGfxFence(Queue.Graphics, 5) == STATUS_IO_TIMEOUT);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, FALSE) == STATUS_DEVICE_BUSY && Queue.Owner == &Engine);
    LateRing = &Engine.Graphics;
    LateSlot = 0;
    LgQuiesceEngine(&Engine, TRUE);
    HOST_CHECK(!LateRing && Engine.Halted && !Engine.Graphics.VmFlushPending);
    HOST_CHECK(Engine.Graphics.Phase == Lg110RingStopped && Engine.Ring.Phase == Lg110RingStopped);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, FALSE) == STATUS_SUCCESS);

    HOST_CHECK(Run() == STATUS_SUCCESS && Bind() == STATUS_SUCCESS);
    HOST_CHECK(Lg110SubmitGfxVmIb(Queue.Graphics, 2, 5, Scratch.DcAddress, 0x100000, 16, 7) == STATUS_SUCCESS);
    HOST_CHECK(Lg110SubmitXdmaVmIb(Queue.Ring, 3, 3, CopyAdapter.Segment.DcAddress,
                                    1ULL << 32, 32, 7) == STATUS_SUCCESS);
    LateRing = Queue.Ring;
    LateSlot = 0;
    Queue.Quiesce(Queue.Owner);
    HOST_CHECK(!LateRing && !Engine.Online && !Engine.Halted && Engine.Ring.Phase == Lg110RingStopped);
    HOST_CHECK(Engine.Graphics.Phase == Lg110RingDraining && Engine.Graphics.VmFlushPending);
    HOST_CHECK(Engine.Graphics.Memory.Fence.Cpu[0] != 7 && Engine.Graphics.Memory.Fence.Cpu[2] == 7);
    HOST_CHECK(Registers[0x24 / 4] == Registers[0x28 / 4] && !(Registers[0x80 / 4] & 1));
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, FALSE) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Queue.Owner == &Engine && Queue.Cpu == Workspace && Engine.Common == Common && Engine.Vram == Local);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, TRUE) == STATUS_SUCCESS);
    DropVmFinal = FALSE;
}

static VOID
CheckCopyQueue(VOID)
{
    LG110_COPY_QUEUE Other = {0};
    LG110_RANGE Reserved[3];
    LG110_PLACEMENT Cursor, Saved;
    ULONG Previous;

    PageBytes = 4096;
    StagingBytes = LG110_MMU_VRAM_BYTES_4K;
    Resources.Vector = 51;
    HOST_CHECK(Run() == STATUS_SUCCESS && Engine.Online);
    CopyAdapter.DeviceHandle = &Engine;
    CopyAdapter.Resources = Resources;
    CopyAdapter.Gop = Engine.Config.Gop;
    CopyAdapter.DmaBits = 32;
    CopyAdapter.PagingBufferBytes = LG110_PAGING_IB_BYTES;
    CopyAdapter.GpuPageBytes = 4096;
    HOST_CHECK(Lg110FindVram(&Resources, &CopyAdapter.Gop, NULL, 0, LG110_CURSOR_BYTES, LG_PAGE, &Cursor) == STATUS_SUCCESS);
    Reserved[0] = Cursor.Cpu;
    Reserved[1] = Engine.Local.Cpu;
    HOST_CHECK(Lg110FindVram(&Resources, &CopyAdapter.Gop, Reserved, 2, 20u << 20, LG_PAGE, &CopyAdapter.Segment) == STATUS_SUCCESS);
    Reserved[2] = CopyAdapter.Segment.Cpu;
    HOST_CHECK(Lg110FindVram(&Resources, &CopyAdapter.Gop, Reserved, 3, sizeof(Workspace), 4096, &Scratch) == STATUS_SUCCESS);
    KeInitializeMutex(&Mutex, 0);
    HOST_CHECK(Bind() == STATUS_INVALID_DEVICE_STATE);
    KeWaitForSingleObject(&Mutex, Executive, KernelMode, FALSE, NULL);
    Previous = Writes;
    HostIrql = DISPATCH_LEVEL;
    HOST_CHECK(Bind() == STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    Engine.Io.PowerState = PowerDeviceD3;
    HOST_CHECK(Bind() == STATUS_DEVICE_NOT_READY);
    Engine.Io.PowerState = PowerDeviceD0;
    Engine.VmVerified = FALSE;
    HOST_CHECK(Bind() == STATUS_DEVICE_NOT_READY);
    Engine.VmVerified = TRUE;
    Engine.WriteVerified = FALSE;
    HOST_CHECK(Bind() == STATUS_DEVICE_NOT_READY);
    Engine.WriteVerified = TRUE;
    Engine.Ring.VmFlushPending = TRUE;
    HOST_CHECK(Bind() == STATUS_DEVICE_NOT_READY);
    Engine.Ring.VmFlushPending = FALSE;
    Engine.Ring.Memory.GartFlushed = FALSE;
    HOST_CHECK(Bind() == STATUS_DEVICE_NOT_READY);
    Engine.Ring.Memory.GartFlushed = TRUE;
    CopyAdapter.DmaBits = 40;
    HOST_CHECK(Bind() == STATUS_INVALID_PARAMETER);
    CopyAdapter.DmaBits = 32;
    CopyAdapter.Resources.Bar4.Base.QuadPart += 65536;
    HOST_CHECK(Bind() == STATUS_INVALID_PARAMETER);
    CopyAdapter.Resources = Resources;
    CopyAdapter.Gop.Length -= 4096;
    HOST_CHECK(Bind() == STATUS_INVALID_PARAMETER);
    CopyAdapter.Gop = Engine.Config.Gop;
    Saved = CopyAdapter.Segment;
    CopyAdapter.Segment = Engine.Local;
    HOST_CHECK(Bind() == STATUS_INVALID_PARAMETER);
    CopyAdapter.Segment = Cursor;
    HOST_CHECK(Bind() == STATUS_INVALID_PARAMETER);
    CopyAdapter.Segment = Saved;
    Saved = Scratch;
    Scratch = CopyAdapter.Segment;
    HOST_CHECK(Bind() == STATUS_INVALID_PARAMETER);
    Scratch = Saved;
    Scratch.Cpu.Length = LG110_COPY_IB_BYTES;
    HOST_CHECK(Bind() == STATUS_BUFFER_TOO_SMALL);
    Scratch = Saved;
    HOST_CHECK(LgBindCopyQueue(&Engine, &Queue, &CopyAdapter, &Mutex, &Scratch, Local, 5) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(LgBindCopyQueue(&Engine, &Queue, &CopyAdapter, &Mutex, &Scratch, Workspace, 0) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(LgBindCopyQueue(&Engine, &Queue, &CopyAdapter, &Mutex, &Scratch, Workspace, 1) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(LgBindCopyQueue(&Engine, &Queue, &CopyAdapter, &Mutex, &Scratch, Workspace, 3) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(LgBindCopyQueue(&Engine, &Queue, &CopyAdapter, &Mutex, &Scratch, Workspace, 65536) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(!Queue.Owner && Previous == Writes);
    HOST_CHECK(Bind() == STATUS_SUCCESS && Queue.Owner == &Engine && Queue.Ring == &Engine.Ring);
    HOST_CHECK(Queue.Adapter == &CopyAdapter && Queue.EngineMutex == &Mutex && Queue.Cpu == Workspace);
    HOST_CHECK(Queue.Vmid == 2 && Queue.Pasid == 5 && Queue.Scratch.DcAddress == Scratch.DcAddress);
    HOST_CHECK(Bind() == STATUS_DEVICE_BUSY);
    HOST_CHECK(LgBindCopyQueue(&Engine, &Other, &CopyAdapter, &Mutex, &Scratch, Workspace, 5) == STATUS_DEVICE_BUSY);
    Other = Queue;
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Other, TRUE) == STATUS_INVALID_PARAMETER);
    KeReleaseMutex(&Mutex, FALSE);
    HOST_CHECK(Queue.CheckInterrupts(Queue.Owner) == STATUS_INVALID_DEVICE_STATE);
    HOST_CHECK(LgUploadCursor(&Engine, &Cursor, 0, Pixels) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, FALSE) == STATUS_INVALID_DEVICE_STATE);
    KeWaitForSingleObject(&Mutex, Executive, KernelMode, FALSE, NULL);
    Queue.Vmid = 3;
    HOST_CHECK(Queue.CheckInterrupts(Queue.Owner) == STATUS_INVALID_DEVICE_STATE);
    Queue.Vmid = 2;
    Queue.Scratch.DcAddress += 4096;
    HOST_CHECK(Queue.CheckInterrupts(Queue.Owner) == STATUS_INVALID_DEVICE_STATE);
    Queue.Scratch = Scratch;
    CopyAdapter.Segment.Offset += LG_PAGE;
    HOST_CHECK(Queue.CheckInterrupts(Queue.Owner) == STATUS_INVALID_DEVICE_STATE);
    CopyAdapter.Segment.Offset -= LG_PAGE;
    HOST_CHECK(LgUploadCursor(&Engine, &Cursor, 0, Pixels) == STATUS_SUCCESS);
    HOST_CHECK(Queue.CheckInterrupts(Queue.Owner) == STATUS_SUCCESS);
    HOST_CHECK(Lg110SubmitXdmaVmIb(Queue.Ring, Queue.Vmid, Queue.Pasid, Scratch.DcAddress,
                                    0x100000, 16, 6) == STATUS_SUCCESS);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, FALSE) == STATUS_DEVICE_BUSY && Queue.Owner == &Engine);
    HOST_CHECK(Lg110PollXdmaFence(Queue.Ring, 5) == STATUS_SUCCESS && !Queue.Ring->VmFlushPending);
    HOST_CHECK(Lg110SubmitXdmaVmIb(Queue.Ring, 3, 3, CopyAdapter.Segment.DcAddress,
                                    1ULL << 32, 32, 7) == STATUS_SUCCESS);
    HOST_CHECK(Lg110PollXdmaFence(Queue.Ring, 5) == STATUS_SUCCESS && Queue.Vmid == 2 && Queue.Pasid == 5);
    HOST_CHECK(Queue.Ring && Queue.Ring->Memory.Fence.Cpu[0] == 7 && Queue.Ring->Memory.Fence.Cpu[2] == 7);
    HOST_CHECK(Queue.CheckInterrupts(Queue.Owner) == STATUS_SUCCESS);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, FALSE) == STATUS_SUCCESS && Engine.Online);
    HOST_CHECK(!Queue.Owner && !Queue.Cpu && !Queue.Ring && !Queue.EngineMutex && !Queue.CheckInterrupts);
    HOST_CHECK(Other.CheckInterrupts(Other.Owner) == STATUS_INVALID_DEVICE_STATE);
    Other.Quiesce(Other.Owner);
    HOST_CHECK(Engine.Online && Bind() == STATUS_SUCCESS);
    ((PULONG)Engine.Vectors)[0] = 0x93;
    Registers[0x4c / 4] = 4;
    HOST_CHECK(Queue.CheckInterrupts(Queue.Owner) == STATUS_IO_DEVICE_ERROR && Engine.Ih.FaultCount == 1);
    Queue.Quiesce(Queue.Owner);
    HOST_CHECK(!Engine.Online && Engine.Halted && !Service && Queue.Owner == &Engine);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(Bind() == STATUS_DEVICE_NOT_READY);

    Resources.Vector = 0;
    CopyAdapter.Resources = Resources;
    CheckStalledQueues();
    HOST_CHECK(Run() == STATUS_SUCCESS && Bind() == STATUS_SUCCESS);
    DropVmFlush = TRUE;
    HOST_CHECK(Lg110SubmitXdmaVmIb(Queue.Ring, 2, 5, Scratch.DcAddress, 0x100000, 16, 5) == STATUS_SUCCESS);
    HOST_CHECK(Lg110PollXdmaFence(Queue.Ring, 5) == STATUS_IO_TIMEOUT);
    Queue.Quiesce(Queue.Owner);
    HOST_CHECK(!Engine.Online && !Engine.Halted && Engine.HaltAttempted && Engine.Ring.VmFlushPending);
    HOST_CHECK(!(Registers[0x80 / 4] & 1) && Registers[0x38 / 4] == Registers[0x3c / 4]);
    HOST_CHECK(Engine.Ring.Memory.Fence.Cpu[0] == 5 && Engine.Ring.Memory.Fence.Cpu[2] == ~5u);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, FALSE) == STATUS_DEVICE_BUSY);
    HOST_CHECK(Queue.Owner == &Engine && Queue.Cpu == Workspace && Queue.Adapter == &CopyAdapter);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, TRUE) == STATUS_SUCCESS && !Queue.Owner);
    DropVmFlush = FALSE;
    HOST_CHECK(Run() == STATUS_SUCCESS && Bind() == STATUS_SUCCESS);
    Previous = Writes;
    Engine.Io.PowerState = PowerDeviceD3;
    HOST_CHECK(Queue.CheckInterrupts(Queue.Owner) == STATUS_DEVICE_NOT_READY);
    Queue.Quiesce(Queue.Owner);
    HOST_CHECK(Previous == Writes && !Engine.Online && !Engine.HaltAttempted);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, FALSE) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Run() == STATUS_SUCCESS && Bind() == STATUS_SUCCESS);
    LgQuiesceEngine(&Engine, FALSE);
    Engine.Io.Context = NULL;
    Previous = Writes;
    HOST_CHECK(Queue.CheckInterrupts(Queue.Owner) == STATUS_DEVICE_NOT_READY);
    Queue.Quiesce(Queue.Owner);
    HOST_CHECK(Previous == Writes && !Engine.HaltAttempted);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, FALSE) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LgUnbindCopyQueue(&Engine, &Queue, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(Run() == STATUS_SUCCESS);
    ((PULONG)Engine.Vectors)[0] = 0x92;
    Registers[0x4c / 4] = 4;
    HOST_CHECK(Bind() == STATUS_IO_DEVICE_ERROR && !Queue.Owner && !Engine.Online && Engine.Halted);
    PageBytes = LG_PAGE;
    HOST_CHECK(Run() == STATUS_SUCCESS && Bind() == STATUS_DEVICE_NOT_READY);
    LgQuiesceEngine(&Engine, TRUE);
    KeReleaseMutex(&Mutex, FALSE);
}

int main(void)
{
    const char *Path = getenv("LG110_CP_IMAGE");
    FILE *File;
    if (!Path)
        return 77;
    File = fopen(Path, "rb");
    if (!File || fread(Firmware, 1, sizeof(Firmware), File) != sizeof(Firmware) || fclose(File))
        return 1;
    BusyQueue = TRUE;
    HOST_CHECK(Run() == STATUS_DEVICE_BUSY && !Blanks && !Writes);
    BusyQueue = FALSE;
    GfxFault = TRUE;
    HOST_CHECK(Run() == STATUS_DEVICE_DATA_ERROR && Restores == 1 && !Submissions);
    GfxFault = FALSE;
    FailBlank = TRUE;
    HOST_CHECK(Run() == STATUS_DEVICE_BUSY && !Writes && !Restores && !Engine.Online);
    FailBlank = FALSE;
    FailBoot = TRUE;
    HOST_CHECK(Run() == STATUS_NOT_SUPPORTED && Restores == 1 && !Submissions && !Engine.Online);
    FailBoot = FALSE;
    DropWrite = TRUE;
    HOST_CHECK(Run() == STATUS_IO_TIMEOUT && Restores == 1 && !Submissions && !Engine.Online);
    DropWrite = FALSE;
    Fault = TRUE;
    HOST_CHECK(Run() == STATUS_IO_DEVICE_ERROR && Restores == 1 && Submissions == 1 && !Engine.Online);
    HOST_CHECK(!StagedUploads && Engine.Ring.Sequence == 1 && Engine.Ih.FaultCount == 1);
    Fault = FALSE;
    FailIh = TRUE;
    HOST_CHECK(Run() == STATUS_IO_DEVICE_ERROR && Restores == 1 && !Submissions);
    HOST_CHECK(!Engine.Vectors && !Engine.Ih.Context && !HostAcks && Engine.Halted);
    FailIh = FALSE;
    Corrupt = TRUE;
    HOST_CHECK(Run() == STATUS_DEVICE_DATA_ERROR && Restores == 1 && Submissions == 1 && !Engine.Online);
    Corrupt = FALSE;
    BadStaging = TRUE;
    HOST_CHECK(Run() == STATUS_DEVICE_DATA_ERROR && Restores == 1 && Engine.Halted && !Engine.Online);
    BadStaging = FALSE;
    FailRestore = TRUE;
    HOST_CHECK(Run() == STATUS_IO_DEVICE_ERROR && Restores == 1 && !Engine.Online);
    FailRestore = FALSE;
    MmSystemRangeStart = (PVOID)(ULONG_PTR)0x10000;
    CheckGraphics(16384);
    Resources.UnsupportedInterrupt = TRUE;
    HOST_CHECK(Run() == STATUS_NOT_SUPPORTED && !Blanks && !Writes);
    Resources.UnsupportedInterrupt = FALSE;
    Resources.Vector = 51;
    Resources.Affinity = 1;
    Resources.Irql = DISPATCH_LEVEL + 1;
    Resources.Shared = TRUE;
    FailConnect = TRUE;
    HOST_CHECK(Run() == STATUS_INSUFFICIENT_RESOURCES && !Submissions && Restores == 1 && !Engine.Interrupt);
    FailConnect = FALSE;
    HOST_CHECK(Run() == STATUS_SUCCESS && Restores == 1 && Submissions == 1 && Engine.Online);
    HOST_CHECK(Engine.Interrupt && Service && StagedUploads == 1);
    ((PULONG)(Common + 0x13000))[0] = 0xb5;
    Registers[0x4c / 4] = 4;
    HOST_CHECK(Service(Engine.Interrupt, &Engine) && Engine.Ih.GfxEopCount == 1 && Registers[0x50 / 4] == 4);
    HOST_CHECK(!Service(Engine.Interrupt, &Engine));
    HOST_CHECK(Common[0x3000] == 0xdd && Common[0x6fff] == 0xdd);
    HOST_CHECK(Engine.Config.SafePageDma == 0x204000 && Engine.Mmu.Phase == Lg110MmuEnabled);
    HOST_CHECK(Table[0] == 0 && Table[1] == 0x208009 && Table[2] == 0x20c009 && Table[3] == 0x210009);
    HOST_CHECK(!memcmp(Table, Local, LG110_MMU_VRAM_BYTES_16K) && !Engine.Io.BothCrtcsDisabled);
    HOST_CHECK(Table[4] == 0x218001 && Table[6] == 0);
    HOST_CHECK(Registers[0] == 0x10a && Registers[0x24 / 4] == 32 && Table[5] == 0x21c009);
    {
        LG110_PLACEMENT Cursor;
        HOST_CHECK(Lg110FindVram(&Resources, &Engine.Config.Gop, NULL, 0,
                                 LG110_CURSOR_BYTES, LG_PAGE, &Cursor) == STATUS_SUCCESS);
        Pixels[0] = 0xfeed0123;
        Pixels[LG_PAGE / sizeof(ULONG) - 1] = 0xf8b12345;
        HOST_CHECK(LgUploadCursor(&Engine, &Cursor, 1, Pixels) == STATUS_SUCCESS);
        HOST_CHECK(!memcmp(Slots[1], Pixels, LG_PAGE) && !Slots[0][0]);
        Pixels[0] = 0x6521ac00;
        HOST_CHECK(LgUploadCursor(&Engine, &Cursor, 0, Pixels) == STATUS_SUCCESS);
        HOST_CHECK(!memcmp(Slots[0], Pixels, LG_PAGE) && Slots[1][0] == 0xfeed0123);
        DropUpload = TRUE;
        HOST_CHECK(LgUploadCursor(&Engine, &Cursor, 1, Pixels) == STATUS_IO_TIMEOUT);
        HOST_CHECK(!Engine.Online && Engine.UploadBlocked && Engine.Ring.Phase == Lg110RingDraining);
        HOST_CHECK(LgUploadCursor(&Engine, &Cursor, 0, Pixels) == STATUS_DEVICE_NOT_READY);
        DropUpload = FALSE;
        HOST_CHECK(Run() == STATUS_SUCCESS);
        ((PULONG)(Common + 0x13000))[0] = 0x93;
        Registers[0x4c / 4] = 4;
        HOST_CHECK(Service(Engine.Interrupt, &Engine));
        HOST_CHECK(LgUploadCursor(&Engine, &Cursor, 0, Pixels) == STATUS_IO_DEVICE_ERROR);
        HOST_CHECK(!Engine.Online && Engine.Ring.Sequence == 2 && Engine.Ih.FaultCount == 1 && Engine.Halted && !Service);
    }
    Check4k();
    CheckGraphics(4096);
    CheckCopyQueue();
    return HOST_CHECK_DONE();
}
