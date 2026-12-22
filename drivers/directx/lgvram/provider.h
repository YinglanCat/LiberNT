/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Kernel interface between the PCI owner and its render-only child
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include "../lg110/render.h"

static const GUID LgRenderInterfaceId = {0x87c9a345, 0x4623, 0x4fb6, {0x82, 0xef, 0x62, 0xde, 0x54, 0x21, 0x5e, 0x58}};

typedef struct _LG_RENDER_INTERFACE
{
    INTERFACE Header;
    NTSTATUS (NTAPI *Open)(PVOID Context, LG110_RENDER *Render, const DXGKRNL_INTERFACE *Dxgk);
    NTSTATUS (NTAPI *Enter)(PVOID Context, LG110_RENDER *Render);
    VOID (NTAPI *Leave)(PVOID Context);
    NTSTATUS (NTAPI *Close)(PVOID Context, LG110_RENDER *Render, BOOLEAN Final);
    NTSTATUS (NTAPI *Reset)(PVOID Context, LG110_RENDER *Render);
    NTSTATUS (NTAPI *Restart)(PVOID Context, LG110_RENDER *Render);
} LG_RENDER_INTERFACE;
