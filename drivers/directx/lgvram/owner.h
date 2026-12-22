/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Parent-owned render resources and DMA retirement
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include "segment.h"
#include "provider.h"

typedef struct _LG_OWNER
{
    KMUTEX Mutex;
    LG_ENGINE Engine;
    LG_SEGMENT Segment;
    LG110_COPY_QUEUE Queue;
    LG110_PAGING_DMA Paging;
    LG110_RENDER *Client;
    LG110_PLACEMENT Cursor;
    LG110_PLACEMENT Scanout;
    LG110_ENGINE_REQUEST Recovery;
    ULONGLONG RecoveryGeneration;
    BOOLEAN Recovering;
    BOOLEAN Available;
    BOOLEAN Isolated;
    BOOLEAN ReleasePending;
} LG_OWNER;

NTSTATUS NTAPI
LgQueryRenderInterface(PDEVICE_OBJECT Fdo, PIO_STACK_LOCATION Stack);

VOID
LgRetireOwner(LG_OWNER *Owner);
