/*
 * PROJECT:     LiberNT LG110 VRAM tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Check CP file access, validation and ownership with optional production input
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "../firmware.h"
#include <hostrt.h>

static UCHAR Image[LG110_CP_BYTES];
static LONGLONG FileBytes = sizeof(Image);
static ULONG ReadBytes = sizeof(Image);
static NTSTATUS OpenStatus, QueryStatus, ReadStatus, CloseStatus;
static ULONG Opens, Closes, Reads;
static LGVRAM_CP_FIRMWARE Firmware;

NTSTATUS NTAPI
ZwOpenFile(PHANDLE File, ACCESS_MASK Access, POBJECT_ATTRIBUTES Attributes,
           PIO_STATUS_BLOCK Result, ULONG Share, ULONG Options)
{
    static const WCHAR Path[] = L"\\SystemRoot\\System32\\drivers\\loonggpu\\lg100_cp.bin";
    const ULONG Flags = OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE;

    HOST_CHECK(KeGetCurrentIrql() == PASSIVE_LEVEL && Opens == Closes);
    HOST_CHECK((Attributes->Attributes & Flags) == Flags && !Attributes->RootDirectory);
    HOST_CHECK(Attributes->ObjectName->Length == sizeof(Path) - sizeof(WCHAR) &&
               !memcmp(Attributes->ObjectName->Buffer, Path, sizeof(Path)));
    HOST_CHECK(Access == (FILE_READ_DATA | SYNCHRONIZE) && Share == FILE_SHARE_READ);
    HOST_CHECK((Options & FILE_SYNCHRONOUS_IO_NONALERT) && (Options & FILE_NON_DIRECTORY_FILE));
    HOST_CHECK(Options & FILE_OPEN_REPARSE_POINT);
    if (OpenStatus == STATUS_SUCCESS)
    {
        *File = Image;
        ++Opens;
    }
    Result->Status = OpenStatus;
    return OpenStatus;
}

NTSTATUS NTAPI
ZwQueryInformationFile(HANDLE File, PIO_STATUS_BLOCK Result, PVOID Buffer,
                       ULONG Length, FILE_INFORMATION_CLASS Class)
{
    PFILE_STANDARD_INFORMATION Info = Buffer;

    HOST_CHECK(File == Image && Class == FileStandardInformation && Length == sizeof(*Info));
    RtlZeroMemory(Info, sizeof(*Info));
    Info->EndOfFile.QuadPart = FileBytes;
    Result->Information = sizeof(*Info);
    Result->Status = QueryStatus;
    return QueryStatus;
}

NTSTATUS NTAPI
ZwReadFile(HANDLE File, HANDLE Event, PIO_APC_ROUTINE Apc, PVOID Context, PIO_STATUS_BLOCK Result,
           PVOID Buffer, ULONG Length, PLARGE_INTEGER Offset, PULONG Key)
{
    HOST_CHECK(File == Image && !Event && !Apc && !Context && !Key);
    HOST_CHECK(Length == sizeof(Image) && Offset && !Offset->QuadPart);
    ++Reads;
    memcpy(Buffer, Image, ReadBytes);
    Result->Information = ReadBytes;
    Result->Status = ReadStatus;
    return ReadStatus;
}

NTSTATUS NTAPI
ZwClose(HANDLE File)
{
    HOST_CHECK(File == Image && Opens == Closes + 1);
    ++Closes;
    return CloseStatus;
}

static VOID
ExpectFailure(NTSTATUS Expected)
{
    HOST_CHECK(LgLoadCpFirmware(&Firmware) == Expected);
    HOST_CHECK(!Firmware.Words && !Firmware.WordCount);
    HOST_CHECK(Opens == Closes && HostPoolAllocations == HostPoolFrees);
}

int main(int Argc, char **Argv)
{
    const char *Path = Argc == 2 ? Argv[1] : getenv("LG110_CP_IMAGE");

    HOST_CHECK(LgLoadCpFirmware(NULL) == STATUS_INVALID_PARAMETER);
    HostIrql = APC_LEVEL;
    ExpectFailure(STATUS_INVALID_DEVICE_STATE);
    HostIrql = PASSIVE_LEVEL;
    HOST_CHECK(!Opens);
    OpenStatus = STATUS_OBJECT_NAME_NOT_FOUND;
    ExpectFailure(OpenStatus);
    OpenStatus = STATUS_SUCCESS;
    QueryStatus = STATUS_ACCESS_DENIED;
    ExpectFailure(QueryStatus);
    QueryStatus = STATUS_SUCCESS;
    FileBytes = sizeof(Image) - 1;
    ExpectFailure(STATUS_INVALID_IMAGE_FORMAT);
    FileBytes = sizeof(Image) + 1;
    ExpectFailure(STATUS_INVALID_IMAGE_FORMAT);
    FileBytes = (1LL << 32) + sizeof(Image);
    ExpectFailure(STATUS_INVALID_IMAGE_FORMAT);
    FileBytes = sizeof(Image);
    HostPoolFailAfter = 0;
    ExpectFailure(STATUS_INSUFFICIENT_RESOURCES);
    HOST_CHECK(!Reads);
    ReadStatus = STATUS_IO_DEVICE_ERROR;
    ExpectFailure(ReadStatus);
    ReadStatus = STATUS_SUCCESS;
    --ReadBytes;
    ExpectFailure(STATUS_INVALID_IMAGE_FORMAT);
    ++ReadBytes;
    CloseStatus = STATUS_UNSUCCESSFUL;
    ExpectFailure(CloseStatus);
    CloseStatus = STATUS_SUCCESS;
    ExpectFailure(STATUS_INVALID_IMAGE_HASH);

    if (Path)
    {
        FILE *Input = fopen(Path, "rb");
        PULONG Words;

        if (!Input || fread(Image, 1, sizeof(Image), Input) != sizeof(Image) ||
            fgetc(Input) != EOF || ferror(Input))
            HostFail("Expected a %u-byte CP image at %s", LG110_CP_BYTES, Path);
        fclose(Input);
        HOST_CHECK(LgLoadCpFirmware(&Firmware) == STATUS_SUCCESS);
        Words = Firmware.Words;
        HOST_CHECK(Words && Firmware.WordCount == LG110_CP_WORDS && !memcmp(Words, Image, sizeof(Image)));
        HOST_CHECK(LgLoadCpFirmware(&Firmware) == STATUS_DEVICE_BUSY && Firmware.Words == Words);
        LgReleaseCpFirmware(&Firmware);
        HOST_CHECK(!Firmware.Words && !Firmware.WordCount);
        Image[sizeof(Image) - 1] ^= 1;
        ExpectFailure(STATUS_INVALID_IMAGE_HASH);
    }
    LgReleaseCpFirmware(&Firmware);
    HOST_CHECK(Opens == Closes && HostPoolAllocations == HostPoolFrees);
    return HOST_CHECK_DONE();
}
