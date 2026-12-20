/******************************************************************************
 * Copyright (c) 2025 Ainekko, Co.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Memory contract of the Maxion boot stub, shared by its assembly and C parts.
 * Values must match the SP BL2 driver (maxion_configuration.c) and
 * struct maxion_mailbox_t in device_mgmt_api_rpc_types.h.
 * entry.S includes it too: the structs are hidden from the assembler.
 ******************************************************************************/
#ifndef MAXION_STUB_LAYOUT_H
#define MAXION_STUB_LAYOUT_H

#ifdef __ASSEMBLER__
#define MX_U64(x) x
#else
#define MX_U64(x) x##ULL
#endif

/* 8 KiB boot RAM: stub image, then four hart stacks, then the parameter block. */
#define MX_BOOT_RAM      0x10000
#define MX_BOOT_RAM_SIZE 0x2000
#define MX_PARAM         0x11F80
#define MX_STACK_SHIFT   9 /* 512 bytes per hart slot */
#define MX_STACK_SIZE    (1 << MX_STACK_SHIFT)
#define MX_HART_SLOTS    4
#define MX_STACK_TOP     MX_PARAM /* slot n uses [top - (n+1)*size, top - n*size) */
#define MX_STACK_BASE    (MX_STACK_TOP - MX_HART_SLOTS * MX_STACK_SIZE)

/* SP boot parameters at MX_PARAM: struct mx_boot_params below. SP BL2 writes
   them only while the cores are in warm reset. */
#define MX_PARAM_MAGIC MX_U64(0x3150544F4F42584D) /* "MXBOOTP1" */

/* Maxion-to-SP mailbox: struct mx_mailbox below, at MX_MBOX. */
#define MX_MBOX 0x30000000

#define STAGE_ENTERED 1 /* in debug mode, before dret */
#define STAGE_RUNNING 2 /* left debug mode */
#define STAGE_PRIMARY 3 /* slot 0: ID registers recorded, banner printed */
#define STAGE_HANDOFF 4

/* PU UART1, configured by SP BL2. */
#define MX_UART       0x12007000
#define UART_THR      0x00
#define UART_IER      0x04
#define UART_LSR      0x14
#define UART_LSR_THRE 0x20

#define MX_CLINT    0x02000000 /* msip[4] at +0 */
#define MX_MTIME    0x0200BFF8
#define MIE_MSIE    (1 << 3)
#define MSTATUS_MIE (1 << 3)
#define DCSR_BOOT   0x603 /* prv=M, stoptime, stopcount */

#ifndef __ASSEMBLER__
#include <stddef.h>
#include <stdint.h>

struct mx_boot_params
{
    uint64_t magic;    /* MX_PARAM_MAGIC, or the stub ignores the rest */
    uint64_t entry;    /* next-stage PC, or 0 to stay in the stub */
    uint64_t dtb;      /* a1 at handoff */
    uint64_t hartmask; /* one enable bit per hart slot */
};

_Static_assert(MX_PARAM + sizeof(struct mx_boot_params) <= MX_BOOT_RAM + MX_BOOT_RAM_SIZE,
               "parameter block must fit in the boot RAM");

/* The mailbox SRAM takes 32-bit accesses only, so never dereference this
   struct: it gives the layout, MB() the offsets, and hw_mbox_* do the
   accesses (two 32-bit halves for the u64 fields). */
struct mx_mailbox
{
    uint32_t stage[MX_HART_SLOTS]; /* STAGE_* per hart slot */
    uint32_t trap_count;           /* written after the rest of the trap record */
    uint32_t trap_hart;            /* mhartid */
    uint64_t trap_cause;
    uint64_t trap_epc;
    uint64_t trap_tval;
    uint64_t probe;      /* first 8 bytes at the entry address, as slot 0 read them */
    uint64_t mtime_boot; /* CLINT mtime when slot 0 ran */
    uint64_t misa;       /* slot 0 ID registers */
    uint64_t mvendorid;
    uint64_t marchid;
    uint64_t mimpid;
    uint32_t payload[8]; /* for the next stage; the stub never writes it */
};

#define MB(field) ((uint32_t)offsetof(struct mx_mailbox, field))

/* Host tools decode the mailbox by hand: changing its layout changes the
   DM_CMD_MAXION_CTL ABI. */
_Static_assert(sizeof(struct mx_mailbox) == 0x80 && MB(payload) == 0x60, "mailbox layout");
#endif

#endif
