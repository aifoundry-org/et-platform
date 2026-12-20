/******************************************************************************
 * Copyright (c) 2025 Ainekko, Co.
 * SPDX-License-Identifier: Apache-2.0
 *
 * C part of the Maxion boot stub. entry.S calls it with a stack, before and
 * after dret:
 *
 *  - Slot 0 records its ID registers and mtime, prints a banner on UART1,
 *    reads the first 8 bytes at the entry address, then hands off if the
 *    parameters enable it.
 *  - Other slots sleep in wfi. After each CLINT software interrupt they clear
 *    their msip bit and hand off once the parameters enable them.
 *  - Any trap is recorded in the mailbox and parks the hart.
 *
 * All harts run this code at the same time, so it must not use writable
 * globals. The linker script rejects .data and .bss.
 ******************************************************************************/
#include <stdbool.h>
#include <stdint.h>

#include <stub_hw.h>

#include "maxion_stub.h"

static void mbox_write64(uint32_t off, uint64_t value)
{
    hw_mbox_write32(off, (uint32_t)value);
    hw_mbox_write32(off + 4, (uint32_t)(value >> 32));
}

/* Mailbox access by struct mx_mailbox field, e.g. MBOX_SET(stage[slot], v).
   The field's type picks the access: one 32-bit store, or two for a u64.
   _Generic does not evaluate the null struct pointer. */
#define MB_FIELD(field) (((const struct mx_mailbox *)0)->field)
#define MBOX_SET(field, value)                                                                \
    _Generic(MB_FIELD(field), uint32_t: hw_mbox_write32, uint64_t: mbox_write64)(MB(field), (value))
#define MBOX_GET(field) _Generic(MB_FIELD(field), uint32_t: hw_mbox_read32)(MB(field))

static void put_char(char c)
{
    while (!(hw_uart_read32(UART_LSR) & UART_LSR_THRE))
    {
    }
    hw_uart_write32(UART_THR, (uint8_t)c);
}

static void put_str(const char *s)
{
    while (*s)
    {
        put_char(*s++);
    }
}

static void put_hex(uint64_t value)
{
    for (int shift = 60; shift >= 0; shift -= 4)
    {
        uint32_t digit = (uint32_t)(value >> shift) & 0xF;
        put_char((char)(digit < 10 ? '0' + digit : 'a' + digit - 10));
    }
}

static void put_field(const char *label, uint64_t value)
{
    put_str(label);
    put_hex(value);
}

static bool params_valid(void)
{
    return hw_params()->magic == MX_PARAM_MAGIC;
}

static __attribute__((noreturn)) void handoff(uint64_t hartid, uint32_t slot)
{
    MBOX_SET(stage[slot], STAGE_HANDOFF);
    hw_fence_i();
    /* a0 = raw mhartid, a1 = DTB, a2 = parameter block (ignored by OpenSBI) */
    const volatile struct mx_boot_params *p = hw_params();
    hw_jump(p->entry, hartid, p->dtb, MX_PARAM);
}

static __attribute__((noreturn)) void primary(uint64_t hartid)
{
    MBOX_SET(misa, HW_CSR_READ(misa));
    MBOX_SET(mvendorid, HW_CSR_READ(mvendorid));
    MBOX_SET(marchid, HW_CSR_READ(marchid));
    MBOX_SET(mimpid, HW_CSR_READ(mimpid));
    MBOX_SET(mtime_boot, hw_mtime_read());

    hw_uart_write32(UART_IER, 0); /* PTIME off: LSR.THRE means THR empty */
    put_field("\r\n[MAXION] boot stub, hart ", hartid);
    put_field(" misa=", HW_CSR_READ(misa));
    put_field(" mvendorid=", HW_CSR_READ(mvendorid));
    put_field(" marchid=", HW_CSR_READ(marchid));
    put_field(" mimpid=", HW_CSR_READ(mimpid));
    put_str(" mtime="); /* read mtime after the label, as late as possible */
    put_hex(hw_mtime_read());
    put_str("\r\n");

    MBOX_SET(stage[0], STAGE_PRIMARY);
    uint64_t entry = params_valid() ? hw_params()->entry : 0;
    if (!entry)
    {
        hw_park();
    }

    /* Shows what this hart sees at the entry before it jumps there. */
    uint64_t value = hw_probe_read64(entry);
    MBOX_SET(probe, value);
    put_field("[MAXION] probe [", entry);
    put_field("] = ", value);
    put_str("\r\n");

    if (!(hw_params()->hartmask & 1))
    {
        hw_park();
    }
    put_field("[MAXION] jumping to ", entry);
    put_str("\r\n");
    handoff(hartid, 0);
}

static bool secondary_enabled(uint32_t slot)
{
    return params_valid() && hw_params()->entry && ((hw_params()->hartmask >> slot) & 1);
}

static __attribute__((noreturn)) void secondary(uint64_t hartid, uint32_t slot)
{
    /* MSIE lets a pending msip end wfi; mstatus.MIE stays clear, so the
       interrupt is never taken. Recheck the parameters after each wake. */
    hw_set_mie(MIE_MSIE);
    do
    {
        hw_wfi();
        hw_clint_write32(4 * slot, 0);
    } while (!secondary_enabled(slot));
    hw_set_mie(0);
    handoff(hartid, slot);
}

void stub_pre_dret(uint64_t hartid)
{
    MBOX_SET(stage[hartid & (MX_HART_SLOTS - 1)], STAGE_ENTERED);
}

void stub_main(uint64_t hartid)
{
    uint32_t slot = hartid & (MX_HART_SLOTS - 1);

    MBOX_SET(stage[slot], STAGE_RUNNING);
    if (slot)
    {
        secondary(hartid, slot);
    }
    primary(hartid);
}

void stub_trap(void)
{
    /* Write status before trying the UART, which can itself trap. */
    MBOX_SET(trap_hart, (uint32_t)HW_CSR_READ(mhartid));
    MBOX_SET(trap_cause, HW_CSR_READ(mcause));
    MBOX_SET(trap_epc, HW_CSR_READ(mepc));
    MBOX_SET(trap_tval, HW_CSR_READ(mtval));

    uint32_t count = MBOX_GET(trap_count) + 1;
    MBOX_SET(trap_count, count);
    if (count == 1) /* don't retry the UART after a nested trap */
    {
        hw_uart_write32(UART_IER, 0);
        put_field("\r\n[MAXION] TRAP hart ", HW_CSR_READ(mhartid));
        put_field(" mcause=", HW_CSR_READ(mcause));
        put_field(" mepc=", HW_CSR_READ(mepc));
        put_field(" mtval=", HW_CSR_READ(mtval));
        put_str("\r\n");
    }
    hw_park();
}
