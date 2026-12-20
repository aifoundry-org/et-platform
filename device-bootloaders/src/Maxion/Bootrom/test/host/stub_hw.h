/******************************************************************************
 * Copyright (c) 2025 Ainekko, Co.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host replacement for ../stub_hw.h: the stub's hardware accesses go to the
 * fake machine in host_test.c. hw_park() and hw_jump() unwind to the test.
 ******************************************************************************/
#ifndef MAXION_STUB_HW_H
#define MAXION_STUB_HW_H

#include <stdint.h>
#include "maxion_stub_layout.h"

uint64_t host_csr_read(const char *name);
#define HW_CSR_READ(csr) host_csr_read(#csr)

void hw_set_mie(uint64_t value);
void hw_wfi(void);
void hw_fence_i(void);
uint32_t hw_mbox_read32(uint32_t off);
void hw_mbox_write32(uint32_t off, uint32_t value);
const volatile struct mx_boot_params *hw_params(void);
uint32_t hw_uart_read32(uint32_t off);
void hw_uart_write32(uint32_t off, uint32_t value);
void hw_clint_write32(uint32_t off, uint32_t value);
uint64_t hw_mtime_read(void);
uint64_t hw_probe_read64(uint64_t addr);
__attribute__((noreturn)) void hw_park(void);
__attribute__((noreturn)) void hw_jump(uint64_t entry, uint64_t arg0, uint64_t arg1, uint64_t arg2);

#endif
