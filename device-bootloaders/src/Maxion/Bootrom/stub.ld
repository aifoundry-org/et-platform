/* Copyright (c) 2025 Ainekko, Co.
 * SPDX-License-Identifier: Apache-2.0
 *
 * The boot stub is one read-only image at the start of the Maxion boot
 * RAM. SP BL2 copies it there; nothing initializes .data or .bss, and all
 * harts run concurrently, so writable sections are errors. The image must end
 * below the hart stacks (maxion_stub_layout.h).
 */
OUTPUT_ARCH(riscv)
ENTRY(_start)

MX_BOOT_RAM   = 0x10000;
MX_STACK_BASE = 0x11780;

SECTIONS
{
    . = MX_BOOT_RAM;
    .text : {
        KEEP(*(.text.entry))
        *(.text .text.*)
        *(.rodata .rodata.* .srodata .srodata.*)
    }
    __stub_end = .;

    .data : { *(.data .data.* .sdata .sdata.*) }
    .bss : { *(.bss .bss.* .sbss .sbss.* COMMON) }

    /DISCARD/ : { *(.comment) *(.note .note.*) *(.eh_frame*) *(.riscv.attributes) }
}

ASSERT(_start == MX_BOOT_RAM, "_start must be the first instruction")
ASSERT(__stub_end <= MX_STACK_BASE, "boot stub overlaps the hart stacks")
ASSERT(SIZEOF(.data) == 0, "boot stub must not have .data")
ASSERT(SIZEOF(.bss) == 0, "boot stub must not have .bss")
