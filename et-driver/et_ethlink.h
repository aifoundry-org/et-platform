/* SPDX-License-Identifier: GPL-2.0 OR Apache-2.0 */
/*
 * ET-SoC-1 host <-> Maxion Ethernet link ("ethlink"), wire protocol v1.
 * Shared by et-driver (et_ethlink.c) and the Maxion U-Boot driver.
 *
 * Every access that crosses PCIe is a posted write: each side writes into
 * the other side's memory and only reads its own.
 *
 *   page: PC-MX SRAM on the card (BAR0's final 4 KiB page for the host)
 *         device fields, host fields, and the host->device (h2d) ring
 *   buf:  host DMA buffer (reached by the Maxion through an outbound iATU)
 *         device status and the device->host (d2h) ring
 *
 * A ring is a byte FIFO of records { le32 len; le32 rsvd; frame; pad to 8 }.
 * len == ETL_WRAP means "continue at offset 0".  prod/cons are byte offsets
 * in [0, size); prod == cons is empty, the producer keeps 8 bytes free.
 *
 * Link bring-up: the device publishes MAGIC and a fresh DEV_GEN at each boot.
 * The host writes its config, HOST_DEV_GEN = DEV_GEN and then a new nonzero
 * HOST_GEN; the device resets its indices and answers GEN_ACK = HOST_GEN.
 * HOST_GEN = 0 releases the link (the device answers GEN_ACK = 0 and stops
 * writing to host memory).  The device bumps HEART every ~100 ms.
 *
 * Interrupts (host side NAPI): the host writes IRQ_REQ = IRQ_ACK + 1 when it
 * wants one; the device, whenever IRQ_REQ != IRQ_ACK and there is d2h data
 * the host hasn't consumed or h2d space the host hasn't seen (H2D_SEEN),
 * writes IRQ_ACK = IRQ_REQ and sends the interrupt (level-like, no races).
 */
#ifndef __ET_ETHLINK_H
#define __ET_ETHLINK_H

#define ETL_MAGIC_VAL	0x314c5445	/* "ETL1" */

/* page: written by the device */
#define ETL_MAGIC	0x00
#define ETL_DEV_GEN	0x04
/* page: written by the host */
#define ETL_HOST_GEN	0x40
#define ETL_HOST_DEV_GEN 0x44
#define ETL_HOST_IRQ	0x48	/* mode << 16 | vector */
#define  ETL_IRQ_MSI	1	/* the device writes the MSI message itself */
#define  ETL_IRQ_MSIX	2	/* through the DW MSIX_DOORBELL */
#define ETL_HOST_RING	0x4c	/* d2h ring size, bytes */
#define ETL_HOST_BUF_LO	0x50	/* host buffer IOVA */
#define ETL_HOST_BUF_HI	0x54
#define ETL_H2D_PROD	0x58
#define ETL_D2H_CONS	0x5c
#define ETL_H2D_SEEN	0x60
#define ETL_IRQ_REQ	0x64
#define ETL_H2D_RING	0x100
#define ETL_H2D_SIZE	0xf00

/* buf: written by the device */
#define ETL_B_GEN_ACK	0x00
#define ETL_B_HEART	0x04
#define ETL_B_D2H_PROD	0x08
#define ETL_B_H2D_CONS	0x0c
#define ETL_B_IRQ_ACK	0x10
#define ETL_B_RING	0x40

#define ETL_WRAP	0xffffffffu
#define ETL_HDR		8
#define ETL_MAX_FRAME	1518	/* 1500 MTU + Ethernet header + VLAN tag */
#define ETL_REC(len)	(ETL_HDR + (((len) + 7) & ~7u))

/*
 * Bytes a record of len takes at producer offset p (including the space
 * skipped by a wrap), or 0 if it does not fit before the consumer c.
 */
static inline unsigned int etl_room(unsigned int p, unsigned int c,
				    unsigned int size, unsigned int len)
{
	unsigned int need = ETL_REC(len);
	unsigned int avail = size - (p + size - c) % size - ETL_HDR;

	if (p + need > size)
		need += size - p;
	return need <= avail ? need : 0;
}

#endif
