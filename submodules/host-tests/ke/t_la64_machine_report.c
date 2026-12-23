/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Verify LoongArch64 machine architecture reporting and process machine assignment
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <hostcheck.h>

unsigned int HostChecks;
unsigned int HostCheckFailures;

typedef uint8_t BOOLEAN;
typedef uint16_t USHORT;
typedef uint32_t ULONG, *PULONG;
typedef uint64_t ULONGLONG;
typedef int32_t NTSTATUS;
typedef void VOID, *PVOID;
typedef PVOID HANDLE, *PHANDLE;
typedef int KPROCESSOR_MODE;
typedef int SYSTEM_INFORMATION_CLASS;

typedef enum _MODE
{
    KernelMode = 0,
    UserMode = 1
} MODE;

#define TRUE 1
#define FALSE 0

#define _In_
#define _In_reads_bytes_(n)
#define _Out_opt_
#define _Out_writes_bytes_opt_(n)
#define ASSERT assert
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlZeroMemory(Dst, Len) memset((Dst), 0, (Len))
#define RtlCopyMemory(Dst, Src, Len) memcpy((Dst), (Src), (Len))

#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#define STATUS_INVALID_HANDLE ((NTSTATUS)0xC0000008L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023L)
#define NT_SUCCESS(Status) ((Status) >= 0)

#define PROCESS_QUERY_LIMITED_INFORMATION 0x1000

#define IMAGE_FILE_MACHINE_I386 0x014C
#define IMAGE_FILE_MACHINE_AMD64 0x8664
#define IMAGE_FILE_MACHINE_LOONGARCH64 0x6264
#define IMAGE_FILE_MACHINE_NATIVE IMAGE_FILE_MACHINE_LOONGARCH64

#define SystemSupportedProcessorArchitectures 181
#define SystemSupportedProcessorArchitectures2 230

typedef struct _SYSTEM_SUPPORTED_PROCESSOR_ARCHITECTURES_INFORMATION
{
    ULONG Machine : 16;
    ULONG KernelMode : 1;
    ULONG UserMode : 1;
    ULONG Native : 1;
    ULONG Process : 1;
    ULONG WoW64Container : 1;
    ULONG ReservedZero0 : 11;
} SYSTEM_SUPPORTED_PROCESSOR_ARCHITECTURES_INFORMATION, *PSYSTEM_SUPPORTED_PROCESSOR_ARCHITECTURES_INFORMATION;

_Static_assert(sizeof(SYSTEM_SUPPORTED_PROCESSOR_ARCHITECTURES_INFORMATION) == 4,
               "Architecture entry must be 4 bytes");
_Static_assert(sizeof(PVOID) == sizeof(ULONGLONG),
               "Host test must run in 64-bit mode to match LoongArch64 pointer width");

typedef struct _EPROCESS
{
    USHORT Machine;
} EPROCESS, *PEPROCESS;

static PVOID PsProcessType = (PVOID)0x1;
static EPROCESS FakeNativeProcess = { IMAGE_FILE_MACHINE_LOONGARCH64 };
static EPROCESS FakeI386Process = { IMAGE_FILE_MACHINE_I386 };
static EPROCESS FakeAmd64Process = { IMAGE_FILE_MACHINE_AMD64 };
static int ActiveProcessRefs = 0;

static
NTSTATUS
ObReferenceObjectByHandle(
    _In_ HANDLE Handle,
    _In_ ULONG DesiredAccess,
    _In_ PVOID ObjectType,
    _In_ KPROCESSOR_MODE AccessMode,
    _Out_opt_ PVOID *Object,
    _Out_opt_ PVOID HandleInformation)
{
    (void)DesiredAccess;
    (void)ObjectType;
    (void)AccessMode;
    (void)HandleInformation;

    if (Handle == (HANDLE)0x100)
    {
        *Object = &FakeNativeProcess;
        ActiveProcessRefs++;
        return STATUS_SUCCESS;
    }
    if (Handle == (HANDLE)0x200)
    {
        *Object = &FakeI386Process;
        ActiveProcessRefs++;
        return STATUS_SUCCESS;
    }
    if (Handle == (HANDLE)0x300)
    {
        *Object = &FakeAmd64Process;
        ActiveProcessRefs++;
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_HANDLE;
}

static
VOID
ObDereferenceObject(
    _In_ PVOID Object)
{
    (void)Object;
    ActiveProcessRefs--;
}

static
USHORT
PsWow64GetProcessMachine(
    _In_ PEPROCESS Process)
{
    return Process->Machine;
}

static
VOID
ProbeForWriteUlong(
    _In_ PULONG Address)
{
    (void)Address;
}

static
VOID
ProbeForWrite(
    _In_ PVOID Address,
    _In_ size_t Length,
    _In_ ULONG Alignment)
{
    (void)Address;
    (void)Length;
    (void)Alignment;
}

#define _SEH2_TRY
#define _SEH2_EXCEPT(Filter) if (0)
#define _SEH2_YIELD(Stmt) Stmt
#define _SEH2_GetExceptionCode() STATUS_INVALID_PARAMETER
#define _SEH2_END

#include "la64_machine_report_ke.h"
#include "la64_machine_report_sysinfo.h"

static
BOOLEAN
HasMachineEntry(
    _In_ const SYSTEM_SUPPORTED_PROCESSOR_ARCHITECTURES_INFORMATION *Entries,
    _In_ ULONG EntryCount,
    _In_ USHORT Machine)
{
    ULONG Index;

    for (Index = 0; Index < EntryCount; Index++)
    {
        if (Entries[Index].Machine == Machine)
            return TRUE;
    }
    return FALSE;
}

static
VOID
CheckSupportedArchQuery(
    _In_ SYSTEM_INFORMATION_CLASS InfoClass,
    _In_ HANDLE ProcessHandle,
    _In_ ULONG ExpectedNativeProcessBit,
    _In_ ULONG ExpectedI386ProcessBit)
{
    SYSTEM_SUPPORTED_PROCESSOR_ARCHITECTURES_INFORMATION Entries[4];
    ULONG ResultLength = 0xDEADBEEFu;
    NTSTATUS Status;
    const ULONG ExpectedSize = 3 * sizeof(Entries[0]);

    Status = ExpQuerySupportedProcessorArchitectures(InfoClass,
                                                     (PVOID)&ProcessHandle,
                                                     sizeof(ProcessHandle),
                                                     NULL,
                                                     0,
                                                     &ResultLength,
                                                     KernelMode);
    HOST_CHECK(Status == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(ResultLength == ExpectedSize);

    ResultLength = 0;
    Status = ExpQuerySupportedProcessorArchitectures(InfoClass,
                                                     (PVOID)&ProcessHandle,
                                                     sizeof(ProcessHandle),
                                                     Entries,
                                                     ExpectedSize - sizeof(Entries[0]),
                                                     &ResultLength,
                                                     KernelMode);
    HOST_CHECK(Status == STATUS_BUFFER_TOO_SMALL);
    HOST_CHECK(ResultLength == ExpectedSize);

    memset(Entries, 0xAA, sizeof(Entries));
    ResultLength = 0;
    Status = ExpQuerySupportedProcessorArchitectures(InfoClass,
                                                     (PVOID)&ProcessHandle,
                                                     sizeof(ProcessHandle),
                                                     Entries,
                                                     sizeof(Entries),
                                                     &ResultLength,
                                                     KernelMode);
    HOST_CHECK(Status == STATUS_SUCCESS);
    HOST_CHECK(ResultLength == ExpectedSize);

    HOST_CHECK(Entries[0].Machine == IMAGE_FILE_MACHINE_LOONGARCH64);
    HOST_CHECK(Entries[0].KernelMode == 1);
    HOST_CHECK(Entries[0].UserMode == 1);
    HOST_CHECK(Entries[0].Native == 1);
    HOST_CHECK(Entries[0].WoW64Container == 0);
    HOST_CHECK(Entries[0].Process == ExpectedNativeProcessBit);

    HOST_CHECK(Entries[1].Machine == IMAGE_FILE_MACHINE_I386);
    HOST_CHECK(Entries[1].KernelMode == 0);
    HOST_CHECK(Entries[1].UserMode == 1);
    HOST_CHECK(Entries[1].Native == 0);
    HOST_CHECK(Entries[1].WoW64Container == 1);
    HOST_CHECK(Entries[1].Process == ExpectedI386ProcessBit);

    HOST_CHECK(Entries[2].Machine == 0);
    HOST_CHECK(Entries[2].KernelMode == 0);
    HOST_CHECK(Entries[2].UserMode == 0);
    HOST_CHECK(Entries[2].Native == 0);
    HOST_CHECK(Entries[2].Process == 0);
    HOST_CHECK(Entries[2].WoW64Container == 0);
    HOST_CHECK(!HasMachineEntry(Entries, ResultLength / sizeof(Entries[0]), IMAGE_FILE_MACHINE_AMD64));
}

static
USHORT
TestPsAssignProcessMachine(
    _In_ USHORT SectionMachine,
    _In_ NTSTATUS QueryStatus)
{
    EPROCESS ProcessObj;
    PEPROCESS Process = &ProcessObj;
    typedef struct _SECTION_IMAGE_INFORMATION
    {
        USHORT Machine;
    } SECTION_IMAGE_INFORMATION;
    NTSTATUS Status;
    USHORT FakeSection = SectionMachine;
    PVOID Section = &FakeSection;
    (void)Section;

    Process->Machine = IMAGE_FILE_MACHINE_NATIVE;
#define MmGetSectionImageInformation(Sec, Info) \
    ((Info)->Machine = *(const USHORT *)(Sec), (QueryStatus))
    {
#include "la64_machine_report_ps.h"
        }
    }
#undef MmGetSectionImageInformation
    return Process->Machine;
}

int
main(void)
{
    SYSTEM_SUPPORTED_PROCESSOR_ARCHITECTURES_INFORMATION Entries[4];
    HANDLE BadHandle = (HANDLE)0x999;
    ULONG ResultLength = 0;
    NTSTATUS Status;

    HOST_CHECK(KI_EMULATED_USER_MACHINE == 0);

    HOST_CHECK(TestPsAssignProcessMachine(IMAGE_FILE_MACHINE_LOONGARCH64, STATUS_SUCCESS) == IMAGE_FILE_MACHINE_LOONGARCH64);
    HOST_CHECK(TestPsAssignProcessMachine(IMAGE_FILE_MACHINE_AMD64, STATUS_SUCCESS) == IMAGE_FILE_MACHINE_LOONGARCH64);
    HOST_CHECK(TestPsAssignProcessMachine(IMAGE_FILE_MACHINE_I386, STATUS_SUCCESS) == IMAGE_FILE_MACHINE_LOONGARCH64);
    HOST_CHECK(TestPsAssignProcessMachine(IMAGE_FILE_MACHINE_AMD64, STATUS_INVALID_PARAMETER) == IMAGE_FILE_MACHINE_LOONGARCH64);

    CheckSupportedArchQuery(SystemSupportedProcessorArchitectures, NULL, 0, 0);
    CheckSupportedArchQuery(SystemSupportedProcessorArchitectures2, NULL, 0, 0);

    CheckSupportedArchQuery(SystemSupportedProcessorArchitectures, (HANDLE)0x100, 1, 0);
    CheckSupportedArchQuery(SystemSupportedProcessorArchitectures2, (HANDLE)0x100, 1, 0);

    CheckSupportedArchQuery(SystemSupportedProcessorArchitectures, (HANDLE)0x200, 0, 1);
    CheckSupportedArchQuery(SystemSupportedProcessorArchitectures2, (HANDLE)0x200, 0, 1);

    CheckSupportedArchQuery(SystemSupportedProcessorArchitectures, (HANDLE)0x300, 0, 0);
    CheckSupportedArchQuery(SystemSupportedProcessorArchitectures2, (HANDLE)0x300, 0, 0);

    Status = ExpQuerySupportedProcessorArchitectures(SystemSupportedProcessorArchitectures2,
                                                     NULL,
                                                     sizeof(HANDLE),
                                                     Entries,
                                                     sizeof(Entries),
                                                     &ResultLength,
                                                     KernelMode);
    HOST_CHECK(Status == STATUS_INVALID_PARAMETER);

    Status = ExpQuerySupportedProcessorArchitectures(SystemSupportedProcessorArchitectures2,
                                                     (PVOID)&BadHandle,
                                                     sizeof(HANDLE) - 1,
                                                     Entries,
                                                     sizeof(Entries),
                                                     &ResultLength,
                                                     KernelMode);
    HOST_CHECK(Status == STATUS_INVALID_PARAMETER);

    Status = ExpQuerySupportedProcessorArchitectures(SystemSupportedProcessorArchitectures2,
                                                     (PVOID)&BadHandle,
                                                     sizeof(BadHandle),
                                                     Entries,
                                                     sizeof(Entries),
                                                     &ResultLength,
                                                     KernelMode);
    HOST_CHECK(Status == STATUS_INVALID_HANDLE);
    HOST_CHECK(ActiveProcessRefs == 0);

    return HOST_CHECK_DONE();
}
