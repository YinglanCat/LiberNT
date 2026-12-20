/*
 * PROJECT:     LiberNT LG110
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Construct XDMA indirect buffers for mapped GPU spans
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _LG110_GPU_SPAN
{
    uint64_t GpuVa;
    uint64_t SizeBytes;
} LG110_GPU_SPAN;

size_t Lg110BuildXdmaCopy(uint32_t *Words, size_t CapacityDwords, LG110_GPU_SPAN Destination,
                          LG110_GPU_SPAN Source, uint32_t Bytes);
size_t Lg110BuildXdmaCopyRect(uint32_t *Words, size_t CapacityDwords,
                              LG110_GPU_SPAN Destination, uint32_t DestinationPitch,
                              LG110_GPU_SPAN Source, uint32_t SourcePitch,
                              uint32_t RowBytes, uint32_t Rows);
size_t Lg110BuildXdmaFill(uint32_t *Words, size_t CapacityDwords, LG110_GPU_SPAN Destination,
                          uint32_t Pattern, uint32_t Bytes);

#ifdef __cplusplus
}
#endif
