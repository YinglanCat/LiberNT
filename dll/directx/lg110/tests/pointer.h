/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     DWM gpud3dshader.h PointerPS, ps_4_0 SHDR from vkd3d-shader 2.0
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#pragma once

#include <stdint.h>

static const uint32_t PointerPS[] =
{
    0x00000040, 0x0000001b,
    0x0300005a, 0x00106000, 0x00000000,
    0x04001858, 0x00107000, 0x00000000, 0x00005555,
    0x03000065, 0x001020f2, 0x00000000,
    0x03001062, 0x00101032, 0x00000001,
    0x0b000048, 0x001020f2, 0x00000000, 0x00101046, 0x00000001, 0x00107e46, 0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x00000000,
    0x0100003e,
};
