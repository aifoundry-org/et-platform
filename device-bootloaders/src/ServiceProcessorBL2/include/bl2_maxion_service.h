/***********************************************************************
*
* Copyright (c) 2025 Ainekko, Co.
* SPDX-License-Identifier: Apache-2.0
*
************************************************************************/
/*! \file bl2_maxion_service.h
    \brief DM_CMD_MAXION_CTL service (BL2 linux variant).
*/
/***********************************************************************/
#ifndef __BL2_MAXION_SERVICE_H__
#define __BL2_MAXION_SERVICE_H__

#include "dm.h"

/*! \fn void maxion_service_process_request(tag_id_t tag_id, const void *buffer, uint32_t size)
    \brief Handle DM_CMD_MAXION_CTL (struct device_mgmt_maxion_ctl_cmd_t) and push the
    struct device_mgmt_maxion_ctl_rsp_t response.
*/
void maxion_service_process_request(tag_id_t tag_id, const void *buffer, uint32_t size);

#endif
