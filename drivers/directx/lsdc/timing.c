/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Read LS7A2000 CRTC scan position for a firmware display
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "scanout.h"
#include "../softgpu/firmware_timing.h"

#define LSDC_LS7A2000_ID        0x7a360014u
#define LSDC_PITCH              0x1280
#define LSDC_ORIGIN             0x1300
#define LSDC_HORIZONTAL         0x1400
#define LSDC_VERTICAL           0x1480
#define LSDC_VSYNC              0x14a0
#define LSDC_POSITION           0x14c0
#define LSDC_CONFIG_FORMAT      0x7u
#define LSDC_CONFIG_XRGB8888    0x4u
#define LSDC_CONFIG_TILED       (3u << 4)
#define LSDC_CONFIG_COMPRESSED  (1u << 6)
#define LSDC_CONFIG_ENABLED     (1u << 8)
#define LSDC_CONFIG_CLONE       (1u << 9)
#define LSDC_CONFIG_RESET_N     (1u << 20)
#define LSDC_CONFIG_ANCHORED    (1u << 24)
#define LSDC_VSYNC_ENABLED      (1u << 30)
#define LSDC_DEVIATION_ENABLED  (1u << 31)

PVOID
SoftGpuOpenFirmwareTiming(_In_ PDXGK_INTERFACE Interface)
{
    DXGK_DEVICE_INFO Info = {0};
    PCM_PARTIAL_RESOURCE_LIST Resources;
    PHYSICAL_ADDRESS Address = {0};
    PLSDC_MAPPING Mapping;
    BOOLEAN HasInterrupt = FALSE;
    ULONG Config[3], Bytes, Index;

    if (!Interface || !Interface->DxgkCbReadDeviceSpace || !Interface->DxgkCbGetDeviceInformation ||
        !NT_SUCCESS(Interface->DxgkCbReadDeviceSpace(Interface->DeviceHandle,
                                                      DXGK_WHICHSPACE_CONFIG,
                                                      Config, 0, sizeof(Config), &Bytes)) ||
        Bytes != sizeof(Config) || Config[0] != LSDC_LS7A2000_ID || (Config[2] & 0xff) >= 0x10 ||
        !(Config[1] & PCI_ENABLE_MEMORY_SPACE) ||
        !NT_SUCCESS(Interface->DxgkCbGetDeviceInformation(Interface->DeviceHandle, &Info)) ||
        !Info.TranslatedResourceList || Info.TranslatedResourceList->Count != 1)
    {
        return NULL;
    }

    Resources = &Info.TranslatedResourceList->List[0].PartialResourceList;
    for (Index = 0; Index < Resources->Count; Index++)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Resource = &Resources->PartialDescriptors[Index];
        if (Resource->Type == CmResourceTypeInterrupt)
            HasInterrupt = TRUE;
        if (Resource->Type != CmResourceTypeMemory)
            continue;
        if (Address.QuadPart || Resource->u.Memory.Length < LSDC_REGISTER_BYTES ||
            Resource->u.Memory.Start.QuadPart <= 0 || (Resource->u.Memory.Start.LowPart & 3) ||
            Resource->u.Memory.Start.QuadPart > MAXLONGLONG - (LSDC_REGISTER_BYTES - 1))
        {
            return NULL;
        }
        Address = Resource->u.Memory.Start;
    }
    if (!Address.QuadPart)
        return NULL;

    Mapping = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Mapping), SOFTGPU_POOL_TAG);
    if (!Mapping)
        return NULL;
    RtlZeroMemory(Mapping, sizeof(*Mapping));
    Mapping->HasInterrupt = HasInterrupt;
    Mapping->Base = MmMapIoSpace(Address, LSDC_REGISTER_BYTES, MmNonCached);
    if (!Mapping->Base)
    {
        ExFreePoolWithTag(Mapping, SOFTGPU_POOL_TAG);
        return NULL;
    }
    return Mapping;
}

VOID
SoftGpuCloseFirmwareTiming(_In_ PVOID Mapping)
{
    PLSDC_MAPPING Dc = Mapping;
    ASSERT(Dc != NULL);
    ASSERT(!Dc->Scanout.Acquired);
    ASSERT(!Dc->Busy);
    ASSERT(!Dc->VBlankBit);
    MmUnmapIoSpace(Dc->Base, LSDC_REGISTER_BYTES);
    ExFreePoolWithTag(Dc, SOFTGPU_POOL_TAG);
}

PVOID
LsdcGetDcBase(_In_opt_ PVOID Mapping)
{
    PLSDC_MAPPING Dc = Mapping;
    return Dc ? Dc->Base : NULL;
}

typedef struct _LSDC_LINEAR_PLANE
{
    ULONG PipeIndex;
    ULONG Config;
    ULONG Pitch;
    ULONG Horizontal;
    ULONG Vertical;
} LSDC_LINEAR_PLANE, *PLSDC_LINEAR_PLANE;

static NTSTATUS
LsdcReadLinearPlane(_In_ PSOFTGPU_DEVICE Device, _Out_ PLSDC_LINEAR_PLANE Plane)
{
    const ULONG Mask = LSDC_CONFIG_FORMAT | LSDC_CONFIG_ENABLED | LSDC_CONFIG_CLONE |
                       LSDC_CONFIG_RESET_N | LSDC_CONFIG_ANCHORED | LSDC_CONFIG_TILED |
                       LSDC_CONFIG_COMPRESSED;
    const ULONG Expected = LSDC_CONFIG_ENABLED | LSDC_CONFIG_RESET_N | LSDC_CONFIG_XRGB8888;
    PUCHAR Base = LsdcGetDcBase(Device->PlatformServicesContext);
    PUCHAR Pipe;
    ULONG Config[2], Index;

    if (!Base || !Device->Width || !Device->Height || Device->ScanoutShadowed)
        return STATUS_NOT_SUPPORTED;

    Config[0] = LsdcRead(Base, LSDC_CONFIG);
    Config[1] = LsdcRead(Base, LSDC_CONFIG + LSDC_PIPE_STEP);
    if (!((Config[0] ^ Config[1]) & LSDC_CONFIG_ENABLED) ||
        ((Config[0] | Config[1]) & LSDC_CONFIG_CLONE))
        return STATUS_NOT_SUPPORTED;
    Index = (Config[1] & LSDC_CONFIG_ENABLED) ? 1 : 0;
    Pipe = LsdcPipeBase(Base, Index);
    if ((Config[Index] & Mask) != Expected)
        return STATUS_NOT_SUPPORTED;

    Plane->PipeIndex = Index;
    Plane->Config = Config[Index];
    Plane->Pitch = LsdcRead(Pipe, LSDC_PITCH);
    Plane->Horizontal = LsdcRead(Pipe, LSDC_HORIZONTAL);
    Plane->Vertical = LsdcRead(Pipe, LSDC_VERTICAL);
    if (Plane->Pitch != Device->ScanoutPitch || (Plane->Horizontal & 0x1fff) != Device->Width ||
        (Plane->Vertical & 0xfff) != Device->Height || Plane->Pitch < Device->Width * 4)
    {
        return STATUS_NOT_SUPPORTED;
    }
    return STATUS_SUCCESS;
}

static BOOLEAN
LsdcPlaneStable(_In_ PUCHAR Base, _In_ const LSDC_LINEAR_PLANE *Plane)
{
    PUCHAR Pipe = LsdcPipeBase(Base, Plane->PipeIndex);
    PUCHAR Other = LsdcPipeBase(Base, Plane->PipeIndex ^ 1);

    return LsdcRead(Pipe, LSDC_PITCH) == Plane->Pitch &&
           LsdcRead(Pipe, LSDC_HORIZONTAL) == Plane->Horizontal &&
           LsdcRead(Pipe, LSDC_VERTICAL) == Plane->Vertical &&
           LsdcRead(Pipe, LSDC_CONFIG) == Plane->Config &&
           !(LsdcRead(Other, LSDC_CONFIG) & (LSDC_CONFIG_ENABLED | LSDC_CONFIG_CLONE));
}

NTSTATUS
LsdcReadMode(_In_ PSOFTGPU_DEVICE Device, _Out_ PLSDC_MODE Mode, _Out_opt_ PULONG Y)
{
    LSDC_LINEAR_PLANE Plane;
    PUCHAR Base, Pipe;
    ULONG Start, End, Total;
    NTSTATUS Status = LsdcReadLinearPlane(Device, &Plane);
    if (!NT_SUCCESS(Status))
        return Status;

    Base = LsdcGetDcBase(Device->PlatformServicesContext);
    Pipe = LsdcPipeBase(Base, Plane.PipeIndex);
    if (LsdcRead(Pipe, LSDC_ORIGIN) || (LsdcRead(Pipe, LSDC_SYNC_DEVIATION) & LSDC_DEVIATION_ENABLED))
        return STATUS_NOT_SUPPORTED;

    Mode->PipeIndex = Plane.PipeIndex;
    Mode->Config = Plane.Config;
    Mode->Pitch = Plane.Pitch;
    Mode->Horizontal = Plane.Horizontal;
    Mode->Vertical = Plane.Vertical;
    Mode->Sync = LsdcRead(Pipe, LSDC_VSYNC);
    Total = (Mode->Vertical >> 16) & 0xfff;
    Start = Mode->Sync & 0xfff;
    End = (Mode->Sync >> 16) & 0xfff;
    if (((Mode->Horizontal >> 16) & 0x1fff) <= Device->Width ||
        !(Mode->Sync & LSDC_VSYNC_ENABLED) || Start < Device->Height || End <= Start || End > Total)
    {
        return STATUS_DEVICE_DATA_ERROR;
    }
    if (Y)
    {
        *Y = LsdcRead(Pipe, LSDC_POSITION) & 0xffff;
        if (*Y > Total)
            return STATUS_DEVICE_DATA_ERROR;
    }
    if (LsdcRead(Pipe, LSDC_ORIGIN) || (LsdcRead(Pipe, LSDC_SYNC_DEVIATION) & LSDC_DEVIATION_ENABLED) ||
        LsdcRead(Pipe, LSDC_VSYNC) != Mode->Sync || !LsdcPlaneStable(Base, &Plane))
    {
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
LsdcReadCursorPlane(_In_ PSOFTGPU_DEVICE Device,
                    _Out_ PULONG PipeIndex,
                    _Out_opt_ PULONGLONG Address)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    LSDC_LINEAR_PLANE Plane;
    ULONGLONG Value = 0;
    NTSTATUS Status;

    if (!Dc)
        return STATUS_NOT_SUPPORTED;
    if (!LsdcTryEnter(Dc))
        return STATUS_DEVICE_BUSY;

    Status = LsdcReadLinearPlane(Device, &Plane);
    if (!NT_SUCCESS(Status))
        goto Exit;
    if (Dc->Scanout.Pending || (Plane.Config & LSDC_CONFIG_SWITCH))
    {
        Status = STATUS_DEVICE_BUSY;
        goto Exit;
    }
    if (Address)
    {
        PUCHAR Pipe = LsdcPipeBase(Dc->Base, Plane.PipeIndex);
        ULONG Slot = !!(Plane.Config & LSDC_CONFIG_FB1);
        Value = LsdcReadSlot(Pipe, Slot);
        if (Value >= LSDC_ADDRESS_LIMIT)
        {
            Status = STATUS_DEVICE_DATA_ERROR;
            goto Exit;
        }
        if (Value != LsdcReadSlot(Pipe, Slot))
        {
            Status = STATUS_RETRY;
            goto Exit;
        }
    }
    if (!LsdcPlaneStable(Dc->Base, &Plane))
    {
        Status = STATUS_RETRY;
        goto Exit;
    }
    *PipeIndex = Plane.PipeIndex;
    if (Address)
        *Address = Value;
Exit:
    LsdcLeave(Dc);
    return Status;
}

NTSTATUS
LsdcGetActivePipe(_In_ PSOFTGPU_DEVICE Device, _Out_ PULONG PipeIndex)
{
    if (!Device || !PipeIndex)
        return STATUS_INVALID_PARAMETER;
    return LsdcReadCursorPlane(Device, PipeIndex, NULL);
}

NTSTATUS
LsdcGetFrontAddress(_In_ PSOFTGPU_DEVICE Device,
                    _In_ ULONG PipeIndex,
                    _Out_ PULONGLONG Address)
{
    ULONG Active;
    ULONGLONG Value;
    NTSTATUS Status;

    if (!Device || PipeIndex > 1 || !Address)
        return STATUS_INVALID_PARAMETER;
    Status = LsdcReadCursorPlane(Device, &Active, &Value);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Active != PipeIndex)
        return STATUS_NOT_SUPPORTED;
    *Address = Value;
    return STATUS_SUCCESS;
}

NTSTATUS
SoftGpuQueryFirmwareTiming(_In_ PSOFTGPU_DEVICE Device,
                           _Inout_ PDXGKARG_GETSCANLINE Query)
{
    LSDC_MODE Mode;
    ULONG Y, First;
    NTSTATUS Status = LsdcReadMode(Device, &Mode, &Y);
    if (!NT_SUCCESS(Status))
        return Status;

    First = ((Mode.Vertical >> 16) & 0xfff) - (Mode.Sync & 0xfff) + 1;
    Query->InVerticalBlank = Y < First || Y >= First + (Mode.Vertical & 0xfff);
    Query->ScanLine = Query->InVerticalBlank ? 0 : Y - First;
    return STATUS_SUCCESS;
}
