/******************************************************************************
 * Copyright (c) 2025 Ainekko, Co.
 * SPDX-License-Identifier: Apache-2.0
 *
 * C part of the Maxion boot stub. entry.S calls it with a stack, before and
 * after dret:
 *
 *  - Slot 0 records its ID registers and mtime, prints a banner on UART1
 *    unless the parameters are valid and request quiet mode, runs the
 *    optional probe read, then hands off if the parameters enable it.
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

static void mbox_put64(uint32_t off, uint64_t value)
{
    hw_mbox_write32(off, (uint32_t)value);
    hw_mbox_write32(off + 4, (uint32_t)(value >> 32));
}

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
    return hw_param_read64(P_MAGIC) == MX_PARAM_MAGIC;
}

static __attribute__((noreturn)) void handoff(uint64_t hartid, uint32_t slot)
{
    mbox_put64(MB_STAGE + 8 * slot, STAGE_HANDOFF);
    hw_fence_i();
    /* a0 = raw mhartid, a1 = DTB, a2 = parameter block (ignored by OpenSBI) */
    uint64_t dtb = hw_param_read64(P_DTB);
    hw_jump(hw_param_read64(P_ENTRY), hartid, dtb, MX_PARAM);
}

static __attribute__((noreturn)) void primary(uint64_t hartid)
{
    mbox_put64(MB_MISA, HW_CSR_READ(misa));
    mbox_put64(MB_MTVEC, HW_CSR_READ(mtvec));
    mbox_put64(MB_MVENDORID, HW_CSR_READ(mvendorid));
    mbox_put64(MB_MARCHID, HW_CSR_READ(marchid));
    mbox_put64(MB_MIMPID, HW_CSR_READ(mimpid));
    mbox_put64(MB_MTIME, hw_mtime_read());

    bool valid = params_valid();
    bool quiet = valid && (hw_param_read64(P_FLAGS) & P_QUIET);

    if (!quiet)
    {
        hw_uart_write32(UART_IER, 0); /* PTIME off: LSR.THRE means THR empty */
        put_field("\r\n[MAXION] boot stub, hart ", hartid);
        put_field(" misa=", HW_CSR_READ(misa));
        put_field(" mvendorid=", HW_CSR_READ(mvendorid));
        put_field(" marchid=", HW_CSR_READ(marchid));
        put_field(" mimpid=", HW_CSR_READ(mimpid));
        put_str(" mtime="); /* read mtime after the label, as late as possible */
        put_hex(hw_mtime_read());
        put_str("\r\n");
    }

    hw_mbox_write32(MB_MAGIC, MB_MAGIC_VALUE);
    mbox_put64(MB_STAGE, STAGE_PRIMARY);
    if (!valid)
    {
        hw_park();
    }

    uint64_t probe = hw_param_read64(P_PROBE);
    if (probe)
    {
        uint64_t value = hw_probe_read64(probe);
        mbox_put64(MB_PROBE, value);
        if (!quiet)
        {
            put_field("[MAXION] probe [", probe);
            put_field("] = ", value);
            put_str("\r\n");
        }
    }

    uint64_t entry = hw_param_read64(P_ENTRY);
    if (!entry || !(hw_param_read64(P_HARTMASK) & 1))
    {
        hw_park();
    }
    if (!quiet)
    {
        put_field("[MAXION] jumping to ", entry);
        put_str("\r\n");
    }
    handoff(hartid, 0);
}

static bool secondary_enabled(uint32_t slot)
{
    return params_valid() && hw_param_read64(P_ENTRY) &&
           ((hw_param_read64(P_HARTMASK) >> slot) & 1);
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
    uint32_t slot = hartid & (MX_HART_SLOTS - 1);

    mbox_put64(MB_HARTID + 8 * slot, hartid);
    mbox_put64(MB_STAGE + 8 * slot, STAGE_ALIVE);
    hw_mbox_write32(MB_DRET + 4 * slot, MB_DRET_BEFORE);
}

void stub_main(uint64_t hartid)
{
    uint32_t slot = hartid & (MX_HART_SLOTS - 1);

    hw_mbox_write32(MB_DRET + 4 * slot, MB_DRET_AFTER);
    if (slot)
    {
        secondary(hartid, slot);
    }
    primary(hartid);
}

void stub_trap(void)
{
    /* Write status before trying the UART, which can itself trap. */
    hw_mbox_write32(MB_TRAP_SEEN, MB_TRAP_SEEN_VALUE);
    mbox_put64(MB_TRAP_HART, HW_CSR_READ(mhartid));
    mbox_put64(MB_TRAP_CAUSE, HW_CSR_READ(mcause));
    mbox_put64(MB_TRAP_EPC, HW_CSR_READ(mepc));
    mbox_put64(MB_TRAP_TVAL, HW_CSR_READ(mtval));

    uint32_t count = hw_mbox_read32(MB_TRAP_COUNT) + 1;
    hw_mbox_write32(MB_TRAP_COUNT, count);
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
