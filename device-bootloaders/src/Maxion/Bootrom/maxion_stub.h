/******************************************************************************
 * Copyright (c) 2025 Ainekko, Co.
 * SPDX-License-Identifier: Apache-2.0
 *
 * C entry points of the Maxion boot stub, called from entry.S.
 ******************************************************************************/
#ifndef MAXION_STUB_H
#define MAXION_STUB_H

#include <stdint.h>

/* In debug mode, before dret: mailbox stores only. */
void stub_pre_dret(uint64_t hartid);
/* After dret. */
__attribute__((noreturn)) void stub_main(uint64_t hartid);
/* From the trap vector, on a fresh stack. */
__attribute__((noreturn)) void stub_trap(void);

#endif
