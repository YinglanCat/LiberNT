/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise BasicDisplay scan timing on the LS7A2000 display function
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "softgpu.h"
#include <hostrt.h>

static ULONG Registers[0x1c00 / sizeof(ULONG)];
static SOFTGPU_DEVICE Device;
static BOOLEAN InterruptOnRead;
static ULONG TimingReads, NonInterruptReads;
static ULONG Writes, LastValue, WriteOffsets[16], Trigger, Change, Toggle, Drop, TriggerWrite;

BOOLEAN LsdcAcknowledgeVBlank(PSOFTGPU_DEVICE Device);

static ULONG
ReadDc(PULONG Address)
{
    ULONG Value = *Address;
    ULONG Offset = ((ULONG)(Address - Registers) * 4) & ~0x10u;
    if (Address != Registers + 0x1570 / 4)
        NonInterruptReads++;
    if (Offset == 0x1300 || Offset == 0x1b80 || Offset == 0x14a0 ||
        Offset == 0x14c0 || Offset == 0x1a00)
        TimingReads++;
    if (InterruptOnRead && Address == Registers + 0x1240 / 4)
    {
        InterruptOnRead = FALSE;
        HOST_CHECK(LsdcAcknowledgeVBlank(&Device));
    }
    if (Address == Registers + Trigger / 4 && Trigger)
    {
        Registers[Change / 4] ^= Toggle;
        Trigger = 0;
    }
    return Value;
}

static VOID
WriteDc(PULONG Address, ULONG Value)
{
    ULONG Offset = (ULONG)(Address - Registers) * 4;
    HOST_CHECK(Writes < RTL_NUMBER_OF(WriteOffsets));
    WriteOffsets[Writes++ % RTL_NUMBER_OF(WriteOffsets)] = Offset;
    LastValue = Value;
    if (Offset == Drop)
        return;
    if (Offset == TriggerWrite)
    {
        Registers[Change / 4] ^= Toggle;
        TriggerWrite = 0;
    }
    if (Offset == 0x1570)
        *Address = (Value & 0xffff0000u) | (*Address & ~Value & 0xffff);
    else
        *Address = Value;
}

#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#define READ_REGISTER_ULONG ReadDc
#define WRITE_REGISTER_ULONG WriteDc
#include "drivers/directx/lsdc/timing.c"
#include "drivers/directx/lsdc/scanout.c"
#include "drivers/directx/lsdc/planes.c"
#include "drivers/directx/softgpu/platform_root.c"

static ULONG Config[3], ConfigSize, Maps, Unmaps;
static UCHAR Storage[sizeof(CM_RESOURCE_LIST) + sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR)];

static NTSTATUS APIENTRY
ReadConfig(HANDLE Handle, ULONG Space, PVOID Buffer, ULONG Offset, ULONG Length, PULONG Read)
{
    HOST_CHECK(Space == DXGK_WHICHSPACE_CONFIG && Offset == 0 && Length == sizeof(Config));
    RtlCopyMemory(Buffer, Config, min(Length, ConfigSize));
    *Read = ConfigSize;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY
GetInfo(HANDLE Handle, PDXGK_DEVICE_INFO Info)
{
    Info->TranslatedResourceList = (PCM_RESOURCE_LIST)Storage;
    return STATUS_SUCCESS;
}

PVOID NTAPI
MmMapIoSpace(PHYSICAL_ADDRESS Address, SIZE_T Length, MEMORY_CACHING_TYPE Cache)
{
    HOST_CHECK(Address.QuadPart == 0xe4811110000ull);
    HOST_CHECK(Length == 0x1b94 && Cache == MmNonCached);
    Maps++;
    return Registers;
}

VOID NTAPI
MmUnmapIoSpace(PVOID Address, SIZE_T Length)
{
    HOST_CHECK(Address == Registers && Length == 0x1b94);
    Unmaps++;
}

static VOID
CheckMapping(VOID)
{
    DXGK_INTERFACE Interface = {0};
    PCM_RESOURCE_LIST List = (PCM_RESOURCE_LIST)Storage;
    PCM_PARTIAL_RESOURCE_LIST Resources = &List->List[0].PartialResourceList;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Memory = Resources->PartialDescriptors;

    Interface.DxgkCbReadDeviceSpace = ReadConfig;
    Interface.DxgkCbGetDeviceInformation = GetInfo;
    List->Count = 1;
    Resources->Count = 2;
    Memory->Type = CmResourceTypeMemory;
    Memory->u.Memory.Start.QuadPart = 0xe4811110000ull;
    Memory->u.Memory.Length = 0x10000;
    Memory[1].Type = CmResourceTypeInterrupt;
    Config[0] = 0x7a250014;
    ConfigSize = sizeof(Config);
    HOST_CHECK(SoftGpuOpenFirmwareTiming(&Interface) == NULL);
    Config[0] = 0x7a360014;
    ConfigSize = 2;
    HOST_CHECK(SoftGpuOpenFirmwareTiming(&Interface) == NULL);
    ConfigSize = sizeof(Config);
    HOST_CHECK(SoftGpuOpenFirmwareTiming(&Interface) == NULL);
    Config[1] = 2;
    Config[2] = 0x03000010;
    HOST_CHECK(SoftGpuOpenFirmwareTiming(&Interface) == NULL);
    Config[2] = 0x03000002;
    Memory->u.Memory.Length = 0x1b93;
    HOST_CHECK(SoftGpuOpenFirmwareTiming(&Interface) == NULL);
    Memory->u.Memory.Length = 0x10000;
    Memory[1] = Memory[0];
    HOST_CHECK(SoftGpuOpenFirmwareTiming(&Interface) == NULL);
    HOST_CHECK(Maps == 0);
    RtlZeroMemory(&Memory[1], sizeof(Memory[1]));
    Memory[1].Type = CmResourceTypeInterrupt;
    Memory[1].u.Interrupt.Level = 5;
    Memory[1].u.Interrupt.Vector = 81;
    Memory[1].u.Interrupt.Affinity = 1;
    Device.PlatformServicesContext = SoftGpuOpenFirmwareTiming(&Interface);
    HOST_CHECK(LsdcGetDcBase(Device.PlatformServicesContext) == Registers && Maps == 1);
}

static VOID
CheckPosition(ULONG Pipe, ULONG Y, BOOLEAN Blank, ULONG Line)
{
    DXGKARG_GETSCANLINE Query = {0};
    Registers[(0x14c0 + 16 * Pipe) / 4] = (1577u << 16) | Y;
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == STATUS_SUCCESS);
    HOST_CHECK(Query.InVerticalBlank == Blank);
    HOST_CHECK(Query.ScanLine == Line);
}

static VOID
SetMode(ULONG Pipe)
{
    ULONG *Base = Registers + (SIZE_T)Pipe * 4;
    Base[0x1240 / 4] = 0x100104;
    Base[0x1280 / 4] = 7680;
    Base[0x1400 / 4] = (2200u << 16) | 1920;
    Base[0x1480 / 4] = (1125u << 16) | 1080;
    Base[0x14a0 / 4] = (1u << 30) | (1089u << 16) | 1084;
}

static VOID
CheckHandoff(VOID)
{
    PLSDC_MAPPING Dc = Device.PlatformServicesContext;
    ULONG Pipe = 2, Index;
    const ULONG Unsupported[] = {0x10, 0x20, 0x40, 0x200, 0x1000000};
    ULONGLONG Address = 1;
    DXGKARG_GETSCANLINE Query = {0};

    HOST_CHECK(Dc->CursorContext == NULL && LsdcGetDcBase(NULL) == NULL);
    RtlZeroMemory(Registers, sizeof(Registers));
    HOST_CHECK(LsdcGetActivePipe(&Device, &Pipe) == STATUS_NOT_SUPPORTED && Pipe == 2);
    SetMode(0);
    HOST_CHECK(LsdcGetActivePipe(&Device, &Pipe) == STATUS_SUCCESS && Pipe == 0);
    HOST_CHECK(LsdcGetFrontAddress(&Device, 0, &Address) == STATUS_SUCCESS && Address == 0);
    HOST_CHECK(LsdcGetFrontAddress(&Device, 1, &Address) == STATUS_NOT_SUPPORTED);
    HOST_CHECK(LsdcGetFrontAddress(&Device, 2, &Address) == STATUS_INVALID_PARAMETER);
    for (Index = 0; Index < RTL_NUMBER_OF(Unsupported); Index++)
    {
        Registers[0x1240 / 4] |= Unsupported[Index];
        HOST_CHECK(LsdcGetFrontAddress(&Device, 0, &Address) == STATUS_NOT_SUPPORTED);
        SetMode(0);
    }
    Registers[0x1250 / 4] = 0x200;
    HOST_CHECK(LsdcGetFrontAddress(&Device, 0, &Address) == STATUS_NOT_SUPPORTED);
    Registers[0x1250 / 4] = 0x100;
    HOST_CHECK(LsdcGetFrontAddress(&Device, 0, &Address) == STATUS_NOT_SUPPORTED);
    Registers[0x1250 / 4] = 0;
    Registers[0x1240 / 4] |= 0x80;
    HOST_CHECK(LsdcGetActivePipe(&Device, &Pipe) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LsdcGetFrontAddress(&Device, 0, &Address) == STATUS_DEVICE_BUSY);
    SetMode(0);
    Registers[0x15a0 / 4] = 0x20000;
    HOST_CHECK(LsdcGetFrontAddress(&Device, 0, &Address) == STATUS_DEVICE_DATA_ERROR);
    Registers[0x15a0 / 4] = 0x10000;
    Trigger = 0x1260;
    Change = 0x1240;
    Toggle = 0x800;
    HOST_CHECK(LsdcGetFrontAddress(&Device, 0, &Address) == STATUS_RETRY);
    SetMode(0);
    Trigger = 0x15a0;
    Change = 0x1260;
    Toggle = 0x100;
    HOST_CHECK(LsdcGetFrontAddress(&Device, 0, &Address) == STATUS_RETRY);
    HOST_CHECK(Address == 0);
    HOST_CHECK(LsdcGetFrontAddress(&Device, 0, &Address) == STATUS_SUCCESS && Address == 0x1000000000100ull);
    Trigger = 0x14c0;
    Change = 0x1480;
    Toggle = 1u << 16;
    Query.ScanLine = 99;
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(Query.ScanLine == 99);
    SetMode(0);
    CheckPosition(0, 1125, TRUE, 0);
    HOST_CHECK(Writes == 0);
}

static VOID
CheckCursorOnly(ULONG ExpectedPipe, ULONGLONG ExpectedAddress, NTSTATUS TimingStatus)
{
    ULONG Pipe = 2;
    ULONGLONG Address = 17;
    DXGKARG_GETSCANLINE Query = {0};
    LSDC_VBLANK VBlank = {0};
    LSDC_BUFFER Front = {ExpectedAddress, (ULONGLONG)Device.ScanoutPitch * Device.Height};
    LSDC_BUFFER Back = {ExpectedAddress + 0x1000000, Front.Bytes};

    TimingReads = 0;
    HOST_CHECK(LsdcGetActivePipe(&Device, &Pipe) == STATUS_SUCCESS && Pipe == ExpectedPipe);
    HOST_CHECK(LsdcGetFrontAddress(&Device, ExpectedPipe, &Address) == STATUS_SUCCESS);
    HOST_CHECK(Address == ExpectedAddress);
    HOST_CHECK(TimingReads == 0);
    Query.ScanLine = 77;
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == TimingStatus && Query.ScanLine == 77);
    HOST_CHECK(LsdcReadVBlank(&Device, &VBlank) == TimingStatus);
    HOST_CHECK(LsdcAcquireScanout(&Device, &Front, &Back) == TimingStatus);
    HOST_CHECK(Writes == 0);
}

static VOID
CheckQa612(VOID)
{
    ULONG Pipe = 2;
    ULONGLONG Address = 17;
    LSDC_POST Post = {0};
    LSDC_BUFFER Front = {0x1000000000000ull, 8294400};
    LSDC_BUFFER Back = {0x1000000800000ull, 8294400};

    RtlZeroMemory(Registers, sizeof(Registers));
    Registers[0x1240 / 4] = 0x100004;
    Registers[0x1280 / 4] = 7680;
    Registers[0x15a0 / 4] = 0x10000;
    Registers[0x1300 / 4] = 0xe;
    Registers[0x1b80 / 4] = 0x80000000;
    Registers[0x1400 / 4] = 0x08980780;
    Registers[0x1480 / 4] = 0x04650438;
    Registers[0x14a0 / 4] = 0x4441043c;
    Registers[0x1a00 / 4]++;
    Device.ScanoutSize = 8294400;
    HOST_CHECK(!LsdcCapturePost(&Device, 0, Front.DcAddress, &Post));
    HOST_CHECK(LsdcGetActivePipe(&Device, &Pipe) == STATUS_NOT_SUPPORTED && Pipe == 2);

    /* Model the second output with the reported Xorg dimensions and a synthetic linear surface. */
    Registers[0x1250 / 4] = 0x100104;
    Registers[0x1290 / 4] = 10240;
    Registers[0x1410 / 4] = (2720u << 16) | 2560;
    Registers[0x1490 / 4] = (1481u << 16) | 1440;
    Registers[0x1310 / 4] = 0xe;
    Registers[0x1b90 / 4] = 0x80000000;
    Registers[0x1a00 / 4]++;
    Registers[0x1a10 / 4]++;
    HOST_CHECK(LsdcGetActivePipe(&Device, &Pipe) == STATUS_NOT_SUPPORTED && Pipe == 2);
    Device.Width = 2560;
    Device.Height = 1440;
    Device.ScanoutPitch = 10240;
    HOST_CHECK(LsdcGetFrontAddress(&Device, 0, &Address) == STATUS_NOT_SUPPORTED && Address == 17);
    CheckCursorOnly(1, 0, STATUS_NOT_SUPPORTED);

    Device.Width = 1920;
    Device.Height = 1080;
    Device.ScanoutPitch = 7680;
    Registers[0x1250 / 4] = 0;
    /* Replay the captured DVO0 registers with only output enable synthesized. */
    Registers[0x1240 / 4] |= 0x100;
    HOST_CHECK(LsdcCapturePost(&Device, 0, Front.DcAddress, &Post));
    HOST_CHECK(Post.Front == Front.DcAddress && Post.Origin == 0xe && Post.Deviation == 0x80000000);
    HOST_CHECK(Post.Mode.Pitch == 1920 * 4 && Post.Mode.Pitch * 1080 == Device.ScanoutSize);
    HOST_CHECK(LsdcPostMatches((PUCHAR)Registers, &Post, FALSE));
    Registers[0x1240 / 4] = 0x100004;
    HOST_CHECK(LsdcPostMatches((PUCHAR)Registers, &Post, TRUE));
    Registers[0x1300 / 4] = 0;
    HOST_CHECK(!LsdcPostMatches((PUCHAR)Registers, &Post, TRUE));
    Registers[0x1300 / 4] = 0xe;
    Registers[0x1240 / 4] = 0x100104;
    CheckCursorOnly(0, Front.DcAddress, STATUS_NOT_SUPPORTED);
    Registers[0x1b80 / 4] = 0;
    CheckCursorOnly(0, Front.DcAddress, STATUS_NOT_SUPPORTED);
    Registers[0x1300 / 4] = 0;
    Registers[0x1b80 / 4] = 0x80000000;
    CheckCursorOnly(0, Front.DcAddress, STATUS_NOT_SUPPORTED);
    Registers[0x1b80 / 4] = 0;
    Registers[0x14a0 / 4] = 0;
    CheckCursorOnly(0, Front.DcAddress, STATUS_DEVICE_DATA_ERROR);
    Trigger = 0x1400;
    Change = 0x1280;
    Toggle = 0x100;
    HOST_CHECK(LsdcGetActivePipe(&Device, &Pipe) == STATUS_RETRY && Pipe == 2);
    Registers[0x1280 / 4] = 7680;
    Trigger = 0x15a0;
    Change = 0x1250;
    Toggle = 0x100;
    HOST_CHECK(LsdcGetFrontAddress(&Device, 0, &Address) == STATUS_RETRY && Address == 17);
    Registers[0x1250 / 4] = 0;
    Registers[0x14a0 / 4] = 0x4441043c;
    HOST_CHECK(LsdcAcquireScanout(&Device, &Front, &Back) == STATUS_SUCCESS);
    Registers[0x1300 / 4] = 0xe;
    HOST_CHECK(LsdcQueueFlip(&Device, 1) == STATUS_NOT_SUPPORTED);
    Registers[0x1300 / 4] = 0;
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_SUCCESS && Writes == 0);
    Device.ScanoutSize = 0;
}

static VOID
CheckOriginChange(ULONG Pipe)
{
    PLSDC_MAPPING Dc = Device.PlatformServicesContext;
    PULONG Base = Registers + Pipe * 4;
    LSDC_BUFFER A = {0x1000000000000ull, 8294400};
    LSDC_BUFFER B = {0x1000000800000ull, 8294400};
    ULONG BackHigh = (Pipe ? 0x15a0 : 0x15c0) + Pipe * 16;
    ULONG Front = 2;

    RtlZeroMemory(Registers, sizeof(Registers));
    Writes = 0;
    SetMode(Pipe);
    Base[0x1240 / 4] |= Pipe << 11;
    Base[0x15a0 / 4] = Base[0x15c0 / 4] = 0x10000;
    Base[(Pipe ? 0x1260 : 0x1580) / 4] = 0x800000;
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_SUCCESS);

    Change = 0x1300 + Pipe * 16;
    Toggle = 0xe;
    Trigger = BackHigh;
    HOST_CHECK(LsdcQueueFlip(&Device, 1) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(!Trigger && Base[0x1300 / 4] == 0xe && !Writes && !Dc->Scanout.Pending);
    Base[0x1300 / 4] = 0;
    HOST_CHECK(LsdcQueueFlip(&Device, 1) == STATUS_SUCCESS && Writes == 1);
    Base[0x1240 / 4] ^= 0x880;
    Trigger = BackHigh;
    HOST_CHECK(LsdcPollFlip(&Device, &Front) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(!Trigger && Front == 2 && Dc->Scanout.Pending && Dc->Scanout.FrontIndex == 0);
    Base[0x1300 / 4] = 0;
    HOST_CHECK(LsdcPollFlip(&Device, &Front) == STATUS_SUCCESS && Front == 1);
    HOST_CHECK(LsdcQueueFlip(&Device, 0) == STATUS_SUCCESS && Writes == 2);
    Base[0x1240 / 4] ^= 0x880;
    HOST_CHECK(LsdcPollFlip(&Device, &Front) == STATUS_SUCCESS && Front == 0);
    Trigger = BackHigh;
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_DEVICE_NOT_READY && Dc->Scanout.Acquired);
    Base[0x1300 / 4] = 0;
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_SUCCESS && Writes == 2);
}

static VOID
CheckFlip(ULONG Pipe, ULONG Slot)
{
    ULONG *Base = Registers + (SIZE_T)Pipe * 4;
    ULONG Low = Slot ? 0x1260 : 0x1580;
    ULONG High = Slot ? 0x15a0 : 0x15c0;
    ULONG Front = 2, Active = 2;
    ULONG Original;
    ULONGLONG Address = 17;
    LSDC_BUFFER A = {0x1000000000000ull, 8294400};
    LSDC_BUFFER B = {0x1000100800000ull, 8294400};

    RtlZeroMemory(Registers, sizeof(Registers));
    Writes = 0;
    SetMode(Pipe);
    Base[0x1240 / 4] |= (Slot << 11) | 0x21000;
    Original = Base[0x1240 / 4];
    Base[(Slot ? 0x15c0 : 0x15a0) / 4] = 0x10000;
    HOST_CHECK(LsdcGetFrontAddress(&Device, Pipe, &Address) == STATUS_SUCCESS && Address == A.DcAddress);
    HOST_CHECK(LsdcQueueFlip(&Device, 1) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_SUCCESS);
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LsdcPollFlip(&Device, &Front) == STATUS_SUCCESS && Front == 0);
    HOST_CHECK(LsdcQueueFlip(&Device, 0) == STATUS_INVALID_PARAMETER);
    HOST_CHECK(LsdcQueueFlip(&Device, 2) == STATUS_INVALID_PARAMETER);
    Base[0x1280 / 4] += 256;
    HOST_CHECK(!NT_SUCCESS(LsdcQueueFlip(&Device, 1)));
    Base[0x1280 / 4] -= 256;
    Base[Low / 4] = 256;
    HOST_CHECK(!NT_SUCCESS(LsdcQueueFlip(&Device, 1)));
    Base[Low / 4] = 0;
    HOST_CHECK(Writes == 0);
    HOST_CHECK(LsdcQueueFlip(&Device, 1) == STATUS_SUCCESS);
    HOST_CHECK(Writes == 3 && WriteOffsets[0] == Low + 16 * Pipe && WriteOffsets[1] == High + 16 * Pipe);
    HOST_CHECK(WriteOffsets[2] == 0x1240 + 16 * Pipe && LastValue == (Original | 0x80));
    HOST_CHECK(Base[Low / 4] == 0x800000 && Base[High / 4] == 0x10001);
    HOST_CHECK(LsdcPollFlip(&Device, &Front) == STATUS_DEVICE_BUSY && Front == 0);
    Base[0x1240 / 4] &= ~0x80u;
    Base[0x1a00 / 4]++;
    HOST_CHECK(LsdcPollFlip(&Device, &Front) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LsdcGetActivePipe(&Device, &Active) == STATUS_DEVICE_BUSY && Active == 2);
    HOST_CHECK(LsdcGetFrontAddress(&Device, Pipe, &Address) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LsdcQueueFlip(&Device, 1) == STATUS_DEVICE_BUSY && Writes == 3);
    Base[0x1240 / 4] ^= 0x800;
    HOST_CHECK(LsdcPollFlip(&Device, &Front) == STATUS_SUCCESS && Front == 1);
    HOST_CHECK(LsdcGetFrontAddress(&Device, Pipe, &Address) == STATUS_SUCCESS && Address == B.DcAddress);
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_DEVICE_BUSY);
    HOST_CHECK(LsdcQueueFlip(&Device, 0) == STATUS_SUCCESS && Writes == 4);
    HOST_CHECK(WriteOffsets[3] == WriteOffsets[2] && LastValue == ((Original ^ 0x800) | 0x80));
    Base[0x1240 / 4] = Original;
    HOST_CHECK(LsdcPollFlip(&Device, &Front) == STATUS_SUCCESS && Front == 0);
    TriggerWrite = High + 16 * Pipe;
    Change = 0x1300 + 16 * Pipe;
    Toggle = 0xe;
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_DEVICE_NOT_READY && Writes == 6);
    HOST_CHECK(!TriggerWrite && Base[0x1300 / 4] == 0xe);
    Base[0x1300 / 4] = 0;
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_SUCCESS && Writes == 6);
    HOST_CHECK(!Base[Low / 4] && !Base[High / 4] && Base[0x1240 / 4] == Original);
    HOST_CHECK(LsdcGetFrontAddress(&Device, Pipe, &Address) == STATUS_SUCCESS && Address == A.DcAddress);
}

static VOID
CheckVBlank(ULONG Pipe)
{
    PLSDC_MAPPING Dc = Device.PlatformServicesContext;
    ULONG Bit = Pipe ? 1 : 4;
    ULONG Mask = Bit << 16;
    ULONG Other = 0x7fff7fffu & ~(Mask | Bit);
    PULONG Irq = &Registers[0x1570 / 4];
    ULONG Counter = 0x1a00 + Pipe * 16;
    LSDC_VBLANK VBlank = {0};
    ULONGLONG Address = 1;
    LSDC_BUFFER A = {0, 8294400};

    RtlZeroMemory(Registers, sizeof(Registers));
    Writes = 0;
    SetMode(Pipe);
    *Irq = MAXULONG;
    HOST_CHECK(LsdcReadVBlank(&Device, &VBlank) == STATUS_DEVICE_DATA_ERROR);
    *Irq = Other | Mask | Bit;
    Registers[Counter / 4] = MAXULONG;
    HOST_CHECK(!LsdcAcknowledgeVBlank(&Device));
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, TRUE) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(LsdcReadVBlank(&Device, &VBlank) == STATUS_SUCCESS);
    HOST_CHECK(VBlank.Counter == MAXULONG && VBlank.Enabled && VBlank.Pending);
    Trigger = 0x1570;
    Change = Counter;
    Toggle = MAXULONG;
    HOST_CHECK(LsdcReadVBlank(&Device, &VBlank) == STATUS_RETRY && VBlank.Counter == MAXULONG);
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, NULL) == STATUS_SUCCESS);
    HOST_CHECK(LsdcQueueFlip(&Device, 1) == STATUS_NOT_SUPPORTED);
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, TRUE) == STATUS_DEVICE_BUSY);
    HOST_CHECK(!LsdcAcknowledgeVBlank(&Device));
    *Irq &= ~Mask;
    Dc->HasInterrupt = FALSE;
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, TRUE) == STATUS_NOT_SUPPORTED);
    Dc->HasInterrupt = TRUE;
    HOST_CHECK(Writes == 0);
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, TRUE) == STATUS_SUCCESS);
    HOST_CHECK(*Irq == (Other | Mask) && (LastValue & 0xffff) == Bit);
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, TRUE) == STATUS_SUCCESS && Writes == 1);
    HOST_CHECK(!LsdcAcknowledgeVBlank(&Device) && Writes == 1);
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_DEVICE_BUSY);
    *Irq |= Bit;
    InterruptOnRead = TRUE;
    HOST_CHECK(LsdcGetFrontAddress(&Device, Pipe, &Address) == STATUS_SUCCESS && !Address);
    HOST_CHECK(!InterruptOnRead && Writes == 2);
    HOST_CHECK(*Irq == (Other | Mask) && (LastValue & 0xffff) == Bit);
    HOST_CHECK(LsdcReadVBlank(&Device, &VBlank) == STATUS_SUCCESS);
    HOST_CHECK(!VBlank.Counter && VBlank.Enabled && !VBlank.Pending);
    *Irq |= Bit;
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(*Irq == Other && Writes == 3);
    *Irq |= Bit;
    HOST_CHECK(!LsdcAcknowledgeVBlank(&Device) && Writes == 3);
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_SUCCESS);
}

static VOID
CheckVBlankTeardown(ULONG Pipe)
{
    PLSDC_MAPPING Dc = Device.PlatformServicesContext;
    LSDC_BUFFER Front = {0, 8294400};
    ULONG Bit = Pipe ? 1 : 4;
    ULONG Mask = Bit << 16;
    ULONG Other = 0x60456045u & ~(Mask | Bit);
    PULONG Irq = &Registers[0x1570 / 4];

    RtlZeroMemory(Registers, sizeof(Registers));
    Writes = 0;
    SetMode(Pipe);
    *Irq = Other;
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, FALSE) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(LsdcAcquireScanout(&Device, &Front, NULL) == STATUS_SUCCESS);
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, TRUE) == STATUS_SUCCESS);
    *Irq = Other | Bit;
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(*Irq == (Other | Bit) && Writes == 1 && Dc->VBlankBit == 0);
    *Irq |= Mask;
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(*Irq == (Other | Mask | Bit) && Writes == 1);

    *Irq = Other;
    Writes = 0;
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, TRUE) == STATUS_SUCCESS);
    *Irq |= Bit;
    if (Pipe == 0)
    {
        Registers[0x1300 / 4] = 0xe;
        Registers[0x1b80 / 4] = 0x80000000;
    }
    else
    {
        Registers[0x1250 / 4] &= ~0x100u;
        SetMode(0);
    }
    HOST_CHECK(!NT_SUCCESS(LsdcSetVBlankInterrupt(&Device, TRUE)) && Writes == 1);

    NonInterruptReads = 0;
    Dc->Busy = 1;
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, FALSE) == STATUS_DEVICE_BUSY && Writes == 1);
    Dc->Busy = 0;
    Drop = 0x1570;
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, FALSE) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(*Irq == (Other | Mask | Bit) && Dc->VBlankBit == (LONG)Bit);
    Drop = 0;
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(*Irq == Other && Dc->VBlankBit == 0);
    HOST_CHECK(Writes == 3 && WriteOffsets[2] == 0x1570 && LastValue == ((Other & 0xffff0000u) | Bit));
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, FALSE) == STATUS_SUCCESS && Writes == 3);
    HOST_CHECK(NonInterruptReads == 0);
    HOST_CHECK(!LsdcAcknowledgeVBlank(&Device));

    RtlZeroMemory(Registers, sizeof(Registers));
    SetMode(Pipe);
    *Irq = Other | Mask;
    HOST_CHECK(LsdcSetVBlankInterrupt(&Device, FALSE) == STATUS_SUCCESS);
    HOST_CHECK(*Irq == (Other | Mask) && Writes == 3);
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_SUCCESS);
}

static VOID
CheckFailures(VOID)
{
    LSDC_BUFFER A = {0, 8294400}, B = {0x800000, 8294400};
    PLSDC_MAPPING Dc = Device.PlatformServicesContext;

    RtlZeroMemory(Registers, sizeof(Registers));
    Writes = 0;
    SetMode(0);
    B.Bytes--;
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_INVALID_PARAMETER);
    B.Bytes++;
    B.DcAddress = 0x100;
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_INVALID_PARAMETER);
    B.DcAddress = 0x800001;
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_INVALID_PARAMETER);
    B.DcAddress = 0xffffffffff00ull;
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_INVALID_PARAMETER);
    B.DcAddress = 0x1000000800000ull;
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_INVALID_PARAMETER);
    B.DcAddress = 0x800000;
    Registers[0x1260 / 4] = 256;
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_DEVICE_NOT_READY);
    Registers[0x1260 / 4] = 0;
    Registers[0x1580 / 4] = 256;
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_DEVICE_BUSY);
    Registers[0x1580 / 4] = 0;
    Trigger = Change = 0x1580;
    Toggle = 0x100;
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(!Dc->Scanout.Acquired && Registers[0x1580 / 4] == 0x100);
    Registers[0x1580 / 4] = 0;
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_SUCCESS);
    Registers[0x1250 / 4] = LSDC_CONFIG_SWITCH;
    HOST_CHECK(!NT_SUCCESS(LsdcQueueFlip(&Device, 1)) && !Dc->Scanout.Pending && !Writes);
    Registers[0x1250 / 4] = 0;
    HOST_CHECK(LsdcTryEnter(Dc));
    HOST_CHECK(LsdcQueueFlip(&Device, 1) == STATUS_DEVICE_BUSY);
    LsdcLeave(Dc);
    HOST_CHECK(Writes == 0);
    Drop = 0x1580;
    HOST_CHECK(LsdcQueueFlip(&Device, 1) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(Writes == 1 && Registers[0x1240 / 4] == 0x100104);
    Drop = 0;
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_SUCCESS);
    B.DcAddress = 0x100800000ull;
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_SUCCESS);
    Drop = 0x15c0;
    HOST_CHECK(LsdcQueueFlip(&Device, 1) == STATUS_DEVICE_DATA_ERROR);
    HOST_CHECK(Registers[0x1580 / 4] == 0x800000 && Registers[0x1240 / 4] == 0x100104);
    Drop = 0;
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_SUCCESS);
    HOST_CHECK(Registers[0x1580 / 4] == 0 && Registers[0x15c0 / 4] == 0);
    HOST_CHECK(LsdcAcquireScanout(&Device, &A, &B) == STATUS_SUCCESS);
    HOST_CHECK(LsdcReleaseScanout(&Device) == STATUS_SUCCESS);
}

int
main(void)
{
    DXGKARG_GETSCANLINE Query = {0};
    ULONG Before[RTL_NUMBER_OF(Registers)];

    CheckMapping();
    Device.Width = 1920;
    Device.Height = 1080;
    Device.ScanoutPitch = 7680;
    SetMode(0);
    CheckPosition(0, 41, TRUE, 0);
    CheckPosition(0, 42, FALSE, 0);
    CheckPosition(0, 1121, FALSE, 1079);
    CheckPosition(0, 1122, TRUE, 0);
    SetMode(1);
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == STATUS_NOT_SUPPORTED);
    Registers[0x1290 / 4] = 4096;
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == STATUS_NOT_SUPPORTED);
    SetMode(1);
    Registers[0x1240 / 4] = 0;
    CheckPosition(1, 0, TRUE, 0);
    CheckPosition(1, 43, FALSE, 1);
    Registers[0x1290 / 4] = 4096;
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == STATUS_NOT_SUPPORTED);
    SetMode(1);
    Registers[0x1250 / 4] |= 1u << 24;
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == STATUS_NOT_SUPPORTED);
    SetMode(1);
    Registers[0x14b0 / 4] = (1u << 30) | (1100u << 16) | 1079;
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == STATUS_DEVICE_DATA_ERROR);
    SetMode(1);
    Registers[0x14d0 / 4] = 1126;
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == STATUS_DEVICE_DATA_ERROR);
    Query.VidPnTargetId = 1;
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == STATUS_INVALID_PARAMETER);
    Query.VidPnTargetId = 0;
    Registers[0x14d0 / 4] = 111;
    Registers[0x1570 / 4] = 0x00050005;
    RtlCopyMemory(Before, Registers, sizeof(Before));
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == STATUS_SUCCESS);
    HOST_CHECK(RtlEqualMemory(Registers, Before, sizeof(Before)));
    CheckHandoff();
    CheckQa612();
    CheckOriginChange(0);
    CheckOriginChange(1);
    CheckFailures();
    CheckFlip(0, 0);
    CheckFlip(0, 1);
    CheckFlip(1, 0);
    CheckFlip(1, 1);
    CheckVBlank(0);
    CheckVBlank(1);
    CheckVBlankTeardown(0);
    CheckVBlankTeardown(1);
    HOST_CHECK(Device.ScanoutRundown.Count == 0);
    ExWaitForRundownProtectionRelease(&Device.ScanoutRundown);
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(SoftGpuPlatformStopScanout(&Device) == STATUS_SUCCESS);
    HOST_CHECK(SoftGpuPlatformStopScanout(&Device) == STATUS_SUCCESS);
    HOST_CHECK(Device.PlatformServicesContext == NULL && Unmaps == 1);
    return HOST_CHECK_DONE();
}
