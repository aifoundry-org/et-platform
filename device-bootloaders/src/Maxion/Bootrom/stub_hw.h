/******************************************************************************
 * Copyright (c) 2025 Ainekko, Co.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Maxion hardware access for the C boot stub. The host tests provide another
 * header with the same interface (test/host/stub_hw.h).
 ******************************************************************************/
#ifndef MAXION_STUB_HW_H
#define MAXION_STUB_HW_H

#include <stdint.h>
#include "maxion_stub_layout.h"

#define HW_CSR_READ(csr)                                                \
    ({                                                                  \
        uint64_t v_;                                                    \
        __asm__ volatile("csrr %0, " #csr : "=r"(v_) : : "memory");     \
        v_;                                                             \
    })

static inline void hw_set_mie(uint64_t value)
{
    __asm__ volatile("csrw mie, %0" : : "r"(value) : "memory");
}

static inline void hw_wfi(void)
{
    __asm__ volatile("wfi" : : : "memory");
}

/* Make stores visible and drop stale instructions before the handoff. */
static inline void hw_fence_i(void)
{
    __asm__ volatile("fence\n\tfence.i" : : : "memory");
}

static inline uint32_t hw_mbox_read32(uint32_t off)
{
    return *(volatile uint32_t *)(uintptr_t)(MX_MBOX + off);
}

static inline void hw_mbox_write32(uint32_t off, uint32_t value)
{
    *(volatile uint32_t *)(uintptr_t)(MX_MBOX + off) = value;
}

/* Volatile: written by the SP, so every check reloads it from the boot RAM. */
static inline const volatile struct mx_boot_params *hw_params(void)
{
    return (const volatile struct mx_boot_params *)(uintptr_t)MX_PARAM;
}

static inline uint32_t hw_uart_read32(uint32_t off)
{
    return *(volatile uint32_t *)(uintptr_t)(MX_UART + off);
}

static inline void hw_uart_write32(uint32_t off, uint32_t value)
{
    *(volatile uint32_t *)(uintptr_t)(MX_UART + off) = value;
}

static inline void hw_clint_write32(uint32_t off, uint32_t value)
{
    *(volatile uint32_t *)(uintptr_t)(MX_CLINT + off) = value;
}

static inline uint64_t hw_mtime_read(void)
{
    return *(volatile uint64_t *)(uintptr_t)MX_MTIME;
}

static inline uint64_t hw_probe_read64(uint64_t addr)
{
    return *(volatile uint64_t *)(uintptr_t)addr;
}

static inline __attribute__((noreturn)) void hw_park(void)
{
    for (;;)
    {
        __asm__ volatile("wfi" : : : "memory");
    }
}

/* Enter the next stage with a0..a2 set; never returns. */
static inline __attribute__((noreturn)) void hw_jump(uint64_t entry, uint64_t arg0, uint64_t arg1,
                                                     uint64_t arg2)
{
    register uint64_t a0 __asm__("a0") = arg0;
    register uint64_t a1 __asm__("a1") = arg1;
    register uint64_t a2 __asm__("a2") = arg2;

    __asm__ volatile("jr %0" : : "r"(entry), "r"(a0), "r"(a1), "r"(a2) : "memory");
    __builtin_unreachable();
}

#endif
