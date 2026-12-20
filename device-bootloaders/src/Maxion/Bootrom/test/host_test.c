/******************************************************************************
 * Copyright (c) 2025 Ainekko, Co.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host unit tests for the Maxion boot stub (stub.c) against a fake
 * machine: mailbox, parameter block, UART, CLINT, mtime and CSRs.
 ******************************************************************************/
#include <inttypes.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "maxion_stub.h"
#include "maxion_stub_layout.h"

#define MBOX_WORDS     (MB(payload) / 4) /* the stub owns the words below the payload area */
#define MAX_WRITES     512
#define UART_MAX       1024
#define WFI_LIMIT      16
#define PROBE_VALUE    0x1122334455667788ULL /* first 8 bytes at ENTRY */
#define ENTRY          0x8004200000ULL
#define DTB            0x8004000000ULL
#define MTIME          0x0000000012345678ULL

enum stop { STOP_NONE, STOP_PARK, STOP_JUMP, STOP_WFI_LIMIT };

typedef void (*wake_fn)(int wake);

static struct machine
{
    uint64_t hartid;
    struct mx_boot_params params;
    union
    {
        uint32_t w[sizeof(struct mx_mailbox) / 4];
        struct mx_mailbox f; /* the host can read it as a struct; the stub may not */
    } mbox;
    uint32_t mbox_writes[MAX_WRITES]; /* offsets in write order */
    int n_mbox_writes;
    char uart[UART_MAX];
    int n_uart;
    int ier_writes;
    uint64_t mie;
    uint64_t mie_log[4];
    int n_mie;
    int wfi;
    int msip_clears[4];
    int probe_reads;
    int fences;
    uint64_t csr_mcause, csr_mepc, csr_mtval;
    wake_fn on_wake;
    enum stop stop;
    uint64_t jump[4];
    jmp_buf exit;
} m;

static int failures;

#define CHECK(cond)                                                                  \
    do                                                                               \
    {                                                                                \
        if (!(cond))                                                                 \
        {                                                                            \
            fprintf(stderr, "%s:%d: %s: check failed: %s\n", __FILE__, __LINE__,    \
                    __func__, #cond);                                                \
            failures++;                                                              \
        }                                                                            \
    } while (0)

#define CHECK_EQ(a, b)                                                               \
    do                                                                               \
    {                                                                                \
        uint64_t a_ = (uint64_t)(a), b_ = (uint64_t)(b);                             \
        if (a_ != b_)                                                                \
        {                                                                            \
            fprintf(stderr, "%s:%d: %s: %s = 0x%" PRIx64 ", expected 0x%" PRIx64 "\n", \
                    __FILE__, __LINE__, __func__, #a, a_, b_);                       \
            failures++;                                                              \
        }                                                                            \
    } while (0)

/* ---- fake hardware ---- */

uint64_t host_csr_read(const char *name)
{
    static const struct
    {
        const char *name;
        uint64_t value;
    } fixed[] = {
        { "misa", 0x800000000014112dULL }, { "mvendorid", 0x5e5 },
        { "marchid", 0x8000000000000002ULL }, { "mimpid", 1 },
    };
    if (!strcmp(name, "mhartid"))
        return m.hartid;
    if (!strcmp(name, "mcause"))
        return m.csr_mcause;
    if (!strcmp(name, "mepc"))
        return m.csr_mepc;
    if (!strcmp(name, "mtval"))
        return m.csr_mtval;
    for (size_t i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++)
        if (!strcmp(name, fixed[i].name))
            return fixed[i].value;
    fprintf(stderr, "unexpected CSR read: %s\n", name);
    abort();
}

void hw_set_mie(uint64_t value)
{
    m.mie = value;
    if (m.n_mie < 4)
        m.mie_log[m.n_mie++] = value;
}

void hw_wfi(void)
{
    if (++m.wfi > WFI_LIMIT)
    {
        m.stop = STOP_WFI_LIMIT;
        longjmp(m.exit, 1);
    }
    if (m.on_wake)
        m.on_wake(m.wfi);
}

void hw_fence_i(void)
{
    m.fences++;
}

static void check_mbox_off(uint32_t off)
{
    if (off % 4 || off >= MBOX_WORDS * 4)
    {
        fprintf(stderr, "bad mailbox offset 0x%x\n", off);
        abort();
    }
}

uint32_t hw_mbox_read32(uint32_t off)
{
    check_mbox_off(off);
    return m.mbox.w[off / 4];
}

void hw_mbox_write32(uint32_t off, uint32_t value)
{
    check_mbox_off(off);
    m.mbox.w[off / 4] = value;
    if (m.n_mbox_writes < MAX_WRITES)
        m.mbox_writes[m.n_mbox_writes++] = off;
}

const volatile struct mx_boot_params *hw_params(void)
{
    return &m.params;
}

uint32_t hw_uart_read32(uint32_t off)
{
    if (off != UART_LSR)
    {
        fprintf(stderr, "unexpected UART read 0x%x\n", off);
        abort();
    }
    return UART_LSR_THRE;
}

void hw_uart_write32(uint32_t off, uint32_t value)
{
    if (off == UART_IER && value == 0)
        m.ier_writes++;
    else if (off == UART_THR && value < 0x100 && m.n_uart < UART_MAX - 1)
        m.uart[m.n_uart++] = (char)value;
    else
    {
        fprintf(stderr, "unexpected UART write 0x%x = 0x%x\n", off, value);
        abort();
    }
}

void hw_clint_write32(uint32_t off, uint32_t value)
{
    if (off % 4 || off >= 16 || value)
    {
        fprintf(stderr, "unexpected CLINT write 0x%x = 0x%x\n", off, value);
        abort();
    }
    m.msip_clears[off / 4]++;
}

uint64_t hw_mtime_read(void)
{
    return MTIME;
}

uint64_t hw_probe_read64(uint64_t addr)
{
    CHECK_EQ(addr, ENTRY);
    m.probe_reads++;
    return PROBE_VALUE;
}

void hw_park(void)
{
    m.stop = STOP_PARK;
    longjmp(m.exit, 1);
}

void hw_jump(uint64_t entry, uint64_t arg0, uint64_t arg1, uint64_t arg2)
{
    m.stop = STOP_JUMP;
    m.jump[0] = entry;
    m.jump[1] = arg0;
    m.jump[2] = arg1;
    m.jump[3] = arg2;
    longjmp(m.exit, 1);
}

/* ---- helpers ---- */

static void reset(uint64_t hartid)
{
    memset(&m, 0, sizeof(m));
    m.hartid = hartid;
}

static void set_params(uint64_t entry, uint64_t hartmask)
{
    m.params = (struct mx_boot_params){
        .magic = MX_PARAM_MAGIC, .entry = entry, .dtb = DTB, .hartmask = hartmask };
}

/* Index of the first write to off at or after start, or -1. */
static int write_index(uint32_t off, int start)
{
    for (int i = start; i < m.n_mbox_writes; i++)
        if (m.mbox_writes[i] == off)
            return i;
    return -1;
}

/* Boot one hart as entry.S does: pre-dret markers, then stub_main. */
static enum stop boot(void)
{
    if (!setjmp(m.exit))
    {
        stub_pre_dret(m.hartid);
        stub_main(m.hartid);
    }
    return m.stop;
}

static enum stop trap(void)
{
    if (!setjmp(m.exit))
        stub_trap();
    return m.stop;
}

#define BANNER                                                                       \
    "\r\n[MAXION] boot stub, hart 0000000000000000 misa=800000000014112d"            \
    " mvendorid=00000000000005e5 marchid=8000000000000002"                           \
    " mimpid=0000000000000001 mtime=0000000012345678\r\n"

/* ---- tests ---- */

#define PROBE_LINE "[MAXION] probe [0000008004200000] = 1122334455667788\r\n"

static void test_primary_handoff(void)
{
    reset(0);
    set_params(ENTRY, 0xF);
    CHECK_EQ(boot(), STOP_JUMP);

    CHECK_EQ(m.mbox.f.stage[0], STAGE_HANDOFF);
    CHECK_EQ(m.mbox.f.misa, 0x800000000014112dULL);
    CHECK_EQ(m.mbox.f.mvendorid, 0x5e5);
    CHECK_EQ(m.mbox.f.marchid, 0x8000000000000002ULL);
    CHECK_EQ(m.mbox.f.mimpid, 1);
    CHECK_EQ(m.mbox.f.mtime_boot, MTIME);
    CHECK_EQ(m.mbox.f.probe, PROBE_VALUE);
    CHECK_EQ(m.probe_reads, 1);
    CHECK_EQ(m.ier_writes, 1);
    CHECK_EQ(m.fences, 1);
    CHECK_EQ(m.wfi, 0);
    CHECK_EQ(m.jump[0], ENTRY);
    CHECK_EQ(m.jump[1], 0);
    CHECK_EQ(m.jump[2], DTB);
    CHECK_EQ(m.jump[3], MX_PARAM);
    CHECK(!strcmp(m.uart, BANNER PROBE_LINE "[MAXION] jumping to 0000008004200000\r\n"));

    /* Stage writes in order, and the ID registers before "primary ready". */
    int entered = write_index(MB(stage), 0);
    int running = write_index(MB(stage), entered + 1);
    int misa = write_index(MB(misa), 0);
    int primary = write_index(MB(stage), running + 1);
    int handoff = write_index(MB(stage), primary + 1);
    CHECK(entered == 0 && entered < running && running < misa && misa < primary);
    CHECK(primary < handoff && write_index(MB(stage), handoff + 1) == -1);
    CHECK(write_index(MB(payload), 0) == -1);
}

/* Without valid parameters the stub prints and parks, without a probe. */
static void test_primary_invalid_params(void)
{
    reset(0);
    set_params(ENTRY, 0xF);
    m.params.magic = MX_PARAM_MAGIC ^ 1;
    CHECK_EQ(boot(), STOP_PARK);
    CHECK(!strcmp(m.uart, BANNER));
    CHECK_EQ(m.mbox.f.stage[0], STAGE_PRIMARY);
    CHECK_EQ(m.probe_reads, 0);
    CHECK_EQ(m.fences, 0);
}

static void test_primary_no_entry(void)
{
    reset(0);
    set_params(0, 0xF);
    CHECK_EQ(boot(), STOP_PARK);
    CHECK_EQ(m.mbox.f.stage[0], STAGE_PRIMARY);
    CHECK_EQ(m.probe_reads, 0);
    CHECK(!strcmp(m.uart, BANNER));
}

/* Slot 0 not in the mask: it still probes the entry, then parks. */
static void test_primary_disabled(void)
{
    reset(0);
    set_params(ENTRY, 0xE);
    CHECK_EQ(boot(), STOP_PARK);
    CHECK_EQ(m.mbox.f.stage[0], STAGE_PRIMARY);
    CHECK_EQ(m.mbox.f.probe, PROBE_VALUE);
    CHECK(!strcmp(m.uart, BANNER PROBE_LINE));
}

/* The SP publishes parameters while slot 2 sleeps; only the last wake enables it. */
static void secondary_script(int wake)
{
    switch (wake)
    {
        case 1: /* spurious wake, no parameters */
            break;
        case 2:
            set_params(0, 0xF); /* no entry */
            break;
        case 3:
            set_params(ENTRY, 0x3); /* slot 2 not enabled */
            break;
        case 4:
            set_params(ENTRY, 0x5);
            break;
    }
}

static void test_secondary_wake(void)
{
    reset(6); /* slot 2 */
    m.on_wake = secondary_script;
    CHECK_EQ(boot(), STOP_JUMP);
    CHECK_EQ(m.wfi, 4);
    CHECK_EQ(m.msip_clears[2], 4);
    CHECK_EQ(m.msip_clears[0] + m.msip_clears[1] + m.msip_clears[3], 0);
    CHECK_EQ(m.n_mie, 2);
    CHECK_EQ(m.mie_log[0], MIE_MSIE);
    CHECK_EQ(m.mie_log[1], 0);
    CHECK_EQ(m.mbox.f.stage[2], STAGE_HANDOFF);
    CHECK_EQ(m.mbox.f.stage[0], 0);
    CHECK_EQ(m.probe_reads, 0);
    CHECK_EQ(m.n_uart, 0);
    CHECK_EQ(m.jump[0], ENTRY);
    CHECK_EQ(m.jump[1], 6);
    CHECK_EQ(m.jump[2], DTB);
    CHECK_EQ(m.jump[3], MX_PARAM);
}

static void test_secondary_never_enabled(void)
{
    reset(1);
    set_params(ENTRY, 0x1);
    CHECK_EQ(boot(), STOP_WFI_LIMIT);
    CHECK_EQ(m.mbox.f.stage[1], STAGE_RUNNING);
    CHECK_EQ(m.msip_clears[1], WFI_LIMIT);
}

static void test_trap(void)
{
    reset(3);
    m.csr_mcause = 5;
    m.csr_mepc = 0x10123;
    m.csr_mtval = 0xdead0000;
    CHECK_EQ(trap(), STOP_PARK);
    CHECK_EQ(m.mbox.f.trap_hart, 3);
    CHECK_EQ(m.mbox.f.trap_cause, 5);
    CHECK_EQ(m.mbox.f.trap_epc, 0x10123);
    CHECK_EQ(m.mbox.f.trap_tval, 0xdead0000);
    CHECK_EQ(m.mbox.f.trap_count, 1);
    CHECK_EQ(m.mbox_writes[m.n_mbox_writes - 1], MB(trap_count)); /* count goes last */
    CHECK_EQ(m.ier_writes, 1);
    CHECK(!strcmp(m.uart, "\r\n[MAXION] TRAP hart 0000000000000003 mcause=0000000000000005"
                          " mepc=0000000000010123 mtval=00000000dead0000\r\n"));

    /* A second trap updates the record but leaves the UART alone. */
    m.n_uart = 0;
    memset(m.uart, 0, sizeof(m.uart));
    m.csr_mcause = 7;
    CHECK_EQ(trap(), STOP_PARK);
    CHECK_EQ(m.mbox.f.trap_count, 2);
    CHECK_EQ(m.mbox.f.trap_cause, 7);
    CHECK_EQ(m.n_uart, 0);
    CHECK_EQ(m.ier_writes, 1);
}

int main(void)
{
    static const struct
    {
        const char *name;
        void (*fn)(void);
    } tests[] = {
#define T(fn) { #fn, fn }
        T(test_primary_handoff),  T(test_primary_invalid_params), T(test_primary_no_entry),
        T(test_primary_disabled),
        T(test_secondary_wake),   T(test_secondary_never_enabled), T(test_trap),
#undef T
    };
    size_t n = sizeof(tests) / sizeof(tests[0]);

    for (size_t i = 0; i < n; i++)
    {
        int before = failures;
        tests[i].fn();
        printf("%-32s %s\n", tests[i].name, failures == before ? "ok" : "FAIL");
    }
    printf("%zu tests, %d failed checks\n", n, failures);
    return failures ? 1 : 0;
}
