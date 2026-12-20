/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Exercise BasicDisplay scan timing on the LS7A2000 display function
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "drivers/directx/softgpu/platform_root.c"
#include "drivers/directx/lsdc/timing.c"
#include <hostrt.h>

static ULONG Registers[0x1600 / sizeof(ULONG)];
static SOFTGPU_DEVICE Device;

static ULONG ConfigId, ConfigSize, Maps, Unmaps;
static UCHAR Storage[sizeof(CM_RESOURCE_LIST) + sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR)];

static NTSTATUS APIENTRY
ReadConfig(HANDLE Handle, ULONG Space, PVOID Buffer, ULONG Offset, ULONG Length, PULONG Read)
{
    HOST_CHECK(Space == DXGK_WHICHSPACE_CONFIG && Offset == 0 && Length == 4);
    RtlCopyMemory(Buffer, &ConfigId, ConfigSize);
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
    HOST_CHECK(Length == 0x14d4 && Cache == MmNonCached);
    Maps++;
    return Registers;
}

VOID NTAPI
MmUnmapIoSpace(PVOID Address, SIZE_T Length)
{
    HOST_CHECK(Address == Registers && Length == 0x14d4);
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
    ConfigId = 0x7a250014;
    ConfigSize = 4;
    HOST_CHECK(SoftGpuOpenFirmwareTiming(&Interface) == NULL);
    ConfigId = 0x7a360014;
    ConfigSize = 2;
    HOST_CHECK(SoftGpuOpenFirmwareTiming(&Interface) == NULL);
    ConfigSize = 4;
    Memory->u.Memory.Length = 0x14d3;
    HOST_CHECK(SoftGpuOpenFirmwareTiming(&Interface) == NULL);
    Memory->u.Memory.Length = 0x10000;
    Memory[1] = Memory[0];
    HOST_CHECK(SoftGpuOpenFirmwareTiming(&Interface) == NULL);
    HOST_CHECK(Maps == 0);
    Memory[1].Type = CmResourceTypeInterrupt;
    Device.PlatformServicesContext = SoftGpuOpenFirmwareTiming(&Interface);
    HOST_CHECK(Device.PlatformServicesContext == Registers && Maps == 1);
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
    ULONG *Base = Registers + Pipe * 4;
    Base[0x1240 / 4] = 0x100104;
    Base[0x1280 / 4] = 7680;
    Base[0x1400 / 4] = (2200u << 16) | 1920;
    Base[0x1480 / 4] = (1125u << 16) | 1080;
    Base[0x14a0 / 4] = (1u << 30) | (1089u << 16) | 1084;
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
    HOST_CHECK(Device.ScanoutRundown.Count == 0);
    ExWaitForRundownProtectionRelease(&Device.ScanoutRundown);
    HOST_CHECK(SoftGpuPlatformQueryScanLine(&Device, &Query) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(SoftGpuPlatformStopScanout(&Device) == STATUS_SUCCESS);
    HOST_CHECK(SoftGpuPlatformStopScanout(&Device) == STATUS_SUCCESS);
    HOST_CHECK(Device.PlatformServicesContext == NULL && Unmaps == 1);
    return HOST_CHECK_DONE();
}
