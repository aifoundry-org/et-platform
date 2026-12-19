/*-------------------------------------------------------------------------
* Copyright (c) 2025 Ainekko, Co.
* SPDX-License-Identifier: Apache-2.0
*-------------------------------------------------------------------------
*/

#include "etsoc/isa/esr_defines.h"
#include "hwinc/hal_device.h"
#include "config/mgmt_build_config.h"
#include "interrupt.h"
#include "etsoc/drivers/pcie/pcie_int.h"
#include "bl2_asset_trk.h"
#include "bl2_firmware_update.h"
#include "bl2_thermal_power_monitor.h"
#include "bl2_link_mgmt.h"
#include "bl2_error_control.h"
#include "bl2_historical_extreme.h"
#include "minion_configuration.h"
#include "bl2_perf.h"
#include "bl2_timer.h"
#include "trace.h"
#include "command_dispatcher.h"
#include "mdi_debug_task.h"
#if MAXION_MODE
#include "bl2_maxion_service.h"
#include "maxion_configuration.h"
#include "hwinc/sp_plic.h"
#endif

#include "sp_host_iface.h"

#include "mm_iface.h"
#include "transports/sp_mm_iface/sp_mm_comms_spec.h"

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"
#include "timers.h"

#include "dm.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include "log.h"

static TaskHandle_t g_pc_vq_task_handle;
static StackType_t g_pc_vq_task_stack[VQUEUE_STACK_SIZE];
static StaticTask_t g_pc_vq_task_ptr;

TaskHandle_t g_mm_cmd_hdlr_handle;
static StackType_t g_mm_cmd_hdlr_stack[VQUEUE_STACK_SIZE];
static StaticTask_t g_mm_cmd_hdlr_ptr;

static void mm_cmd_hdlr_task(void *pvParameters);
static void pc_vq_task(void *pvParameters);

#if MAXION_MODE
/* PMIC register accesses take ~1.2 ms each (i2c_read busy-waits 1 ms) and the DM sampling task
   issues them back to back every 10 ms; with all interrupts masked, host doorbells for the Maxion
   waited up to ~1.3 ms. During a PMIC access only the host mailbox interrupt (priority 2, the
   threshold is raised to 1) is taken, the tick stays masked and mailbox bits other than the
   Maxion doorbell are deferred to the end of the access, so no task switch can happen. */
static volatile uint32_t s_pmic_window;
static uint32_t s_pmic_window_mode;
static uint64_t s_pmic_window_mie;
static uint32_t s_deferred_bits;

void SP_Pmic_Window_Enter(void)
{
    uint64_t mstatus;
    __asm__ volatile("csrr %0, mstatus" : "=r"(mstatus));
    if ((xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED) || !(mstatus & 0x8u))
    {
        portENTER_CRITICAL();
        s_pmic_window_mode = 1;
        return;
    }
    __asm__ volatile("csrci mstatus, 8" ::: "memory");
    __asm__ volatile("csrr %0, mie" : "=r"(s_pmic_window_mie));
    __asm__ volatile("csrc mie, %0" ::"r"(0x88ul) : "memory"); /* MTIE, MSIE */
    iowrite32(R_SP_PLIC_BASEADDR + SPIO_PLIC_THRESHOLD_T0_ADDRESS, 1);
    s_pmic_window = 1;
    s_pmic_window_mode = 2;
    __asm__ volatile("csrsi mstatus, 8" ::: "memory");
}

void SP_Pmic_Window_Exit(void)
{
    uint32_t bits;
    if (s_pmic_window_mode == 1)
    {
        s_pmic_window_mode = 0;
        portEXIT_CRITICAL();
        return;
    }
    __asm__ volatile("csrci mstatus, 8" ::: "memory");
    s_pmic_window = 0;
    s_pmic_window_mode = 0;
    iowrite32(R_SP_PLIC_BASEADDR + SPIO_PLIC_THRESHOLD_T0_ADDRESS, 0);
    __asm__ volatile("csrw mie, %0" ::"r"(s_pmic_window_mie) : "memory");
    bits = s_deferred_bits;
    s_deferred_bits = 0;
    __asm__ volatile("csrsi mstatus, 8" ::: "memory");
    if (bits)
    {
        (void)xTaskNotify(g_pc_vq_task_handle, bits, eSetBits);
    }
}
#endif

static void vqueue_pcie_isr(void)
{
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    const uint32_t ipi_trigger = *(volatile uint32_t *)R_PU_TRG_PCIE_BASEADDR;
    volatile uint32_t *const ipi_clear_ptr = (volatile uint32_t *)(R_PU_TRG_PCIE_SP_BASEADDR);

    *ipi_clear_ptr = ipi_trigger;

#if MAXION_MODE
    if (ipi_trigger & MAXION_HOST_DOORBELL_BIT)
    {
        Maxion_Host_Doorbell();
        if (ipi_trigger == MAXION_HOST_DOORBELL_BIT)
        {
            return;
        }
    }
    if (s_pmic_window)
    {
        s_deferred_bits |= ipi_trigger & ~MAXION_HOST_DOORBELL_BIT;
        return;
    }
#endif

    xTaskNotifyFromISR(g_pc_vq_task_handle, ipi_trigger, eSetBits, &xHigherPriorityTaskWoken);
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
}

static void vqueue_mm_isr(void)
{
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    const uint32_t ipi_trigger = *(volatile uint32_t *)R_PU_TRG_MMIN_BASEADDR;
    volatile uint32_t *const ipi_clear_ptr = (volatile uint32_t *)(R_PU_TRG_MMIN_SP_BASEADDR);

    *ipi_clear_ptr = ipi_trigger;

    xTaskNotifyFromISR(g_mm_cmd_hdlr_handle, ipi_trigger, eSetBits, &xHigherPriorityTaskWoken);
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
}

static void create_pc_vq_task(void)
{
    /* Create PCIe VQueue task */
    g_pc_vq_task_handle = xTaskCreateStatic(pc_vq_task, "SP_PC_VQueue_Task", VQUEUE_STACK_SIZE,
                                            NULL, VQUEUE_TASK_PRIORITY, g_pc_vq_task_stack,
                                            &g_pc_vq_task_ptr);
    if (g_pc_vq_task_handle == NULL)
    {
        Log_Write(LOG_LEVEL_ERROR, "xTaskCreateStatic(pc_vq_task) failed!\r\n");
    }
}

static void create_mm_cmd_hdlr_task(void)
{
    /* Create MM_CMD_Handle_Task */
    g_mm_cmd_hdlr_handle = xTaskCreateStatic(mm_cmd_hdlr_task, "MM_CMD_Handle_Task",
                                             VQUEUE_STACK_SIZE, NULL, VQUEUE_TASK_PRIORITY,
                                             g_mm_cmd_hdlr_stack, &g_mm_cmd_hdlr_ptr);
    if (g_mm_cmd_hdlr_handle == NULL)
    {
        Log_Write(LOG_LEVEL_ERROR, "xTaskCreateStatic(mm_cmd_hdlr_task) failed!\r\n");
    }
}

static inline int8_t pc_vq_process_pending_command(vq_cb_t *vq_cached, vq_cb_t *vq_shared,
                                                   void *shared_mem_ptr, uint64_t vq_used_space)
{
    static uint8_t buffer[SP_HOST_SQ_MAX_ELEMENT_SIZE] __attribute__((aligned(8))) = { 0 };
    tag_id_t tag_id;
    msg_id_t msg_id;
    int8_t status = STATUS_SUCCESS;

    /* Enter critical section - Prevents the calling task to not to schedule out.
    Context switching messes the shared VQ regions, hence this is required for now. */
    portENTER_CRITICAL();

    /* Pop a command from SP<->PC VQueue */
    int32_t pop_ret_val = VQ_Pop_Optimized(vq_cached, vq_used_space, shared_mem_ptr, buffer);

    /* Update the tail offset in VQ shared memory (SRAM) so that host is able to push new commands */
    SP_Host_Iface_Optimized_SQ_Update_Tail(vq_shared, vq_cached);

    /* Exit critical section */
    portEXIT_CRITICAL();

    /* Check for valid data */
    if (pop_ret_val > 0)
    {
        const dev_mgmt_cmd_header_t *const hdr = (void *)buffer;
        tag_id = hdr->cmd_hdr.tag_id;
        msg_id = hdr->cmd_hdr.msg_id;

        Log_Write(LOG_LEVEL_INFO, "pc_vq_process_pending_command TagID: %d MsgID:%d\r\n", tag_id,
                  msg_id);

        /* Process new message */
        switch (msg_id)
        {
            case DM_CMD_GET_MODULE_MANUFACTURE_NAME ... DM_CMD_GET_MODULE_MEMORY_TYPE:
            case DM_CMD_SET_MODULE_PART_NUMBER:
            case DM_CMD_SET_VMIN_LUT:
            case DM_CMD_GET_VMIN_LUT:
            case DM_CMD_SET_FRU:
            case DM_CMD_GET_FRU:
                /* Process asset tracking service request cmd */
                asset_tracking_process_request(tag_id, msg_id, (void *)buffer);
                break;
            case DM_CMD_GET_FUSED_PUBLIC_KEYS ... DM_CMD_SET_FIRMWARE_VALID:
                /* Process firmware service request cmd */
                firmware_service_process_request(tag_id, msg_id, (void *)buffer);
                break;
            case DM_CMD_SET_THROTTLE_POWER_STATE_TEST:
            case DM_CMD_SET_FREQUENCY:
            case DM_CMD_SET_MODULE_VOLTAGE:
            case DM_CMD_GET_MODULE_TEMPERATURE_THRESHOLDS ... DM_CMD_GET_MODULE_RESIDENCY_POWER_STATES:
            case DM_CMD_GET_ASIC_PVT_SAMPLES:
                thermal_power_monitoring_process(tag_id, msg_id, (void *)buffer);
                break;
            case DM_CMD_SET_PCIE_RESET ... DM_CMD_SET_PCIE_RETRAIN_PHY:
                link_mgmt_process_request(tag_id, msg_id, (void *)buffer);
                break;
            case DM_CMD_SET_DDR_ECC_COUNT ... DM_CMD_SET_SRAM_ECC_COUNT:
                /* Process set error control cmd */
                error_control_process_request(tag_id, msg_id);
                break;
            case DM_CMD_GET_MODULE_MAX_TEMPERATURE ... DM_CMD_GET_MAX_MEMORY_ERROR:
                historical_extreme_value_request(tag_id, msg_id);
                break;
            case DM_CMD_GET_MM_ERROR_COUNT ... DM_CMD_MM_RESET:
                Minion_State_Host_Iface_Process_Request(tag_id, msg_id);
                break;
            case DM_CMD_GET_SP_STATS:
            case DM_CMD_GET_MM_STATS:
            case DM_CMD_SET_STATS_RUN_CONTROL:
            case DM_CMD_GET_ASIC_FREQUENCIES ... DM_CMD_GET_ASIC_LATENCY:
                process_performance_request(tag_id, msg_id, (void *)buffer);
                break;
            case DM_CMD_GET_DEVICE_ERROR_EVENTS:
#ifdef TEST_EVENT_GEN
                start_test_events(tag_id, msg_id);
#endif
                break;
            case DM_CMD_SET_DM_TRACE_RUN_CONTROL:
            case DM_CMD_SET_DM_TRACE_CONFIG:
                Trace_Process_CMD(tag_id, msg_id, (void *)buffer);
                break;
            case DM_CMD_RESET_ETSOC:
                /* Process firmware service request cmd */
                firmware_service_process_request(tag_id, msg_id, (void *)buffer);
                break;
            case DM_CMD_MDI_SELECT_HART ... DM_CMD_MDI_WRITE_MEM:
                /* Process minion debug request cmd */
                minion_debug_request(tag_id, msg_id, (void *)buffer);
                break;
            case DM_CMD_SET_SHIRE_CACHE_CONFIG ... DM_CMD_GET_SHIRE_CACHE_CONFIG:
                /* Process cache controls cmds*/
                cache_control_process_cmd(tag_id, msg_id, (void *)buffer);
                break;
#if MAXION_MODE
            case DM_CMD_MAXION_CTL:
                /* Stop/start/query the Maxion cores (host-staged images) */
                maxion_service_process_request(tag_id, buffer, (uint32_t)pop_ret_val);
                break;
#endif
            default:
                Log_Write(LOG_LEVEL_ERROR, "[PC VQ] Invalid message id: %d\r\n", msg_id);
                Log_Write(LOG_LEVEL_ERROR, "message length: %d, buffer:\r\n", pop_ret_val);
                // TODO:
                // Implement error handler
                break;
        }
    }
    else if (pop_ret_val < 0)
    {
        Log_Write(LOG_LEVEL_ERROR, "pc_vq_task:ERROR:Host cmd processing failed:%d\r\n",
                  pop_ret_val);

        status = GENERAL_ERROR;
    }

    return status;
}

static void pc_vq_task(void *pvParameters)
{
    (void)pvParameters;

    circ_buff_cb_t circ_buff_cached __attribute__((aligned(64)));
    void *shared_mem_ptr;
    vq_cb_t vq_cached;
    uint64_t tail_prev;

    /* Declare a pointer to the VQ control block that is pointing to the VQ attributes in
    global memory and the actual Circular Buffer CB in SRAM (which is shared with host) */
    vq_cb_t *vq_shared = SP_Host_Iface_Get_VQ_Base_Addr(SQ);

    /* Make a copy of the VQ CB in global data to cached L1 stack variable */
    memcpy(&vq_cached, vq_shared, sizeof(vq_cached));

    /* Make a copy of the Circular Buffer CB in shared SRAM to cached L1 stack variable */
    memcpy(&circ_buff_cached, vq_cached.circbuff_cb, sizeof(circ_buff_cached));

    /* Save the shared memory pointer to data buffer */
    shared_mem_ptr = (void *)vq_cached.circbuff_cb->buffer_ptr;

    /* Update the local VQ CB to point to the cached L1 stack variable */
    vq_cached.circbuff_cb = &circ_buff_cached;

    /* Disable buffering on stdout */
    setbuf(stdout, NULL);

    while (1)
    {
        uint32_t notificationValue;

        /* ISRs set notification bits per ipi_trigger in case we want them - not currently using them */
        xTaskNotifyWait(0, 0xFFFFFFFFU, &notificationValue, portMAX_DELAY);

        Log_Write(LOG_LEVEL_INFO, "Host_Iface: Received DM request from host.\n");

        /* Get the cached tail pointer */
        tail_prev = VQ_Get_Tail_Offset(&vq_cached);

        /* Refresh the cached VQ CB - Get updated head and tail values from SRAM */
        VQ_Get_Head_And_Tail(vq_shared, &vq_cached);

        /* Verify that the tail value read from memory is equal to previous tail value */
        if (tail_prev != VQ_Get_Tail_Offset(&vq_cached))
        {
            /* If this condition occurs, there's definitely some corruption in VQs */
            Log_Write(
                LOG_LEVEL_ERROR,
                "pc_vq_task:FATAL_ERROR:Tail Mismatch:Cached: %ld, Shared Memory: %ld Using cached value as fallback mechanism\r\n",
                tail_prev, VQ_Get_Tail_Offset(&vq_cached));

            /* Fallback mechanism: use the cached copy of SQ tail */
            vq_cached.circbuff_cb->tail_offset = tail_prev;
        }

        /* Calculate the total number of bytes available in the VQ */
        uint64_t vq_used_space = VQ_Get_Used_Space(&vq_cached, CIRCBUFF_FLAG_NO_READ);

        /* Process as many new messages as possible */
        while (vq_used_space)
        {
            /* Process the command */
            if (STATUS_SUCCESS !=
                pc_vq_process_pending_command(&vq_cached, vq_shared, shared_mem_ptr, vq_used_space))
            {
                break;
            }

            /* Re-calculate the total number of bytes available in the VQ */
            vq_used_space = VQ_Get_Used_Space(&vq_cached, CIRCBUFF_FLAG_NO_READ);
        }
    }
}

static void mm2sp_echo_cmd_handler(const void *cmd_buffer)
{
    const struct mm2sp_echo_cmd_t *cmd = cmd_buffer;
    struct mm2sp_echo_rsp_t rsp;
    int8_t status;

    Log_Write(LOG_LEVEL_DEBUG, "MM2SP_CMD_ECHO: \n");

    /* Initialize command header */
    SP_MM_IFACE_INIT_MSG_HDR(&rsp.msg_hdr, MM2SP_RSP_ECHO, sizeof(struct mm2sp_echo_rsp_t),
                             cmd->msg_hdr.issuing_hart_id)

    rsp.payload = cmd->payload;

    status = MM_Iface_Push_Rsp_To_MM2SP_CQ((void *)&rsp, sizeof(rsp));
    if (status != STATUS_SUCCESS)
    {
        Log_Write(LOG_LEVEL_ERROR,
                  "mm2sp_echo:MM_Iface_Push_Rsp_To_MM2SP_CQ:Cqueue push error:%d\n", status);
    }
}

static void mm2sp_get_active_shire_mask_cmd_handler(const void *cmd_buffer)
{
    const struct mm2sp_get_active_shire_mask_cmd_t *cmd = cmd_buffer;
    struct mm2sp_get_active_shire_mask_rsp_t rsp;
    int8_t status;

    Log_Write(LOG_LEVEL_DEBUG, "MM2SP_CMD_GET_ACTIVE_SHIRE_MASK: response going to  MM HART: %d\n",
              cmd->msg_hdr.issuing_hart_id);

    SP_MM_IFACE_INIT_MSG_HDR(&rsp.msg_hdr, MM2SP_RSP_GET_ACTIVE_SHIRE_MASK,
                             sizeof(struct mm2sp_get_active_shire_mask_rsp_t),
                             cmd->msg_hdr.issuing_hart_id)

    rsp.active_shire_mask = Minion_State_MM_Iface_Get_Active_Shire_Mask();
    rsp.lvdpll_strap = get_lvdpll_strap_value();

    status = MM_Iface_Push_Rsp_To_MM2SP_CQ((void *)&rsp, sizeof(rsp));
    if (status != STATUS_SUCCESS)
    {
        Log_Write(
            LOG_LEVEL_ERROR,
            "mm2sp_get_active_shire_mask:MM_Iface_Push_Rsp_To_MM2SP_CQ:Cqueue push error:%d\n",
            status);
    }
}

static void mm2sp_get_fw_version_cmd_handler(const void *cmd_buffer)
{
    const struct mm2sp_get_fw_version_t *cmd = cmd_buffer;
    struct mm2sp_get_fw_version_rsp_t rsp;
    int8_t status;

    Log_Write(LOG_LEVEL_DEBUG, "MM2SP_CMD_GET_FW_VERSION: \n");

    SP_MM_IFACE_INIT_MSG_HDR(&rsp.msg_hdr, MM2SP_RSP_GET_FW_VERSION,
                             sizeof(struct mm2sp_get_fw_version_rsp_t),
                             cmd->msg_hdr.issuing_hart_id)

    Log_Write(LOG_LEVEL_DEBUG, "mm_cmd_hldr: MM requesting FW type: %d\n", cmd->fw_type);

    /* Call the API to get the FW version */
    if (cmd->fw_type == MM2SP_MASTER_MINION_FW)
    {
        Log_Write(LOG_LEVEL_DEBUG, "MM2SP_MASTER_MINION_FW: \n");

        /* Request firmware service for version */
        firmware_service_get_mm_version(&rsp.major, &rsp.minor, &rsp.revision);

        Log_Write(LOG_LEVEL_DEBUG, "mm_cmd_hldr: MM FW version:major:%d:minor:%d:revision:%d\n",
                  rsp.major, rsp.minor, rsp.revision);
    }
    else if (cmd->fw_type == MM2SP_MACHINE_MINION_FW)
    {
        Log_Write(LOG_LEVEL_DEBUG, "MM2SP_MACHINE_MINION_FW: \n");

        /* Request firmware service for version */
        firmware_service_get_machm_version(&rsp.major, &rsp.minor, &rsp.revision);

        Log_Write(LOG_LEVEL_DEBUG,
                  "mm_cmd_hldr: Machine FW version:major:%d:minor:%d:revision:%d\n", rsp.major,
                  rsp.minor, rsp.revision);
    }
    else if (cmd->fw_type == MM2SP_WORKER_MINION_FW)
    {
        Log_Write(LOG_LEVEL_DEBUG, "MM2SP_WORKER_MINION_FW: \n");

        /* Request firmware service for version */
        firmware_service_get_wm_version(&rsp.major, &rsp.minor, &rsp.revision);

        Log_Write(LOG_LEVEL_DEBUG, "mm_cmd_hldr: Worker FW version:major:%d:minor:%d:revision:%d\n",
                  rsp.major, rsp.minor, rsp.revision);
    }
    else
    {
        /* Unknown FW type */
        Log_Write(LOG_LEVEL_ERROR, "mm_cmd_hldr: ERROR:Unknown FW type:%d\n", cmd->fw_type);
    }

    status = MM_Iface_Push_Rsp_To_MM2SP_CQ((void *)&rsp, sizeof(rsp));
    if (status != STATUS_SUCCESS)
    {
        Log_Write(LOG_LEVEL_ERROR,
                  "mm2sp_get_fw_version:MM_Iface_Push_Rsp_To_MM2SP_CQ:Cqueue push error:%d\n",
                  status);
    }
}

static void mm2sp_get_cm_boot_freq_cmd_handler(const void *cmd_buffer)
{
    const struct mm2sp_get_cm_boot_freq_cmd_t *cmd = cmd_buffer;
    struct mm2sp_get_cm_boot_freq_rsp_t rsp;
    int8_t status;

    SP_MM_IFACE_INIT_MSG_HDR(&rsp.msg_hdr, MM2SP_RSP_GET_CM_BOOT_FREQ,
                             sizeof(struct mm2sp_get_cm_boot_freq_rsp_t),
                             cmd->msg_hdr.issuing_hart_id)

    get_pll_frequency(PLL_ID_SP_PLL_4, &rsp.cm_boot_freq);

    status = MM_Iface_Push_Rsp_To_MM2SP_CQ((void *)&rsp, sizeof(rsp));
    if (status != STATUS_SUCCESS)
    {
        Log_Write(LOG_LEVEL_ERROR,
                  "mm2sp_get_cm_boot_freq:MM_Iface_Push_Rsp_To_MM2SP_CQ:Cqueue push error:%d\n",
                  status);
    }
}

static void mm2sp_minion_reset_handler(const void *cmd_buffer)
{
    const struct mm2sp_reset_minion_cmd_t *cmd = cmd_buffer;
    struct mm2sp_reset_minion_rsp_t rsp;
    int8_t status;

    Log_Write(LOG_LEVEL_INFO, "MM2SP_CMD_MINION_RESET: \n");

    uint64_t available_shires = Minion_State_MM_Iface_Get_Active_Shire_Mask();

    /* Make sure the Shire Mask sent was valid and then issue the MM reset */
    if (((cmd->shire_mask & available_shires) != cmd->shire_mask) ||
        (0 != Compute_Minion_Reset_Threads(cmd->shire_mask)))
    {
        Log_Write(LOG_LEVEL_ERROR, "Compute_Minion_Reset_Threads: Unable to Reset Shires!\n");
        rsp.results = -1;
    }
    else
    {
        /* Return success */
        rsp.results = 0;
    }

    SP_MM_IFACE_INIT_MSG_HDR(&rsp.msg_hdr, MM2SP_RSP_RESET_MINION,
                             sizeof(struct mm2sp_reset_minion_rsp_t), cmd->msg_hdr.issuing_hart_id)

    status = MM_Iface_Push_Rsp_To_MM2SP_CQ((void *)&rsp, sizeof(rsp));
    if (status != STATUS_SUCCESS)
    {
        Log_Write(LOG_LEVEL_ERROR,
                  "mm2sp_minion_reset:MM_Iface_Push_Rsp_To_MM2SP_CQ:Cqueue push error:%d\n",
                  status);
    }
}

static void mm2sp_report_error_event_handler(const void *cmd_buffer)
{
    const struct mm2sp_report_error_event_t *event = cmd_buffer;

    Log_Write(LOG_LEVEL_DEBUG, "MM_Error_Reported: Code = %d \r\n", event->error_code);

    /* Handle the error */
    Minion_State_MM_Error_Handler(event->error_type, event->error_code);

    if (event->error_type == SP_RECOVERABLE_FW_MM_ERROR)
    {
        /* Do not reset the MM from here. This handler runs in the MM command handler task,
           which Master_Minion_Reset() deletes and re-creates: the reset would stop at the
           vTaskDelete() of the calling task, after all minion threads have been disabled and
           the SP<->MM queues re-initialised but before the master shire threads are enabled
           again. The MM would stay stopped with nothing left on the SP to process MM
           messages, and a later DM_CMD_MM_RESET would delete the task a second time. As for
           MM hangs (SW-12973), the error is accounted by Minion_State_MM_Error_Handler()
           above, which raises MINION_EXCEPT_TH to the host once the threshold is exceeded,
           and the host recovers with DM_CMD_MM_RESET or DM_CMD_RESET_ETSOC */
        Log_Write(LOG_LEVEL_ERROR, "MM Firmware Error reported, MM needs to be reset\r\n");
    }
}

static void mm2sp_heartbeat_event_handler(const void *cmd_buffer)
{
    const struct mm2sp_heartbeat_event_t *cmd = cmd_buffer;

    Thermal_Pwr_Mgmt_Update_MM_State(cmd->state);

    /* TODO: SW-8081: Register watchdog timer for MM->SP heartbeat. Whenever a heatbeat is
    received from MM, SP will reset WD timer. If the heartbeat is no received within specified
    time interval of SP WD timer (error threshold of timer should be incorporated), SP detects
    a MM hang and resets the MM FW with taking approriate measures */

    /* Increment MM heartbeat count */
    Minion_State_MM_Heartbeat_Handler();
}

static void mm2sp_get_ddr_mem_size_cmd_handler(const void *cmd_buffer)
{
    const struct mm2sp_get_ddr_mem_size_t *cmd = cmd_buffer;
    struct mm2sp_get_ddr_mem_size_rsp_t rsp;
    const struct ddr_mem_info_t *mem_info;
    int status;

    SP_MM_IFACE_INIT_MSG_HDR(&rsp.msg_hdr, MM2SP_RSP_GET_DDR_MEM_SIZE,
                             sizeof(struct mm2sp_get_ddr_mem_size_rsp_t),
                             cmd->msg_hdr.issuing_hart_id)

    /* get memory info from mem controller */
    mem_info = mem_controller_get_ddr_info();
    rsp.ddr_mem_size = mem_info->ddr_mem_size;

    status = MM_Iface_Push_Rsp_To_MM2SP_CQ((void *)&rsp, sizeof(rsp));
    if (status != STATUS_SUCCESS)
    {
        Log_Write(
            LOG_LEVEL_ERROR,
            "mm2sp_get_ddr_mem_size_cmd_handler:MM_Iface_Push_Rsp_To_MM2SP_CQ:Cqueue push error:%d\n",
            status);
    }
}

static void mm_cmd_hdlr_task(void *pvParameters)
{
    (void)pvParameters;
    uint8_t buffer[SP_MM_CQ_MAX_ELEMENT_SIZE] __attribute__((aligned(8))) = { 0 };
    const struct dev_cmd_hdr_t *hdr;
    int64_t cmd_length = 0;
    circ_buff_cb_t circ_buff_cached __attribute__((aligned(64)));
    void *shared_mem_ptr;
    vq_cb_t vq_cached;
    uint64_t tail_prev;

    /* Declare a pointer to the VQ control block that is pointing to the VQ attributes in
    global memory and the actual Circular Buffer CB in SRAM (which is shared with host) */
    vq_cb_t *vq_shared = SP_MM_Iface_Get_VQ_Base_Addr(SP_SQ);

    /* Make a copy of the VQ CB in global data to cached L1 stack variable */
    memcpy(&vq_cached, vq_shared, sizeof(vq_cached));

    /* Make a copy of the Circular Buffer CB in shared SRAM to cached L1 stack variable */
    memcpy(&circ_buff_cached, vq_cached.circbuff_cb, sizeof(circ_buff_cached));

    /* Save the shared memory pointer to data buffer */
    shared_mem_ptr = (void *)vq_cached.circbuff_cb->buffer_ptr;

    /* Update the local VQ CB to point to the cached L1 stack variable */
    vq_cached.circbuff_cb = &circ_buff_cached;

    /* Disable buffering on stdout */
    setbuf(stdout, NULL);

    while (1)
    {
        uint32_t notificationValue;

        /* ISRs set notification bits per ipi_trigger in case we want them - not currently using them */
        xTaskNotifyWait(0, 0xFFFFFFFFU, &notificationValue, portMAX_DELAY);

        Log_Write(LOG_LEVEL_DEBUG, "MM request received: %s\n", __func__);

        /* Get the cached tail pointer */
        tail_prev = VQ_Get_Tail_Offset(&vq_cached);

        /* Refresh the cached VQ CB - Get updated head and tail values from SRAM */
        VQ_Get_Head_And_Tail(vq_shared, &vq_cached);

        /* Verify that the tail value read from memory is equal to previous tail value */
        if (tail_prev != VQ_Get_Tail_Offset(&vq_cached))
        {
            /* If this condition occurs, there's definitely some corruption in VQs */
            Log_Write(
                LOG_LEVEL_ERROR,
                "mm_cmd_hdlr_task:FATAL_ERROR:Tail Mismatch:Cached: %ld, Shared Memory: %ld Using cached value as fallback mechanism\r\n",
                tail_prev, VQ_Get_Tail_Offset(&vq_cached));

            vq_cached.circbuff_cb->tail_offset = tail_prev;
        }

        /* Calculate the total number of bytes available in the VQ */
        uint64_t vq_used_space = VQ_Get_Used_Space(&vq_cached, CIRCBUFF_FLAG_NO_READ);

        /* Process as many new messages as possible */
        while (vq_used_space)
        {
            /* Enter critical section - Prevents the calling task to not to schedule out.
            Context switching messes the shared VQ regions, hence this is required for now. */
            portENTER_CRITICAL();

            /* Pop a command from SP<->MM VQueue */
            int32_t pop_ret_val =
                VQ_Pop_Optimized(&vq_cached, vq_used_space, shared_mem_ptr, buffer);

            if (pop_ret_val < 0)
            {
                /* Exit critical section */
                portEXIT_CRITICAL();
                Log_Write(LOG_LEVEL_ERROR, "MM VQ pop failed: %s\n", __func__);
                break;
            }

            /* Update tail value in VQ memory */
            VQ_Set_Tail_Offset(vq_shared, VQ_Get_Tail_Offset(&vq_cached));

            /* Exit critical section */
            portEXIT_CRITICAL();

            vq_used_space = VQ_Get_Used_Space(&vq_cached, CIRCBUFF_FLAG_NO_READ);

            hdr = (void *)&buffer[0];

            /* Process new message */
            switch (hdr->msg_id)
            {
                case MM2SP_CMD_ECHO:
                    mm2sp_echo_cmd_handler(buffer);
                    break;

                case MM2SP_CMD_GET_ACTIVE_SHIRE_MASK:
                    mm2sp_get_active_shire_mask_cmd_handler(buffer);
                    break;

                case MM2SP_CMD_GET_FW_VERSION:
                    mm2sp_get_fw_version_cmd_handler(buffer);
                    break;

                case MM2SP_CMD_GET_CM_BOOT_FREQ:
                    mm2sp_get_cm_boot_freq_cmd_handler(buffer);
                    break;

                case MM2SP_EVENT_REPORT_ERROR:
                    mm2sp_report_error_event_handler(buffer);
                    break;

                case MM2SP_EVENT_HEARTBEAT:
                    mm2sp_heartbeat_event_handler(buffer);
                    break;

                case MM2SP_CMD_RESET_MINION:
                    mm2sp_minion_reset_handler(buffer);
                    break;
                case MM2SP_CMD_GET_DDR_MEM_SIZE:
                    mm2sp_get_ddr_mem_size_cmd_handler(buffer);
                    break;
                default:
                    Log_Write(LOG_LEVEL_ERROR, "[MM VQ] Invalid message id: %" PRIu16 "\r\n",
                              hdr->msg_id);
                    Log_Write(LOG_LEVEL_ERROR, "message length: %" PRIi64 ", buffer:\r\n",
                              cmd_length);
                    break;
            }
        }
    }
}

void launch_host_sp_command_handler(void)
{
    /* Launch the SP-HOST Command Dispatcher*/
    create_pc_vq_task();

    /* Launch the MDI Breakpoint notify task */
    create_dm_mdi_bp_notify_task();

#if MAXION_MODE
    /* above every other SP source (all priority 1): stays live during PMIC accesses */
    INT_enableInterrupt(SPIO_PLIC_MBOX_HOST_INTR, 2, vqueue_pcie_isr);
#else
    INT_enableInterrupt(SPIO_PLIC_MBOX_HOST_INTR, 1, vqueue_pcie_isr);
#endif
}

void launch_mm_sp_command_handler(void)
{
    /* Launch the SP-MM Command Dispatcher*/
    create_mm_cmd_hdlr_task();

    INT_enableInterrupt(SPIO_PLIC_MBOX_MMIN_INTR, 1, vqueue_mm_isr);
}
