/*
 * PROJECT:     LiberNT LG110 VRAM
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Parent-side contract for the optional internal LG110 render PDO
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#pragma once

#include <ntddk.h>

typedef struct _LG_CHILD_BUS *PLG_CHILD_BUS;

typedef NTSTATUS (NTAPI *PLG_CHILD_QUERY_INTERFACE)(
    _In_ PDEVICE_OBJECT Fdo,
    _In_ PIO_STACK_LOCATION Stack);

_IRQL_requires_(PASSIVE_LEVEL)
BOOLEAN
LgPciLocation(_In_ PDEVICE_OBJECT Pdo, _Out_ PULONG BusNumber, _Out_ PULONG Address);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
LgPublishChild(
    _Inout_ PLG_CHILD_BUS *ChildBus,
    _In_ PDEVICE_OBJECT Fdo,
    _In_ PDEVICE_OBJECT PhysicalDevice,
    _In_ PLG_CHILD_QUERY_INTERFACE QueryInterface);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
LgChildBusRelations(
    _In_opt_ PLG_CHILD_BUS ChildBus,
    _Inout_ PIRP Irp);

_IRQL_requires_(PASSIVE_LEVEL)
VOID
LgWithdrawChild(
    _Inout_ PLG_CHILD_BUS *ChildBus,
    _In_ BOOLEAN Permanent);

BOOLEAN
LgIsChild(_In_ PDEVICE_OBJECT DeviceObject);

DRIVER_DISPATCH LgChildDispatch;
