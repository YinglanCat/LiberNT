/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Verify LoongArch64 LS7A PCI BAR intersection-capacity selection, MemoryLarge decoding, and translation
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <hostcheck.h>

unsigned int HostChecks;
unsigned int HostCheckFailures;

typedef uint8_t BOOLEAN;
typedef uint8_t UCHAR;
typedef uint16_t USHORT;
typedef uint32_t ULONG;
typedef uint64_t ULONG64;
typedef int64_t LONGLONG;
typedef int32_t NTSTATUS;
typedef uintptr_t ULONG_PTR;
typedef UCHAR *PUCHAR;
typedef ULONG *PULONG;
typedef ULONG64 *PULONG64;
typedef ULONG_PTR KSPIN_LOCK;
typedef void VOID;

typedef union _LARGE_INTEGER
{
    LONGLONG QuadPart;
} PHYSICAL_ADDRESS, *PPHYSICAL_ADDRESS;

typedef enum _INTERFACE_TYPE
{
    Internal = 0,
    PCIBus = 5
} INTERFACE_TYPE;

#define TRUE 1
#define FALSE 0
#define NTAPI
#define _In_
#define _Inout_
#define _Out_
#define MAXULONGLONG 0xFFFFFFFFFFFFFFFFULL
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define FIELD_OFFSET(Type, Field) ((ULONG)offsetof(Type, Field))

#define CmResourceTypePort        1
#define CmResourceTypeMemory      3
#define CmResourceTypeMemoryLarge 7

#define CM_RESOURCE_MEMORY_LARGE_40 0x0200u
#define CM_RESOURCE_MEMORY_LARGE_48 0x0400u
#define CM_RESOURCE_MEMORY_LARGE_64 0x0800u

typedef struct _IO_RESOURCE_DESCRIPTOR
{
    UCHAR Option;
    UCHAR Type;
    UCHAR ShareDisposition;
    UCHAR Spare1;
    USHORT Flags;
    USHORT Spare2;
    union
    {
        struct
        {
            ULONG Length;
            ULONG Alignment;
            PHYSICAL_ADDRESS MinimumAddress;
            PHYSICAL_ADDRESS MaximumAddress;
        } Memory;
        struct
        {
            ULONG Length40;
            ULONG Alignment40;
            PHYSICAL_ADDRESS MinimumAddress;
            PHYSICAL_ADDRESS MaximumAddress;
        } Memory40;
        struct
        {
            ULONG Length48;
            ULONG Alignment48;
            PHYSICAL_ADDRESS MinimumAddress;
            PHYSICAL_ADDRESS MaximumAddress;
        } Memory48;
        struct
        {
            ULONG Length64;
            ULONG Alignment64;
            PHYSICAL_ADDRESS MinimumAddress;
            PHYSICAL_ADDRESS MaximumAddress;
        } Memory64;
        struct
        {
            ULONG Length;
            ULONG Alignment;
            PHYSICAL_ADDRESS MinimumAddress;
            PHYSICAL_ADDRESS MaximumAddress;
        } Port;
    } u;
} IO_RESOURCE_DESCRIPTOR, *PIO_RESOURCE_DESCRIPTOR;

typedef struct _IO_RESOURCE_LIST
{
    USHORT Version;
    USHORT Revision;
    ULONG Count;
    IO_RESOURCE_DESCRIPTOR Descriptors[10];
} IO_RESOURCE_LIST, *PIO_RESOURCE_LIST;

typedef struct _IO_RESOURCE_REQUIREMENTS_LIST
{
    ULONG ListSize;
    INTERFACE_TYPE InterfaceType;
    ULONG BusNumber;
    ULONG SlotNumber;
    ULONG Reserved[3];
    ULONG AlternativeLists;
    IO_RESOURCE_LIST List[1];
} IO_RESOURCE_REQUIREMENTS_LIST, *PIO_RESOURCE_REQUIREMENTS_LIST;

typedef struct _HALP_LA64_PLATFORM
{
    ULONG64 PciHighMemoryBase;
    ULONG64 PciHighMemoryLength;
} HALP_LA64_PLATFORM;

static HALP_LA64_PLATFORM HalpLa64Platform;
static ULONG64 HalpLa64PhysicalLimit = 0x0001000000000000ULL;

#include "la64_pci_window_extracted.h"

static VOID SetupQa612n0Host(VOID)
{
    memset(&HalpLa64PciHost, 0, sizeof(HalpLa64PciHost));
    memset(&HalpLa64Platform, 0, sizeof(HalpLa64Platform));
    HalpLa64PciHost.Present = TRUE;
    HalpLa64PciHost.Cfg1 = TRUE;
    HalpLa64PciHost.EcamBase = 0x00000EFE00000000ULL;
    HalpLa64PciHost.FirstBus = 0;
    HalpLa64PciHost.LastBus = 255;
    HalpLa64PciHost.Segment = 0;
    HalpLa64PciHost.MemoryBase = 0x30000000ULL;
    HalpLa64PciHost.MemorySize = 0x50000000ULL;
    HalpLa64PciHost.IoBase = 0x4000ULL;
    HalpLa64PciHost.IoSize = 0xC000ULL;
    HalpLa64PciHost.IoMapping = 0x00000EFDFC000000ULL;
    HalpLa64Platform.PciHighMemoryBase = 0x0000004800000000ULL;
    HalpLa64Platform.PciHighMemoryLength = 0x000000B500000000ULL;
}

int main(void)
{
    PHYSICAL_ADDRESS In, Out;
    ULONG Space;
    IO_RESOURCE_REQUIREMENTS_LIST Req;
    PIO_RESOURCE_REQUIREMENTS_LIST ListPtr;

    SetupQa612n0Host();

    In.QuadPart = 0x40000000LL;
    Space = 0;
    HOST_CHECK(HalTranslateBusAddress(PCIBus, 0, In, &Space, &Out) == TRUE);
    HOST_CHECK((ULONG64)Out.QuadPart == 0x00000E0040000000ULL);

    In.QuadPart = 0x0000004800000000LL;
    Space = 0;
    HOST_CHECK(HalTranslateBusAddress(PCIBus, 0, In, &Space, &Out) == TRUE);
    HOST_CHECK((ULONG64)Out.QuadPart == 0x00000E4800000000ULL);

    In.QuadPart = 0x00000E4800000000LL;
    Space = 0;
    HOST_CHECK(HalTranslateBusAddress(PCIBus, 0, In, &Space, &Out) == TRUE);
    HOST_CHECK((ULONG64)Out.QuadPart == 0x00000E4800000000ULL);

    In.QuadPart = 0x00000E0040000000LL;
    Space = 0;
    HOST_CHECK(HalTranslateBusAddress(PCIBus, 0, In, &Space, &Out) == TRUE);
    HOST_CHECK((ULONG64)Out.QuadPart == 0x00000E0040000000ULL);

    In.QuadPart = 0x00000E0020000000LL;
    Space = 0;
    HOST_CHECK(HalTranslateBusAddress(PCIBus, 0, In, &Space, &Out) == FALSE);

    In.QuadPart = 0x0000FE4800000000LL;
    Space = 0;
    HOST_CHECK(HalTranslateBusAddress(PCIBus, 0, In, &Space, &Out) == FALSE);

    memset(&Req, 0, sizeof(Req));
    Req.ListSize = (ULONG)(FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List[0]) +
                           FIELD_OFFSET(IO_RESOURCE_LIST, Descriptors[0]) +
                           10 * sizeof(IO_RESOURCE_DESCRIPTOR));
    Req.InterfaceType = PCIBus;
    Req.AlternativeLists = 1;
    Req.List[0].Count = 10;

    Req.List[0].Descriptors[0].Type = CmResourceTypeMemory;
    Req.List[0].Descriptors[0].u.Memory.Length = 0x10000000u;
    Req.List[0].Descriptors[0].u.Memory.Alignment = 0x10000000u;
    Req.List[0].Descriptors[0].u.Memory.MinimumAddress.QuadPart = 0x7F000000LL;
    Req.List[0].Descriptors[0].u.Memory.MaximumAddress.QuadPart = (LONGLONG)MAXULONGLONG;

    Req.List[0].Descriptors[1].Type = CmResourceTypeMemory;
    Req.List[0].Descriptors[1].u.Memory.Length = 0x10000000u;
    Req.List[0].Descriptors[1].u.Memory.Alignment = 0x10000000u;
    Req.List[0].Descriptors[1].u.Memory.MinimumAddress.QuadPart = 0x70000000LL;
    Req.List[0].Descriptors[1].u.Memory.MaximumAddress.QuadPart = (LONGLONG)MAXULONGLONG;

    Req.List[0].Descriptors[2].Type = CmResourceTypeMemory;
    Req.List[0].Descriptors[2].u.Memory.Length = 0x08000000u;
    Req.List[0].Descriptors[2].u.Memory.Alignment = 0x10000000u;
    Req.List[0].Descriptors[2].u.Memory.MinimumAddress.QuadPart = 0x70001000LL;
    Req.List[0].Descriptors[2].u.Memory.MaximumAddress.QuadPart = (LONGLONG)MAXULONGLONG;

    Req.List[0].Descriptors[3].Type = CmResourceTypeMemory;
    Req.List[0].Descriptors[3].u.Memory.Length = 0x80000000u;
    Req.List[0].Descriptors[3].u.Memory.Alignment = 0x80000000u;
    Req.List[0].Descriptors[3].u.Memory.MinimumAddress.QuadPart = 0;
    Req.List[0].Descriptors[3].u.Memory.MaximumAddress.QuadPart = (LONGLONG)MAXULONGLONG;

    Req.List[0].Descriptors[4].Type = CmResourceTypeMemory;
    Req.List[0].Descriptors[4].u.Memory.Length = 0x00100000u;
    Req.List[0].Descriptors[4].u.Memory.Alignment = 0x00100000u;
    Req.List[0].Descriptors[4].u.Memory.MinimumAddress.QuadPart = 0;
    Req.List[0].Descriptors[4].u.Memory.MaximumAddress.QuadPart = 0xFFFFFFFFLL;

    Req.List[0].Descriptors[5].Type = CmResourceTypeMemoryLarge;
    Req.List[0].Descriptors[5].Flags = CM_RESOURCE_MEMORY_LARGE_40;
    Req.List[0].Descriptors[5].u.Memory40.Length40 = 0x02000000u;
    Req.List[0].Descriptors[5].u.Memory40.Alignment40 = 0x00100000u;
    Req.List[0].Descriptors[5].u.Memory40.MinimumAddress.QuadPart = 0;
    Req.List[0].Descriptors[5].u.Memory40.MaximumAddress.QuadPart = (LONGLONG)MAXULONGLONG;

    Req.List[0].Descriptors[6].Type = CmResourceTypeMemoryLarge;
    Req.List[0].Descriptors[6].Flags = CM_RESOURCE_MEMORY_LARGE_48;
    Req.List[0].Descriptors[6].u.Memory48.Length48 = 0x00040000u;
    Req.List[0].Descriptors[6].u.Memory48.Alignment48 = 0x00010000u;
    Req.List[0].Descriptors[6].u.Memory48.MinimumAddress.QuadPart = 0;
    Req.List[0].Descriptors[6].u.Memory48.MaximumAddress.QuadPart = (LONGLONG)MAXULONGLONG;

    Req.List[0].Descriptors[7].Type = CmResourceTypeMemoryLarge;
    Req.List[0].Descriptors[7].Flags = CM_RESOURCE_MEMORY_LARGE_64;
    Req.List[0].Descriptors[7].u.Memory64.Length64 = 0x10u;
    Req.List[0].Descriptors[7].u.Memory64.Alignment64 = 0x1u;
    Req.List[0].Descriptors[7].u.Memory64.MinimumAddress.QuadPart = 0;
    Req.List[0].Descriptors[7].u.Memory64.MaximumAddress.QuadPart = (LONGLONG)MAXULONGLONG;

    Req.List[0].Descriptors[8].Type = CmResourceTypeMemoryLarge;
    Req.List[0].Descriptors[8].Flags = CM_RESOURCE_MEMORY_LARGE_64;
    Req.List[0].Descriptors[8].u.Memory64.Length64 = 0x100u;
    Req.List[0].Descriptors[8].u.Memory64.Alignment64 = 0x1u;
    Req.List[0].Descriptors[8].u.Memory64.MinimumAddress.QuadPart = 0;
    Req.List[0].Descriptors[8].u.Memory64.MaximumAddress.QuadPart = (LONGLONG)MAXULONGLONG;

    Req.List[0].Descriptors[9].Type = CmResourceTypeMemory;
    Req.List[0].Descriptors[9].u.Memory.Length = 0x10000000u;
    Req.List[0].Descriptors[9].u.Memory.Alignment = 0x10000000u;
    Req.List[0].Descriptors[9].u.Memory.MinimumAddress.QuadPart = 0x0000004800000000LL;
    Req.List[0].Descriptors[9].u.Memory.MaximumAddress.QuadPart = 0x00000048FFFFFFFFLL;

    ListPtr = &Req;
    HOST_CHECK(HalAdjustResourceList(&ListPtr) == STATUS_SUCCESS);

    HOST_CHECK((ULONG64)Req.List[0].Descriptors[0].u.Memory.MinimumAddress.QuadPart == 0x0000004800000000ULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[0].u.Memory.MaximumAddress.QuadPart == 0x000000FCFFFFFFFFULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[1].u.Memory.MinimumAddress.QuadPart == 0x70000000ULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[1].u.Memory.MaximumAddress.QuadPart == 0x7FFFFFFFULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[2].u.Memory.MinimumAddress.QuadPart == 0x0000004800000000ULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[2].u.Memory.MaximumAddress.QuadPart == 0x000000FCFFFFFFFFULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[3].u.Memory.MinimumAddress.QuadPart == 0x0000004800000000ULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[3].u.Memory.MaximumAddress.QuadPart == 0x000000FCFFFFFFFFULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[4].u.Memory.MinimumAddress.QuadPart == 0x30000000ULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[4].u.Memory.MaximumAddress.QuadPart == 0x7FFFFFFFULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[5].u.Memory40.MinimumAddress.QuadPart == 0x0000004800000000ULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[5].u.Memory40.MaximumAddress.QuadPart == 0x000000FCFFFFFFFFULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[6].u.Memory48.MinimumAddress.QuadPart == 0x0000004800000000ULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[6].u.Memory48.MaximumAddress.QuadPart == 0x000000FCFFFFFFFFULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[7].u.Memory64.MinimumAddress.QuadPart == 0x0000004800000000ULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[7].u.Memory64.MaximumAddress.QuadPart == 0x000000FCFFFFFFFFULL);
    HOST_CHECK(Req.List[0].Descriptors[8].u.Memory64.MinimumAddress.QuadPart == 0);
    HOST_CHECK(Req.List[0].Descriptors[8].u.Memory64.MaximumAddress.QuadPart == 0);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[9].u.Memory.MinimumAddress.QuadPart == 0x0000004800000000ULL);
    HOST_CHECK((ULONG64)Req.List[0].Descriptors[9].u.Memory.MaximumAddress.QuadPart == 0x00000048FFFFFFFFULL);

    {
        IO_RESOURCE_DESCRIPTOR Desc;

        memset(&Desc, 0, sizeof(Desc));
        Desc.Type = CmResourceTypeMemory;
        Desc.u.Memory.MinimumAddress.QuadPart = 0x1000LL;
        Desc.u.Memory.MaximumAddress.QuadPart = 0xFFFF0000LL;
        HalpLa64ClampToWindow(&Desc, 0, 0, 0);
        HOST_CHECK(Desc.u.Memory.MinimumAddress.QuadPart == 0);
        HOST_CHECK(Desc.u.Memory.MaximumAddress.QuadPart == 0);

        Desc.u.Memory.MinimumAddress.QuadPart = 0;
        Desc.u.Memory.MaximumAddress.QuadPart = (LONGLONG)MAXULONGLONG;
        HalpLa64ClampToWindow(&Desc, 0, 0xFFFFFFFFFFFF0000ULL, 0x20000ULL);
        HOST_CHECK((ULONG64)Desc.u.Memory.MinimumAddress.QuadPart == 0xFFFFFFFFFFFF0000ULL);
        HOST_CHECK((ULONG64)Desc.u.Memory.MaximumAddress.QuadPart == MAXULONGLONG);
    }

    return HOST_CHECK_DONE();
}
