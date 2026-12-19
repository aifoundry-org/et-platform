// SPDX-License-Identifier: GPL-2.0
/*
 * Ethernet link to the Maxion (prototype): a point-to-point Ethernet netdev
 * (etmx<N>) over two byte rings, see et_ethlink.h for the protocol.
 *
 *  - h2d: the host writes frames into the PC-MX SRAM page (BAR0's final
 *    4 KiB, mapped write-combining); the Maxion maps that page with an
 *    inbound iATU region when its driver starts;
 *  - d2h: the Maxion writes frames into a coherent host buffer;
 *  - interrupts: the Maxion raises ET's ops CQ vector (3), shared with ET;
 *    NAPI does the rest.  Works with ET's normal MSI setup.
 *
 * The link comes up by itself whenever a Maxion driver is running; a delayed
 * work polls the page (and the Maxion's heartbeat) every 500 ms.
 */
#include <linux/etherdevice.h>
#include <linux/if_vlan.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/pci.h>
#include <linux/rtnetlink.h>
#include <linux/sizes.h>

#include "et_ethlink.h"
#include "et_ethlink_host.h"
#include "et_pci_dev.h"

#define ETL_VEC		3		/* ET ops CQ vector, shared */
#define ETL_POLL	msecs_to_jiffies(500)
#define ETL_STALE	3		/* polls without a heartbeat */
#define ETL_OFFER_TMO	(2 * HZ)	/* re-offer when not acknowledged */

static bool enable_ethlink = true;
module_param_named(ethlink, enable_ethlink, bool, 0444);
MODULE_PARM_DESC(ethlink, "Create the etmx<N> Ethernet link to the Maxion");

static unsigned int ethlink_ring = SZ_256K;
module_param(ethlink_ring, uint, 0444);
MODULE_PARM_DESC(ethlink_ring, "Maxion->host ring size in bytes");

struct et_ethlink {
	struct net_device *ndev;
	struct et_pci_dev *et_dev;
	struct napi_struct napi;
	struct delayed_work link_work;
	void __iomem *page;		/* PC-MX via BAR0, write-combining */
	void *buf;			/* device-written status + d2h ring */
	dma_addr_t buf_dma;
	size_t buf_len;
	u32 ring;			/* d2h ring size */
	int irq;
	bool attached, up;
	u32 dev_gen, host_gen, irq_req;
	u32 h2d_prod, h2d_seen, d2h_cons;
	u32 heart, stale;
	unsigned long offered;		/* jiffies of the last offer */
	u8 bounce[ETL_MAX_FRAME] __aligned(8);
};

static u32 b32(struct et_ethlink *l, u32 off)
{
	return le32_to_cpu(READ_ONCE(*(__le32 *)(l->buf + off)));
}

static void p32(struct et_ethlink *l, u32 off, u32 v)
{
	writel(v, l->page + off);
}

/* ---- data path ---- */
static bool etl_pending(struct et_ethlink *l)
{
	return b32(l, ETL_B_D2H_PROD) != l->d2h_cons ||
	       b32(l, ETL_B_H2D_CONS) != l->h2d_seen;
}

static netdev_tx_t etl_xmit(struct sk_buff *skb, struct net_device *ndev)
{
	struct et_ethlink *l = netdev_priv(ndev);
	u32 len = skb->len, p = l->h2d_prod, need;
	void __iomem *rec;

	if (!l->up || len > ETL_MAX_FRAME)
		goto drop;
	need = etl_room(p, b32(l, ETL_B_H2D_CONS), ETL_H2D_SIZE, len);
	if (!need) {
		/* full: ask for an interrupt when the device frees space */
		netif_stop_queue(ndev);
		p32(l, ETL_IRQ_REQ, ++l->irq_req);
		wmb();
		need = etl_room(p, b32(l, ETL_B_H2D_CONS), ETL_H2D_SIZE, len);
		if (!need)
			return NETDEV_TX_BUSY;
		netif_start_queue(ndev);
	}
	if (p + ETL_REC(len) > ETL_H2D_SIZE) {
		p32(l, ETL_H2D_RING + p, ETL_WRAP);
		p = 0;
	}
	rec = l->page + ETL_H2D_RING + p;
	if (skb_headlen(skb) == len) {
		memcpy_toio(rec + ETL_HDR, skb->data, len);
	} else {
		skb_copy_bits(skb, 0, l->bounce, len);
		memcpy_toio(rec + ETL_HDR, l->bounce, len);
	}
	writel(len, rec);
	l->h2d_prod = (l->h2d_prod + need) % ETL_H2D_SIZE;
	wmb();			/* frame before the index; flush WC */
	p32(l, ETL_H2D_PROD, l->h2d_prod);
	wmb();
	ndev->stats.tx_packets++;
	ndev->stats.tx_bytes += len;
	dev_consume_skb_any(skb);
	return NETDEV_TX_OK;
drop:
	ndev->stats.tx_dropped++;
	dev_kfree_skb_any(skb);
	return NETDEV_TX_OK;
}

static int etl_poll(struct napi_struct *napi, int budget)
{
	struct et_ethlink *l = container_of(napi, struct et_ethlink, napi);
	struct net_device *ndev = l->ndev;
	u32 prod = b32(l, ETL_B_D2H_PROD), c = l->d2h_cons, cons;
	int work = 0;

	dma_rmb();		/* index before the records */
	while (work < budget && c != prod) {
		u32 len = b32(l, ETL_B_RING + c);
		struct sk_buff *skb;

		if (len == ETL_WRAP) {
			c = 0;
			continue;
		}
		if (len > ETL_MAX_FRAME || c + ETL_REC(len) > l->ring) {
			netdev_err(ndev, "bad record len %u at %u, resetting link\n", len, c);
			l->up = false;
			mod_delayed_work(system_wq, &l->link_work, 0);
			break;
		}
		skb = napi_alloc_skb(napi, len);
		if (skb) {
			skb_put_data(skb, l->buf + ETL_B_RING + c + ETL_HDR, len);
			skb->protocol = eth_type_trans(skb, ndev);
			ndev->stats.rx_packets++;
			ndev->stats.rx_bytes += len;
			napi_gro_receive(napi, skb);
		} else {
			ndev->stats.rx_dropped++;
		}
		c = (c + ETL_REC(len)) % l->ring;
		work++;
	}
	if (c != l->d2h_cons) {
		l->d2h_cons = c;
		p32(l, ETL_D2H_CONS, c);
	}
	cons = b32(l, ETL_B_H2D_CONS);
	if (cons != l->h2d_seen) {
		l->h2d_seen = cons;
		p32(l, ETL_H2D_SEEN, cons);
		if (netif_queue_stopped(ndev) && l->up &&
		    etl_room(l->h2d_prod, cons, ETL_H2D_SIZE, ETL_MAX_FRAME))
			netif_wake_queue(ndev);
	}
	if (work < budget && napi_complete_done(napi, work)) {
		p32(l, ETL_IRQ_REQ, ++l->irq_req);
		wmb();
		if (l->up && etl_pending(l))
			napi_schedule(napi);
	}
	return work;
}

static irqreturn_t etl_isr(int irq, void *data)
{
	struct et_ethlink *l = data;

	if (!l->up) {
		if (l->host_gen && b32(l, ETL_B_GEN_ACK) == l->host_gen)
			mod_delayed_work(system_wq, &l->link_work, 0);
		return IRQ_NONE;
	}
	if (!etl_pending(l))
		return IRQ_NONE;	/* ET's */
	napi_schedule(&l->napi);
	return IRQ_HANDLED;
}

/* ---- link management (under rtnl) ---- */
static void etl_quiesce(struct et_ethlink *l)
{
	l->up = false;
	netif_carrier_off(l->ndev);
	netif_tx_disable(l->ndev);
	if (netif_running(l->ndev)) {
		napi_disable(&l->napi);
		napi_enable(&l->napi);
	}
}

/* offer a fresh link to device generation dev_gen */
static void etl_offer(struct et_ethlink *l, u32 dev_gen)
{
	etl_quiesce(l);
	p32(l, ETL_HOST_GEN, 0);
	wmb();
	memset(l->buf, 0, ETL_B_RING);
	l->h2d_prod = l->h2d_seen = l->d2h_cons = l->irq_req = 0;
	l->dev_gen = dev_gen;
	l->stale = 0;
	l->offered = jiffies;
	if (++l->host_gen == 0)
		l->host_gen = 1;
	p32(l, ETL_HOST_IRQ, (l->et_dev->pdev->msix_enabled ? ETL_IRQ_MSIX : ETL_IRQ_MSI) << 16 | ETL_VEC);
	p32(l, ETL_HOST_RING, l->ring);
	p32(l, ETL_HOST_BUF_LO, lower_32_bits(l->buf_dma));
	p32(l, ETL_HOST_BUF_HI, upper_32_bits(l->buf_dma));
	p32(l, ETL_H2D_PROD, 0);
	p32(l, ETL_D2H_CONS, 0);
	p32(l, ETL_H2D_SEEN, 0);
	p32(l, ETL_IRQ_REQ, 0);
	p32(l, ETL_HOST_DEV_GEN, dev_gen);
	wmb();
	p32(l, ETL_HOST_GEN, l->host_gen);
	wmb();
}

static void etl_link_work(struct work_struct *work)
{
	struct et_ethlink *l = container_of(to_delayed_work(work),
					    struct et_ethlink, link_work);
	unsigned long next = ETL_POLL;
	u32 magic, gen, heart;

	rtnl_lock();
	if (!l->attached)
		goto out;
	magic = readl(l->page + ETL_MAGIC);
	gen = readl(l->page + ETL_DEV_GEN);
	if (magic != ETL_MAGIC_VAL || !gen) {	/* no device driver (yet) */
		if (l->dev_gen) {
			netdev_info(l->ndev, "Maxion gone\n");
			etl_quiesce(l);
			l->dev_gen = 0;
		}
		goto out;
	}
	heart = b32(l, ETL_B_HEART);
	l->stale = heart == l->heart ? l->stale + 1 : 0;
	l->heart = heart;
	if (gen != l->dev_gen || (l->up && l->stale >= ETL_STALE) ||
	    (!l->up && time_after(jiffies, l->offered + ETL_OFFER_TMO))) {
		if (l->up)
			netdev_info(l->ndev, "link reset (device gen %08x)\n", gen);
		etl_offer(l, gen);
		next = msecs_to_jiffies(10);
	} else if (!l->up) {
		if (b32(l, ETL_B_GEN_ACK) == l->host_gen) {
			l->up = true;
			netif_carrier_on(l->ndev);
			if (netif_running(l->ndev)) {
				netif_wake_queue(l->ndev);
				napi_schedule(&l->napi);
			}
			netdev_info(l->ndev, "link up (device gen %08x)\n", gen);
		} else if (time_before(jiffies, l->offered + HZ / 10)) {
			next = msecs_to_jiffies(10);
		}
	}
out:
	if (l->attached)
		schedule_delayed_work(&l->link_work, next);
	rtnl_unlock();
}

static int etl_open(struct net_device *ndev)
{
	struct et_ethlink *l = netdev_priv(ndev);

	napi_enable(&l->napi);
	if (l->up) {
		netif_start_queue(ndev);
		napi_schedule(&l->napi);
	}
	return 0;
}

static int etl_stop(struct net_device *ndev)
{
	struct et_ethlink *l = netdev_priv(ndev);

	netif_tx_disable(ndev);
	napi_disable(&l->napi);
	return 0;
}

static const struct net_device_ops etl_ops = {
	.ndo_open = etl_open,
	.ndo_stop = etl_stop,
	.ndo_start_xmit = etl_xmit,
	.ndo_set_mac_address = eth_mac_addr,
	.ndo_validate_addr = eth_validate_addr,
};

/* ---- ET hooks ---- */

/* ET device is up (probe, after a SoC reset): map, allocate, start polling */
void et_ethlink_attach(struct et_pci_dev *et_dev)
{
	struct et_ethlink *l = et_dev->ethlink;
	struct pci_dev *pdev = et_dev->pdev;
	resource_size_t bar0 = pci_resource_len(pdev, 0);
	int rv;

	if (!l || l->attached)
		return;
	l->page = pci_iomap_wc_range(pdev, 0, bar0 - SZ_4K, SZ_4K);
	l->buf = dma_alloc_coherent(&pdev->dev, l->buf_len, &l->buf_dma, GFP_KERNEL);
	l->irq = pci_irq_vector(pdev, ETL_VEC);
	if (!l->page || !l->buf || l->irq < 0)
		goto err;
	rv = request_irq(l->irq, etl_isr, IRQF_SHARED, l->ndev->name, l);
	if (rv) {
		dev_warn(&pdev->dev, "ethlink: irq %d busy (%d)\n", l->irq, rv);
		goto err;
	}
	rtnl_lock();
	l->dev_gen = l->host_gen = 0;
	l->attached = true;
	rtnl_unlock();
	schedule_delayed_work(&l->link_work, 0);
	return;
err:
	if (l->buf)
		dma_free_coherent(&pdev->dev, l->buf_len, l->buf, l->buf_dma);
	if (l->page)
		pci_iounmap(pdev, l->page);
	l->buf = NULL;
	l->page = NULL;
}

/* ET device goes down: release the link before the buffer goes away */
void et_ethlink_detach(struct et_pci_dev *et_dev)
{
	struct et_ethlink *l = et_dev->ethlink;
	struct pci_dev *pdev = et_dev->pdev;
	int i;

	if (!l || !l->attached)
		return;
	rtnl_lock();
	l->attached = false;
	etl_quiesce(l);
	rtnl_unlock();
	cancel_delayed_work_sync(&l->link_work);
	if (l->host_gen && pci_device_is_present(pdev)) {
		p32(l, ETL_HOST_GEN, 0);
		wmb();
		for (i = 0; i < 100 && b32(l, ETL_B_GEN_ACK); i++)
			usleep_range(1000, 2000);
	}
	free_irq(l->irq, l);
	dma_free_coherent(&pdev->dev, l->buf_len, l->buf, l->buf_dma);
	pci_iounmap(pdev, l->page);
	l->buf = NULL;
	l->page = NULL;
}

int et_ethlink_init(struct et_pci_dev *et_dev)
{
	struct net_device *ndev;
	struct et_ethlink *l;
	u8 mac[ETH_ALEN] = { 0x02, 0xe5, 0x00, et_dev->devnum, 0x00, 0x01 };
	int rv;

	if (!enable_ethlink)
		return 0;
	ndev = alloc_netdev(sizeof(*l), "etmx%d", NET_NAME_PREDICTABLE, ether_setup);
	if (!ndev)
		return -ENOMEM;
	l = netdev_priv(ndev);
	l->ndev = ndev;
	l->et_dev = et_dev;
	l->ring = clamp(ALIGN(ethlink_ring, 8), (unsigned int)SZ_16K, (unsigned int)SZ_16M);
	l->buf_len = PAGE_ALIGN(ETL_B_RING + l->ring);
	INIT_DELAYED_WORK(&l->link_work, etl_link_work);
	SET_NETDEV_DEV(ndev, &et_dev->pdev->dev);
	ndev->netdev_ops = &etl_ops;
	ndev->min_mtu = ETH_MIN_MTU;
	ndev->max_mtu = ETL_MAX_FRAME - VLAN_ETH_HLEN;
	ndev->mtu = ndev->max_mtu;
	eth_hw_addr_set(ndev, mac);
	netif_napi_add(ndev, &l->napi, etl_poll);
	netif_carrier_off(ndev);
	rv = register_netdev(ndev);
	if (rv) {
		netif_napi_del(&l->napi);
		free_netdev(ndev);
		return rv;
	}
	et_dev->ethlink = l;
	return 0;
}

void et_ethlink_exit(struct et_pci_dev *et_dev)
{
	struct et_ethlink *l = et_dev->ethlink;

	if (!l)
		return;
	et_ethlink_detach(et_dev);
	unregister_netdev(l->ndev);
	netif_napi_del(&l->napi);
	et_dev->ethlink = NULL;
	free_netdev(l->ndev);
}
