/******************************************************************************
 * Copyright (c) 2025 Ainekko, Co.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Memory contract of the Maxion boot stub, shared by its assembly and C parts.
 * Values must match the SP BL2 driver (maxion_configuration.c) and
 * struct maxion_mailbox_t in device_mgmt_api_rpc_types.h.
 * This header must stay usable from assembly: macros only.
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

/* SP boot parameters: little-endian u64 fields. */
#define P_MAGIC        0x00
#define P_ENTRY        0x08 /* next-stage PC, or 0 to stay in the stub */
#define P_DTB          0x10 /* a1 at handoff */
#define P_HARTMASK     0x18 /* one enable bit per slot */
#define P_FLAGS        0x20 /* bit 0: quiet */
#define P_PROBE        0x28 /* optional address for a read-only u64 probe */
#define MX_PARAM_MAGIC MX_U64(0x3150544F4F42584D) /* "MXBOOTP1" */
#define P_QUIET        1

/* Maxion-to-SP mailbox, offsets from MX_MBOX. Use 32-bit accesses only. */
#define MX_MBOX         0x30000000
#define MB_MAGIC        0x000 /* u32 legacy marker */
#define MB_MAGIC_VALUE  0xDEADBEEF
#define MB_STAGE        0x008 /* u64[4]: 1=alive, 2=primary banner done, 3=handoff */
#define MB_HARTID       0x028 /* u64[4]: raw mhartid */
#define MB_TRAP_HART    0x048
#define MB_TRAP_CAUSE   0x050
#define MB_TRAP_EPC     0x058
#define MB_TRAP_TVAL    0x060
#define MB_TRAP_COUNT   0x068 /* low word counts traps */
#define MB_PROBE        0x080
#define MB_MISA         0x088
#define MB_MVENDORID    0x090
#define MB_MARCHID      0x098
#define MB_MIMPID       0x0A0
#define MB_MTIME        0x0A8
#define MB_MTVEC        0x0C0
#define MB_TRAP_SEEN    0x0C8 /* low word set to 7 on trap entry */
#define MB_TRAP_SEEN_VALUE 7
#define MB_DRET         0x0D0 /* u32[4]: 0xD1 before dret, 0xD2 after */
#define MB_DRET_BEFORE  0xD1
#define MB_DRET_AFTER   0xD2

#define STAGE_ALIVE   1
#define STAGE_PRIMARY 2
#define STAGE_HANDOFF 3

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

#endif
