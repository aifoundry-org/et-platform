# Maxion boot stub

SP BL2 copies this stub to the Maxion boot RAM at `0x10000` before it releases
the cores. The stub leaves debug mode, reports to the SP mailbox and UART1, and
hands off to the next stage. See `doc/Maxion/MaxionBringup.md` for the boot
flow, and `maxion_stub_layout.h` for the parameter block and mailbox layout.

## Split

`entry.S` holds the code that can't be C:

- `_start` installs `mtvec`, masks interrupts and sets up a per-hart stack.
  Registers are undefined at reset.
- It calls `stub_pre_dret()`, which only writes the hart's stage word, then writes
  `dcsr`/`dpc` and runs `dret`. Harts start in debug mode, and a trap before
  `dret` hangs the core because the debug ROM is held in reset.
- The 256-byte aligned trap vector resets the stack, since the trap may have
  come from a bad stack pointer, and tail-calls `stub_trap()`.

`stub.c` does the rest:

- Slot 0 (`mhartid & 3`) records its ID registers and `mtime` and prints a
  banner. With a valid entry it reads the first 8 bytes there (the probe,
  which shows what the core sees before it jumps), and it hands off if the
  hart mask enables it.
- The other slots sleep in `wfi`. After each CLINT software interrupt they
  clear their `msip` bit, and they hand off once the parameters enable them.
- At handoff, `a0` is the raw `mhartid`, `a1` the DTB address and `a2` the
  parameter block.
- Any trap is recorded in the mailbox and parks the hart. Only the first trap
  prints to the UART.

`stub_hw.h` holds all hardware access: CSRs, `wfi`, fences, volatile 32-bit
mailbox stores and the final jump. The host tests replace it.

## Build constraints

- Memory: each hart slot gets a 512-byte stack in `[0x11780, 0x11F80)`, just
  below the parameter block. The stub image must end below `0x11780`.
  `stub.ld` checks this and rejects any `.data` or `.bss`. All harts run the
  same code at once, and nothing initializes writable data.
- ISA: `-march=rv64imac_zicsr_zifencei`. `mstatus.FS` is off, so the image
  must not contain FP instructions.
- No library code: `-ffreestanding -fno-builtin
  -fno-tree-loop-distribute-patterns -nostdlib` keep the compiler from
  calling `memset`/`memcpy`. No `__global_pointer$` is defined, so there is no
  gp relaxation.
- Stack: `-Wstack-usage=256` bounds each function. The deepest path uses
  56 bytes in the emulator tests.

## Tests

```
test/run.sh [BUILD_DIR/src/Maxion/Bootrom]
```

- `test/host_test.c` runs `stub.c` on the host against a fake machine. It
  checks the mailbox fields and stage order, the exact UART text, invalid
  parameters, wake rechecks and `msip` clears, handoff registers, and nested
  traps.
- `test/emulate.py` needs the `unicorn` Python package. It runs the built
  image on a RISC-V emulator with modeled boot RAM, mailbox, UART and CLINT.
  Each scenario's trace of device accesses, UART output, `wfi`, `dret`, traps
  and handoffs must match `test/emulate.expected`. The script also checks
  that mailbox accesses are 32 bits wide and stay out of the payload area,
  and that boot RAM writes stay inside the hart's own stack slot.
- Unicorn has no debug mode and doesn't deliver traps to `mtvec`, so the
  script emulates `dcsr`/`dpc`/`dret`, the ID CSRs and the one
  illegal-instruction trap it tests.

## Cosimulation boot ROM

`bootrom-dv.S` is the boot ROM of the RTL cosimulation setup, which starts
the cores in debug mode. BL2 used to load it and now loads the stub instead.
It is kept unchanged for that flow, and the `maxion_boot_rom_dv` target
assembles it to `maxion_bootrom_dv.bin` so that it keeps building. As written,
hart 0 sets `dcsr`, `dpc` (`0x8000000000`) and `a1` (DTB at boot RAM + 256),
writes `0xDEADBEEF` to the mailbox and then parks in `wfi`. It never reaches
its `dret`. The other harts park at once.
