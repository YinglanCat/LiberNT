/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Check WDDM GFX command layout, lifetime and failure isolation
 * COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
 */
#include "../gfxsubmit.h"
#include "../layout.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

int AuthorizeGfx(const uint32_t *Words, unsigned Bytes);
int TestTiledGfx(const uint32_t *Words, unsigned Bytes);

static uint32_t Mapping[LG110_COPY_IB_BYTES / 4 + 1];
static uint32_t Captured[LG110_DRAW_STORAGE / 4];
static const LG110_TILED_LAYOUT Full = {1920, 1080, 8192};
static const RECT Screen = {0, 0, 1920, 1080};
static const UINT Color = 0xff336699;
static D3DDDI_DEVICECALLBACKS Callbacks;
static LG110_TRANSFER Gfx = {&Callbacks, (HANDLE)51, {Mapping, 9, {0x100300000ULL, sizeof(Captured)}}, FALSE, FALSE};
static LG110_RESIDENT_BUFFER Target = {Mapping, 10, {0x100200000ULL, (uint64_t)LG110_DRAW_TARGET}};
static LG110_TEXTURE Linear = {{Mapping, 11, {0x300300000ULL, 8306688}}, 1920, 1080, 7680};
static LG110_TEXTURE_RECT Texture = {{1920, 1080, 8192}, 1920, 1080, 7680,
    {17, 29, 1901, 1053}, {21, 7, 1801, 1079}, LG110_TEXTURE_POINT, LG110_TEXTURE_OPAQUE, LG110_ALPHA_TEXTURE, 0, 0, {0}, {0}, {0}, {0}, {0}, {0}, {0}, 0};
static BOOL ChangeDuringLock;
static unsigned Step;
static HRESULT LockResult, UnlockResult, SubmitResult;
static void *Address = Mapping;

static HRESULT APIENTRY
Lock(HANDLE Device, D3DDDICB_LOCK2 *Args)
{
    CHECK(!Step && Device == Mapping && Args->hAllocation == 9 && Gfx.Busy && !Gfx.UnlockPending);
    if (ChangeDuringLock)
    {
        Texture.Kernel.Count = LG110_FILTER_TAPS;
        Texture.Kernel.Center = 0x3f800000;
        Texture.Crop[0] = Texture.Crop[1] = Texture.Crop[6] = Texture.Crop[7] = 0x3f800000;
        Texture.Source.Left = 0;
        Texture.Filter = LG110_TEXTURE_LINEAR;
        Texture.Blend = LG110_TEXTURE_PREMULTIPLIED;
    }
    Args->pData = Address;
    ++Step;
    return LockResult;
}

static HRESULT APIENTRY
Unlock(HANDLE Device, const D3DDDICB_UNLOCK2 *Args)
{
    CHECK(Step == 1 && Device == Mapping && Args->hAllocation == 9 && Gfx.Busy && !Gfx.UnlockPending);
    CHECK(Mapping[LG110_DRAW_STORAGE / 4] == 0xa5a5a5a5);
    ++Step;
    return UnlockResult;
}

static HRESULT APIENTRY
SubmitGfx(HANDLE Device, const D3DDDICB_SUBMITCOMMAND *Args)
{
    CHECK(Step == 2 && Device == Mapping && Gfx.Busy && !Gfx.UnlockPending);
    CHECK(Args->Commands == Gfx.Ib.Span.GpuVa && Args->CommandLength == 576);
    CHECK(Args->BroadcastContextCount == 1 && Args->BroadcastContext[0] == (HANDLE)51);
    CHECK(!Args->Flags.Value && !Args->PrivateDriverDataSize && !Args->pPrivateDriverData && !Args->NumPrimaries);
    CHECK(sizeof(Captured) == 131072);
    memcpy(Captured, Mapping, sizeof(Captured));
    CHECK(Captured[0] == 0x10088 && Captured[2] == 0x810089 && Captured[54] == 0x200000 && Captured[55] == 0xc60001);
    ++Step;
    return SubmitResult;
}

static VOID
CheckLegacy(void)
{
    const RECT Box = {17, 29, 198, 116};
    --Gfx.Ib.Span.SizeBytes;
    CHECK(Lg110SubmitRect(&Gfx, &Target, &Box, 0) == E_INVALIDARG && !Step);
    ++Gfx.Ib.Span.SizeBytes;
    Target.Allocation = 9;
    CHECK(Lg110SubmitRect(&Gfx, &Target, &Box, 0) == E_INVALIDARG && !Step);
    Target.Allocation = 10;
    CHECK(Lg110SubmitRect(&Gfx, &Target, &Box, Color) == S_OK && Step == 3 && Gfx.Busy);
    CHECK(Captured[74] == 0x304000 && Captured[75] == 1 && Captured[98] == 0x308000 && Captured[99] == 1);
    CHECK(Captured[84] == (29u << 16 | 17) && Captured[85] == (116u << 16 | 198));
    CHECK(Captured[LG110_CODE_PAGE / 4 + 29] == 0xe0000001);
    CHECK(Captured[LG110_CODE_PAGE / 2 + 7] == 0xe0000001);
    CHECK(AuthorizeGfx(Captured, 576));
    Captured[LG110_CODE_PAGE / 4] ^= 1;
    CHECK(!AuthorizeGfx(Captured, 576));
    CHECK(Lg110SubmitRect(&Gfx, &Target, &Box, 0) == DXGI_ERROR_WAS_STILL_DRAWING && Step == 3);
    Step = 0;
    Gfx.Busy = FALSE;
    SubmitResult = DXGI_ERROR_DEVICE_HUNG;
    CHECK(Lg110SubmitRect(&Gfx, &Target, &Box, Color) == DXGI_ERROR_DEVICE_HUNG && Gfx.Busy && Step == 3);
    SubmitResult = S_OK;
}

static HRESULT
SubmitFull(void)
{
    return Lg110SubmitTiledRect(&Gfx, &Target, Full, &Screen, Color);
}

static VOID
CheckFullSize(void)
{
    LG110_TILED_LAYOUT Layout = Full;
    RECT Box = Screen;

    Gfx.Busy = FALSE;
    Step = 0;
    memset(Mapping, 0xa5, sizeof(Mapping));
    Gfx.Ib.Span.GpuVa = 0x102000000ULL;
    Target.Span.SizeBytes = 8847360;
    CHECK(Lg110SubmitRect(&Gfx, &Target, &Screen, Color) == E_INVALIDARG);
    --Gfx.Ib.Span.SizeBytes;
    CHECK(SubmitFull() == E_INVALIDARG);
    ++Gfx.Ib.Span.SizeBytes;
    --Target.Span.SizeBytes;
    CHECK(SubmitFull() == E_INVALIDARG);
    ++Target.Span.SizeBytes;
    Target.Allocation = Gfx.Ib.Allocation;
    CHECK(SubmitFull() == E_INVALIDARG);
    Target.Allocation = 10;
    Target.Device = &Gfx;
    CHECK(SubmitFull() == E_INVALIDARG);
    Target.Device = Mapping;
    Gfx.Ib.Span.GpuVa = Target.Span.GpuVa + Target.Span.SizeBytes - LG110_CODE_PAGE;
    CHECK(SubmitFull() == E_INVALIDARG);
    Gfx.Ib.Span.GpuVa = 0x102000000ULL;
    --Layout.PitchBytes;
    CHECK(Lg110SubmitTiledRect(&Gfx, &Target, Layout, &Screen, Color) == E_INVALIDARG);
    Box.left = -1;
    CHECK(Lg110SubmitTiledRect(&Gfx, &Target, Full, &Box, Color) == E_INVALIDARG);
    Box.left = 0;
    ++Box.right;
    CHECK(Lg110SubmitTiledRect(&Gfx, &Target, Full, &Box, Color) == E_INVALIDARG);
    CHECK(!Step && !Gfx.Busy && !Gfx.UnlockPending && Mapping[0] == 0xa5a5a5a5);
    CHECK(SubmitFull() == S_OK && Step == 3 && Gfx.Busy && !Gfx.UnlockPending);
    CHECK(Captured[42] == 0x08000000 && Captured[53] == 0x04380780 && !Captured[84] && Captured[85] == 0x04380780);
    CHECK(SubmitFull() == DXGI_ERROR_WAS_STILL_DRAWING && Step == 3);
    CHECK(!memcmp(Captured, Mapping, sizeof(Captured)));
    CHECK(!TestTiledGfx(Captured, sizeof(Captured)));

    {
        LG110_SOLID_BLEND Blend = {LG110_BLEND_INVERT, {0x3f800000, 0x3e800000, 0, 0x3f000000}};
        Step = 0;
        Gfx.Busy = FALSE;
        Blend.Control ^= 0x400;
        CHECK(Lg110SubmitSolid(&Gfx, &Target, Full, &Screen, Color, &Blend) == DXGI_ERROR_UNSUPPORTED);
        CHECK(!Step && !Gfx.Busy && !memcmp(Captured, Mapping, sizeof(Captured)));
        Blend.Control ^= 0x400;
        CHECK(Lg110SubmitSolid(&Gfx, &Target, Full, &Screen, Color, &Blend) == S_OK);
        CHECK(Step == 3 && Gfx.Busy && !Gfx.UnlockPending && Captured[44] == 0x78622551u);
        CHECK(!memcmp(Captured + 87, Blend.Rgba, sizeof(Blend.Rgba)));
    }

    Step = 0;
    Gfx.Busy = FALSE;
    Layout = Full;
    ++Layout.Height;
    Box.left = 1919;
    Box.top = 1080;
    Box.right = 1920;
    Box.bottom = 1081;
    Target.Span.SizeBytes = 8192 * 1084 - 1;
    CHECK(Lg110SubmitTiledRect(&Gfx, &Target, Layout, &Box, Color) == E_INVALIDARG && !Step);
    ++Target.Span.SizeBytes;
    CHECK(Lg110SubmitTiledRect(&Gfx, &Target, Layout, &Box, Color) == S_OK && Step == 3);
    CHECK(Captured[53] == 0x04390780 && Captured[84] == 0x0438077f && Captured[85] == 0x04390780);
    Target.Span.SizeBytes = 8847360;
}

static HRESULT
SubmitTexture(void)
{
    return Lg110SubmitTextureRect(&Gfx, &Target, &Linear, &Texture);
}

static VOID
CheckTexture(void)
{
    static uint32_t Expected[LG110_DRAW_STORAGE / 4];
    const LG110_TEXTURE Original = Linear;
    const LG110_TEXTURE_RECT Rect = Texture;
    const uint32_t *Image = Captured + LG110_TEXTURE_IMAGE_OFFSET / 4;
    const uint32_t *Sampler = Captured + LG110_TEXTURE_SAMPLER_OFFSET / 4;

    Gfx.Busy = FALSE;
    Step = 0;
    SubmitResult = S_OK;
    Gfx.Ib.Span.SizeBytes = (uint64_t)LG110_COPY_IB_BYTES;
    memset(Mapping, 0xa5, sizeof(Mapping));
    CHECK(Lg110SubmitTextureRect(&Gfx, &Target, NULL, &Texture) == E_INVALIDARG);
    CHECK(Lg110SubmitTextureRect(&Gfx, &Target, &Linear, NULL) == E_INVALIDARG);
    Linear.Buffer.Device = &Gfx;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Linear = Original;
    Linear.Buffer.Allocation = Target.Allocation;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Linear.Buffer.Allocation = Gfx.Ib.Allocation;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Linear = Original;
    Linear.Buffer.Span.GpuVa = Target.Span.GpuVa + Target.Span.SizeBytes - LG110_CODE_PAGE;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Linear.Buffer.Span.GpuVa = Gfx.Ib.Span.GpuVa + sizeof(Captured);
    CHECK(SubmitTexture() == E_INVALIDARG);
    Linear = Original;
    Linear.Buffer.Span.GpuVa += 8;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Linear = Original;
    Linear.Buffer.Span.SizeBytes = 7680 * 1080 - 1;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Linear = Original;
    --Linear.Width;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Linear = Original;
    --Linear.Height;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Linear = Original;
    Linear.Pitch += 8;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Linear = Original;
    Texture.Source.Right = 1921;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Texture = Rect;
    Texture.Destination.Bottom = 1081;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Texture = Rect;
    Texture.Filter = LG110_TEXTURE_LINEAR + 1;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Texture = Rect;
    Texture.Blend = LG110_TEXTURE_INVERT + 1;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Texture = Rect;
    Gfx.Ib.Span.SizeBytes = LG110_DRAW_STORAGE - 1;
    CHECK(SubmitTexture() == E_INVALIDARG);
    Gfx.Ib.Span.SizeBytes = (uint64_t)LG110_COPY_IB_BYTES;
    CHECK(!Step && !Gfx.Busy && !Gfx.UnlockPending && Mapping[0] == 0xa5a5a5a5);

    CHECK(Lg110PackTextureRect(Expected, sizeof(Expected), Gfx.Ib.Span, Target.Span, Linear.Buffer.Span, &Rect));
    ChangeDuringLock = TRUE;
    CHECK(SubmitTexture() == S_OK && Step == 3 && Gfx.Busy && !Gfx.UnlockPending);
    ChangeDuringLock = FALSE;
    CHECK(!memcmp(Captured, Expected, sizeof(Captured)));
    CHECK(Captured[44] == 0x78000000 && Captured[110] == 0x02013400 && Captured[111] == 1);
    CHECK(Captured[LG110_CODE_PAGE / 4 + 39] == 0xe0000001 && Captured[LG110_CODE_PAGE / 2 + 35] == 0xe0000001);
    CHECK(Image[0] == 0x300000 && Image[1] == 0xa00003 && Image[2] == 0x410e0780 && Image[4] == 0xf00001);
    CHECK(Sampler[0] == 0x92 && Sampler[2] == 0x20000000);
    CHECK(SubmitTexture() == DXGI_ERROR_WAS_STILL_DRAWING && Step == 3);
    CHECK(SubmitFull() == DXGI_ERROR_WAS_STILL_DRAWING && Step == 3);
    CHECK(!memcmp(Mapping, Expected, sizeof(Expected)));
    Gfx.Busy = FALSE;
    Step = 0;
    CHECK(SubmitTexture() == S_OK && Step == 3 && Gfx.Busy);
    CHECK(Captured[44] == 0x7cc22611 && Sampler[2] == 0x20500000);
    CHECK(Lg110PackTextureRect(Expected, sizeof(Expected), Gfx.Ib.Span, Target.Span, Linear.Buffer.Span, &Texture));
    CHECK(!memcmp(Captured, Expected, sizeof(Captured)));
    for (unsigned i = LG110_DRAW_STORAGE / 4; i < sizeof(Mapping) / sizeof(*Mapping); ++i)
        CHECK(Mapping[i] == 0xa5a5a5a5);
    Texture = Rect;
    Texture.Blend = LG110_TEXTURE_ALPHA;
    Step = 0;
    Gfx.Busy = FALSE;
    CHECK(SubmitTexture() == S_OK && Step == 3 && Gfx.Busy);
    CHECK(Captured[44] == 0x7cc22631 && Sampler[2] == 0x20000000);
    Texture.Blend = LG110_TEXTURE_INVERT;
    memcpy(Expected, Captured, sizeof(Expected));
    Expected[44] = 0x78622551u;
    Step = 0;
    Gfx.Busy = FALSE;
    ChangeDuringLock = TRUE;
    CHECK(SubmitTexture() == S_OK && Step == 3 && Gfx.Busy && !Gfx.UnlockPending);
    ChangeDuringLock = FALSE;
    CHECK(!memcmp(Captured, Expected, sizeof(Captured)));
    Texture = Rect;
}

static VOID
CheckFailures(HRESULT (*Send)(void))
{
    Step = 0;
    Gfx.Busy = FALSE;
    SubmitResult = S_OK;
    Callbacks.pfnSubmitCommandCb = NULL;
    CHECK(Send() == DXGI_ERROR_UNSUPPORTED && !Step && !Gfx.Busy);
    Callbacks.pfnSubmitCommandCb = SubmitGfx;
    LockResult = E_OUTOFMEMORY;
    CHECK(Send() == E_OUTOFMEMORY && Step == 1 && !Gfx.Busy && !Gfx.UnlockPending);
    Step = 0;
    LockResult = S_FALSE;
    CHECK(Send() == E_FAIL && Step == 1 && !Gfx.Busy && !Gfx.UnlockPending);
    Step = 0;
    LockResult = S_OK;
    Address = NULL;
    CHECK(Send() == E_FAIL && Step == 2 && !Gfx.Busy && !Gfx.UnlockPending);
    Step = 0;
    Address = (BYTE *)Mapping + 1;
    CHECK(Send() == E_FAIL && Step == 2 && !Gfx.Busy && !Gfx.UnlockPending);
    Step = 0;
    Address = Mapping;
    UnlockResult = DXGI_ERROR_DEVICE_REMOVED;
    CHECK(Send() == DXGI_ERROR_DEVICE_REMOVED && Step == 2 && Gfx.Busy && Gfx.UnlockPending);
    CHECK(Send() == DXGI_ERROR_WAS_STILL_DRAWING && Step == 2);
    Gfx.Busy = Gfx.UnlockPending = FALSE;
    Step = 0;
    UnlockResult = S_OK;
    SubmitResult = DXGI_ERROR_DEVICE_HUNG;
    CHECK(Send() == DXGI_ERROR_DEVICE_HUNG && Step == 3 && Gfx.Busy && !Gfx.UnlockPending);
    CHECK(Send() == DXGI_ERROR_WAS_STILL_DRAWING && Step == 3);
    Step = 0;
    Gfx.Busy = FALSE;
    SubmitResult = S_FALSE;
    CHECK(Send() == E_FAIL && Step == 3 && Gfx.Busy && !Gfx.UnlockPending);
}

int main(void)
{
    Callbacks.pfnLock2Cb = Lock;
    Callbacks.pfnUnlock2Cb = Unlock;
    Callbacks.pfnSubmitCommandCb = SubmitGfx;
    memset(Mapping, 0xa5, sizeof(Mapping));
    CheckLegacy();
    CheckFullSize();
    CheckFailures(SubmitFull);
    CheckTexture();
    CheckFailures(SubmitTexture);
    puts("LG110 WDDM RECTLIST: legacy, tiled 1080p, linear texture, 128 KiB capture, private KMD rebuild and queue errors: PASS");
    return 0;
}
