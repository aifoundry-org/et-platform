/************************************************************************
* Copyright (c) 2025 Ainekko, Co.
* SPDX-License-Identifier: Apache-2.0
************************************************************************/
/* Maxion shire initialization and next-stage boot control. */
#include "log.h"

#include "hwinc/etsoc_shire_other_esr.h"
#include "hwinc/etsoc_shire_cache_esr.h"
#include "hwinc/hal_device.h"
#include "hwinc/sp_cru_reset.h"
#include "hwinc/sp_misc.h"
#include "esr.h"

#include "bl2_sp_pll.h"
#include "bl2_pmic_controller.h"
#include "bl2_reset.h"
#include "thermal_pwr_mgmt.h"
#include "bl_error_code.h"
#include "bl2_flash_fs.h"
#include "etsoc/isa/io.h"
#include "etsoc/drivers/serial/serial.h"
#include "bl2_main.h"
#include "FreeRTOS.h"
#include "task.h"

#include "delays.h"
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "maxion_configuration.h"
#include "maxion_bootrom.h"
#include "maxion_stub_layout.h"
#include "bl2_cache_control.h" /* SC_BANK_NUM */
#include "hwinc/pu_timer.h"

/*! \def SC_BANK_BROADCAST
    \brief Shire cache bank broadcast ID
*/
#ifndef SC_BANK_BROADCAST
#define SC_BANK_BROADCAST 0xFu
#endif

/*! \def SC_BANK_SIZE
    \brief Shire cache bank size (1MB)
*/
#ifndef SC_BANK_SIZE
#define SC_BANK_SIZE 0x400u
#endif

/*! \def SHIRE_ID_IOSHIRE
    \brief Shire ID for IOSHIRE (254)
*/
#ifndef SHIRE_ID_IOSHIRE
#define SHIRE_ID_IOSHIRE 0xFE
#endif

#ifndef SUB_REGION_ADDR
#define SUB_REGION_ADDR 0x02
#endif

#ifndef MASK_ALL_NEIGHBOURHOODS
#define MASK_ALL_NEIGHBOURHOODS 0xF
#endif

#define RISCV_NOP_INSTRUCTION_ENCODING (uint32_t)0x00000013

inline __attribute__((always_inline)) uint8_t get_highest_set_bit_offset(uint64_t shire_mask)
{
    return (uint8_t)(63 - __builtin_clzl(shire_mask));
}

void Maxion_Shire_Channel_Enable(void)
{
    /* Maxion Shire Channel enable*/

    volatile uint64_t *pEsr = esr_address_new(PP_MACHINE, SHIRE_ID_IOSHIRE, REGION_OTHER,
                                              SUB_REGION_ADDR,
                                              ETSOC_SHIRE_OTHER_ESR_SHIRE_CONFIG_ADDRESS, 0x0);

    *pEsr = ETSOC_SHIRE_OTHER_ESR_SHIRE_CONFIG_RESET_VALUE |
            ETSOC_SHIRE_OTHER_ESR_SHIRE_CONFIG_NEIGH_EN_SET(MASK_ALL_NEIGHBOURHOODS) |
            ETSOC_SHIRE_OTHER_ESR_SHIRE_CONFIG_CACHE_EN_SET(1) |
            ETSOC_SHIRE_OTHER_ESR_SHIRE_CONFIG_SHIRE_ID_SET(SHIRE_ID_IOSHIRE);
}

void Maxion_Shire_Cache_Partition(void)
{
    volatile uint64_t *pEsr;

    uint64_t scp_ctl_value;
    uint64_t l2_ctl_value;
    uint64_t l3_ctl_value;
    uint16_t set_mask;
    uint16_t tag_mask;
    uint8_t high_bit;

    /* Disable L3 and SCP */
    scp_ctl_value = ETSOC_SHIRE_CACHE_ESR_SC_SCP_CACHE_CTL_ESR_SC_SCP_SET_SIZE_SET(0);
    l3_ctl_value = ETSOC_SHIRE_CACHE_ESR_SC_L3_CACHE_CTL_ESR_SC_L3_SET_SIZE_SET(0);

    /* L2 calculation */
    high_bit = get_highest_set_bit_offset((uint64_t)SC_BANK_SIZE);
    set_mask = (uint16_t)((0x1u << high_bit) - 0x1u);
    tag_mask = ((0x1u << high_bit) == SC_BANK_SIZE) ?
                   (uint16_t)((0x1u << high_bit) - 0x1u) :
                   (uint16_t)((0x1u << (high_bit - 0x1u)) - 0x1u);

    l2_ctl_value = ETSOC_SHIRE_CACHE_ESR_SC_L2_CACHE_CTL_ESR_SC_L2_SET_BASE_SET(0) |
                   ETSOC_SHIRE_CACHE_ESR_SC_L2_CACHE_CTL_ESR_SC_L2_SET_SIZE_SET(SC_BANK_SIZE) |
                   ETSOC_SHIRE_CACHE_ESR_SC_L2_CACHE_CTL_ESR_SC_L2_SET_MASK_SET(set_mask) |
                   ETSOC_SHIRE_CACHE_ESR_SC_L2_CACHE_CTL_ESR_SC_L2_TAG_MASK_SET(tag_mask);

    /* Set scp cache ctrl */
    write_esr_new(PP_MACHINE, SHIRE_ID_IOSHIRE, REGION_OTHER, ESR_OTHER_SUBREGION_CACHE,
                  ETSOC_SHIRE_CACHE_ESR_SC_SCP_CACHE_CTL_ADDRESS, scp_ctl_value, SC_BANK_BROADCAST);

    /* Set l2 cache ctrl */
    write_esr_new(PP_MACHINE, SHIRE_ID_IOSHIRE, REGION_OTHER, ESR_OTHER_SUBREGION_CACHE,
                  ETSOC_SHIRE_CACHE_ESR_SC_L2_CACHE_CTL_ADDRESS, l2_ctl_value, SC_BANK_BROADCAST);

    /* Set l3 cache ctrl */
    write_esr_new(PP_MACHINE, SHIRE_ID_IOSHIRE, REGION_OTHER, ESR_OTHER_SUBREGION_CACHE,
                  ETSOC_SHIRE_CACHE_ESR_SC_L3_CACHE_CTL_ADDRESS, l3_ctl_value, SC_BANK_BROADCAST);

    /* Print out cache ctrl registers */
    pEsr = esr_address_new(PP_MACHINE, SHIRE_ID_IOSHIRE, REGION_OTHER, ESR_OTHER_SUBREGION_CACHE,
                           ETSOC_SHIRE_CACHE_ESR_SC_L2_CACHE_CTL_ADDRESS, 0x0);
    Log_Write(LOG_LEVEL_DEBUG, "\tSC_L2_CACHE_CTL: 0x%lx\r\n", *pEsr);
    pEsr = esr_address_new(PP_MACHINE, SHIRE_ID_IOSHIRE, REGION_OTHER, ESR_OTHER_SUBREGION_CACHE,
                           ETSOC_SHIRE_CACHE_ESR_SC_L3_CACHE_CTL_ADDRESS, 0x0);
    Log_Write(LOG_LEVEL_DEBUG, "\tSC_L3_CACHE_CTL: 0x%lx\r\n", *pEsr);
    pEsr = esr_address_new(PP_MACHINE, SHIRE_ID_IOSHIRE, REGION_OTHER, ESR_OTHER_SUBREGION_CACHE,
                           ETSOC_SHIRE_CACHE_ESR_SC_SCP_CACHE_CTL_ADDRESS, 0x0);
    Log_Write(LOG_LEVEL_DEBUG, "\tSC_SCP_CACHE_CTL: 0x%lx\r\n", *pEsr);
}

void Maxion_Set_BootVector(uint64_t address)
{
    iowrite32(R_SP_MISC_BASEADDR + SPIO_MISC_ESR_MAX_RESET_BOOT_VECTOR_LO_OFFSET,
              (uint32_t)(address & 0xFFFFFFFF));
    iowrite32(R_SP_MISC_BASEADDR + SPIO_MISC_ESR_MAX_RESET_BOOT_VECTOR_HI_OFFSET,
              (uint32_t)((address >> 32) & 0xFFFFFFFF));
}

void Maxion_Fill_Bootram_With_Nops(void)
{
    for (uint32_t *pInstr = (uint32_t *)R_MX_ROM_BASEADDR;
         pInstr < (uint32_t *)(R_MX_ROM_BASEADDR + R_MX_ROM_SIZE); pInstr++)
    {
        *pInstr = RISCV_NOP_INSTRUCTION_ENCODING;
    }
}

/* Result of the last Maxion_Init(); ERROR_MAXION_NOT_CLOCKED until it has run. */
static int gs_maxion_init_status = ERROR_MAXION_NOT_CLOCKED;

int Maxion_SetVoltage(uint8_t voltage)
{
    const uint8_t requested = voltage;
    int status = pmic_set_voltage(MODULE_MAXION, voltage);
    US_DELAY_GENERIC(5000)
    voltage = 0;
    const int read_status = pmic_get_voltage(MODULE_MAXION, &voltage);
    if (status == 0 && (read_status != 0 || voltage < requested))
    {
        status = ERROR_MAXION_RAIL_VOLTAGE;
    }
    Log_Write(status == 0 ? LOG_LEVEL_CRITICAL : LOG_LEVEL_ERROR,
              "MAXION rail: requested %u mV (0x%X), status %d, readback %u mV (0x%X)\r\n",
              PMIC_MAXION_VOLTAGE_BASE + PMIC_MAXION_VOLTAGE_MULTIPLIER * requested, requested, status,
              PMIC_MAXION_VOLTAGE_BASE + PMIC_MAXION_VOLTAGE_MULTIPLIER * voltage, voltage);
    return status;
}

/* Rail setting for running the Maxion at max_mhz: the first VMIN LUT point whose Maxion frequency
   covers max_mhz. Point 0 is the LUT's lowest frequency (600 MHz @ 600 mV on fleet cards), far too
   low for 933/1000 MHz: there the PLLs lock only now and then and SP writes into the boot RAM read
   back corrupted. Without a valid LUT or a covering point, use the nominal default. */
static uint8_t Maxion_Voltage_For(uint16_t max_mhz)
{
    const ESPERANTO_VMIN_LUT_SINGLE_POINT_t *lut =
        get_service_processor_bl2_data()->flash_fs_bl2_info.asset_config_data.persistent_config.vmin_lut;

    if (Thermal_Pwr_Mgmt_Validate_Vmin_Lut((const char *)lut) != STATUS_SUCCESS)
    {
        Log_Write(LOG_LEVEL_WARNING,
                  "Invalid VMIN LUT! System will use predefined default boot voltages!\n");
        return MXN_DEFAULT_BOOT_VOLTAGE;
    }
    for (uint32_t i = 0; i < NUMBER_OF_VMIN_LUT_POINTS; i++)
    {
        if (lut[i].mxn.freq >= max_mhz && lut[i].mxn.volt != 0)
        {
            return lut[i].mxn.volt;
        }
    }
    Log_Write(LOG_LEVEL_WARNING, "VMIN LUT has no Maxion point for %u MHz, using the default\n", max_mhz);
    return MXN_DEFAULT_BOOT_VOLTAGE;
}

int Maxion_Configure_PLL_Core(uint8_t mode)
{
    return configure_maxion_pll_core(mode);
}

int Maxion_Configure_PLL_Uncore(uint8_t mode)
{
    return configure_maxion_pll_uncore(mode);
}

static int Maxion_Init_Clocks(uint8_t pllModeUncore, uint8_t pllModeCore, uint16_t maxMhz)
{
    int status = 0;

    /* The rail first: the PLLs and the uncore need the voltage for the target clock. Below it the
       PLLs lock only now and then and the uncore corrupts SP writes, so do not go on. */
    status = Maxion_SetVoltage(Maxion_Voltage_For(maxMhz));
    if (SUCCESS != status)
    {
        return status;
    }

    Maxion_Reset_Cold_Release();

    Maxion_Reset_Warm_Uncore_Release();

    Maxion_Shire_Channel_Enable();

    Maxion_Shire_Cache_Partition();

    Maxion_Reset_PLL_Uncore_Release();

    Maxion_Reset_PLL_Core_Release();

    status = Maxion_Configure_PLL_Uncore(pllModeUncore);
    if (SUCCESS != status)
    {
        Log_Write(LOG_LEVEL_ERROR, "Error programming Maxion Uncore PLL\r\n");
        return status;
    }

    status = Maxion_Configure_PLL_Core(pllModeCore);
    if (SUCCESS != status)
    {
        Log_Write(LOG_LEVEL_ERROR, "Error programming Maxion Core PLL\r\n");
        return status;
    }

    return SUCCESS;
}

int Maxion_Init(uint8_t pllModeUncore, uint8_t pllModeCore, uint16_t maxMhz)
{
    gs_maxion_init_status = Maxion_Init_Clocks(pllModeUncore, pllModeCore, maxMhz);
    return gs_maxion_init_status;
}

static void Maxion_Initialize_Boot_Code(void)
{
    memcpy((void *)R_MX_ROM_BASEADDR, gs_maxion_bootrom_bin, gs_maxion_bootrom_bin_len);
}

/* Parameter block consumed by the boot stub (src/Maxion/Bootrom/maxion_stub_layout.h). */
#define MAXION_HART_MASK 0xFu
#define MAXION_BOOT_PARAMS                                                                    \
    ((volatile struct mx_boot_params *)(R_MX_ROM_BASEADDR + (MX_PARAM - MX_BOOT_RAM)))

/* The mailbox (R_PU_MBOX_MX_SP) that the stub writes, struct mx_mailbox of maxion_stub_layout.h,
   reaches the host as struct maxion_mailbox_t: the two must agree field by field. */
#define SAME_MAILBOX_FIELD(f) (offsetof(struct maxion_mailbox_t, f) == MB(f))
_Static_assert(R_PU_MBOX_MX_SP_BASEADDR == MX_MBOX, "stub mailbox address");
_Static_assert(SAME_MAILBOX_FIELD(stage) && SAME_MAILBOX_FIELD(trap_count) && SAME_MAILBOX_FIELD(trap_hart) &&
                   SAME_MAILBOX_FIELD(trap_cause) && SAME_MAILBOX_FIELD(trap_epc) &&
                   SAME_MAILBOX_FIELD(trap_tval) && SAME_MAILBOX_FIELD(probe) &&
                   SAME_MAILBOX_FIELD(mtime_boot) && SAME_MAILBOX_FIELD(misa) &&
                   SAME_MAILBOX_FIELD(mvendorid) && SAME_MAILBOX_FIELD(marchid) &&
                   SAME_MAILBOX_FIELD(mimpid) && SAME_MAILBOX_FIELD(payload) &&
                   sizeof(struct maxion_mailbox_t) == sizeof(struct mx_mailbox),
               "struct maxion_mailbox_t must match struct mx_mailbox");

#define MAXION_MTIME_ADDR (R_MX_CLINT_BASEADDR + 0xBFF8u)

/* The mailbox SRAM is only used with 32-bit accesses. */
static inline uint32_t mbox_read32(uint32_t offset)
{
    return ioread32(R_PU_MBOX_MX_SP_BASEADDR + offset);
}

static inline uint64_t mbox_read64(uint32_t offset)
{
    return mbox_read32(offset) | ((uint64_t)mbox_read32(offset + 4) << 32);
}

/* Read a mailbox field by name, e.g. MBOX_GET(stage[1]); the field type picks the access width. */
#define MBOX_GET(field)                                                                       \
    _Generic((((const struct mx_mailbox *)0)->field), uint32_t: mbox_read32, uint64_t: mbox_read64)(MB(field))

/* Called from the TRG_PCIE ISR. Fires PU TIMER8 after one tick (user-defined mode, unmasked);
   it keeps the PLIC line asserted until the Maxion disables it. */
void Maxion_Host_Doorbell(void)
{
    if (gs_maxion_init_status != SUCCESS)
    {
        return;
    }
    iowrite32(R_PU_TIMER_BASEADDR + TIMERS_TIMER8CONTROLREG_OFFSET, 0);
    iowrite32(R_PU_TIMER_BASEADDR + TIMERS_TIMER8LOADCOUNT_OFFSET, 1);
    iowrite32(R_PU_TIMER_BASEADDR + TIMERS_TIMER8CONTROLREG_OFFSET, 0x3u); /* enable | user mode */
}

/* Only called with the cores in warm reset, so no hart sees a half-written block. */
static void Maxion_Set_Boot_Params(uint64_t entry, uint64_t dtb, uint64_t hartmask)
{
    volatile struct mx_boot_params *p = MAXION_BOOT_PARAMS;

    p->entry = entry;
    p->dtb = dtb;
    p->hartmask = hartmask;
    p->magic = MX_PARAM_MAGIC;
}

static void Maxion_Wake_Harts(uint64_t hartmask)
{
    /* Secondary harts sleep in wfi inside the boot stub; a pending CLINT software
       interrupt ends the wfi (they never take it, mstatus.MIE == 0). */
    for (uint32_t hart = 0; hart < 4; hart++)
    {
        if (hartmask & (1u << hart))
        {
            iowrite32(R_MX_CLINT_BASEADDR + 4u * hart, 1);
        }
    }
}

static void Maxion_Clear_Boot_Status(void)
{
    for (uint32_t off = 0; off < sizeof(struct mx_mailbox); off += 4)
    {
        iowrite32(R_PU_MBOX_MX_SP_BASEADDR + off, 0);
    }
}

static uint64_t Maxion_Read_Mtime(void)
{
    return ioread64(MAXION_MTIME_ADDR);
}

/* Shire-cache index-op state machine (SC_IDX_COP_SM_CTL), same encoding the Master
   Minion uses on its own shire (device-minion-runtime .../shire_cache.h). */
#define SC_COP_OPCODE_L2_EVICT 3u /* write back + invalidate every L2 index */
#define SC_COP_STATE_IDLE      (1u << 2)
#define SC_COP_WAIT_LOOPS      2000000u /* ~ >100 ms of ESR polling, far above the few ms an evict needs */

static int maxion_sc_wait_idle(volatile uint64_t *ctl)
{
    for (uint32_t i = 0; i < SC_COP_WAIT_LOOPS; i++)
    {
        if (((*ctl >> 24) & 0xFFu) == SC_COP_STATE_IDLE)
        {
            return 0;
        }
    }
    return -1;
}

static int Maxion_Shire_Cache_Evict(void)
{
    /* The I/O-shire cache is the Maxions' L2 (Maxion_Shire_Cache_Partition()). Write back and
       invalidate all of it, bank by bank, so that a re-booted core never fetches lines of a
       previous run and no dirty line of a previous run is written back over an image the host
       stages afterwards. Only called with the cores held in reset. */
    int status = 0;

    for (uint8_t bank = 0; bank < SC_BANK_NUM; bank++)
    {
        volatile uint64_t *ctl =
            esr_address_new(PP_MACHINE, SHIRE_ID_IOSHIRE, REGION_OTHER, ESR_OTHER_SUBREGION_CACHE,
                            ETSOC_SHIRE_CACHE_ESR_SC_IDX_COP_SM_CTL_ADDRESS, bank);

        if (0 != maxion_sc_wait_idle(ctl))
        {
            Log_Write(LOG_LEVEL_ERROR, "MAXION: I/O-shire cache bank %u not idle (0x%lx)\r\n", bank, *ctl);
            status = -1;
            continue;
        }
        *ctl = ETSOC_SHIRE_CACHE_ESR_SC_IDX_COP_SM_CTL_GO_SET(1) |
               ETSOC_SHIRE_CACHE_ESR_SC_IDX_COP_SM_CTL_OPCODE_SET(SC_COP_OPCODE_L2_EVICT);
        if (0 != maxion_sc_wait_idle(ctl))
        {
            Log_Write(LOG_LEVEL_ERROR, "MAXION: I/O-shire cache bank %u evict timed out (0x%lx)\r\n", bank, *ctl);
            status = -1;
        }
    }
    return status;
}

int Maxion_Stop(void)
{
    Maxion_Reset_Warm_Core_Assert();
    return Maxion_Shire_Cache_Evict();
}

void Maxion_Get_Status(struct maxion_status_t *st)
{
    const volatile struct mx_boot_params *p = MAXION_BOOT_PARAMS;
    uint8_t *mb = (uint8_t *)st + offsetof(struct maxion_status_t, mailbox);

    st->rm_max_warm = ioread32(R_SP_CRU_BASEADDR + RESET_MANAGER_RM_MAX_WARM_OFFSET);
    st->rm_max_cold = ioread32(R_SP_CRU_BASEADDR + RESET_MANAGER_RM_MAX_COLD_OFFSET);
    st->mtime = Maxion_Read_Mtime();
    const bool valid = p->magic == MX_PARAM_MAGIC;
    st->entry = valid ? p->entry : 0;
    st->hartmask = valid ? p->hartmask : 0;
    for (uint32_t off = 0; off < sizeof(st->mailbox); off += 4) /* the mailbox SRAM: 32-bit accesses */
    {
        uint32_t v = mbox_read32(off);
        memcpy(mb + off, &v, sizeof(v));
    }
}

static void Maxion_Report_Boot_Status(void)
{
    const uint32_t trap_count = MBOX_GET(trap_count);

    Log_Write(LOG_LEVEL_INFO,
              "MAXION: hart stages = %u %u %u %u (1=entered 2=running 3=primary ready 4=handoff)\r\n",
              MBOX_GET(stage[0]), MBOX_GET(stage[1]), MBOX_GET(stage[2]), MBOX_GET(stage[3]));
    if (trap_count != 0)
    {
        Log_Write(LOG_LEVEL_ERROR, "MAXION: trap(s)=%u hart=%u mcause=0x%lx mepc=0x%lx mtval=0x%lx\r\n",
                  trap_count, MBOX_GET(trap_hart), MBOX_GET(trap_cause), MBOX_GET(trap_epc), MBOX_GET(trap_tval));
    }
}

/* Install the stub and release the cores. With entry == 0 the harts stay in the stub. */
static void Maxion_Start_Stub(uint64_t entry, uint64_t dtb, uint64_t hartmask)
{
    Maxion_Initialize_Boot_Code();
    Maxion_Clear_Boot_Status();
    hartmask = entry ? hartmask & MAXION_HART_MASK : 0;
    Maxion_Set_Boot_Params(entry, dtb, hartmask);
    Maxion_Reset_Warm_Core_Release();
    Maxion_Wake_Harts(hartmask & ~1ull);
}

int Maxion_Start(const struct maxion_ctl_req_t *req)
{
    if (gs_maxion_init_status != SUCCESS)
    {
        /* On a failed Maxion_Init() the clocks are on the 100 MHz reference (or the rail is wrong):
           not a state anyone asked for, so do not run code there. */
        Log_Write(LOG_LEVEL_WARNING, "MAXION: not started, Maxion_Init() failed (%d)\r\n",
                  gs_maxion_init_status);
        return gs_maxion_init_status;
    }
    if (req->entry == 0 || Maxion_Stop() != 0)
    {
        return -1;
    }
    /* Warm core reset does not reset UART1. Restore the console a previous payload may have changed. */
    SERIAL_init(PU_UART1);
    Maxion_Start_Stub(req->entry, req->dtb, req->hartmask);
    Log_Write(LOG_LEVEL_INFO, "MAXION: released, entry 0x%lx harts 0x%x\r\n", req->entry, req->hartmask & MAXION_HART_MASK);
    return 0;
}

void Maxion_Boot(void)
{
    /* The platform's reset vector already points to the boot RAM. DDR and UART1 are initialized.
       Without a next stage, the harts report to the mailbox and wait in the stub. */
    Maxion_Start_Stub(0, 0, 0);
    vTaskDelay(pdMS_TO_TICKS(1000));
    Maxion_Report_Boot_Status();
}
