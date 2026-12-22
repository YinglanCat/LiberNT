/*
 * PROJECT:     LiberNT Loongson Display Controller
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Kernel-only cursor storage shared by the GPU and display functions
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include <ntddk.h>

static const GUID GUID_DEVINTERFACE_LG110_VRAM =
    {0x3f4c1971, 0xc3ca, 0x4275, {0xac, 0xc5, 0x19, 0x5b, 0xd5, 0x80, 0xd7, 0x07}};

#define IOCTL_LG110_ACQUIRE_CURSOR CTL_CODE(FILE_DEVICE_VIDEO, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_LG110_UPLOAD_CURSOR  CTL_CODE(FILE_DEVICE_VIDEO, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define LG110_CURSOR_SLOT_BYTES   (64u * 64u * sizeof(ULONG))
#define LG110_CURSOR_BYTES        (2u * LG110_CURSOR_SLOT_BYTES)

typedef struct _LG110_CURSOR_GATE
{
    KSPIN_LOCK Lock;
    BOOLEAN Ready;
    PVOID Context;
    VOID (*Quiesce)(PVOID Context);
} LG110_CURSOR_GATE, *PLG110_CURSOR_GATE;

typedef struct _LG110_CURSOR_REQUEST
{
    PHYSICAL_ADDRESS GopBase;
    ULONGLONG GopBytes;
    PLG110_CURSOR_GATE Gate;
} LG110_CURSOR_REQUEST;

typedef struct _LG110_CURSOR_LEASE
{
    ULONGLONG Offset;
    ULONGLONG VramBytes;
    BOOLEAN EngineStarted;
} LG110_CURSOR_LEASE;

typedef struct _LG110_CURSOR_UPLOAD
{
    ULONG Slot;
    ULONG Pixels[64 * 64];
} LG110_CURSOR_UPLOAD;

#define IOCTL_LG110_START_ENGINE CTL_CODE(FILE_DEVICE_VIDEO, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_LG110_BIND_RECOVERY CTL_CODE(FILE_DEVICE_VIDEO, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _LG110_ENGINE_REQUEST
{
    PVOID Context;
    NTSTATUS (NTAPI *Blank)(PVOID Context);
    NTSTATUS (NTAPI *Restore)(PVOID Context);
    PDEVICE_OBJECT DisplayPdo;
    PEX_RUNDOWN_REF Rundown;
} LG110_ENGINE_REQUEST;
