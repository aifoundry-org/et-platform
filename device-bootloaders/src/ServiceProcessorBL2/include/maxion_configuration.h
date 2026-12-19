/***********************************************************************
*
* Copyright (c) 2025 Ainekko, Co.
* SPDX-License-Identifier: Apache-2.0
*
************************************************************************/
/*! \file maxion_configuration.h
    \brief A C header that defines the maxion configuration service's
    public interfaces.
*/
/***********************************************************************/
#ifndef __MAXION_CONFIGURATION_H__
#define __MAXION_CONFIGURATION_H__

#define MAXION_PLL_MHZ_1000 3
#define MAXION_PLL_MHZ_933  28
#define MAXION_MAX_MHZ      1000 /* highest of the two clocks above, selects the VMIN LUT point */

void Maxion_Shire_Channel_Enable(void);
void Maxion_Shire_Cache_Partition(void);
void Maxion_Set_BootVector(uint64_t address);
void Maxion_Fill_Bootram_With_Nops(void);
int Maxion_Configure_PLL_Core(uint8_t mode);
int Maxion_Configure_PLL_Uncore(uint8_t mode);
/* Set the rail for maxMhz, release the Maxion from cold reset and lock both PLLs. Returns 0 or the
   first error; on error the cores stay in warm reset and Maxion_Start() refuses. */
int Maxion_Init(uint8_t pllModeUncore, uint8_t pllModeCore, uint16_t maxMhz);
int Maxion_SetVoltage(uint8_t voltage);

struct maxion_ctl_req_t;
struct maxion_status_t;

/* Cold boot: install the boot stub and release the cores; they wait in the stub. */
void Maxion_Boot(void);
/* Hold the cores in warm reset and write back/invalidate the I/O-shire L2. */
int Maxion_Stop(void);
/* Warm restart into req->entry; return an error if Maxion_Init() failed, entry is 0 or cache eviction fails. */
int Maxion_Start(const struct maxion_ctl_req_t *req);
void Maxion_Get_Status(struct maxion_status_t *st);

/* Host -> Maxion doorbell: the host sets this bit in the TRG_PCIE IPI trigger (BAR2), the SP
   relays it as PU PLIC source 13 (PU TIMER8, otherwise unused). The Maxion handler must ack
   (TIMER8 control = 0, then read TIMER8 EOI) before it looks for work. */
#define MAXION_HOST_DOORBELL_BIT (1u << 27)
void Maxion_Host_Doorbell(void);

#endif // __MAXION_CONFIGURATION_H__
