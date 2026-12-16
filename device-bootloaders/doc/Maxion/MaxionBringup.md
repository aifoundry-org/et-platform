# Booting the ET-SoC-1 Maxion cores

This branch provides the Service Processor (SP) BL2 boot path and management
command. OpenSBI builds and device trees live in the companion `pr/maxion-opensbi`
branch; Linux builds and hardware validation notes live in `pr/maxion-linux`.
The ET system simulator does not model the Maxion cores.

## Boot from flash

Use the `linux` BL2 variant. After DDR and Maxion initialization, BL2 copies the
stub to the Maxion boot RAM at `0x10000` and uses the existing reset vector. It
looks for an optional `MAXION_BL1` image in the active flash partition and loads
it through the BL2 firmware loader. Include a packaged `MAXION_BL1` image in that
partition to boot a payload. Without a loadable image, the harts remain in the
stub and the rest of SP boot continues.

Every hart enters in debug mode and executes `dret` before handing off. For a
flash boot, all four harts may enter the payload; the stub wakes the secondaries
through CLINT software interrupts. At handoff, `a0` is the raw `mhartid`, `a1` is
the DTB address (zero for the flash path, which expects an embedded DTB), and
`a2` points to the stub parameter block. The stub console is PU UART1 at
`0x12007000`, 115200 8N1 (`ttyUSB3` on the tested PCIe dev card).

The stub source is in `src/Maxion/Bootrom/`: a small assembly entry and trap
vector, with the rest in C. Its README covers the build constraints and tests.

## Boot an image staged by the host

With a BL2 build that enables `LINUX_MODE`, the host can send
`DM_CMD_MAXION_CTL` (75). Request and response layout are defined by
[`device_mgmt_api_rpc_types.h`](../../../device-api/include/management-api/device_mgmt_api_rpc_types.h).
This interface assumes a trusted host controlling the card; it does not reserve
memory or authenticate a host-staged payload.

1. Send `STOP` and check for success. It holds the cores in warm reset, then
   writes back and invalidates their I/O-shire L2. Do not stage a new image if
   eviction failed.
2. Stage the image at its linked device address. For the SP scratch window,
   BAR0 offset zero maps to `SP_DM_SCRATCH_REGION_BEGIN`; the companion
   OpenSBI image at `0x8004200000` is at BAR0 offset `0x1ff000`.
3. Send `START` with the entry, optional external DTB address, and hart mask.
   `0x1` lets only hart 0 enter; `0xf` enables all four. `START` also performs a
   warm stop/eviction and restores UART1 before releasing the cores. Entry
   zero requests a reload from flash. A failed flash load leaves the harts in
   the stub and returns an error.
4. Check `STATUS` and the UART console. `START` success is not proof that the
   payload booted. `WAKE` asserts CLINT software interrupts for the selected
   harts; it does not change their handoff mask.

The companion Linux validation records a warm flash reload that failed after
Linux had run. Restaging the OpenSBI hello payload from the host recovered that
card. Do not treat warm flash reload as a guaranteed recovery path.

The mailbox gives per-hart progress (`0` not reported, `1` alive, `2` primary
ready, `3` handing off), debug-exit markers, unexpected trap records, and the
primary's read-only probe value. Unless the host supplies a different probe
address, the probe reads the first eight bytes at the entry address. A mailbox
snapshot is not atomic, and a handoff marker does not report payload progress.

## Platform constraints

- PU PLIC MMIO contexts `0..7` are `S0,M0,S1,M1,S2,M2,S3,M3`, not the logical
  target IDs. The PLIC is shared with the SP and Master Minion; use companion
  OpenSBI/Linux builds that preserve existing source priorities.
- The firmware programs nominal PLL targets of 933 MHz uncore and 1 GHz core.
  BL2 reports raw CLINT ticks, not a calibrated rate. The companion Linux
  clock validation documents the measured-consistent 9.33 MHz timebase.
- Use exclusive card-memory access for Linux. Neither the high Linux DRAM window
  nor OpenSBI's relocated DTB is reserved from the host allocator by this code.
  Do not run SDK workloads or perform an OTA update while Linux owns those
  ranges or OpenSBI occupies the SP scratch window.

The companion Linux branch records hardware boots to BusyBox with one and four
CPUs. Those boots used the earlier all-assembly stub. The C stub reproduces its
emulated device traces but has not yet run on silicon. This is not a
production Linux port or evidence that arbitrary payloads can safely share the
card with the ET runtime.
