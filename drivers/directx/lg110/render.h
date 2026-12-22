/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Adapter-wide WDDM render callback ownership
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */

#pragma once

#include "copy.h"

typedef struct _LG110_RENDER
{
    LG110_COPY_QUEUE *Queue;
    LG110_PAGING_DMA PagingDma;
    DXGKCB_GETHANDLEDATA GetHandleData;
    LG110_CONTEXT_STATE Objects;
    LG110_RESIDENCY Residency;
    LG110_SUBMIT_STATE Submit;
} LG110_RENDER;

NTSTATUS
Lg110InitializeRender(LG110_RENDER *Render, LG110_COPY_QUEUE *Queue,
                      const volatile ULONG *Segment, const DXGKRNL_INTERFACE *Dxgk, ULONG MessageNumber);

VOID
Lg110InstallRenderCallbacks(DRIVER_INITIALIZATION_DATA *Init);

DXGKDDI_BUILDPAGINGBUFFER Lg110RenderBuildPaging;
