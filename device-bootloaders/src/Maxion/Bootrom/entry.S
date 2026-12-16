//******************************************************************************
// Copyright (c) 2025 Ainekko, Co.
// SPDX-License-Identifier: Apache-2.0
//------------------------------------------------------------------------------
// Assembly part of the Maxion boot stub: the code that can't run as C.
//
// All four harts enter _start in debug mode with undefined registers. Each
// hart gets a 512-byte stack below the parameter block, records that it is
// alive, and leaves debug mode with dret before running code that can take a
// trap: the debug exception vector points to a debug ROM that the SP keeps in
// reset. The trap vector resets the stack because the trap may have come from
// a bad stack pointer. Neither C entry point returns.

#include "maxion_stub_layout.h"

        .section .text.entry, "ax"
        .option  norvc
        .globl   _start

        // sp = MX_STACK_TOP - slot * MX_STACK_SIZE, with slot = mhartid & 3
        .macro  set_hart_stack scratch
        csrr    \scratch, mhartid
        andi    \scratch, \scratch, MX_HART_SLOTS - 1
        slli    \scratch, \scratch, MX_STACK_SHIFT
        li      sp, MX_STACK_TOP
        sub     sp, sp, \scratch
        .endm

_start:
        // Install mtvec before leaving debug mode; its reset value is 0.
        la      t0, trap_entry
        csrw    mtvec, t0
        csrw    mie, zero
        csrci   mstatus, MSTATUS_MIE
        set_hart_stack t0
        csrr    s0, mhartid             // callee-saved across the C call
        mv      a0, s0
        call    stub_pre_dret           // mailbox stores only

        li      t0, DCSR_BOOT
        csrw    dcsr, t0
        la      t0, 1f
        csrw    dpc, t0
        dret
1:
        mv      a0, s0
        tail    stub_main

        .balign 256                     // mtvec alignment
trap_entry:
        set_hart_stack t0
        tail    stub_trap
