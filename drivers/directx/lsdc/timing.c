/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Read LS7A2000 CRTC scan position for a firmware display
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "scanout.h"
#include "cursor.h"
#include "../softgpu/firmware_timing.h"

#define LSDC_LS7A2000_ID        0x7a360014u
#define LSDC_PCI_INTX_DISABLE   0x0400u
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
#define LSDC_CONFIG_CLONE       (1u << 9)
#define LSDC_CONFIG_RESET_N     (1u << 20)
#define LSDC_CONFIG_ANCHORED    (1u << 24)
#define LSDC_VSYNC_ENABLED      (1u << 30)
#define LSDC_DEVIATION_ENABLED  (1u << 31)
#define LSDC_DEVIATION_PIXELS   0x1fffu

static BOOLEAN
LsdcSyncShifted(ULONG Deviation)
{
    return (Deviation & LSDC_DEVIATION_ENABLED) && (Deviation & LSDC_DEVIATION_PIXELS);
}

PVOID
SoftGpuOpenFirmwareTiming(_In_ PDXGK_INTERFACE Interface)
{
    DXGK_DEVICE_INFO Info = {0};
    PCM_PARTIAL_RESOURCE_LIST Resources;
    PHYSICAL_ADDRESS Address = {0};
    PLSDC_MAPPING Mapping;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Line = NULL;
    ULONG Interrupts = 0;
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
        {
            Line = Resource;
            Interrupts++;
        }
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
    if (Interrupts == 1 && !(Config[1] & LSDC_PCI_INTX_DISABLE) &&
        !(Line->Flags & (CM_RESOURCE_INTERRUPT_MESSAGE | CM_RESOURCE_INTERRUPT_LATCHED |
                         CM_RESOURCE_INTERRUPT_SECONDARY_INTERRUPT)) &&
        Line->u.Interrupt.Vector && Line->u.Interrupt.Level > DISPATCH_LEVEL &&
        Line->u.Interrupt.Level < PROFILE_LEVEL && Line->u.Interrupt.Affinity)
    {
        Mapping->HasInterrupt = TRUE;
        Mapping->Level = (KIRQL)Line->u.Interrupt.Level;
        Mapping->Vector = Line->u.Interrupt.Vector;
        Mapping->Affinity = Line->u.Interrupt.Affinity;
        Mapping->Shared = Line->ShareDisposition == CmResourceShareShared;
    }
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

static ULONG
LsdcPostOutputMask(_In_ PDEVICE_OBJECT Pdo)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"PostOutputMask");
    ULONG Buffer[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) / sizeof(ULONG) + 1];
    PKEY_VALUE_PARTIAL_INFORMATION Value = (PKEY_VALUE_PARTIAL_INFORMATION)Buffer;
    ULONG Bytes;
    HANDLE Key;
    NTSTATUS Status;

    if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Pdo, PLUGPLAY_REGKEY_DEVICE, KEY_QUERY_VALUE, &Key)))
        return 0;
    Status = ZwQueryValueKey(Key, &Name, KeyValuePartialInformation, Value, sizeof(Buffer), &Bytes);
    ZwClose(Key);
    if (Status != STATUS_SUCCESS || Bytes != sizeof(Buffer) || Value->Type != REG_DWORD ||
        Value->DataLength != sizeof(ULONG))
        return 0;
    return *(PULONG)Value->Data;
}

static BOOLEAN
LsdcMirrorMatches(_In_ PUCHAR Base, _In_ ULONG Index, _In_ const LSDC_POST *Post, _In_ BOOLEAN Report)
{
    PUCHAR Pipe = LsdcPipeBase(Base, Index);
    /* On 7A36 rev 02, FB_ORIGIN echoes cursor or HPD reads; the mirror keeps both firmware buffers in place. */
    static const ULONG Offsets[] = {LSDC_CONFIG, LSDC_PITCH, LSDC_HORIZONTAL, LSDC_VERTICAL,
                                    LSDC_VSYNC, LSDC_SYNC_DEVIATION};
    const ULONG Expected[] = {Post->Mode.Config, Post->Mode.Pitch, Post->Mode.Horizontal, Post->Mode.Vertical,
                              Post->Mode.Sync, Post->Deviation};
    ULONGLONG Front;
    ULONG i, Value;

    C_ASSERT(RTL_NUMBER_OF(Offsets) == RTL_NUMBER_OF(Expected));
    for (i = 0; i < RTL_NUMBER_OF(Offsets); ++i)
    {
        Value = LsdcRead(Pipe, Offsets[i]);
        if (Value != Expected[i])
        {
            if (Report)
                DPRINT1("LSDC: pipe %lu register %04lx read %08lx expected %08lx\n",
                        Index, Offsets[i] + Index * LSDC_PIPE_STEP, Value, Expected[i]);
            return FALSE;
        }
    }
    Front = LsdcReadSlot(Pipe, !!(Post->Mode.Config & LSDC_CONFIG_FB1));
    Value = LsdcRead(Pipe, LSDC_CONFIG);
    if (Front == Post->Front && Value == Post->Mode.Config)
        return TRUE;
    if (Report)
        DPRINT1("LSDC: pipe %lu front %I64x config %08lx expected %I64x/%08lx\n",
                Index, Front, Value, Post->Front, Post->Mode.Config);
    return FALSE;
}

BOOLEAN
LsdcMirrorStable(_In_ PLSDC_MAPPING Dc, _In_ BOOLEAN Blanked)
{
    LSDC_POST Post = Dc->CursorMirror;

    ASSERT(Dc->Busy);
    if (!Post.Mode.Config)
        return FALSE;
    if (Blanked)
        Post.Mode.Config &= ~LSDC_CONFIG_ENABLED;
    return LsdcMirrorMatches(Dc->Base, 0, &Post, FALSE) &&
           LsdcMirrorMatches(Dc->Base, 1, &Post, FALSE);
}

VOID
LsdcSelectPostOutput(_In_ PSOFTGPU_DEVICE Device)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    LSDC_POST Post = {0};
    ULONG Mask, Selected, Config;
    PUCHAR Active, Peer;

    PAGED_CODE();
    if (!Dc || !Device->PhysicalDeviceObject || !Device->Scanout || Device->ScanoutShadowed ||
        Device->ModeCount || Device->ScanoutPhys.QuadPart <= 0 || !Device->Width || !Device->Height ||
        (Device->Format != D3DDDIFMT_X8R8G8B8 && Device->Format != D3DDDIFMT_A8R8G8B8) ||
        !(LsdcRead(Dc->Base, LSDC_CONFIG) & LsdcRead(Dc->Base, LSDC_CONFIG + LSDC_PIPE_STEP) & LSDC_CONFIG_ENABLED))
        return;

    /* HDMI HPD alone cannot exclude a VGA sink on pipe 0. Require the board's output mask. */
    Mask = LsdcPostOutputMask(Device->PhysicalDeviceObject);
    DPRINT1("LSDC: firmware mirror, output mask %lx HPD %lx, pitch %lu/%lu, sync %08lx/%08lx, cursors idle %u\n",
            Mask, LsdcRead(Dc->Base, LSDC_HDMI_HPD), LsdcRead(Dc->Base, LSDC_PITCH),
            LsdcRead(Dc->Base, LSDC_PITCH + LSDC_PIPE_STEP), LsdcRead(Dc->Base, LSDC_VSYNC),
            LsdcRead(Dc->Base, LSDC_VSYNC + LSDC_PIPE_STEP), (unsigned)LsdcCursorsDisabled(Dc->Base));
    if ((Mask != 1 && Mask != 2) || !LsdcTryEnter(Dc))
        return;
    Selected = Mask == 2;
    Active = LsdcPipeBase(Dc->Base, Selected);
    Peer = LsdcPipeBase(Dc->Base, Selected ^ 1);
    Config = LsdcRead(Peer, LSDC_CONFIG);
    if (Dc->CursorMirror.Mode.Config || Dc->CursorContext || Dc->Scanout.Acquired || Dc->VBlankBit ||
        (Config & ~LSDC_CONFIG_FB1) != (LSDC_CONFIG_ENABLED | LSDC_CONFIG_RESET_N | LSDC_CONFIG_XRGB8888) ||
        (LsdcRead(Dc->Base, LSDC_HDMI_HPD) & 3) != Mask || !LsdcCursorsDisabled(Dc->Base))
        goto Exit;
    Post.Mode.PipeIndex = Selected;
    Post.Mode.Config = Config;
    Post.Mode.Pitch = Device->ScanoutPitch;
    Post.Mode.Horizontal = LsdcRead(Peer, LSDC_HORIZONTAL);
    Post.Mode.Vertical = LsdcRead(Peer, LSDC_VERTICAL);
    Post.Mode.Sync = LsdcRead(Peer, LSDC_VSYNC);
    Post.Deviation = LsdcRead(Peer, LSDC_SYNC_DEVIATION);
    Post.Front = LsdcReadSlot(Peer, !!(Config & LSDC_CONFIG_FB1));
    if ((Post.Mode.Horizontal & 0x1fff) != Device->Width || (Post.Mode.Vertical & 0xfff) != Device->Height ||
        Post.Mode.Pitch < (ULONGLONG)Device->Width * 4 || (ULONGLONG)Post.Mode.Pitch * Device->Height > Device->ScanoutSize ||
        LsdcSyncShifted(Post.Deviation) || !LsdcSyncValid(&Post.Mode) ||
        (Post.Front != LSDC_VRAM_ROUTE && Post.Front != (Device->ScanoutPhys.QuadPart & LSDC_BUS_MASK)) ||
        !LsdcMirrorMatches(Dc->Base, Selected, &Post, TRUE) ||
        !LsdcMirrorMatches(Dc->Base, Selected ^ 1, &Post, TRUE) ||
        (LsdcRead(Dc->Base, LSDC_HDMI_HPD) & 3) != Mask)
    {
        DPRINT1("LSDC: mirror rejected, config %08lx/%08lx, timing %08lx:%08lx, deviation %08lx/%08lx, front %I64x\n",
                Config, LsdcRead(Active, LSDC_CONFIG), Post.Mode.Horizontal, Post.Mode.Vertical,
                Post.Deviation, LsdcRead(Active, LSDC_SYNC_DEVIATION), Post.Front);
        goto Exit;
    }
    Dc->CursorMirror = Post;
    DPRINT1("LSDC: preserving firmware mirror at %I64x, HDMI pipe %lu for deferred GPU pairing\n",
            Post.Front, Selected);
Exit:
    LsdcLeave(Dc);
}

static NTSTATUS
LsdcReadLinearPlane(_In_ PSOFTGPU_DEVICE Device, _Out_ PLSDC_MODE Plane)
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
    Plane->Sync = 0;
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
LsdcPlaneStable(_In_ PUCHAR Base, _In_ const LSDC_MODE *Plane)
{
    PUCHAR Pipe = LsdcPipeBase(Base, Plane->PipeIndex);
    PUCHAR Other = LsdcPipeBase(Base, Plane->PipeIndex ^ 1);

    return LsdcRead(Pipe, LSDC_PITCH) == Plane->Pitch &&
           LsdcRead(Pipe, LSDC_HORIZONTAL) == Plane->Horizontal &&
           LsdcRead(Pipe, LSDC_VERTICAL) == Plane->Vertical &&
           LsdcRead(Pipe, LSDC_CONFIG) == Plane->Config &&
           !(LsdcRead(Other, LSDC_CONFIG) & (LSDC_CONFIG_ENABLED | LSDC_CONFIG_CLONE));
}

BOOLEAN
LsdcPostMatches(_In_ PUCHAR Base, _In_ const LSDC_POST *Post, _In_ BOOLEAN Blanked)
{
    LSDC_MODE Mode = Post->Mode;
    PUCHAR Pipe = LsdcPipeBase(Base, Mode.PipeIndex);
    PUCHAR Other = LsdcPipeBase(Base, Mode.PipeIndex ^ 1);
    ULONG Slot = !!(Mode.Config & LSDC_CONFIG_FB1);

    if (Blanked)
        Mode.Config &= ~LSDC_CONFIG_ENABLED;
    return LsdcRead(Pipe, LSDC_CONFIG) == Mode.Config &&
           LsdcReadSlot(Pipe, Slot) == Post->Front &&
           LsdcRead(Pipe, LSDC_ORIGIN) == Post->Origin &&
           LsdcRead(Pipe, LSDC_SYNC_DEVIATION) == Post->Deviation &&
           LsdcRead(Pipe, LSDC_VSYNC) == Mode.Sync &&
           !(LsdcRead(Other, LSDC_CONFIG) & LSDC_CONFIG_SWITCH) &&
           LsdcReadSlot(Pipe, Slot) == Post->Front && LsdcPlaneStable(Base, &Mode);
}

BOOLEAN
LsdcCapturePost(_In_ PSOFTGPU_DEVICE Device, _In_ ULONG Index, _In_ ULONGLONG Front,
                _Out_ PLSDC_POST Post)
{
    PUCHAR Base = LsdcGetDcBase(Device->PlatformServicesContext);
    PUCHAR Pipe;

    if (!NT_SUCCESS(LsdcReadLinearPlane(Device, &Post->Mode)) || Post->Mode.PipeIndex != Index ||
        (Post->Mode.Config & LSDC_CONFIG_SWITCH) ||
        (ULONGLONG)Post->Mode.Pitch * Device->Height > Device->ScanoutSize)
        return FALSE;

    Pipe = LsdcPipeBase(Base, Index);
    Post->Front = Front;
    Post->Origin = LsdcRead(Pipe, LSDC_ORIGIN);
    Post->Deviation = LsdcRead(Pipe, LSDC_SYNC_DEVIATION);
    Post->Mode.Sync = LsdcRead(Pipe, LSDC_VSYNC);
    return LsdcPostMatches(Base, Post, FALSE);
}

BOOLEAN
LsdcSyncValid(_In_ const LSDC_MODE *Mode)
{
    ULONG Start = Mode->Sync & 0xfff;
    ULONG End = (Mode->Sync >> 16) & 0xfff;

    return ((Mode->Horizontal >> 16) & 0x1fff) > (Mode->Horizontal & 0x1fff) &&
           (Mode->Sync & LSDC_VSYNC_ENABLED) && Start >= (Mode->Vertical & 0xfff) &&
           End > Start && End <= ((Mode->Vertical >> 16) & 0xfff);
}

NTSTATUS
LsdcReadMode(_In_ PSOFTGPU_DEVICE Device, _Out_ PLSDC_MODE Mode, _Out_opt_ PULONG Y)
{
    PUCHAR Base, Pipe;
    ULONG Origin, Deviation;
    NTSTATUS Status = LsdcReadLinearPlane(Device, Mode);
    if (!NT_SUCCESS(Status))
        return Status;

    Base = LsdcGetDcBase(Device->PlatformServicesContext);
    Pipe = LsdcPipeBase(Base, Mode->PipeIndex);
    Origin = LsdcRead(Pipe, LSDC_ORIGIN);
    Deviation = LsdcRead(Pipe, LSDC_SYNC_DEVIATION);
    /* The scanline counter is independent of byte origin; buffer flips require a zero origin. */
    if ((!Y && Origin) || Origin == MAXULONG || LsdcSyncShifted(Deviation))
        return STATUS_NOT_SUPPORTED;

    Mode->Sync = LsdcRead(Pipe, LSDC_VSYNC);
    if (!LsdcSyncValid(Mode))
        return STATUS_DEVICE_DATA_ERROR;
    if (Y)
    {
        *Y = LsdcRead(Pipe, LSDC_POSITION) & 0xffff;
        if (*Y > ((Mode->Vertical >> 16) & 0xfff))
            return STATUS_DEVICE_DATA_ERROR;
    }
    if (LsdcRead(Pipe, LSDC_ORIGIN) != Origin || LsdcRead(Pipe, LSDC_SYNC_DEVIATION) != Deviation ||
        LsdcRead(Pipe, LSDC_VSYNC) != Mode->Sync || !LsdcPlaneStable(Base, Mode))
    {
        return STATUS_DEVICE_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
LsdcReadCursorPlane(_In_ PSOFTGPU_DEVICE Device,
                    _Out_ PULONG PipeIndex,
                    _Out_opt_ PULONGLONG Address)
{
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    LSDC_MODE Plane;
    ULONGLONG Value = 0;
    NTSTATUS Status;

    if (!Dc)
        return STATUS_NOT_SUPPORTED;
    if (!LsdcTryEnter(Dc))
        return STATUS_DEVICE_BUSY;

    if (Dc->CursorMirror.Mode.Config)
    {
        const LSDC_POST *Post = &Dc->CursorMirror;
        ULONG Index = Post->Mode.PipeIndex, Hpd;
        BOOLEAN Report = !Dc->PairReports;

        Status = STATUS_NOT_SUPPORTED;
        if (Dc->Scanout.Acquired || Dc->Scanout.Pending || Device->ScanoutShadowed ||
            Device->ScanoutPitch != Post->Mode.Pitch || Device->Width != (Post->Mode.Horizontal & 0x1fff) ||
            Device->Height != (Post->Mode.Vertical & 0xfff))
            goto Exit;
        Status = STATUS_RETRY;
        if (!LsdcMirrorMatches(Dc->Base, 0, Post, Report) ||
            !LsdcMirrorMatches(Dc->Base, 1, Post, Report))
            goto Exit;
        Hpd = LsdcRead(Dc->Base, LSDC_HDMI_HPD) & 3;
        if (Hpd != (1u << Index))
        {
            if (Report)
                DPRINT1("LSDC: HPD %lx changed since POST, expected %lx\n", Hpd, 1ul << Index);
            Status = STATUS_DEVICE_NOT_CONNECTED;
            goto Exit;
        }
        *PipeIndex = Index;
        if (Address)
            *Address = Post->Front;
        Status = STATUS_SUCCESS;
        goto Exit;
    }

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
    PLSDC_MAPPING Dc = Device->PlatformServicesContext;
    LSDC_MODE Mode;
    ULONG Y, First;
    NTSTATUS Status;

    if (!Dc)
        return STATUS_NOT_SUPPORTED;
    if (!LsdcTryEnter(Dc))
        return STATUS_DEVICE_BUSY;
    Status = LsdcReadMode(Device, &Mode, &Y);
    LsdcLeave(Dc);
    if (!NT_SUCCESS(Status))
        return Status;

    First = ((Mode.Vertical >> 16) & 0xfff) - (Mode.Sync & 0xfff) + 1;
    Query->InVerticalBlank = Y < First || Y >= First + (Mode.Vertical & 0xfff);
    Query->ScanLine = Query->InVerticalBlank ? 0 : Y - First;
    return STATUS_SUCCESS;
}
