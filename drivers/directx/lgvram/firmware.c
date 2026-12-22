/*
 * PROJECT:     LiberNT LG110 VRAM
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Read and authenticate the LG100 command processor image for the LG110 GPU
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "firmware.h"

#define LGVRAM_CP_TAG 'pCgL'

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
LgReadCpFirmware(HANDLE File, PULONG *Words)
{
    FILE_STANDARD_INFORMATION Info;
    LARGE_INTEGER Offset;
    IO_STATUS_BLOCK Result = {0};
    NTSTATUS Status;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ASSERT(Words != NULL);
    ASSERT(*Words == NULL);
    Status = ZwQueryInformationFile(File, &Result, &Info, sizeof(Info), FileStandardInformation);
    if (Status != STATUS_SUCCESS)
        return Status;
    if (Result.Information != sizeof(Info) || Info.Directory || Info.EndOfFile.QuadPart != LG110_CP_BYTES)
        return STATUS_INVALID_IMAGE_FORMAT;

    *Words = ExAllocatePool2(POOL_FLAG_NON_PAGED, LG110_CP_BYTES, LGVRAM_CP_TAG);
    if (!*Words)
        return STATUS_INSUFFICIENT_RESOURCES;

    Offset.QuadPart = 0;
    Status = ZwReadFile(File, NULL, NULL, NULL, &Result, *Words, LG110_CP_BYTES, &Offset, NULL);
    if (Status != STATUS_SUCCESS)
        return Status;
    if (Result.Information != LG110_CP_BYTES)
        return STATUS_INVALID_IMAGE_FORMAT;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
LgLoadCpFirmware(PLGVRAM_CP_FIRMWARE Firmware)
{
    UNICODE_STRING Path = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\drivers\\loonggpu\\lg100_cp.bin");
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Result = {0};
    HANDLE File;
    PULONG Words = NULL;
    ULONG Count;
    NTSTATUS Status, CloseStatus;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || KeAreAllApcsDisabled())
        return STATUS_INVALID_DEVICE_STATE;
    if (!Firmware)
        return STATUS_INVALID_PARAMETER;
    if (Firmware->Words || Firmware->WordCount)
        return STATUS_DEVICE_BUSY;

    InitializeObjectAttributes(&Attributes, &Path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = ZwOpenFile(&File, FILE_READ_DATA | SYNCHRONIZE, &Attributes, &Result, FILE_SHARE_READ,
                        FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_REPARSE_POINT);
    if (Status != STATUS_SUCCESS)
        return NT_SUCCESS(Status) ? STATUS_IO_DEVICE_ERROR : Status;

    Status = LgReadCpFirmware(File, &Words);
    CloseStatus = ZwClose(File);
    if (Status == STATUS_SUCCESS)
        Status = CloseStatus;
    if (Status == STATUS_SUCCESS)
        Status = Lg110PrepareCp((const UCHAR *)Words, LG110_CP_BYTES, Words, LG110_CP_WORDS, &Count);
    if (Status != STATUS_SUCCESS)
    {
        if (Words)
            ExFreePoolWithTag(Words, LGVRAM_CP_TAG);
        return NT_SUCCESS(Status) ? STATUS_IO_DEVICE_ERROR : Status;
    }

    ASSERT(Words != NULL);
    ASSERT(Count == LG110_CP_WORDS);
    Firmware->Words = Words;
    Firmware->WordCount = Count;
    return STATUS_SUCCESS;
}

_IRQL_requires_max_(DISPATCH_LEVEL)
VOID
LgReleaseCpFirmware(PLGVRAM_CP_FIRMWARE Firmware)
{
    ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    ASSERT(Firmware != NULL);
    if (Firmware->Words)
    {
        ASSERT(Firmware->WordCount == LG110_CP_WORDS);
        ExFreePoolWithTag(Firmware->Words, LGVRAM_CP_TAG);
        Firmware->Words = NULL;
        Firmware->WordCount = 0;
    }
}
