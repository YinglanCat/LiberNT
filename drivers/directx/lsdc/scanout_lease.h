/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Kernel-only BAR2 scanout reservation pinned until owner file cleanup
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <ntddk.h>

#define IOCTL_LG110_ACQUIRE_SCANOUT CTL_CODE(FILE_DEVICE_VIDEO, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _LG110_SCANOUT_REQUEST
{
    PDEVICE_OBJECT DisplayPdo;
    ULONGLONG Bytes;
} LG110_SCANOUT_REQUEST;

typedef struct _LG110_SCANOUT_LEASE
{
    ULONGLONG Offset;
    ULONGLONG Bytes;
} LG110_SCANOUT_LEASE;
