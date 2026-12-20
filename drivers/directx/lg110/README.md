# LG110 kernel library

`lg110` is a static dependency of the 0014:7a25 function driver. The function
driver owns PnP, locking, power, leases and mappings. Placement and command preparation use caller-owned memory.
Only the explicit cold-start entry point performs register transactions, through
caller-supplied callbacks. The GOP/VRAM lease path stays independent of CP boot.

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
