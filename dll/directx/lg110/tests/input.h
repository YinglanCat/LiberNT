/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     POSITION/TEXCOORD0 pass-through main, vs_4_0 SHDR from vkd3d-shader 2.0
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#pragma once

#include <stdint.h>

static const uint32_t InputVs[] =
{
    0x00010040, 0x0000001a, 0x04000067, 0x001020f2, 0x00000000, 0x00000001,
    0x03000065, 0x00102032, 0x00000001, 0x0300005f, 0x001010f2, 0x00000000,
    0x0300005f, 0x00101032, 0x00000001, 0x05000036, 0x001020f2, 0x00000000,
    0x00101e46, 0x00000000, 0x05000036, 0x00102032, 0x00000001, 0x00101046,
    0x00000001, 0x0100003e
};
