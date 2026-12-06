// SPDX-License-Identifier: GPL-2.0
/*
 * Linux on Basilisk II: Ethernet.
 *
 * Basilisk II gives Mac OS a network through a stand-in for Apple's
 * Ethernet driver, ".ENET". What Mac OS takes for that driver's Open and
 * Control routines are two of the emulator's opcodes, and they take what
 * Mac OS would pass: a parameter block, of which the emulator reads the
 * few fields below. This driver makes those calls itself:
 *
 *   Open                it allocates its data (see basilisk_newptr());
 *   Control "get info"  tells the station address, all zero if the emulator
 *                       was not given a network (its "ether" preference);
 *   Control "attach"    names a routine to be called with each packet of
 *                       one protocol that arrives: basilisk_ether_packet in
 *                       entry.S, for IPv4 and for ARP. It is called from the
 *                       emulator's interrupt opcode, so in the interrupt
 *                       handler (ints.c), like the keyboard's;
 *   Control "write"     sends a packet, given as a list of pieces. The
 *                       emulator fills in the source address.
 *
 * The emulator's side of this is its files ether.cpp and ether_unix.cpp.
 * It hands packets to whatever it was set up with; with "ether slirp" that
 * is a network of its own with a DHCP server and a gateway to the host's.
 */

#include <linux/etherdevice.h>
#include <linux/if_ether.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/unaligned.h>

#include <asm/basilisk.h>

/* A Mac OS parameter block for a driver's Control call: offsets into it. */
#define PB_SIZE		80
#define PB_CSCODE	26	/* what to do */
#define PB_PROT_TYPE	28	/* attach, detach: the protocol */
#define PB_POINTER	30	/* a handler, a buffer, or the pieces to write */
#define PB_BUFF_SIZE	34	/* get info: the size of the buffer */

#define ENET_WRITE	249
#define ENET_DETACH_PH	248
#define ENET_ATTACH_PH	247
#define ENET_GET_INFO	252

/* The emulator keeps no more than the driver's address from this. */
#define DCE_SIZE	64

struct basilisk_ether {
	u8 control_pb[PB_SIZE];
	u8 write_pb[PB_SIZE];
	u8 dce[DCE_SIZE];
	/* What to write: a length and an address, then a length of 0. */
	struct {
		__be16 len;
		__be32 data;
		__be16 end;
	} __packed wds;
};

static const u16 basilisk_ether_protocols[] = { ETH_P_IP, ETH_P_ARP };

static struct net_device *basilisk_ether_dev;

static long basilisk_ether_call(struct basilisk_ether *eth, u8 *pb,
				unsigned int code, unsigned int prot,
				const void *pointer)
{
	put_unaligned_be16(code, pb + PB_CSCODE);
	put_unaligned_be16(prot, pb + PB_PROT_TYPE);
	put_unaligned_be32((unsigned long)pointer, pb + PB_POINTER);
	return basilisk_ether_control(pb, eth->dce);
}

asmlinkage void basilisk_ether_receive(const u8 *header, const u8 *data,
				       unsigned long len)
{
	struct net_device *dev = basilisk_ether_dev;
	struct sk_buff *skb;

	if (!dev || !netif_running(dev) || len > ETH_DATA_LEN)
		return;

	skb = netdev_alloc_skb_ip_align(dev, ETH_HLEN + len);
	if (!skb) {
		dev->stats.rx_dropped++;
		return;
	}
	skb_put_data(skb, header, ETH_HLEN);
	skb_put_data(skb, data, len);
	skb->protocol = eth_type_trans(skb, dev);
	dev->stats.rx_packets++;
	dev->stats.rx_bytes += ETH_HLEN + len;
	netif_rx(skb);
}

static int basilisk_ether_up(struct net_device *dev)
{
	struct basilisk_ether *eth = netdev_priv(dev);
	int i;

	for (i = 0; i < ARRAY_SIZE(basilisk_ether_protocols); i++) {
		u16 prot = basilisk_ether_protocols[i];

		/* Attaching twice is an error; detaching what is not is not. */
		basilisk_ether_call(eth, eth->control_pb, ENET_DETACH_PH, prot,
				    NULL);
		if (basilisk_ether_call(eth, eth->control_pb, ENET_ATTACH_PH,
					prot, basilisk_ether_packet))
			return -EIO;
	}
	netif_start_queue(dev);
	return 0;
}

static int basilisk_ether_down(struct net_device *dev)
{
	struct basilisk_ether *eth = netdev_priv(dev);
	int i;

	netif_stop_queue(dev);
	for (i = 0; i < ARRAY_SIZE(basilisk_ether_protocols); i++)
		basilisk_ether_call(eth, eth->control_pb, ENET_DETACH_PH,
				    basilisk_ether_protocols[i], NULL);
	return 0;
}

static netdev_tx_t basilisk_ether_xmit(struct sk_buff *skb,
				       struct net_device *dev)
{
	struct basilisk_ether *eth = netdev_priv(dev);

	if (skb_put_padto(skb, ETH_ZLEN))
		return NETDEV_TX_OK;

	/* The emulator copies the packet out before the call returns. */
	eth->wds.len = cpu_to_be16(skb->len);
	eth->wds.data = cpu_to_be32((unsigned long)skb->data);
	eth->wds.end = 0;
	if (basilisk_ether_call(eth, eth->write_pb, ENET_WRITE, 0,
				&eth->wds)) {
		dev->stats.tx_errors++;
	} else {
		dev->stats.tx_packets++;
		dev->stats.tx_bytes += skb->len;
	}
	dev_consume_skb_any(skb);
	return NETDEV_TX_OK;
}

static const struct net_device_ops basilisk_ether_ops = {
	.ndo_open		= basilisk_ether_up,
	.ndo_stop		= basilisk_ether_down,
	.ndo_start_xmit		= basilisk_ether_xmit,
	.ndo_validate_addr	= eth_validate_addr,
};

static int __init basilisk_ether_init(void)
{
	struct basilisk_ether *eth;
	struct net_device *dev;
	u8 info[18] = {};
	int err;

	/* The opcodes are used on trust: see basilisk_opcodes_known. */
	if (!basilisk_opcodes_known)
		return -ENODEV;

	dev = alloc_etherdev(sizeof(*eth));
	if (!dev)
		return -ENOMEM;
	eth = netdev_priv(dev);

	put_unaligned_be16(sizeof(info), eth->control_pb + PB_BUFF_SIZE);
	if (basilisk_ether_open(eth->control_pb, eth->dce) ||
	    basilisk_ether_call(eth, eth->control_pb, ENET_GET_INFO, 0, info) ||
	    !is_valid_ether_addr(info)) {
		pr_info("basilisk-ether: the emulator has no network\n");
		free_netdev(dev);
		return -ENODEV;
	}

	eth_hw_addr_set(dev, info);
	dev->netdev_ops = &basilisk_ether_ops;
	/* Only what basilisk_ether_protocols lists is ever received. */
	dev->flags &= ~IFF_MULTICAST;

	err = register_netdev(dev);
	if (err) {
		free_netdev(dev);
		return err;
	}
	basilisk_ether_dev = dev;
	netdev_info(dev, "Basilisk II Ethernet, %pM\n", dev->dev_addr);
	return 0;
}
device_initcall(basilisk_ether_init);
