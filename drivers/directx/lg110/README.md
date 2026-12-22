# LG110 kernel driver

The PCI owner [lgvram.sys](../lgvram/lgvram.c) binds 0014:7a25 and owns
BARs, power, DMA, CP and the interrupt. The 0014:7a36 display controller leases
cursor and scanout storage through the parent. Its display handoff coordinates
blanking and restoration with the GPU cold start. A resource-free child PDO
`LGVRAM\LG110` exposes the render-only [WDDM miniport](../lgvram/miniport.c).
`lg110` is the kernel library shared by these two drivers.

## PCI ownership and adapter identity

[lgvram.c](../lgvram/lgvram.c) reads a complete type-0 header with
`IRP_MN_READ_CONFIG` and saves the six BAR DWORDs at start. The initial BAR2
lease requires memory decoding. Before engine startup and active render
handoff, `LgCheckPci` also requires bus mastering, the original BARs and
`0014:7a25` revision `01`. The PCI bus driver owns the command register.
`LgPaired` requires the GPU at function 0 and the display at function 1 of
the same bus and device. On resume the parent rechecks PCI state and the
display pairing before restoring render availability. A changed BAR or lost
bus-master bit leaves the render path unavailable. The
[lease tests](../lgvram/tests/lease.c) exercise both failure and recovery.

For initial publication the parent requires an interrupt, verified VM
transfers, 4 KiB GPU pages and registered display recovery callbacks.
[child.c](../lgvram/child.c) reports an internal bus and forwards the parent's
bus number and packed device/function address. This lets
[dxgkrnl](../dxgkrnl/d3dkmt.c) query the real PCI header for KMT while the
parent retains the BARs and IRQ. The [UMD](../../../dll/directx/lg110/adapter.c)
checks hardware render type and uses the private identity when the physical
query is unavailable. A conflicting physical identity fails the open.

[adapter.c](adapter.c) answers `DXGKQAITYPE_UMDRIVERPRIVATE` with the exact
[version 2 structure](../../../dll/directx/lg110/layout.h). `CopyReady`
requires GPU MMU, virtual submission, fences and room for the 256 KiB command
allocation. `GraphicsReady` additionally requires verified graphics, and
`InverseBlendReady` requires both earlier gates and a successful inverse probe.
Deploy the matching UMD and miniport together. These fields control private
operations; the UMD advertises a zero D3D11 pipeline-level mask.

## Render path

* [owner.c](../lgvram/owner.c) partitions BAR2 around the live POST frame,
  scanout, cursor, VBIOS, engine resources and private submission storage.
  VidMm sees one CPU-visible local segment. The parent DMA adapter supplies
  device addresses for the common buffer used to stage paging operations.
* [execute.c](../lgvram/execute.c) initializes the CP, MMU, IH and rings while
  both CRTCs are disabled. After display restoration it verifies VMID 1 XDMA
  fill and pitched copy, then runs the requested graphics checks. WDDM uses
  40-bit GPU VA with 4 KiB pages and 9/9/10 index bits from leaf to root.
  The root has 1,024 entries (8 KiB) and 4 KiB alignment. The 16 KiB native
  self-test configuration is separate from the WDDM page-table layout.
* [residency.c](residency.c) checks page ownership and permissions and takes
  a full 128 KiB graphics snapshot including programs and descriptors. The
  kernel derives a bounded request, reconstructs the original image and
  compares it before rebuilding for private mappings. Storage and source are
  read-only; the target is writable. The texture path validates UV and color
  parameters as integer bit patterns so the kernel uses no floating point.
  Input assembly, including index and instance fetch, stays in the UMD. The
  kernel validates the resulting RECTLIST commands, programs and descriptors.
* `ExecuteRect` recovers the window style, alpha, crop and coverage constants
  from the snapshot. `BorderPS` builds a ring from geometry and brush constants
  without a source. `ShadowPS` uses a two-row `R32G32_FLOAT` lookup table.
  Other sampled rectangles use linear BGRA8 or BGRX8. The resident allocation
  determines width, height, pitch and format. In particular, BGRX8 (layout 5)
  requires the alpha-ONE swizzle even for a writable shared import. Changing
  the descriptor to expose the X byte fails the full image comparison in
  [copy.c](copy.c). The destination is a writable tiled BGRA8 allocation.
* The private rebuild also checks progressive layer parameters, the Kawase
  tap list and optional noise parameters, backdrop material data and the
  selected visual mode with up to two clip transforms. Rebuilding first at
  the submitted addresses catches changes to shader words, constants, sampler
  state and padding. Only the matching image is rebuilt for the private VM.
* `DecodeFilter` recovers the axis, crop, center weight and up to 32 symmetric
  pairs. For `p` pairs, the clamped program has `74 + 82p` DWORDs and the
  mirrored X or Y program has `98 + 114p`. The encoded length includes a
  separate 20-byte adjustment. The largest `FilterPS` program uses **3,746
  DWORDs (14,984 bytes)** of the 16 KiB code page. Reconstruction writes
  directly into private command storage to keep the kernel stack bounded.
* The win32k and dxgkrnl shared-open bridge carries each NT handle's granted
  access. VidMm keeps read-only and writable aliases distinct even in one
  process. CPU mappings, GPU page tables, presentation and subsequent sharing
  must all honor the alias. Deploy `win32k.sys` and `dxgkrnl.sys` together.
* The virtual node serializes COPY and GFX. `PublishIb` validates ownership,
  checks IH status, publishes the ring and verifies VM flush and completion
  fences. Timeout recovery stops the CP and rechecks late fences. Unretired
  DMA keeps the memory pinned until quiescence or proven isolation. Final
  removal closes allocation bindings before allocations and retires the
  remaining context tree under reference counting.

### Inverse-color verification

The [parent INF](../lgvram/lgvram.inf) sets `GpuPageBytes=4096` and
`VerifyGraphics=1`. The normal GFX probe checks a clear and partial rectangle
on a guarded 256×256 tiled target (GFX fences 2/3). `GraphicsReady` requires
the ring probe and this draw verification. `VerifyInverseBlend` is an opt-in
device DWORD, default **0**. At value 1, after the ordinary probe succeeds,
`LgVerifyGraphics` runs two additional passes (GFX fences 4/5):

1. Clear all 65,536 pixels to `0x5d645a23`.
2. Blend `0xac3355cc` into `[17,198) × [29,116)` with state slot 40 set to
   `0x78622551`. Expect `0x5d6f73b7` inside, the original background outside
   and alpha `0x5d` throughout.

The probe compares all pixels on the first readback of each pass and checks
both guard regions, the rebuilt IB and interrupt status. A pixel mismatch
with clean interrupt status leaves ordinary graphics online and inverse
blending disabled. Guard corruption,
invalid command storage, IH faults or fence failures stop engine startup.
The owner clears verification on quiesce and derives readiness again on restart.

The residency decoder checks IB DWORD 44 before dispatch. `Lg110ExecutePrivateRect`
checks the decoded solid control or texture mode 3 again before private rebuild.
Both require `Adapter.InverseBlendReady == TRUE`. The
[residency test](tests/residency.c) covers `FALSE`, noncanonical value 2 and
revocation between those checks. It also flips each control bit separately and
alters target permissions, code, descriptors and padding. Rejections return
`STATUS_INVALID_PARAMETER` with unchanged WPTR, flush and final fences, WDDM
completion fence, interrupt count and DPC count. A valid retry advances the
GFX ring by 32 DWORDs and completes once after both fences match.

## Reference code and firmware licensing

LiberNT uses [GPLv3](../../../COPYING) and preserves the licences in existing
file headers. Follow the [contribution rules](../../../CONTRIBUTING.md#copyright-and-licences)
when comparing the driver to other implementations:

* The [LG1xx Gallium and ACO sources](https://github.com/leesin872/lg110-open-gpu/tree/db2c49b86b9459f44abe73b7c2f2202bdc031cad/src/userspace/mesa-lg1xx/src/gallium/drivers/lg1xx)
  carry MIT identifiers (Copyright 2026 Loongson LG110 (7A2000) open-source
  driver project). The optional host comparisons in `tests/nir/run.py`,
  `tests/draw.c` and `tests/texture.c` under `dll/directx/lg110` use a separate
  checkout. Retain the copyright and [MIT permission notice](https://spdx.org/licenses/MIT.html)
  with any copies or substantial portions, including in redistributed tools.
  The installed drivers build from LiberNT sources. Review other directories,
  including the ISA tables and recorded outputs, separately before reuse.
* Use Linux DRM, gsgpu and the [AOSC DKMS sources](https://github.com/AOSC-Tracking/loonggpu-kernel-dkms/tree/42e77cbbe9a52b2ef0b15097ff1fdcd951c9b8ee)
  to cross-check hardware behaviour only. Implement register transitions and
  packet formats independently. The AOSC package contains mixed file notices;
  its module tag gives no file-level permission. In particular, GPL-2.0-only
  code cannot be combined with this GPLv3 driver. LiberNT also prohibits
  copying GPL code from Linux when the file permits later GPL versions.
  The AOSC host utility `dll/directx/lg110/tests/aosc.c` uses the installed
  [public DRM header](https://github.com/AOSC-Tracking/loonggpu-kernel-dkms/blob/42e77cbbe9a52b2ef0b15097ff1fdcd951c9b8ee/include/loonggpu_drm.h),
  which carries its own MIT grant. Preserve its notices with any copies.
* `lg100_cp.bin` is a separate Loongson binary. The AOSC package
  `firmware-loongson-graphics` version `2:1.0.2+lnd25.1` ships the
  [driver agreement](https://github.com/leesin872/lg110-open-gpu/blob/db2c49b86b9459f44abe73b7c2f2202bdc031cad/firmware/LOONGGPU-firmware-EULA.txt)
  in `/usr/share/doc/firmware-loongson-graphics/copyright`. Section 2.1.2
  concerns software designed exclusively for Linux or its derivatives;
  section 2.1.3 restricts component separation. Obtain confirmation from
  Loongson covering standalone use and redistribution with LiberNT before
  relying on either permission. Keep the binary out of source, build packages,
  disk images and release assets. The digest below checks identity only.

## QA612 deployment

Build `lgvram`, `lg110kmd`, `lg110kmd_inf_files` and `lg110um` together.
The runtime loader looks for separately licensed firmware at
`System32\drivers\loonggpu\lg100_cp.bin` on the target. GPU startup requires
that file; the display controller can use the firmware framebuffer independently.
The [board test instructions](../../../dll/directx/lg110/README.md) separate
AOSC packet tests from a full LiberNT WDDM submission.

After changing `lg110um.dll` or `dwmcore.dll`, regenerate the Code Integrity
catalog with the [ci_catalog target](../../../sdk/cmake/ci.cmake) and relink
`ntoskrnl.exe`. Run the QA612 offline migration check on a saved SYSTEM hive
before staging the package. `qa612-lg110.py` resolves the current files from
`boot/preinstall.Debug.lst` and computes each DLL's PE extent and digest with
[catalog_identity](../../../sdk/lib/ci/catalog.py). Require a passing repeat plan
and `Kernel CI identity verified:` for both DLLs in the rebuilt kernel.
The migration log records whole-file SHA-256 hashes separately. Stage these
**10 files** under `Windows` together:

* `System32`: `ntoskrnl.exe`, `win32k.sys`, `dwmcore.dll`, `lg110um.dll`.
* `System32\drivers`: `dxgkrnl.sys`, `BasicDisplay.sys`, `lgvram.sys`,
  `lg110kmd.sys`.
* `INF`: `lgvram.inf`, `lg110kmd.inf`.

Keep the matching SYSTEM hive and files for rollback. The selective migration
updates the PCI parent package and registers the `LGVRAM\LG110` child with
both services demand-start. In `gfx/gpu-hive.log` the saved hive passed
flat and mapped CMLIB readback (4,419 keys, 10,365 values) and repeat planning.
The diagnostic executables are built separately.

## Sharing BAR2 with 0014:7a36

1. After the lower stack starts, pass a complete type-0 `PCI_COMMON_HEADER`
   and both PnP lists to `Lg110ParseResources`. The supported profile is
   revision 01 with three 64-bit memory BARs. The parser identifies BARs by
   their raw bus addresses, then takes CPU addresses from the corresponding
   translated descriptors. It accepts ordinary memory lengths and checks the
   256-byte BAR0 and 64 KiB BAR4 against the measured profile. BAR2 length
   defines the usable aperture, independently of the installed DDR capacity.
2. Under the allocator lock, pass the full GOP span and every other live
   allocation, scanout and firmware reservation to `Lg110FindVram`. All ranges
   are CPU physical, in bytes, wholly inside BAR2. Overlap between reservations
   is allowed. The search descends from the start of the last MiB, which is
   protected because the VBIOS starts there. Keep the lease registered until
   the DC has stopped using it. `Lg110ValidPlacement` checks geometry only;
   the allocator owns liveness and exclusivity.
3. For two ARGB8888 64x64 slots request 32768 bytes aligned to 16384.
   Map `Cpu.Base` only for `Cpu.Length`. Give the DC the BAR-relative `Offset`.
   The AOSC LS7A2000 GPU/DC window uses bit 48 (`DcAddress`); upstream Linux
   `lsdc_plane.c` programs the low 40 bits of the BAR-based address instead.
   Confirm the active POST route and the same adapter before using the offset.
   AOSC `loonggpu_device.c` distinguishes LS7A2000 (DC revision below 0x10)
   from 2K2000 (0x10). Revalidate on restart.

## Command preparation

`Lg110PrepareCp` stages the pinned AOSC `lg100_cp.bin` (41,600 bytes) in
caller-provided, aligned, private storage. Allocate `LG110_CP_WORDS` words
outside the kernel stack. The native little-endian words are the complete
image, including word zero. The function hashes the staged copy with the
existing `RsnaSha256` primitive. Only success publishes the word count.
The production loader checks its firmware write pointer in **bytes**.

`Lg110PlanCopy` prepares one linear VRAM-to-VRAM IB, an indirect packet and
a 32-bit polling fence. Pass two distinct live allocations, a byte count and
source/destination offsets aligned to 64 bytes, a 256-byte-aligned IB address
(`loonggpu_ib.c:37` and `LOONGGPU_INFO_HW_IP_INFO` on QA612), and a coherent snapshot of a
serialized queue. Ring/IB/fence addresses are GPU addresses of independently
owned GTT storage in a zero-based GART. Ring indices and capacity are in
32-bit words. One word stays free to distinguish full from empty. The caller
owns the sequence and must distinguish it from the current writeback value.
The output is a CPU-side plan. Hardware execution requires verified CP startup,
GART mappings, queue ownership, visibility barriers, writeback and recovery.

## DMA mappings and submission checks

`Lg110StageGartPtes` prepares VMID 0 leaves in private RAM from stable DMA
addresses supplied by the device owner. AOSC `loonggpu_device.c:402–414`
sets the zero-based GART to 128 MiB for 4 KiB pages or 256 MiB for 16 KiB.
`loonggpu_mmu.c:165–186,293,376–384`, `loonggpu_ttm.c:1405–1418` and
`include/loonggpu_vm.h:32–35` define ordinary present leaves (bit 0), write
permission (bit 3) and device DMA limits. `loonggpu_gart.c:244–266` consumes
page DMA addresses. The owner supplies the negotiated width, pins the pages,
publishes the table and flushes the translation cache before dispatch.

`Lg110ValidateXdmaIb` checks a captured IB against the owner's resident mappings,
access rights, backing offsets and GPU address space. Keep the snapshot and
bindings immutable until the fence completes. For `Lg110XdmaCopyRect`, `Bytes`
is the row length; `Rows`, `SourcePitch` and `DestinationPitch` determine the
bounds. Validate both complete footprints, including padding, for aliases and
check each packet's exact row addresses. Linear requests set all three geometry
fields to zero. See the [hardware test](../../../dll/directx/lg110/README.md).

## LG110 CP cold start (`boot.h`)

`Lg110BootCp` is for an exclusive cold start. The QA612 production sample
(`perf/aosc-gpu.txt:74–78,110–118,157–180,191–194`) pairs 0014:7a25 rev 01
with 0014:7a36 rev 02 and reports LG110, features zero. Its firmware SHA-256 is
`026f8de8bf47e8d539b0e2b30b01186961c6d4cc24a49e264f240f61a003031a`.
The register sequence below comes from AOSC `loonggpu-1.0.2`, package
`loonggpu-kernel-dkms 2:1.0.2+lnd25.1-1`. The sample confirms the resulting
identity, while the transaction order and delays come from the source.

### Caller prerequisites

* Run at PASSIVE_LEVEL. Hold the started adapter in D0 with PCI memory decode
  active, the current `Lg110ParseResources` result and a live, uncached mapping
  of its **GPU BAR0**. `Io.Mapping` gives that translated physical range (256
  bytes); `Io.Context` binds the callbacks to the mapping. Check the paired
  LS7A2000 DC on the same adapter. Retain power, removal and mapping protection
  through the final callback. Serialize against reset, suspend and submitters.
* `ExclusiveColdStart` requires exclusive CP ownership and all queues offline.
  `FirmwareDisplayReleased` and `BothCrtcsDisabled` require confirmation from
  the display owner, including release of GOP scanout and cursor use. These
  fields report conditions already established by the owner. Keep them clear
  on the shared display path. Linux `loonggpu_drv.c:386–415,627–705` enables
  the PCI functions, clears the enable bit on both 7a36 CRTCs and invokes
  `lg_kick_out_firmware_fb` before KMS load (`include/loonggpu_helper.h:900–923`).
  This is the observed ordering adopted as a conservative integration gate.
* Supply the complete image and private, aligned staging space for at least
  10,400 ULONGs. Keep staging separate from the I/O context, output and any
  concurrent writer. `Lg110PrepareCp` validates the staged copy before the first
  callback. Only use `Info` after `STATUS_SUCCESS`.
* `Read32` and `Write32` perform one ordered 32-bit device access per call,
  using byte offsets from BAR0. Writes to the same port must stay distinct.
  `DelayUs` accepts microseconds; use a passive wait for the long settles.
  All callbacks are synchronous, bounded and return `STATUS_SUCCESS` on
  completion. Stop on loss of ownership or device removal. Pending and other
  informational completions fail closed; `STATUS_TIMEOUT` becomes
  `STATUS_IO_TIMEOUT`. An all-ones read is treated as suspect device access.

### Linux transaction evidence

`loonggpu_kms.c:54–79` selects the GPU PCI function. `loonggpu_device.c:87–104,
160–168,1389–1421,1467–1505` uses byte-offset `readl`/`writel` on BAR0, runs
IP early init, fence bookkeeping and mode configuration, then CP startup before
main IP initialization. `loonggpu_ih.c:129` sets bus master in the later IH
path. The cold-start helper touches only CP registers; the caller retains
control over PCI, DC, GART, bus mastering, interrupts and queues.

1. Read `EC_CTRL` at `0x80`, clear only bit 0, write it back and wait 100 ms.
2. Write all 10,400 LE32 words in order to `0xf0`. Read `0xf4` once and require
   41,600 **bytes** before proceeding. Linux loads the complete raw image with
   a 64 KiB ceiling (`loonggpu_cp.c:23–39,89–114`).
3. Read `0x80` again, set bit 0 in that fresh value, write it and wait 100 ms.
   Poll `0x04` for exact equality with `0xd02ed02e`. The budget counts reads:
   `include/loonggpu.h:117` supplies 100,000 via `loonggpu_device.c:1346`;
   `include/loonggpu_cp.h:13–25` delays 100 microseconds after every miss.
   Exhaustion returns `STATUS_IO_TIMEOUT` after 10 seconds of requested poll
   delays plus 200 ms of settling. Actual time also includes I/O and scheduling.
4. After DONE, read firmware version `0x78`, features `0x7c` and hardware info
   `0x8c` in order. The version's low three bytes are major, minor, revision.
   Publish raw version and features together only for hardware ID `0x110`
   (low 12 bits). See `include/loonggpu.h:411–472` and `loonggpu_cp.c:116–169`.

**INFO_NEEDED for hardware integration:** verify the platform's power/clock and
reset state at handoff, the effect of an EC stop on the firmware write pointer
and stale DONE state, and a safe recovery procedure after a partial upload or
a timeout with RUN already requested. Active-GOP coexistence needs separate
hardware evidence. On any failure stop the transcript, keep queues offline and
retain ownership for recovery. There is no speculative status clear, pointer
reset, retry or display reprogramming in this helper.

## Evidence and tests

The host run in `gfx/tests.log` passed **37/37 tests**. `lg110.residency`
passed **1,846 checks**, including both mirror axes, styled windows, BGRX8,
shadow, progressive, Kawase, backdrop, visual and inverse-blend reconstruction.
The [engine fixture](../lgvram/tests/engine.c) injects pixel, guard, IB, IH
and dual-fence faults. The miniport, adapter, context and submit fixtures
passed 218,121, 323, 302 and 578 checks respectively.

The restricted UMD translator covers **22/22 DWM entries** (3 vertex and
19 pixel shaders) under the [rectangle restrictions](../../../dll/directx/lg110/README.md#input-assembly-and-restricted-dwm-shaders).
The separate [offline ISA experiment](../../../dll/directx/lg110/README.md#offline-shader-compilation)
produced code for **17/22** with the single-mip contract. Standard D3D11
device creation still requires an advertised feature level. Use
`lg110_standard.exe --handshake` to inspect PCI identity, private readiness
and the FL 11.0/10.1/10.0 negotiation independently.

**Recorded QA612 hardware results** under AOSC cover an 8,294,400-byte
XDMA fill and copy plus a 640×359 pitched rectangle with guard checks
(`gfx/hardware-xdma.log`). GFX clear, rectangle, inverse blend, and BGRA8
and BGRX8 sampling matched readback. The rounded window had two one-unit
blue differences (`gfx/mirror/hardware-gfx.log`). For LiberNT, capture the
engine probe and WDDM fence logs separately. The direct DDI target is **20
readbacks, 1,196,032 pixels across two devices** with `lg110_hardware.exe`.
Record DWM selection and display-controller scanout separately. See the
[UMD test instructions](../../../dll/directx/lg110/README.md#qa612-hardware-run-on-libernt).

* Loongson 7A2000 user manual V1.2, §§3.1–3.2, especially tables 3-4 and 3-5:
  PCI BAR2/3 sizing and separate GPU/DC address windows. WDK `IRP_MN_START_DEVICE`
  supplies corresponding raw and translated descriptors.
* AOSC `loonggpu-1.0.2`: `loonggpu_mmu.c` (aperture and GPU base),
  `loonggpu_dc_vbios.c` (tail), `loonggpu_dc_plane.c` and `loonggpu_dc_cursor.c`
  (pinned VRAM address), `loonggpu_cp.c` (raw LE32 stream, 64 KiB limit),
  `loonggpu_ring.c`, `loonggpu_xdma.c`, `include/loonggpu{,_xdma}.h` (packet
  fields, copy limit, padding, writeback and pointer units).
* QA612 `perf/aosc-gpu.txt`: BAR geometry, LG110 identity, GART and firmware
  digest. `gfx/lastboot.log`: GOP base and 8,294,400-byte surface. These
  physical addresses occur only in the tests.

Run the standalone host tests from this directory, with `F` pointing at an
existing target build. Supply `-DLG110_CP_IMAGE=/path/to/lg100_cp.bin` at
configure time for the additional exact-image and single-bit corruption test.

```sh
cmake -S tests -B tests/.host -G 'Unix Makefiles' -DCMAKE_C_COMPILER=clang \
  -DREACTOS_BINARY_DIR="$F" -DCMAKE_C_FLAGS='-fsanitize=address,undefined -fno-sanitize-recover=all'
cmake --build tests/.host
ctest --test-dir tests/.host --output-on-failure
```

`lg110.boot` accepts the production `lg100_cp.bin` path as an argument or via
the `LG110_CP_IMAGE` environment variable. Its mock checks every
access and delay, including the entire production word stream, fresh control
values, byte-count mismatch, injected failures, last-poll success, timeout
and rejection before I/O. Delay callbacks record requests without sleeping.
