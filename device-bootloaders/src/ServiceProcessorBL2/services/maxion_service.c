/***********************************************************************
*
* Copyright (c) 2025 Ainekko, Co.
* SPDX-License-Identifier: Apache-2.0
*
************************************************************************/
/* Host management command for the Maxion boot service. */
#include "bl2_maxion_service.h"
#include "maxion_configuration.h"
#include "dm.h"
#include "sp_host_iface.h"
#include "bl2_timer.h"
#include "log.h"
#include <stddef.h>
#include <string.h>

/* The host tools (tools/maxion/et-maxion) pack these layouts by hand. */
_Static_assert(sizeof(struct device_mgmt_maxion_ctl_cmd_t) == 32, "DM_CMD_MAXION_CTL command size");
_Static_assert(offsetof(struct maxion_status_t, mailbox) == 0x20 && sizeof(struct maxion_status_t) == 0xA0,
               "DM_CMD_MAXION_CTL status layout");

void maxion_service_process_request(tag_id_t tag_id, const void *buffer, uint32_t size)
{
    static struct device_mgmt_maxion_ctl_rsp_t dm_rsp; /* One caller: the PCIe command task. */
    const struct device_mgmt_maxion_ctl_cmd_t *cmd = buffer;
    const uint64_t req_start_time = timer_get_ticks_count();
    int32_t status = GENERAL_ERROR;

    if (size == sizeof(*cmd))
    {
        switch (cmd->req.op)
        {
            case MAXION_CTL_OP_STATUS:
                status = STATUS_SUCCESS;
                break;
            case MAXION_CTL_OP_STOP:
                status = Maxion_Stop() == 0 ? STATUS_SUCCESS : GENERAL_ERROR;
                break;
            case MAXION_CTL_OP_START:
                /* 0, GENERAL_ERROR, or the Maxion_Init() error that keeps the cores in reset */
                status = Maxion_Start(&cmd->req);
                break;
            default:
                break;
        }
    }

    memset(&dm_rsp, 0, sizeof(dm_rsp));
    Maxion_Get_Status(&dm_rsp.status);
    FILL_RSP_HEADER(dm_rsp, tag_id, DM_CMD_MAXION_CTL, timer_get_ticks_count() - req_start_time, status);

    if (STATUS_SUCCESS != SP_Host_Iface_CQ_Push_Cmd(&dm_rsp, sizeof(dm_rsp)))
    {
        Log_Write(LOG_LEVEL_ERROR, "maxion_service: Cqueue push error!\r\n");
    }
}
