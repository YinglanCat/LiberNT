/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Authorize submitted WDDM test streams using independent kernel mappings
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#include "../../../../drivers/directx/lg110/validate.h"

int
Authorize(const uint32_t *Words, unsigned Bytes, unsigned Submission)
{
    static int Space, Objects[3];
    const LG110_XDMA_MAPPING Ib = {&Space, &Objects[0], 0, 0x100000, 16384, TRUE, TRUE, FALSE};
    const LG110_XDMA_MAPPING Src = {&Space, &Objects[1], 0, 0x100000000ULL, 8388608, TRUE, TRUE, FALSE};
    const LG110_XDMA_MAPPING Dst = {&Space, &Objects[2], 0, 0x200000000ULL, 8388608, TRUE, FALSE, TRUE};
    const LG110_XDMA_MAPPING Maps[] = {Ib, Src, Dst};
    LG110_XDMA_REQUEST Decoded;
    const LG110_XDMA_REQUEST Requests[] = {
        {Lg110XdmaFill, {&Ib, 0}, {&Dst, 0}, {NULL, 0}, 8294400, 0xff2751ad, 0, 0, 0},
        {Lg110XdmaCopy, {&Ib, 0}, {&Dst, 0}, {&Src, 0}, 8294400, 0, 0, 0, 0},
        {Lg110XdmaCopyRect, {&Ib, 0}, {&Dst, 95 * 7680 + 82 * 4}, {&Src, 21 * 4096 + 16 * 4},
         2560, 0, 359, 4096, 7680}
    };
    return Submission < RTL_NUMBER_OF(Requests) && !(Bytes & 3) && Bytes <= Ib.SizeBytes &&
           Lg110DecodeXdmaIb(&Space, Maps, 3, Ib.GpuVa, Words, Bytes / 4, &Decoded) == STATUS_SUCCESS &&
           Decoded.Operation == Requests[Submission].Operation &&
           Lg110ValidateXdmaIb(&Requests[Submission], Words, Bytes / 4) == STATUS_SUCCESS;
}

int
AuthorizeGfx(const uint32_t *Words, unsigned Bytes)
{
    static int Space, Objects[3];
    static uint32_t Rebuilt[LG110_DRAW_STORAGE / sizeof(uint32_t)];
    const LG110_XDMA_MAPPING Storage = {&Space, &Objects[0], 0, 0x100300000ULL, LG110_DRAW_STORAGE, TRUE, TRUE, FALSE};
    const LG110_XDMA_MAPPING Target = {&Space, &Objects[1], 0, 0x100200000ULL, LG110_DRAW_TARGET, TRUE, TRUE, TRUE};
    const LG110_XDMA_MAPPING Code = {&Space, &Objects[2], 0, 0x100100000ULL, LG110_DRAW_STORAGE, TRUE, TRUE, FALSE};
    const LG110_RECT_REQUEST Request = {{&Storage, 0}, {&Target, 0}, 17, 29, 198, 116, 0xff336699, {0}};
    const LG110_XDMA_BINDING Private = {&Code, 0};

    return !(Bytes & 3) &&
           Lg110RebuildRectIb(&Request, Words, LG110_DRAW_STORAGE, Bytes / 4, &Private,
                              Rebuilt, sizeof(Rebuilt)) == STATUS_SUCCESS &&
           Rebuilt[54] == 0x200000 && Rebuilt[55] == 0xc60001 && Rebuilt[74] == 0x104000 &&
           Rebuilt[75] == 1 && Rebuilt[98] == 0x108000 && Rebuilt[99] == 1 && Rebuilt[80] == 0x110000;
}
