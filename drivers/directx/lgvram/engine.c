/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Bind the LG110 CP and XDMA queue to translated PCI resources and WDM DMA
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#include "engine.h"

static NTSTATUS NTAPI
LgReadBar(PVOID Context, ULONG Offset, PULONG Value)
{
    if ((Offset & 3) || Offset >= 256)
        return STATUS_INVALID_PARAMETER;
    *Value = READ_REGISTER_ULONG((PULONG)((PUCHAR)Context + Offset));
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
LgWriteBar(PVOID Context, ULONG Offset, ULONG Value)
{
    if ((Offset & 3) || Offset >= 256)
        return STATUS_INVALID_PARAMETER;
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)Context + Offset), Value);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
LgDelay(PVOID Context, ULONG Microseconds)
{
    LARGE_INTEGER Delay;
    UNREFERENCED_PARAMETER(Context);
    if (Microseconds <= 100)
    {
        KeStallExecutionProcessor(Microseconds);
        return STATUS_SUCCESS;
    }
    Delay.QuadPart = -10LL * Microseconds;
    return KeDelayExecutionThread(KernelMode, FALSE, &Delay);
}

VOID
LgReleaseEngine(LG_ENGINE *Engine)
{
    PDMA_ADAPTER Adapter = Engine->Adapter;
    if (Engine->Copy.Queue || Engine->Copy.Mutex)
        return;
    LgReleaseCpFirmware(&Engine->Firmware);
    if (Engine->Common)
        Adapter->DmaOperations->FreeCommonBuffer(Adapter, Engine->CommonBytes, Engine->Logical,
                                                  Engine->Common, FALSE);
    if (Adapter)
        Adapter->DmaOperations->PutDmaAdapter(Adapter);
    if (Engine->Vram)
        MmUnmapIoSpace((PVOID)Engine->Vram, LG_LOCAL_BYTES);
    if (Engine->Io.Context)
        MmUnmapIoSpace(Engine->Io.Context, (SIZE_T)Engine->Io.Mapping.Length);
    RtlZeroMemory(Engine, sizeof(*Engine));
}

static ULONG
LgEngineSetting(PDEVICE_OBJECT Pdo, PCWSTR ValueName, ULONG DefaultValue)
{
    ULONG Buffer[(FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) / sizeof(ULONG)) + 1];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PKEY_VALUE_PARTIAL_INFORMATION)Buffer;
    UNICODE_STRING Name;
    HANDLE Key;
    ULONG Bytes;
    NTSTATUS Status;

    RtlInitUnicodeString(&Name, ValueName);
    Status = IoOpenDeviceRegistryKey(Pdo, PLUGPLAY_REGKEY_DEVICE, KEY_QUERY_VALUE, &Key);
    if (Status != STATUS_SUCCESS)
        return DefaultValue;
    Status = ZwQueryValueKey(Key, &Name, KeyValuePartialInformation, Info, sizeof(Buffer), &Bytes);
    ZwClose(Key);
    if (Status != STATUS_SUCCESS || Bytes != sizeof(Buffer) || Info->Type != REG_DWORD ||
        Info->DataLength != sizeof(ULONG))
        return DefaultValue;
    return *(PULONG)Info->Data;
}

static NTSTATUS
LgMapEngine(LG_ENGINE *Engine, PDEVICE_OBJECT Pdo, const LG110_RESOURCES *Resources,
            const LG110_RANGE *Gop, const LG110_RANGE *Cursor)
{
    DEVICE_DESCRIPTION Description = {0};
    PDMA_ADAPTER Adapter;
    ULONG Registers;
    NTSTATUS Status;

    Status = Lg110FindVram(Resources, Gop, Cursor, 1, LG_LOCAL_BYTES, LG_PAGE, &Engine->Local);
    if (Status != STATUS_SUCCESS)
        return Status;
    Engine->Config.Gop = *Gop;
    Engine->Cursor = *Cursor;
    Engine->Io.Mapping = Resources->Bar0;
    Engine->Io.Context = MmMapIoSpace(Resources->Bar0.Base, (SIZE_T)Resources->Bar0.Length, MmNonCached);
    if (!Engine->Io.Context)
        return STATUS_INSUFFICIENT_RESOURCES;
    Engine->Vram = MmMapIoSpace(Engine->Local.Cpu.Base, LG_LOCAL_BYTES, MmNonCached);
    if (!Engine->Vram)
        return STATUS_INSUFFICIENT_RESOURCES;
    Description.Version = DEVICE_DESCRIPTION_VERSION2;
    Description.Master = TRUE;
    Description.ScatterGather = TRUE;
    Description.Dma32BitAddresses = TRUE;
    Description.InterfaceType = PCIBus;
    Engine->CommonBytes = (Engine->VerifyGraphics || Engine->Config.GpuPageBytes == LG_PAGE_4K) ?
                          LG_DRAW_BYTES : LG_COMMON_BYTES;
    Description.MaximumLength = Engine->CommonBytes;
    Engine->Adapter = Adapter = IoGetDmaAdapter(Pdo, &Description, &Registers);
    if (!Adapter)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (!Adapter->DmaOperations->AllocateCommonBuffer || !Adapter->DmaOperations->FreeCommonBuffer)
        return STATUS_NOT_SUPPORTED;
    Engine->Common = Adapter->DmaOperations->AllocateCommonBuffer(Adapter, Engine->CommonBytes,
                                                                 &Engine->Logical, FALSE);
    if (!Engine->Common)
        return STATUS_INSUFFICIENT_RESOURCES;
    Engine->Io.Read32 = LgReadBar;
    Engine->Io.Write32 = LgWriteBar;
    Engine->Io.DelayUs = LgDelay;
    Engine->Io.PowerState = PowerDeviceD0;
    Engine->Io.ExclusiveColdStart = TRUE;
    return STATUS_SUCCESS;
}

NTSTATUS
LgStartEngine(LG_ENGINE *Engine, PDEVICE_OBJECT Pdo, const LG110_RESOURCES *Resources,
              const LG110_RANGE *Gop, const LG110_RANGE *Cursor, const LG110_ENGINE_REQUEST *Request)
{
    LGVRAM_CP_FIRMWARE Firmware = {0};
    PULONGLONG Staging;
    ULONG PageBytes, StagingBytes;
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Engine->Attempted)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Request->Context || !Request->Blank || !Request->Restore || !LgPaired(Pdo, Request->DisplayPdo))
        return STATUS_INVALID_PARAMETER;
    PageBytes = LgEngineSetting(Pdo, L"GpuPageBytes", LG_PAGE);
    if (PageBytes != LG_PAGE && PageBytes != LG_PAGE_4K)
        return STATUS_INVALID_PARAMETER;
    StagingBytes = PageBytes == LG_PAGE_4K ? LG110_MMU_VRAM_BYTES_4K : LG110_MMU_VRAM_BYTES_16K;
    Status = LgLoadCpFirmware(&Firmware);
    if (Status != STATUS_SUCCESS)
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "lgvram: lg100_cp.bin load failed %08x\n", (unsigned)Status);
        return Status;
    }
    Staging = ExAllocatePool2(POOL_FLAG_NON_PAGED, StagingBytes, 'tGgL');
    if (!Staging)
        Status = STATUS_INSUFFICIENT_RESOURCES;
    else
    {
        Engine->Config.GpuPageBytes = PageBytes;
        Engine->VerifyGraphics = LgEngineSetting(Pdo, L"VerifyGraphics", 0) == 1;
        Engine->VerifyInverseBlend = LgEngineSetting(Pdo, L"VerifyInverseBlend", 0) == 1;
        Status = LgMapEngine(Engine, Pdo, Resources, Gop, Cursor);
        if (Status == STATUS_SUCCESS)
            Status = LgRunEngine(Engine, Resources, Request, Firmware.Words, Staging, StagingBytes);
        ExFreePoolWithTag(Staging, 'tGgL');
    }
    if (Status == STATUS_SUCCESS && PageBytes == LG_PAGE_4K)
        Engine->Firmware = Firmware;
    else
        LgReleaseCpFirmware(&Firmware);
    if (!Engine->Attempted)
        LgReleaseEngine(Engine);
    return Status == STATUS_SUCCESS || !NT_SUCCESS(Status) ? Status : STATUS_IO_DEVICE_ERROR;
}
