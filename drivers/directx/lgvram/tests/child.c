/*
 * PROJECT:     LiberNT LG110 VRAM tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Exercise the internal render PDO through the WDM dispatch table
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include "../child.h"
#include <wdmguid.h>
#include <hostrt.h>

static DRIVER_OBJECT Driver;
static DEVICE_OBJECT Parent, Physical;
static PLG_CHILD_BUS Bus;
static PDEVICE_OBJECT Child;
static PIRP Request;
static ULONG Invalidations, Queries, References, PowerChanges;
static DEVICE_POWER_STATE Power;
static INTERFACE Provider;
static const GUID TestId = {1};

static ULONG GpuBus = 3, GpuAddress = 6u << 16;
static BOOLEAN ShortAddress;

NTSTATUS NTAPI
IoGetDeviceProperty(PDEVICE_OBJECT Device, DEVICE_REGISTRY_PROPERTY Property, ULONG Bytes, PVOID Data, PULONG Size)
{
    HOST_CHECK(Device == &Physical && Bytes == sizeof(ULONG) && KeGetCurrentIrql() == PASSIVE_LEVEL);
    *Size = sizeof(ULONG);
    if (Property == DevicePropertyBusNumber)
        *(PULONG)Data = GpuBus;
    else if (Property == DevicePropertyAddress)
    {
        *(PULONG)Data = GpuAddress;
        if (ShortAddress)
            *Size = 1;
    }
    else
        return STATUS_NOT_SUPPORTED;
    return STATUS_SUCCESS;
}

VOID NTAPI
IoInvalidateDeviceRelations(PDEVICE_OBJECT Device, DEVICE_RELATION_TYPE Type)
{
    HOST_CHECK(Device == &Physical && Type == BusRelations && Bus);
    HOST_CHECK(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ++Invalidations;
}

POWER_STATE NTAPI
PoSetPowerState(PDEVICE_OBJECT Device, POWER_STATE_TYPE Type, POWER_STATE State)
{
    POWER_STATE Previous;
    HOST_CHECK(Device == Child && Type == DevicePowerState);
    Previous.DeviceState = Power;
    Power = State.DeviceState;
    ++PowerChanges;
    return Previous;
}

static VOID NTAPI
Reference(PVOID Context)
{
    HOST_CHECK(Context == &Parent);
    ++References;
}

static VOID NTAPI
Dereference(PVOID Context)
{
    HOST_CHECK(Context == &Parent && References > 0);
    --References;
}

static NTSTATUS NTAPI
Query(PDEVICE_OBJECT Fdo, PIO_STACK_LOCATION Stack)
{
    PINTERFACE Output = Stack->Parameters.QueryInterface.Interface;

    HOST_CHECK(Fdo == &Parent && Stack->DeviceObject == Child && Bus);
    HOST_CHECK(Stack->Parameters.QueryInterface.InterfaceSpecificData == &Physical);
    HOST_CHECK(KeGetCurrentIrql() == PASSIVE_LEVEL);
    ++Queries;
    if (!IsEqualGUID(Stack->Parameters.QueryInterface.InterfaceType, &TestId))
        return STATUS_NOT_SUPPORTED;
    if (Stack->Parameters.QueryInterface.Size < sizeof(*Output) || Stack->Parameters.QueryInterface.Version != 1)
        return STATUS_INVALID_PARAMETER;
    Output->Size = sizeof(*Output);
    Output->Version = 1;
    Output->Context = Fdo;
    Output->InterfaceReference = Reference;
    Output->InterfaceDereference = Dereference;
    Output->InterfaceReference(Output->Context);
    return STATUS_SUCCESS;
}

static PIO_STACK_LOCATION
Prepare(UCHAR Major, UCHAR Minor)
{
    PIO_STACK_LOCATION Stack;
    IoReuseIrp(Request, STATUS_NOT_SUPPORTED);
    Stack = IoGetNextIrpStackLocation(Request);
    Stack->MajorFunction = Major;
    Stack->MinorFunction = Minor;
    return Stack;
}

static NTSTATUS
Submit(VOID)
{
    ULONG Completed = HostCompletedIrps;
    NTSTATUS Status = IoCallDriver(Child, Request);
    HOST_CHECK(HostCompletedIrps == Completed + 1 && Request->IoStatus.Status == Status);
    return Status;
}

static NTSTATUS
Pnp(UCHAR Minor)
{
    Prepare(IRP_MJ_PNP, Minor);
    return Submit();
}

static NTSTATUS
GetProvider(VOID)
{
    PIO_STACK_LOCATION Stack = Prepare(IRP_MJ_PNP, IRP_MN_QUERY_INTERFACE);
    Stack->Parameters.QueryInterface.InterfaceType = &TestId;
    Stack->Parameters.QueryInterface.Interface = &Provider;
    Stack->Parameters.QueryInterface.InterfaceSpecificData = &Physical;
    Stack->Parameters.QueryInterface.Size = sizeof(Provider);
    Stack->Parameters.QueryInterface.Version = 1;
    return Submit();
}

static PDEVICE_RELATIONS
Relations(NTSTATUS Lower, PDEVICE_RELATIONS Existing, NTSTATUS Expected)
{
    ULONG Completed = HostCompletedIrps;
    Prepare(IRP_MJ_PNP, IRP_MN_QUERY_DEVICE_RELATIONS)->Parameters.QueryDeviceRelations.Type = BusRelations;
    Request->IoStatus.Status = Lower;
    Request->IoStatus.Information = (ULONG_PTR)Existing;
    HOST_CHECK(LgChildBusRelations(Bus, Request) == Expected);
    HOST_CHECK(HostCompletedIrps == Completed);
    return (PDEVICE_RELATIONS)Request->IoStatus.Information;
}

static VOID
FreeRelations(PDEVICE_RELATIONS List)
{
    if (!List)
        return;
    while (List->Count)
        ObDereferenceObject(List->Objects[--List->Count]);
    ExFreePool(List);
    HOST_CHECK(HostObjectReferences == 0);
}

static VOID
CheckEnumeration(VOID)
{
    PDEVICE_RELATIONS List;
    DEVICE_RELATIONS Overflow = {MAXULONG};

    HOST_CHECK(!LgIsChild(&Parent));
    List = ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*List), 'tCgL');
    List->Count = 1;
    List->Objects[0] = &Physical;
    ObReferenceObject(&Physical);
    HOST_CHECK(Relations(STATUS_SUCCESS, List, STATUS_SUCCESS) == List && HostObjectReferences == 1);
    FreeRelations(List);
    List = Relations(STATUS_NOT_SUPPORTED, NULL, STATUS_SUCCESS);
    HOST_CHECK(List && List->Count == 0);
    FreeRelations(List);
    ShortAddress = TRUE;
    HOST_CHECK(LgPublishChild(&Bus, &Parent, &Physical, Query) == STATUS_DEVICE_NOT_READY);
    ShortAddress = FALSE;
    GpuAddress = 0x60001;
    HOST_CHECK(LgPublishChild(&Bus, &Parent, &Physical, Query) == STATUS_DEVICE_NOT_READY);
    GpuAddress = 0x200000;
    HOST_CHECK(LgPublishChild(&Bus, &Parent, &Physical, Query) == STATUS_DEVICE_NOT_READY);
    GpuAddress = 0x60000;
    GpuBus = MAXULONG;
    HOST_CHECK(LgPublishChild(&Bus, &Parent, &Physical, Query) == STATUS_DEVICE_NOT_READY);
    GpuBus = 3;
    HOST_CHECK(!Bus && !Invalidations && !Driver.DeviceObject);
    HostPoolFailAfter = 0;
    HOST_CHECK(LgPublishChild(&Bus, &Parent, &Physical, Query) == STATUS_INSUFFICIENT_RESOURCES);
    HOST_CHECK(!Bus && !Invalidations && !Driver.DeviceObject);
    HOST_CHECK(LgPublishChild(&Bus, &Parent, &Physical, Query) == STATUS_SUCCESS);
    HOST_CHECK(Bus && Invalidations == 1 && LgIsChild(Driver.DeviceObject));
    LgWithdrawChild(&Bus, FALSE);
    List = Relations(STATUS_NOT_SUPPORTED, NULL, STATUS_SUCCESS);
    HOST_CHECK(List && List->Count == 0);
    FreeRelations(List);
    LgWithdrawChild(&Bus, TRUE);
    HOST_CHECK(!Bus && !Driver.DeviceObject);
    LgWithdrawChild(&Bus, TRUE);
    HOST_CHECK(LgPublishChild(&Bus, &Parent, &Physical, Query) == STATUS_SUCCESS);
    Child = Driver.DeviceObject;
    HOST_CHECK(Invalidations == 2 && !Child->NextDevice && LgIsChild(Child));
    HOST_CHECK(Child->Flags & DO_POWER_PAGABLE);
    HOST_CHECK(!(Child->Flags & DO_DEVICE_INITIALIZING));
    HOST_CHECK(Child->Characteristics & FILE_DEVICE_SECURE_OPEN);
    HOST_CHECK(Child->Characteristics & FILE_AUTOGENERATED_DEVICE_NAME);
    HOST_CHECK(LgPublishChild(&Bus, &Parent, &Physical, Query) == STATUS_SUCCESS);
    GpuBus = 4;
    HOST_CHECK(LgPublishChild(&Bus, &Parent, &Physical, Query) == STATUS_INVALID_DEVICE_STATE);
    GpuBus = 3;
    HOST_CHECK(Driver.DeviceObject == Child && Invalidations == 2);
    HOST_CHECK(!Relations(STATUS_DEVICE_BUSY, NULL, STATUS_DEVICE_BUSY));
    HOST_CHECK(Relations(STATUS_SUCCESS, &Overflow, STATUS_INTEGER_OVERFLOW) == &Overflow);
    List = ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*List), 'tCgL');
    List->Count = 1;
    List->Objects[0] = &Physical;
    ObReferenceObject(&Physical);
    HostPoolFailAfter = 0;
    HOST_CHECK(!Relations(STATUS_SUCCESS, List, STATUS_INSUFFICIENT_RESOURCES));
    HOST_CHECK(HostObjectReferences == 0);
    List = ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*List), 'tCgL');
    List->Count = 1;
    List->Objects[0] = &Physical;
    ObReferenceObject(&Physical);
    List = Relations(STATUS_SUCCESS, List, STATUS_SUCCESS);
    HOST_CHECK(List->Count == 2 && List->Objects[0] == &Physical && List->Objects[1] == Child);
    HOST_CHECK(Relations(STATUS_SUCCESS, List, STATUS_SUCCESS) == List);
    HOST_CHECK(List->Count == 2 && HostObjectReferences == 2);
    FreeRelations(List);
}

static VOID
CheckString(UCHAR Minor, ULONG Type, PCWSTR Expected, SIZE_T Bytes)
{
    PIO_STACK_LOCATION Stack = Prepare(IRP_MJ_PNP, Minor);
    if (Minor == IRP_MN_QUERY_ID)
        Stack->Parameters.QueryId.IdType = Type;
    else
        Stack->Parameters.QueryDeviceText.DeviceTextType = Type;
    HOST_CHECK(Submit() == STATUS_SUCCESS && Request->IoStatus.Information);
    HOST_CHECK(!memcmp((PVOID)Request->IoStatus.Information, Expected, Bytes));
    ExFreePool((PVOID)Request->IoStatus.Information);
}

static VOID
CheckProperties(VOID)
{
    DEVICE_CAPABILITIES Caps = {0};
    PPNP_BUS_INFORMATION Info;
    PDEVICE_RELATIONS List;
    UCHAR Minor;

    CheckString(IRP_MN_QUERY_ID, BusQueryDeviceID, L"LGVRAM\\LG110", sizeof(L"LGVRAM\\LG110"));
    CheckString(IRP_MN_QUERY_ID, BusQueryHardwareIDs, L"LGVRAM\\LG110\0", sizeof(L"LGVRAM\\LG110\0"));
    CheckString(IRP_MN_QUERY_ID, BusQueryInstanceID, L"0", sizeof(L"0"));
    CheckString(IRP_MN_QUERY_ID, BusQueryCompatibleIDs, L"\0", sizeof(L"\0"));
    CheckString(IRP_MN_QUERY_DEVICE_TEXT, DeviceTextDescription, L"LG110 render adapter", sizeof(L"LG110 render adapter"));
    CheckString(IRP_MN_QUERY_DEVICE_TEXT, DeviceTextLocationInformation, L"LGVRAM", sizeof(L"LGVRAM"));
    Prepare(IRP_MJ_PNP, IRP_MN_QUERY_ID)->Parameters.QueryId.IdType = BusQueryContainerID;
    Request->IoStatus.Status = STATUS_SUCCESS;
    Request->IoStatus.Information = 1;
    HOST_CHECK(Submit() == STATUS_NOT_SUPPORTED && !Request->IoStatus.Information);
    Prepare(IRP_MJ_PNP, IRP_MN_QUERY_DEVICE_TEXT);
    Request->IoStatus.Status = STATUS_SUCCESS;
    Request->IoStatus.Information = (ULONG_PTR)L"Existing";
    HOST_CHECK(Submit() == STATUS_SUCCESS && !memcmp((PVOID)Request->IoStatus.Information, L"Existing", sizeof(L"Existing")));
    HostPoolFailAfter = 0;
    HOST_CHECK(Pnp(IRP_MN_QUERY_ID) == STATUS_INSUFFICIENT_RESOURCES && !Request->IoStatus.Information);
    Prepare(IRP_MJ_PNP, IRP_MN_QUERY_CAPABILITIES)->Parameters.DeviceCapabilities.Capabilities = &Caps;
    HOST_CHECK(Submit() == STATUS_INVALID_PARAMETER);
    Caps.Version = 1;
    Caps.Size = sizeof(Caps) - 1;
    Prepare(IRP_MJ_PNP, IRP_MN_QUERY_CAPABILITIES)->Parameters.DeviceCapabilities.Capabilities = &Caps;
    HOST_CHECK(Submit() == STATUS_INVALID_PARAMETER);
    Caps.Size = sizeof(Caps);
    Prepare(IRP_MJ_PNP, IRP_MN_QUERY_CAPABILITIES)->Parameters.DeviceCapabilities.Capabilities = &Caps;
    HOST_CHECK(Submit() == STATUS_SUCCESS && Caps.Address == GpuAddress && Caps.UINumber == MAXULONG);
    HOST_CHECK(!Caps.UniqueID && !Caps.Removable && !Caps.RawDeviceOK && Caps.SilentInstall);
    HOST_CHECK(!Caps.DeviceD1 && !Caps.DeviceD2 && Caps.DeviceWake == PowerDeviceUnspecified);
    HOST_CHECK(Caps.DeviceState[PowerSystemWorking] == PowerDeviceD0 && Caps.DeviceState[PowerSystemSleeping3] == PowerDeviceD3);
    HostPoolFailAfter = 0;
    HOST_CHECK(Pnp(IRP_MN_QUERY_BUS_INFORMATION) == STATUS_INSUFFICIENT_RESOURCES && !Request->IoStatus.Information);
    HOST_CHECK(Pnp(IRP_MN_QUERY_BUS_INFORMATION) == STATUS_SUCCESS);
    Info = (PPNP_BUS_INFORMATION)Request->IoStatus.Information;
    HOST_CHECK(IsEqualGUID(&Info->BusTypeGuid, &GUID_BUS_TYPE_INTERNAL) && Info->LegacyBusType == Internal && Info->BusNumber == GpuBus);
    ExFreePool(Info);
    Prepare(IRP_MJ_PNP, IRP_MN_QUERY_DEVICE_RELATIONS)->Parameters.QueryDeviceRelations.Type = TargetDeviceRelation;
    HOST_CHECK(Submit() == STATUS_SUCCESS);
    List = (PDEVICE_RELATIONS)Request->IoStatus.Information;
    HOST_CHECK(List->Count == 1 && List->Objects[0] == Child && HostObjectReferences == 1);
    FreeRelations(List);
    Prepare(IRP_MJ_PNP, IRP_MN_QUERY_DEVICE_RELATIONS)->Parameters.QueryDeviceRelations.Type = TargetDeviceRelation;
    HostPoolFailAfter = 0;
    HOST_CHECK(Submit() == STATUS_INSUFFICIENT_RESOURCES && !Request->IoStatus.Information && !HostObjectReferences);
    HOST_CHECK(Pnp(IRP_MN_QUERY_DEVICE_RELATIONS) == STATUS_NOT_SUPPORTED);
    Prepare(IRP_MJ_PNP, IRP_MN_DEVICE_USAGE_NOTIFICATION)->Parameters.UsageNotification.InPath = TRUE;
    HOST_CHECK(Submit() == STATUS_NOT_SUPPORTED);
    HOST_CHECK(Pnp(IRP_MN_DEVICE_USAGE_NOTIFICATION) == STATUS_SUCCESS);
    for (Minor = IRP_MN_QUERY_RESOURCES; Minor <= IRP_MN_QUERY_RESOURCE_REQUIREMENTS; ++Minor)
    {
        HOST_CHECK(Pnp(Minor) == STATUS_NOT_SUPPORTED && !Request->IoStatus.Information);
        Prepare(IRP_MJ_PNP, Minor);
        Request->IoStatus.Status = STATUS_SUCCESS;
        Request->IoStatus.Information = (ULONG_PTR)&Physical;
        HOST_CHECK(Submit() == STATUS_SUCCESS && Request->IoStatus.Information == (ULONG_PTR)&Physical);
    }
    Prepare(IRP_MJ_CREATE, 0);
    HOST_CHECK(Submit() == STATUS_INVALID_DEVICE_REQUEST);
    Prepare(IRP_MJ_CLEANUP, 0);
    HOST_CHECK(Submit() == STATUS_SUCCESS);
    Prepare(IRP_MJ_CLOSE, 0);
    HOST_CHECK(Submit() == STATUS_SUCCESS);
}

static NTSTATUS
SetPower(UCHAR Minor, DEVICE_POWER_STATE State)
{
    PIO_STACK_LOCATION Stack = Prepare(IRP_MJ_POWER, Minor);
    Stack->Parameters.Power.Type = DevicePowerState;
    Stack->Parameters.Power.State.DeviceState = State;
    return Submit();
}

static NTSTATUS NTAPI
RepeatRemove(PDEVICE_OBJECT Device, PIRP Irp, PVOID Context)
{
    PIRP Nested = IoAllocateIrp(1, FALSE);
    PIO_STACK_LOCATION Stack = IoGetNextIrpStackLocation(Nested);
    Stack->MajorFunction = IRP_MJ_PNP;
    Stack->MinorFunction = IRP_MN_REMOVE_DEVICE;
    HOST_CHECK(Irp == Request && Irp->IoStatus.Status == STATUS_SUCCESS && Driver.DeviceObject == Child);
    HOST_CHECK(IoCallDriver(Child, Nested) == STATUS_NO_SUCH_DEVICE);
    HOST_CHECK(Nested->IoStatus.Status == STATUS_NO_SUCH_DEVICE && Driver.DeviceObject == Child);
    IoFreeIrp(Nested);
    return STATUS_SUCCESS;
}

static VOID
CheckLifecycle(VOID)
{
    PIO_STACK_LOCATION Stack;
    PDEVICE_RELATIONS List;
    ULONG Previous;

    HOST_CHECK(GetProvider() == STATUS_SUCCESS && References == 1 && !Request->IoStatus.Information);
    Provider.InterfaceDereference(Provider.Context);
    Stack = Prepare(IRP_MJ_PNP, IRP_MN_QUERY_INTERFACE);
    Stack->Parameters.QueryInterface.InterfaceType = &GUID_BUS_TYPE_INTERNAL;
    Stack->Parameters.QueryInterface.Interface = &Provider;
    Stack->Parameters.QueryInterface.InterfaceSpecificData = &Physical;
    Stack->Parameters.QueryInterface.Size = sizeof(Provider);
    Request->IoStatus.Status = STATUS_SUCCESS;
    HOST_CHECK(Submit() == STATUS_SUCCESS && !References && Queries == 2);
    HOST_CHECK(Pnp(IRP_MN_QUERY_INTERFACE) == STATUS_INVALID_PARAMETER && Queries == 2);
    HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == STATUS_SUCCESS && Power == PowerDeviceD0);
    Previous = PowerChanges;
    HOST_CHECK(SetPower(IRP_MN_QUERY_POWER, PowerDeviceD3) == STATUS_SUCCESS && Previous == PowerChanges);
    HOST_CHECK(SetPower(IRP_MN_QUERY_POWER, PowerDeviceD1) == STATUS_NOT_SUPPORTED);
    HOST_CHECK(SetPower(IRP_MN_SET_POWER, PowerDeviceD3) == STATUS_SUCCESS && Power == PowerDeviceD3);
    HOST_CHECK(SetPower(IRP_MN_SET_POWER, PowerDeviceD0) == STATUS_SUCCESS && Power == PowerDeviceD0);
    Prepare(IRP_MJ_POWER, IRP_MN_SET_POWER)->Parameters.Power.Type = SystemPowerState;
    HOST_CHECK(Submit() == STATUS_SUCCESS && Power == PowerDeviceD0);
    HOST_CHECK(Pnp(IRP_MN_QUERY_STOP_DEVICE) == STATUS_SUCCESS);
    HOST_CHECK(Pnp(IRP_MN_QUERY_REMOVE_DEVICE) == STATUS_SUCCESS);
    HOST_CHECK(Pnp(IRP_MN_CANCEL_STOP_DEVICE) == STATUS_SUCCESS);
    HOST_CHECK(GetProvider() == STATUS_DEVICE_NOT_READY && Queries == 2);
    HOST_CHECK(Pnp(IRP_MN_CANCEL_REMOVE_DEVICE) == STATUS_SUCCESS);
    HOST_CHECK(GetProvider() == STATUS_SUCCESS && Queries == 3);
    Provider.InterfaceDereference(Provider.Context);
    HOST_CHECK(Pnp(IRP_MN_STOP_DEVICE) == STATUS_SUCCESS);
    HOST_CHECK(GetProvider() == STATUS_DEVICE_NOT_READY && Queries == 3);
    LgWithdrawChild(&Bus, FALSE);
    HOST_CHECK(Bus && Pnp(IRP_MN_START_DEVICE) == STATUS_DEVICE_NOT_READY);
    HOST_CHECK(GetProvider() == STATUS_DEVICE_NOT_READY && Queries == 3);
    List = Relations(STATUS_NOT_SUPPORTED, NULL, STATUS_SUCCESS);
    HOST_CHECK(List->Count == 1 && List->Objects[0] == Child);
    FreeRelations(List);
    HOST_CHECK(LgPublishChild(&Bus, &Parent, &Physical, Query) == STATUS_SUCCESS && Invalidations == 3);
    HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == STATUS_SUCCESS && Driver.DeviceObject == Child);
    HOST_CHECK(Pnp(IRP_MN_REMOVE_DEVICE) == STATUS_SUCCESS && Power == PowerDeviceD3);
    HOST_CHECK(GetProvider() == STATUS_DEVICE_NOT_READY && Queries == 3);
    List = Relations(STATUS_NOT_SUPPORTED, NULL, STATUS_SUCCESS);
    HOST_CHECK(List->Count == 1 && List->Objects[0] == Child);
    FreeRelations(List);
    HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == STATUS_SUCCESS);
    HOST_CHECK(GetProvider() == STATUS_SUCCESS && References == 1);
    LgWithdrawChild(&Bus, TRUE);
    HOST_CHECK(!Bus && Driver.DeviceObject == Child);
    HOST_CHECK(GetProvider() == STATUS_NO_SUCH_DEVICE && Queries == 4);
    Provider.InterfaceDereference(Provider.Context);
    HOST_CHECK(Pnp(IRP_MN_SURPRISE_REMOVAL) == STATUS_SUCCESS && Power == PowerDeviceD3);
    HOST_CHECK(Pnp(IRP_MN_CANCEL_REMOVE_DEVICE) == STATUS_SUCCESS);
    HOST_CHECK(Pnp(IRP_MN_START_DEVICE) == STATUS_NO_SUCH_DEVICE);
    HOST_CHECK(SetPower(IRP_MN_SET_POWER, PowerDeviceD0) == STATUS_NO_SUCH_DEVICE);
    Previous = HostCompletedIrps;
    Prepare(IRP_MJ_PNP, IRP_MN_REMOVE_DEVICE);
    IoSetCompletionRoutine(Request, RepeatRemove, NULL, TRUE, TRUE, TRUE);
    HOST_CHECK(IoCallDriver(Child, Request) == STATUS_SUCCESS && !Driver.DeviceObject);
    HOST_CHECK(HostCompletedIrps == Previous + 2);
    HOST_CHECK(!References && HostObjectReferences == 0);
}

static NTSTATUS NTAPI
WithdrawOnCompletion(PDEVICE_OBJECT Device, PIRP Irp, PVOID Context)
{
    HOST_CHECK(Irp == Request && Irp->IoStatus.Status == STATUS_SUCCESS && Bus);
    LgWithdrawChild(&Bus, TRUE);
    return STATUS_SUCCESS;
}

int
main(void)
{
    ULONG i;
    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; ++i)
        Driver.MajorFunction[i] = LgChildDispatch;
    Parent.DriverObject = &Driver;
    Parent.DeviceType = FILE_DEVICE_VIDEO;
    Request = IoAllocateIrp(1, FALSE);
    CheckEnumeration();
    CheckProperties();
    CheckLifecycle();
    HOST_CHECK(LgPublishChild(&Bus, &Parent, &Physical, Query) == STATUS_SUCCESS);
    Child = Driver.DeviceObject;
    FreeRelations(Relations(STATUS_SUCCESS, NULL, STATUS_SUCCESS));
    HOST_CHECK(Pnp(IRP_MN_SURPRISE_REMOVAL) == STATUS_SUCCESS);
    HOST_CHECK(GetProvider() == STATUS_NO_SUCH_DEVICE && Queries == 4);
    Prepare(IRP_MJ_PNP, IRP_MN_REMOVE_DEVICE);
    IoSetCompletionRoutine(Request, WithdrawOnCompletion, NULL, TRUE, TRUE, TRUE);
    HOST_CHECK(Submit() == STATUS_SUCCESS);
    HOST_CHECK(!Bus && !Driver.DeviceObject);
    IoFreeIrp(Request);
    HOST_CHECK(HostPoolAllocations == HostPoolFrees && !HostObjectReferences);
    return HOST_CHECK_DONE();
}
