# Booting the ET-SoC-1 Maxion cores

This describes the Service Processor (SP) BL2 boot path and management
command for running machine-mode payloads such as OpenSBI on the Maxion cores.
OpenSBI builds and device trees live in the companion `pr/maxion-opensbi`
branch. The ET system simulator does not model the Maxion cores.

## Cold boot

Use the `linux` BL2 variant. After DDR and Maxion initialization, BL2 copies the
stub to the Maxion boot RAM at `0x10000`, uses the existing reset vector and
releases the cores. Every hart enters in debug mode and executes `dret`. Hart 0
prints a banner and reports to the mailbox. All harts then wait in the stub
until the host starts a payload, and the rest of SP boot continues.

The stub console is PU UART1 at `0x12007000`, 115200 8N1 (`ttyUSB3` on the
tested PCIe dev card).

The stub source is in `src/Maxion/Bootrom/`: a small assembly entry and trap
vector, with the rest in C. Its README covers the build constraints and tests.

## Boot an image staged by the host

With a BL2 build that enables `MAXION_MODE`, the host can send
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
3. Send `START` with the entry, optional DTB address, and hart mask. `0x1`
   lets only hart 0 enter; `0xf` enables all four, and BL2 wakes the
   secondaries through CLINT software interrupts. `START` also performs a warm
   stop/eviction and restores UART1 before releasing the cores. It rejects
   entry zero without touching the cores, and it replies as soon as the cores
   are released.
4. Wait, then check `STATUS` and the UART console. `START` success is not
   proof that the payload booted.

`et-maxion` (installed to `bin/` with the other host tools) does these steps
for you: `et-maxion boot IMAGE` stops the cores, writes every image through
BAR0 and reads it back, then sends `START`. An ELF image is loaded by its
`PT_LOAD` segments, with BSS zero-filled, and `START` uses its entry point, so
a fixed-address ELF needs no address or `--entry`. A raw binary takes
`IMAGE@ADDR` and `--entry`. Run `et-maxion boot --help` for the rules on
relocatable ELFs and extra images such as a DTB.

At handoff, `a0` is the raw `mhartid`, `a1` is the DTB address from `START`
(zero if the payload embeds its DTB), and `a2` points to the stub parameter
block. The payload runs in machine mode.

The mailbox gives per-hart progress (`0` not reported, `1` entered in debug
mode, `2` running after `dret`, `3` primary ready, `4` handing off), the last
unexpected trap, hart 0's ID registers and `mtime`, and the probe: the first
eight bytes at the entry address as hart 0 read them, which shows whether the
core sees the staged image. The eight words at mailbox offset `0x60` are left
to the payload; BL2 clears them before `START` and returns them in every
response. A mailbox snapshot is not atomic, and a handoff marker does not
report payload progress.

## Platform constraints

- PU PLIC MMIO contexts `0..7` are `S0,M0,S1,M1,S2,M2,S3,M3`, not the logical
  target IDs. The PLIC is shared with the SP and Master Minion; use companion
  OpenSBI builds that preserve existing source priorities.
- The firmware programs nominal PLL targets of 933 MHz uncore and 1 GHz core,
  after raising the Maxion rail to the VMIN LUT voltage for 1 GHz (850 mV on
  the lab cards; the rail powers up at 600 mV, where the PLLs lock only now and
  then and SP writes into the boot RAM read back corrupted). The SP console
  prints the requested and read-back rail. If the rail or a PLL fails, BL2
  keeps the cores in reset and `START` returns that error (`et-maxion` names
  it). BL2 reports raw CLINT ticks, not a calibrated rate; with the uncore at
  933 MHz the CLINT runs at 9.33 MHz.
- Neither the payload nor OpenSBI's relocated DTB is reserved from the host
  allocator by this code. Do not run SDK workloads or perform an OTA update
  while a payload occupies the SP scratch window.

On the lab cards the C stub comes up on every cold boot. Host-staged
payloads (a `wfi` loop and a TamaGo trusted OS) ran on hart 0 after `START`.
The companion OpenSBI branch records OpenSBI and its hello payload running on
all four harts, with an earlier all-assembly version of the stub. None of this
shows that arbitrary payloads can safely share the card with the ET runtime.
