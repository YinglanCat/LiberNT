/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Verify tiled RECTLIST authorization and private KMD relocation
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include "../validate.h"
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "gfx.c:%d: %s\n", __LINE__, #x); return 1; } } while (0)

static uint32_t Snapshot[LG110_DRAW_STORAGE / 4];
static uint32_t Rebuilt[RTL_NUMBER_OF(Snapshot) + 1];

static NTSTATUS
Validate(const LG110_RECT_REQUEST *Request, LG110_TILED_LAYOUT Layout)
{
    return Lg110ValidateTiledRectIb(Request, Layout, Snapshot, sizeof(Snapshot), LG110_DRAW_WORDS);
}

static NTSTATUS
Rebuild(const LG110_RECT_REQUEST *Request, LG110_TILED_LAYOUT Layout, const LG110_XDMA_BINDING *Private)
{
    return Lg110RebuildTiledRectIb(Request, Layout, Snapshot, sizeof(Snapshot), LG110_DRAW_WORDS,
                                  Private, Rebuilt, sizeof(Rebuilt));
}

static int
Rejected(const LG110_RECT_REQUEST *Request, LG110_TILED_LAYOUT Layout, const LG110_XDMA_BINDING *Private)
{
    return Validate(Request, Layout) == STATUS_INVALID_PARAMETER &&
           Rebuild(Request, Layout, Private) == STATUS_INVALID_PARAMETER;
}

int
TestTiledGfx(const uint32_t *Words, unsigned Bytes)
{
    static int Space, Objects[3];
    const LG110_TILED_LAYOUT Full = {1920, 1080, 8192};
    const LG110_XDMA_MAPPING Image = {&Space, &Objects[0], 0, 0x102000000ULL, sizeof(Snapshot), TRUE, TRUE, FALSE};
    const LG110_XDMA_MAPPING Surface = {&Space, &Objects[1], 0, 0x1001fc000ULL, 8847360 + LG110_CODE_PAGE,
                                       TRUE, FALSE, TRUE};
    const LG110_XDMA_MAPPING Code = {&Space, &Objects[2], 0, 0x200100000ULL, sizeof(Snapshot), TRUE, TRUE, FALSE};
    LG110_XDMA_MAPPING Storage = Image, Target = Surface, Output = Code;
    LG110_RECT_REQUEST Request = {{&Storage, 0}, {&Target, LG110_CODE_PAGE}, 0, 0, 1920, 1080, 0xff336699, {0}};
    const LG110_XDMA_BINDING Private = {&Output, 0};
    LG110_TILED_LAYOUT Layout = Full;
    SIZE_T Index;

    CHECK(Bytes == sizeof(Snapshot));
    memcpy(Snapshot, Words, sizeof(Snapshot));
    memset(Rebuilt, 0xa5, sizeof(Rebuilt));
    CHECK(Validate(&Request, Full) == STATUS_SUCCESS);
    CHECK(Rebuild(&Request, Full, &Private) == STATUS_SUCCESS);
    CHECK(Rebuilt[42] == 0x08000000 && Rebuilt[53] == 0x04380780 && Rebuilt[85] == 0x04380780);
    CHECK(Rebuilt[54] == 0x200000 && Rebuilt[55] == 0xc60001);
    CHECK(Rebuilt[74] == 0x104000 && Rebuilt[75] == 2 && Rebuilt[98] == 0x108000 && Rebuilt[99] == 2);
    CHECK(Rebuilt[80] == 0x110000 && Rebuilt[81] == 2 && Rebuilt[104] == 0x110080 && Rebuilt[105] == 2);
    CHECK(Rebuilt[110] == 0x112000 && Rebuilt[111] == 2 && Rebuilt[RTL_NUMBER_OF(Snapshot)] == 0xa5a5a5a5);
    CHECK(!memcmp(Snapshot, Words, sizeof(Snapshot)));
    CHECK(!memcmp(Rebuilt + LG110_DRAW_WORDS, Words + LG110_DRAW_WORDS,
                  sizeof(Snapshot) - LG110_DRAW_WORDS * sizeof(uint32_t)));
    memset(Rebuilt, 0x5a, sizeof(Rebuilt));
    for (Index = 0; Index < RTL_NUMBER_OF(Snapshot); ++Index)
    {
        Snapshot[Index] ^= 1u << (Index % 32);
        CHECK(Rejected(&Request, Full, &Private));
        Snapshot[Index] = Words[Index];
    }
    CHECK(Lg110ValidateTiledRectIb(&Request, Full, Snapshot, sizeof(Snapshot) - 1, LG110_DRAW_WORDS)
          == STATUS_INVALID_PARAMETER);
    CHECK(Lg110RebuildTiledRectIb(&Request, Full, Snapshot, sizeof(Snapshot), LG110_DRAW_WORDS + 1,
                                  &Private, Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    CHECK(Lg110RebuildTiledRectIb(&Request, Full, Snapshot, sizeof(Snapshot), LG110_DRAW_WORDS,
                                  &Private, Snapshot, sizeof(Snapshot)) == STATUS_INVALID_PARAMETER);
    CHECK(Lg110RebuildTiledRectIb(&Request, Full, Snapshot, sizeof(Snapshot), LG110_DRAW_WORDS,
                                  &Private, Rebuilt, sizeof(Snapshot) - 1) == STATUS_INVALID_PARAMETER);
    Layout.PitchBytes = 7680;
    CHECK(Rejected(&Request, Layout, &Private));
    Layout.PitchBytes = 65536;
    CHECK(Rejected(&Request, Layout, &Private));
    Layout = Full;
    ++Layout.Width;
    CHECK(Rejected(&Request, Layout, &Private));
    ++Request.Right;
    CHECK(Rejected(&Request, Full, &Private));
    --Request.Right;
    Request.Bgra ^= 1;
    CHECK(Rejected(&Request, Full, &Private));
    Request.Bgra ^= 1;

    --Target.SizeBytes;
    CHECK(Rejected(&Request, Full, &Private));
    Target = Surface;
    Target.Resident = FALSE;
    CHECK(Rejected(&Request, Full, &Private));
    Target = Surface;
    Target.Writable = FALSE;
    CHECK(Rejected(&Request, Full, &Private));
    Target = Surface;
    Target.AddressSpace = &Objects[1];
    CHECK(Rejected(&Request, Full, &Private));
    Target = Surface;
    Target.BackingOffset = MAXULONGLONG - Target.SizeBytes + 1;
    CHECK(Rejected(&Request, Full, &Private));
    Target = Surface;
    Storage.Readable = FALSE;
    CHECK(Rejected(&Request, Full, &Private));
    Storage = Image;
    Storage.Writable = TRUE;
    CHECK(Rejected(&Request, Full, &Private));
    Storage = Image;
    Storage.Backing = Target.Backing;
    Storage.BackingOffset = Target.SizeBytes - 1;
    CHECK(Rejected(&Request, Full, &Private));
    Storage = Image;
    Output.Writable = TRUE;
    CHECK(Rebuild(&Request, Full, &Private) == STATUS_INVALID_PARAMETER);
    Output = Code;
    Output.Readable = FALSE;
    CHECK(Rebuild(&Request, Full, &Private) == STATUS_INVALID_PARAMETER);
    Output = Code;
    Output.AddressSpace = &Objects[2];
    CHECK(Rebuild(&Request, Full, &Private) == STATUS_INVALID_PARAMETER);
    Output = Code;
    Output.GpuVa = Target.GpuVa + Target.SizeBytes - LG110_CODE_PAGE;
    CHECK(Rebuild(&Request, Full, &Private) == STATUS_INVALID_PARAMETER);
    Output = Code;
    Output.Backing = Target.Backing;
    Output.BackingOffset = Target.SizeBytes - 1;
    CHECK(Rebuild(&Request, Full, &Private) == STATUS_INVALID_PARAMETER);
    CHECK(!memcmp(Snapshot, Words, sizeof(Snapshot)));
    for (Index = 0; Index < RTL_NUMBER_OF(Rebuilt); ++Index)
        CHECK(Rebuilt[Index] == 0x5a5a5a5a);
    ++Output.BackingOffset;
    CHECK(Rebuild(&Request, Full, &Private) == STATUS_SUCCESS);

    Output = Code;
    Layout = Full;
    Layout.PitchBytes = 7680;
    Snapshot[42] = 0x07800000;
    Target.SizeBytes = LG110_CODE_PAGE + 8294400;
    CHECK(Rebuild(&Request, Layout, &Private) == STATUS_SUCCESS);
    Snapshot[42] = Words[42];
    CHECK(Rebuilt[42] == 0x07800000 && Rebuilt[53] == 0x04380780);
    CHECK(Rejected(&Request, Full, &Private));

    Target = Surface;
    Request.Right = Request.Bottom = 256;
    Snapshot[85] = 0x01000100;
    CHECK(Rebuild(&Request, Full, &Private) == STATUS_SUCCESS);
    CHECK(Lg110ValidateRectIb(&Request, Snapshot, sizeof(Snapshot), LG110_DRAW_WORDS) == STATUS_INVALID_PARAMETER);
    CHECK(Lg110RebuildRectIb(&Request, Snapshot, sizeof(Snapshot), LG110_DRAW_WORDS, &Private,
                             Rebuilt, sizeof(Rebuilt)) == STATUS_INVALID_PARAMETER);
    Layout = Full;
    Layout.Height = 1081;
    Snapshot[53] = 0x04390780;
    Target.SizeBytes = LG110_CODE_PAGE + 8192ULL * 1081;
    CHECK(Rejected(&Request, Layout, &Private));
    Target.SizeBytes = LG110_CODE_PAGE + 8192ULL * 1084;
    Output.GpuVa = Target.GpuVa + Target.SizeBytes - LG110_CODE_PAGE;
    CHECK(Validate(&Request, Layout) == STATUS_SUCCESS);
    CHECK(Rebuild(&Request, Layout, &Private) == STATUS_INVALID_PARAMETER);
    Output.GpuVa += LG110_CODE_PAGE;
    CHECK(Rebuild(&Request, Layout, &Private) == STATUS_SUCCESS);
    CHECK(Rebuilt[53] == 0x04390780 && Rebuilt[85] == 0x01000100);
    return 0;
}
