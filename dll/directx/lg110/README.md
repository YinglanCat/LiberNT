# LG110 user-mode packet construction

`lg110_packets` is a static C library. The parent can include it with
`add_subdirectory(lg110)`. Its output is the **body of one XDMA indirect
buffer (IB)**. Device registration, DDI exports and submission belong to
separate integration work. The builders in [lg110_packets.h](lg110_packets.h)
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

1. **KMD / INFO_NEEDED:** provide per-context GPU mappings, access rights,
   residency, validated DMA submission, synchronization and completion.
   A span describes bytes remaining at a mapped VA. The KMD must independently
   check packet contents, allocation bounds, aliases and ownership, including
   the IB itself. `loonggpu_kms.c:278–284` reports DMA IB start alignment 256;
   the uploader owns GPU placement. `loonggpu_ib.c:138–166` and
   `loonggpu_xdma.c:90–143` put VM flush, VMID, ring dispatch and fencing on
   the kernel side. First board check: fill a guarded mapped buffer, wait for
   completion, copy to a second mapping, wait again and compare every byte
   and both guards after CPU synchronization. Record the engine and fence.
2. **Shader and draw / INFO_NEEDED:** the public [lg1xx Gallium snapshot](https://github.com/leesin872/lg110-open-gpu/tree/db2c49b86b9459f44abe73b7c2f2202bdc031cad/src/userspace/mesa-lg1xx/src/gallium/drivers/lg1xx)
   has MIT identifiers on `lg1xx_screen.c`, `lg1xx_context.c`, `lg1xx_compiler.c`,
   `lg1xx_encoder.h` and the inspected `lg1xx_aco` instruction selection,
   pipeline and assembler sources. These are leads for independent work.
   The separate `truth/isa` tables need their own provenance and reuse review.
   [Reported limitations](https://github.com/leesin872/lg110-open-gpu/blob/db2c49b86b9459f44abe73b7c2f2202bdc031cad/KNOWN-ISSUES.md)
   include indexed draws, texture sampling and GPU faults. Obtain verified
   shader encodings, resource bindings and draw-state vectors for LG110.
   The captured `lg100_cp.bin` digest matches the project's documented firmware;
   [license §2.1.2](https://github.com/leesin872/lg110-open-gpu/blob/db2c49b86b9459f44abe73b7c2f2202bdc031cad/firmware/LOONGGPU-firmware-EULA.txt)
   is a Linux exception. Confirm LiberNT distribution terms separately.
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
coverage on the CPU. The board check above exercises actual engine execution.

### QA612 hardware run on AOSC

Compile in this directory against the installed DKMS public UAPI. Run as an
ordinary user with access to the render node. The default invocation checks
identity, queue capabilities, context, private mappings and residency. Explicit
submission uses only these mappings. The render file owns the context, list,
VA bindings and BO handles; closing it retires them together.

```sh
cc -std=gnu11 -O2 -Wall -Wextra -Werror -I/usr/src/loonggpu-1.0.2/include \
   tests/aosc.c lg110_packets.c -o /tmp/lg110-aosc
/tmp/lg110-aosc --submit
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
