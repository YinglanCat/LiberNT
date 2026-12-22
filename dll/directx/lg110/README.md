# LG110 user-mode driver and XDMA packet construction

The render child `LGVRAM\LG110` loads `lg110kmd.sys` and registers
`lg110um.dll` for DXGI. `lg110_packets` builds XDMA indirect buffers (IBs)
and GFX rectangle programs. Both the UMD and the kernel link the builders so
the kernel can independently reconstruct every byte it will execute.

The builders in [lg110_packets.h](lg110_packets.h)
accept a CPU output buffer and capacity in DWORDs, a destination GPU span,
a source span or 32-bit pattern, and a byte count. They return the padded
DWORD count, or zero with the output untouched on rejection.

`Lg110BuildXdmaCopyRect` takes two spans beginning at the respective top-left
pixels, two independent byte pitches, row bytes and row count. It emits one
linear packet per row with a single padded tail. This keeps the command form
identical to the production linear copy while allowing different surface layouts.
The rectangle must fit both mappings through the end of the last row. The
builder accepts up to 65,535 rows of 65,535 eight-byte elements, with each
extent below 4 GiB. Use a separate path for odd BGRA pixel boundaries; rounding
outwards would overwrite neighboring pixels.

## WDDM adapter discovery and transfers

The parent already includes this directory. With `REACTOS_WDDM_TARGET_LEVEL`
at least 2000, `lg110um` builds a DLL with [OpenAdapter10_2](adapter.c) as
its sole export. This matches [Microsoft’s D3D11 initialization contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/initializing-communication-with-the-direct3d-version-11-ddi).
Build `lg110_hardware` and `lg110_standard` explicitly for the direct DDI and
public D3D11 tests, respectively. See [QA612 deployment](../../../drivers/directx/lg110/README.md#qa612-deployment)
for the matching kernel catalog and driver package.

* `Identify` requires a hardware render adapter. The internal child reports
  its PCI parent's bus number and slot so dxgkrnl can read the physical IDs.
  A successful `KMTQAITYPE_PHYSICALADAPTERDEVICEIDS` query must identify
  physical adapter 0 as `0014:7a25` revision `01`. Only `STATUS_NOT_SUPPORTED`
  or `STATUS_INVALID_PARAMETER` permits the private identity fallback. A
  conflicting PCI ID or a software adapter ends the open. Both discovery
  routes require the [version 2 private reply](layout.h) for device creation:
  signature, structure sizes, hardware IDs, 16 KiB allocation granularity and
  256 KiB command allocation must match.
* `GetSupportedVersions` offers the native WDDM 2.0 DDI once paging, fences,
  virtual submission and a GPU-MMU copy node are available. `CreateDevice`
  creates a paging queue, a virtual context, a monitored fence and a mapped
  command allocation. The verified GFX engine enables additional Draw and DXGI
  callbacks. `GetCaps(D3D11DDICAPS_3DPIPELINESUPPORT)` returns a **zero mask**.
  The [native D3D11 runtime](../wine/d3d11/native.cpp) intersects that mask
  with the requested levels before creating the KMT device. For DWM's FL 11.0,
  10.1 and 10.0 requests this stage returns `DXGI_ERROR_UNSUPPORTED`. The
  direct DDI test exercises the WDDM callbacks independently of that negotiation.
* [resource.c](resource.c) handles single-sample, one-level BGRA8, staging
  uploads, shared opens, constant buffers and private TILED4 render backing.
  A shared surface's linear image is authoritative between draws because a
  peer can change its pixels. Blending reads the destination. Rounded coverage
  and color keys can discard pixels, so they also need the latest background
  even with blending disabled. The UMD imports the clipped rectangle with a
  point-sampled pass or a mapped copy, skipping the read for opaque draws that
  overwrite every pixel. After the fence, it publishes the clipped area via a
  tiled-to-linear copy. `ReadTiles` reads aligned interiors in 64-byte 4×4 tiles and handles
  partial edges per pixel. Private dual-use textures track the latest backing.
  A failed shared publication keeps the peer-visible linear image authoritative
  and propagates through EVENT and Present. The graphics kernel preserves the
  access granted to each NT handle across GPU VA, CPU lock and presentation.
* GDI surfaces in `B8G8R8X8_UNORM` use linear `LG110_LAYOUT_BGRX8` (kind 5).
  Initial uploads, staging, updates and same-format copies preserve the bytes.
  Shared creation uses BGRA8. Read-only and writable BGRX8 imports both
  expose an SRV; write access controls updates and copies into the resource.
  The SRV and draw descriptors
  force alpha to ONE, so the unused X byte cannot make a window transparent.
  Tiled render targets use BGRA8, and copies between BGRX8 and BGRA8 are rejected.
* `Lg110SubmitFill` and `Lg110SubmitCopy` use a virtual XDMA context, runtime
  device callbacks and an idle CPU-lockable IB with 256-byte aligned GPU VA.
  The former fills a tightly packed surface with a packed pixel word; the latter
  takes a source box or the whole surface and destination X/Y. Both lock the IB,
  encode, unlock and call [SubmitCommandCb](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/ns-d3dumddi-_d3dddicb_submitcommand)
  with one context and a byte length. `S_OK` means runtime acceptance. Keep
  all bindings pinned and `Busy` set through fence completion. Quarantine
  the slot on unlock or submit errors until the owner recovers it.

## Input assembly and restricted DWM shaders

[resource.c](resource.c) stores default and immutable vertex and index buffers
in UMD memory. Immutable buffers require initial data. Default buffers support
byte-range updates and copies. The input assembler (IA) tracks 32 vertex slots
with independent byte offsets and strides, plus an R16_UINT or R32_UINT index
buffer. Destroying a buffer clears its bindings. [pipeline.c](pipeline.c)
accepts up to 32 layout elements, each with one to four 32-bit float components,
a DWORD-aligned offset and a per-vertex or per-instance classification. Elements
sharing a slot must agree on classification and step rate.

For RECTLIST, `Draw`, `DrawIndexed` and their instanced forms assemble a quad
from a strip or list. The UMD applies the start index, base vertex and instance
offsets during fetch, evaluates vertex IDs or position/UV inputs on the CPU,
checks the corners and interpolation axes, and clips to the viewport, scissor
and target. The KMD receives a bounded rectangle program rather than the IA
buffers. [tests/umd.c](tests/umd.c) covers layout validation, buffer lifetime,
indexed fetch, base vertex and instance stepping.

The restricted SM4 translator recognizes **22/22 DWM entries** from
[gpud3dshader.h](../../../base/system/dwm/gpud3dshader.h): `QuadVS`, `LayerVS`,
`VisualVS` and the 19 pixel programs below. This count measures translation
of the corpus. Each draw must also satisfy the geometry, resource, constant
and blend restrictions for the selected program.

* `SolidPS` supplies a color. `CopyPlainPS`, `WindowOpaquePS`, `PointerPS`,
  `BlurCopyPS`, `PictureLayerPS` and `BackdropPlainPS` use the supported sample,
  alpha, modulation and capture forms. `CopyPS` adds cropping and sRGB encoding;
  the full HDR path also needs FP16 textures.
* `WindowPlainPS` samples the window, computes rounded coverage in local or
  capture coordinates and discards zero-coverage pixels. Output alpha is
  opacity times coverage; the shader multiplies sampled RGB by that alpha.
  `WindowPS` adds color-key discard, opaque, straight and premultiplied inputs,
  frame composition and shell panel glass.
* `ChromePS` computes rounded coverage relative to the client rectangle in
  screen coordinates. It discards uncovered pixels and scales all four sampled
  channels by opacity times coverage. `BorderPS` needs only geometry and brush
  constants. It subtracts the inset rounded rectangle's coverage from the outer
  coverage, discards the empty part and exports a premultiplied border color.
* `FilterInnerPS` clamps to the crop. `FilterPS` can also mirror on X or Y:
  fold the active coordinate over a period of two extents, then clamp to texel
  centers. The UMD snapshots the constants and unrolls a center sample and up
  to 32 symmetric pairs (65 samples). Each sample issues four quad groups and
  waits before register reuse. The shader accumulates RGBA and restores coverage
  before export. The longest clamped and mirrored programs occupy 2,698 and
  3,746 DWORDs respectively. The latter uses 14,984 bytes of a 16 KiB code page.
  For ordered, finite bounds, `med3(x, low, high)` implements clamp. This
  follows the hardware findings in `lg1xx_aco_isel.cpp:2542–2605` in the
  snapshot below: the encoder exposes MIN_F32 but the reported LG110 probe
  favors three-register MED3_F32. Extent transforms use a zero lower bound
  because they operate on nonnegative UVs.
  `tests/texture.c` compares the generated instructions to the public Mesa
  encoder when built with `LG110_MESA_DIFF`.
* `ProgressivePS` selects a top or bottom gradient and layer 0–4 over a full
  vertical UV range. `ShadowPS` point-samples a two-row `R32G32_FLOAT` lookup
  texture and can discard pixels outside rounded corners.
* `KawasePS` specializes a bounded tap list for reduction, downsampling and
  upsampling. Its final saturation/noise variant requires full UVs, integral
  capture coordinates and scale, and a noise modulus of five.
* `BackdropPS` covers the material, glass and normal cases. `VisualPS` selects
  a surface, brush or blurred backdrop and accepts up to two transformed clips.
  The UMD selects the active resource and sampler before encoding a draw.

### Inverse-color blending

[view.c](view.c) checks both `GraphicsReady` and `InverseBlendReady` when
creating and binding the inverse blend state. The RGB factors are
`INV_DEST_COLOR` and `INV_SRC_COLOR` with ADD; alpha uses ZERO and ONE to
preserve destination alpha. Thus RGB is `S * (1 - D) + D * (1 - S)`: black
mask channels keep the destination and white channels invert it. Solid draws
and textured draws (including `PointerPS`) encode `LG110_BLEND_INVERT`
(`0x78622551`, state slot 40, IB DWORD 44). The texture request selects
`LG110_TEXTURE_INVERT` (3). The [kernel probe](../../../drivers/directx/lg110/README.md#inverse-color-verification)
controls availability independently of ordinary straight and premultiplied blends.

## Production evidence

The AOSC capture `perf/aosc-gpu.txt:74–119,157–194` identifies the render
function as `0014:7a25` rev 01 (LG100 series LG110) and display as
`0014:7a36` rev 02. GLX reports accelerated GL 2.1 / GLES 2.0, Mesa 18.3.6,
LLVM 8.0.1. The installed packages are [loonggl 2:1.0.2+lnd25.1-2](https://github.com/AOSC-Dev/aosc-os-abbs/tree/a965b89a65ab7f547bdc1acea1062a26e6164248/runtime-display/loonggl),
[loonggpu-kernel-dkms 2:1.0.2+lnd25.1-1](https://github.com/AOSC-Dev/aosc-os-abbs/tree/7aa9f6f5a29810d761508d039e0f0b5668ed48b7/runtime-kernel/loonggpu-kernel-dkms)
and firmware-loongson-graphics 2:1.0.2+lnd25.1. The GL package extracts
prebuilt DRI/GLX/EGL libraries and depends on the binary [loong-gpucomp package](https://github.com/AOSC-Dev/aosc-os-abbs/blob/a965b89a65ab7f547bdc1acea1062a26e6164248/runtime-scientific/loong-gpucomp/autobuild/defines).
GLX identifies this installation; the D3D runtime queries feature levels separately.

The protocol references below are relative to [AOSC-Tracking 42e77cbb](https://github.com/AOSC-Tracking/loonggpu-kernel-dkms/tree/42e77cbbe9a52b2ef0b15097ff1fdcd951c9b8ee).
All 13 referenced driver files matched the local `gfx/loonggpu-1.0.2`
files byte for byte. The implementation uses the wire fields independently.

* `loonggpu/loonggpu_drv.c:386` selects LG100; `loonggpu_common.c:246–263`
  registers XDMA. `loonggpu_cs.c:891–914` and `loonggpu_queue_mgr.c:45–51`
  route DMA IBs to that engine. These fields describe the engine protocol.
* `include/loonggpu.h:479–507`, [loonggpu/loonggpu_xdma.c:1139–1258](https://github.com/AOSC-Tracking/loonggpu-kernel-dkms/blob/42e77cbbe9a52b2ef0b15097ff1fdcd951c9b8ee/loonggpu/loonggpu_xdma.c#L1139-L1258):
  nine little-endian DWORDs: header, height:width (16 bits each), source
  low/high or pattern/zero, destination low/high, source byte pitch or zero,
  destination byte pitch, zero. Header `0x010801c0` selects linear 8-byte
  elements; `0x070800c0` selects 4-byte fill. `loonggpu_xdma.c:606–620,1336–1344`
  and `loonggpu_ttm.c:2010–2045` give the `0x3fffc0` byte cap and final
  `0x80` NOP padding to eight DWORDs. An odd element left over when splitting
  rows becomes another packet; the next VA advances by the encoded area.
* `loonggpu_mmu.c:410`, `loonggpu_vm.c:2152–2158`, `include/loonggpu_vm.h:45`
  and `loonggpu_kms.c:482–487` give the conservative mapped VA interval
  `[1 MiB, 2^40 − 1 MiB)`. Only the requested range is consumed. The builders
  require whole, naturally aligned elements, nonzero lengths, and disjoint
  copy ranges. The direct VRAM addressing flag (`include/loonggpu_xdma.h:4`)
  and physical aperture addresses lie outside this interval.

## Integration gates

1. **KMD:** the [kernel driver](../../../drivers/directx/lg110/README.md)
   validates resident bindings, captures the IB and shader storage, and
   rebuilds each command for private GPU addresses. On the board, require
   CP identity, successful engine probes, fence completion and pixel checks.
2. **Shader and draw:** the public [lg1xx Gallium snapshot](https://github.com/leesin872/lg110-open-gpu/tree/db2c49b86b9459f44abe73b7c2f2202bdc031cad/src/userspace/mesa-lg1xx/src/gallium/drivers/lg1xx)
   has MIT identifiers on `lg1xx_screen.c`, `lg1xx_context.c`, `lg1xx_compiler.c`,
   `lg1xx_encoder.h` and the inspected `lg1xx_aco` instruction selection,
   pipeline and assembler sources. These are leads for independent work.
   The separate `truth/isa` tables need their own provenance and reuse review.
   [Reported limitations](https://github.com/leesin872/lg110-open-gpu/blob/db2c49b86b9459f44abe73b7c2f2202bdc031cad/KNOWN-ISSUES.md)
   include indexed draws, texture sampling and GPU faults. The restricted
   path resolves quad indices and selects a single sample source in the UMD.
   General control flow and simultaneous texture inputs require wider support.
   Follow the [reference and firmware licence rules](../../../drivers/directx/lg110/README.md#reference-code-and-firmware-licensing)
   for the optional host compiler, Linux comparisons and separate CP firmware.
3. **D3D11:** `dll/directx/wine/d3d11/d3d11_main.c:293–301` uses adapter zero
   for default hardware creation. `dxgi/reactos.c:729–748,823–960` ranks
   render-capable hardware before software and considers output ownership and
   preferences. `d3d11/native.cpp:2581–2648,2685–2735` queries the DX11 UMD
   by LUID, loads `OpenAdapter10_2` and checks callbacks, versions and caps.
   The runtime also has DX12 and Vulkan bridges. DWM checks the registered
   DX11 name itself and passes an explicit adapter with driver type UNKNOWN.
4. **DWM:** `base/system/dwm/gpud3d.cpp` (`CreateDevice`, `CheckSharedSurfaceSupport`,
   `CreateShaders`) tries hardware for the primary output before software.
   It requests FL 11.0/10.1/10.0, verifies vendor/device and LUID, and reopens
   a shared BGRA8 texture. The selection log reports KMT's render/software
   classification, DXGI IDs, LUID and obtained level. A missing positive render
   indication yields `unknown` unless the existing software fallback applies.
   Shader creation (`vs_4_0`, `ps_4_0`) and swap-chain setup precede the later
   initialization log. `perf/lastboot.log:121–122` captured Basic Render followed
   by the old unconditional scanout claim. Actual scanout needs independent
   presentation and display-controller evidence.

## Test

From this directory run `cc -std=c11 -Wall -Wextra -Werror lg110_packets.c tests/packets.c -o /tmp/lg110_packets_test && /tmp/lg110_packets_test`.
`ENABLE_ROSTESTS` also builds `lg110_packets_test`; `dwmstack_apitest gpu_layout`
exercises the three diagnostic labels. Packet tests check encoded words and
coverage on the CPU.

`ENABLE_ROSTESTS` adds `lg110_umd_test`. It substitutes KMT identity and runtime
callbacks, checks callback order and errors, and passes submitted words to the
KMD validator with independent mappings. The 37-test host run in `gfx/tests.log`
includes IA, shared BGRX8 imports, solid and `PointerPS` inverse blending, and
the restricted compositor cases. The [residency test](../../../drivers/directx/lg110/tests/residency.c)
passed **1,846 checks**, including private reconstruction and rejection before
ring publication when inverse blending is disabled or its IB is altered.

### Offline shader compilation

[tests/nir/run.py](tests/nir/run.py) compiles the DWM HLSL with vkd3d and
checks SM4 signatures, restricted translation and the Mesa NIR frontend.
For the separate general ISA experiment, run from this directory on a Linux
x86-64 host with the generated Mesa, vkd3d and host WDK files available:

```sh
python3 tests/nir/run.py --build "$F" --host-build "$B/host-tests" \
    --mesa-build "$MESA_BUILD" --lg1xx "$LG110_OPEN_GPU" --single-mip \
    --ps tests/nir/sample.hlsl
```

`gfx/nir.log` records **17/22** DWM entries and **3/3** independent pixel
shaders producing ISA through the adapted compiler. The raw backend accepted
0/22 and 1/3 respectively. The single-mip lowering replaces offset-free
`SampleLevel(..., 0)` with implicit sampling only for a mip-0 view, clamp,
matching point or linear min/mag filters, zero bias and a LOD range containing
zero. The five expected rejections are `FilterPS`, `FilterInnerPS` and
`KawasePS` (dynamic constant-buffer indexing), `ShadowPS` (texel fetch) and
`VisualPS` (multiple texture/sampler pairs). Their restricted rectangle forms
specialize known state at draw time. The offline test checks generated words
and bindings; the shipping DLL links the restricted translator.

### Host packet and sharing checks

The Mesa comparison in [tests/texture.c](tests/texture.c) matched 28 crop
and 79 sRGB DWORDs for `CopyPS` and 127 DWORDs for `WindowPlainPS` UV saves,
coverage, discard and export. After the common 11-DWORD prologue it matched
2,687 DWORDs for `FilterInnerPS` and 3,735 each for `FilterPS` X and Y.

[BorderShader](tests/shader.c) flips each bit of the 824-DWORD
[`BorderPS` input](tests/border.h) once (26,368 single-bit mutations). A change
to the constant-buffer size (DWORD 5) or temporary register count (DWORD 13)
must translate identically when the new count is in the range 6–4,096. Every
other single-bit change must fail and leave the output untouched.

The [two-device test](tests/shared.c) makes the producer's tile stale by
writing `0xff123456` through the peer before a rounded `WindowPlainPS` draw
and `0xff654321` before a color-keyed `WindowPS` draw. With blending disabled,
each draw must preserve the peer's background in both the tile and the
published linear image, leave the adjacent pixel outside the clip unchanged
and complete both the import and the draw.

**QA612 results:** AOSC ran the LiberNT packet builders on LG110 rev 01 via
the DRM render node. In addition to XDMA, `--draw`, `--draw-invert` and
`--texture-bgrx` completed with exact pixel readbacks. The plain window in
`--texture-window` matched. The rounded pass differed at (255,109) and
(255,146): blue was 48 instead of 47, with source and guards intact. The
CPU coverage formula gives 47.499 before quantization. The run stopped at
that comparison (`gfx/mirror/hardware-gfx.log`). The LiberNT run below
exercises a separate kernel submission and presentation path.

### QA612 hardware run on AOSC

Compile in this directory against the installed DKMS public UAPI. Run as an
ordinary user with access to the render node. The default invocation checks
identity, queue capabilities, context, private mappings and residency. Explicit
submission uses only these mappings. The render file owns the context, list,
VA bindings and BO handles; closing it retires them together.

```sh
cc -std=gnu11 -O2 -Wall -Wextra -Werror -I/usr/src/loonggpu-1.0.2/include \
   -DLG110_AOSC_TEXTURE tests/aosc.c lg110_packets.c draw.c texture.c -o /tmp/lg110-aosc
/tmp/lg110-aosc || exit 1
for mode in submit draw draw-gtt draw-1080p draw-1080p-gtt draw-blend draw-invert texture \
            texture-linear texture-opaque texture-bgrx texture-alpha texture-extent texture-picture texture-resolve \
            texture-backdrop texture-srgb texture-filter texture-window texture-mirror \
            texture-composite texture-border texture-progressive texture-shadow \
            texture-kawase texture-material texture-visual; do
    /tmp/lg110-aosc "--$mode" || break
done
```

On the 3A6000 / LS7A2000, AOSC reported GPU 7a25 rev 01, 16 KiB VA alignment,
DMA ring mask 1, IB start alignment 256 and size alignment 8. Both 24-word
IBs passed. Fence 1 completed a 1920×1080×4-byte fill. CPU readback checked
the fill and untouched second BO, then replaced the source with a different
value at every pixel. Fence 2 completed a copy. The test checked all 8,294,400
bytes of both surfaces and the surrounding guard regions. This exercises
LiberNT's packet builders on LG110 with AOSC's VM, scheduler and fence driver.

Fence 3 completed a 640×359 BGRA rectangle from (16, 21) on a 4096-byte
pitch to (82, 95) on a 7680-byte pitch, using one 3232-DWORD IB. The CPU
compared both 8 MiB allocations against the expected images, including every
pixel outside the destination and the untouched guards. The matching host test
also changes each DWORD separately and checks rejection by the KMD validator.

`--texture-backdrop` covers a negative screen origin, capture region and fixed
opacity. `--texture-srgb` checks the crop and a 16-step transfer curve.
`--texture-filter` checks a horizontal five-sample kernel and a vertical
three-sample kernel with fractional offsets, including crop boundaries,
untouched pixels, the source and guards. `--texture-window` draws a plain
window, then a rounded window over it. Expect 7,540 discarded pixels to retain
the first pass and 1,044 pixels to have partial coverage. `--texture-mirror`
checks both axes on a 32×16 crop with offsets of 3.25 texels and one full
mirror period plus 5.5 texels.

`--texture-composite` runs five `WindowPS` cases: color keys with sRGB and
premultiplied input, frames with opaque and straight-alpha input, and shell
panel glass. `--texture-border` runs five `BorderPS` cases (strip, ellipse,
square, unit and thin) without a source buffer. Check clipping, premultiplied
blending, empty interiors, discarded and partially covered pixel counts and
guard regions. Stop on the first failure and save the mode's output and the
matching kernel log.

`--texture-progressive` checks both directions and first, middle and last
layers. `--texture-shadow` checks a padded two-row float table and rounded
discard. `--texture-kawase` covers reduction, down/up passes, saturation and
noise. `--texture-material` checks mica, glass and normal backdrop output;
`--texture-visual` exercises the clip stack, surface alpha modes, brush and
blur. `--texture-bgrx` varies X from 0 to 255 and compares point and linear
sampling against a BGRA8 control.

`--draw-invert` isolates the two RGB factors (`0x78622351`, `0x78622511`)
before trying the combined DWM word `0x78622551`. Each case clears the target,
draws a partial rectangle and checks the first readback, preserved destination
alpha, IB and guards. For the combined word expect `0x5d6f73b7` inside the
rectangle and `0x5d645a23` outside.

To isolate inverse-color blend factors under the installed AOSC driver, run
in the accelerated desktop session:

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror tests/blend_aosc.c -o /tmp/lg110-blend \
   $(pkg-config --cflags --libs egl glesv2)
/tmp/lg110-blend --bgra
```

Require the LG110 renderer and zero mismatches for A through D. Use `--case`
with one letter to isolate a draw for command capture. Dropping `--bgra`
selects RGBA. `--allow-other` is for testing the oracle with a reference
renderer. Compare command words and pixel results with `--draw-invert`.

### QA612 hardware run on LiberNT

Run [lg110_hardware.exe](tests/hardware.c) in an interactive session. It
selects the KMT adapter registered for `lg110um.dll` and uses `d3dumdrt.dll`
callbacks. Require **20 readbacks across two devices (1,196,032 pixels)**:

* Five 256×256 private target reads check a solid rectangle, texture sampling,
  plain window opacity, full discard and scissored rounded coverage. The full
  discard must preserve all 8,192 pixels of the preceding window.
* Eight 256×256 reads check four `DrawIndexed` cases: R16_UINT and R32_UINT,
  each with list and strip topology. Each case checks the clear and then the
  drawn quad with a nonzero byte offset and start index.
* Two 256×256 target reads check the X and Y mirror filters. Each checks 88
  filtered pixels inside the scissors and the blue clear elsewhere.
* Two 128×64 source reads bracket the textured draws.
* Three 256×256 shared reads check straight-alpha blending on the peer, a peer
  clear observed by the producer and premultiplied blending on the peer.

Require zero mismatches on every readback, successful teardown and exit code zero.

[lg110_standard.exe](tests/standard.cpp) reports the first failing stage,
shader entry where applicable and HRESULT. Use these modes to isolate
compiler, device negotiation and drawing failures:

* `lg110_standard.exe --compile-only [Entry]` compiles all 22 DWM entries or
  one named entry such as `WindowPlainPS`, without creating a device.
* `lg110_standard.exe --handshake` traces KMT identity, the DX11 UMD name,
  `CopyReady`, `GraphicsReady` and `InverseBlendReady`, GPU MMU and node
  metadata, DXGI outputs and the `OpenAdapter10_2` version and capability
  queries. It checks for native WDDM 2.0 build 9 and attempts
  `D3D11CreateDevice`. On success it checks BGRA8
  support, reports 1× and 2× quality levels (1× required), reopens a shared
  texture and creates sampler and blend states and two EVENT queries. It skips
  shader compilation and drawing.
* `lg110_standard.exe --draw-only` requests the explicit LG110 adapter, checks
  its LUID and UMD, then uses `QuadVS` and `SolidPS` for a 64×32 clear and
  scissored draw with staging readback.
* `lg110_standard.exe --draw-indexed` uses a position/UV layout, immutable
  vertex and R16_UINT index buffers and `DrawIndexed(6, 1, base)` with base
  vertices 0 and 4. Each draw has its own expected rectangle.
* `lg110_standard.exe` additionally reopens a shared BGRA8 texture, attempts
  all 22 shader entries and checks sampler and blend states. The draw checks
  include point and linear `CopyPlainPS` and a `PointerPS` inverse mask.

Every device mode requests FL 11.0, 10.1 or 10.0 and checks
`GetDeviceRemovedReason` on a created device. With the current zero pipeline
mask, expect `--handshake` to report the missing requested pipeline even when
the native WDDM 2.0 DDI is available. The draw and readback steps above require
successful device creation. Record DWM adapter selection and visible scanout
separately from API and fence results.
