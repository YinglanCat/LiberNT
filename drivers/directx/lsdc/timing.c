/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Read LS7A2000 CRTC scan position for a firmware display
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "softgpu.h"
#include "../softgpu/firmware_timing.h"

#define LSDC_LS7A2000_ID        0x7a360014u
#define LSDC_PIPE_STEP          0x10
#define LSDC_CONFIG             0x1240
#define LSDC_PITCH              0x1280
#define LSDC_HORIZONTAL         0x1400
#define LSDC_VERTICAL           0x1480
#define LSDC_VSYNC              0x14a0
#define LSDC_POSITION           0x14c0
#define LSDC_REGISTER_BYTES     (LSDC_POSITION + LSDC_PIPE_STEP + sizeof(ULONG))
#define LSDC_CONFIG_FORMAT      0x7u
#define LSDC_CONFIG_XRGB8888    0x4u
#define LSDC_CONFIG_ENABLED     (1u << 8)
#define LSDC_CONFIG_CLONE       (1u << 9)
#define LSDC_CONFIG_RESET_N     (1u << 20)
#define LSDC_CONFIG_ANCHORED    (1u << 24)
#define LSDC_VSYNC_ENABLED      (1u << 30)

PVOID
SoftGpuOpenFirmwareTiming(_In_ PDXGK_INTERFACE Interface)
{
    DXGK_DEVICE_INFO Info = {0};
    PCM_PARTIAL_RESOURCE_LIST Resources;
    PHYSICAL_ADDRESS Address = {0};
    ULONG Id, Bytes, Index;

    if (!Interface->DxgkCbReadDeviceSpace || !Interface->DxgkCbGetDeviceInformation ||
        !NT_SUCCESS(Interface->DxgkCbReadDeviceSpace(Interface->DeviceHandle,
                                                      DXGK_WHICHSPACE_CONFIG,
                                                      &Id, 0, sizeof(Id), &Bytes)) ||
        Bytes != sizeof(Id) || Id != LSDC_LS7A2000_ID ||
        !NT_SUCCESS(Interface->DxgkCbGetDeviceInformation(Interface->DeviceHandle, &Info)) ||
        !Info.TranslatedResourceList || Info.TranslatedResourceList->Count != 1)
    {
        return NULL;
    }

    Resources = &Info.TranslatedResourceList->List[0].PartialResourceList;
    for (Index = 0; Index < Resources->Count; Index++)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Resource = &Resources->PartialDescriptors[Index];
        if (Resource->Type != CmResourceTypeMemory)
            continue;
        if (Address.QuadPart || Resource->u.Memory.Length < LSDC_REGISTER_BYTES ||
            Resource->u.Memory.Start.QuadPart <= 0 || (Resource->u.Memory.Start.LowPart & 3))
        {
            return NULL;
        }
        Address = Resource->u.Memory.Start;
    }
    if (!Address.QuadPart)
        return NULL;
    return MmMapIoSpace(Address, LSDC_REGISTER_BYTES, MmNonCached);
}

VOID
SoftGpuCloseFirmwareTiming(_In_ PVOID Mapping)
{
    MmUnmapIoSpace(Mapping, LSDC_REGISTER_BYTES);
}

static ULONG
LsdcRead(_In_ PUCHAR Pipe, _In_ ULONG Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Pipe + Offset));
}

NTSTATUS
SoftGpuQueryFirmwareTiming(_In_ PSOFTGPU_DEVICE Device,
                           _Inout_ PDXGKARG_GETSCANLINE Query)
{
    const ULONG Mask = LSDC_CONFIG_FORMAT | LSDC_CONFIG_ENABLED | LSDC_CONFIG_CLONE |
                       LSDC_CONFIG_RESET_N | LSDC_CONFIG_ANCHORED;
    const ULONG Expected = LSDC_CONFIG_ENABLED | LSDC_CONFIG_RESET_N | LSDC_CONFIG_XRGB8888;
    PUCHAR Selected = NULL;
    ULONG Index, Vertical, Sync, Total, Start, End, First, Y;

    for (Index = 0; Index < 2; Index++)
    {
        PUCHAR Pipe = (PUCHAR)Device->PlatformServicesContext + Index * LSDC_PIPE_STEP;
        if ((LsdcRead(Pipe, LSDC_CONFIG) & Mask) != Expected ||
            LsdcRead(Pipe, LSDC_PITCH) != Device->ScanoutPitch ||
            (LsdcRead(Pipe, LSDC_HORIZONTAL) & 0xffff) != Device->Width ||
            (LsdcRead(Pipe, LSDC_VERTICAL) & 0xffff) != Device->Height)
        {
            continue;
        }
        if (Selected)
            return STATUS_NOT_SUPPORTED;
        Selected = Pipe;
    }
    if (!Selected)
        return STATUS_NOT_SUPPORTED;

    Vertical = LsdcRead(Selected, LSDC_VERTICAL);
    Sync = LsdcRead(Selected, LSDC_VSYNC);
    Total = Vertical >> 16;
    Start = Sync & 0xfff;
    End = (Sync >> 16) & 0xfff;
    if ((Vertical & 0xffff) != Device->Height || !(Sync & LSDC_VSYNC_ENABLED) ||
        Start < Device->Height || End <= Start || End > Total)
    {
        return STATUS_DEVICE_DATA_ERROR;
    }

    Y = LsdcRead(Selected, LSDC_POSITION) & 0xffff;
    if (Y > Total || (LsdcRead(Selected, LSDC_CONFIG) & Mask) != Expected)
        return STATUS_DEVICE_DATA_ERROR;

    First = Total - Start + 1;
    Query->InVerticalBlank = Y < First || Y >= First + Device->Height;
    Query->ScanLine = Query->InVerticalBlank ? 0 : Y - First;
    return STATUS_SUCCESS;
}
