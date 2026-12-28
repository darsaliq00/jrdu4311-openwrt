// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * swconfig driver for the Realtek RTL8370B switch of the Comtrend JRDU4311
 * (RTL8197F SoC).
 *
 * The switch is managed through the Realtek RTL8367C-family SDK (the copy
 * shipped with the OpenWrt mediatek target). The SDK talks to the chip over
 * SMI, which this driver provides by bit-banging two GPIOs:
 *
 *   SCK   = GPIO H0 (gpiochip 1800351c line 24)
 *   SDA   = GPIO G7 (gpiochip 1800351c line 23)
 *   RESET = GPIO H5 (gpiochip 1800351c line 29, low = reset)
 *
 * On a flash boot the bootloader leaves the switch in reset, so by default
 * the probe resets and initialises it (PHY patches, CPU link on external
 * port 1 = physical port 9 in RGMII forced 1000/full). Load with init=0 to
 * attach to a switch that is already running.
 *
 * swconfig ports 0-7 are the UTP ports, 8 is external port 0 (unused) and
 * 9 is the CPU port.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/machine.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <linux/of.h>
#include <linux/switch.h>

#include <rtk_types.h>
#include <rtk_error.h>
#include <rtk_switch.h>
#include <smi.h>
#include <port.h>
#include <vlan.h>
#include <stat.h>
#include <mirror.h>
#include <igmp.h>
#include <rldp.h>
#include <rate.h>
#include <trunk.h>
#include <led.h>
#include <rtl8367c_asicdrv.h>

#define RTL8370B_NUM_PORTS	10
#define RTL8370B_CPU_PORT	9
#define RTL8370B_NUM_VIDS	4096
#define RTL8370B_CHIP_ID	0x6368
#define RTL8370B_NUM_PHY_PORTS	8	/* front ports; 8 and 9 are the RGMII ports */
#define RTL8370B_NUM_TRUNKS	2	/* trunk0: ports 0-3, trunk1: ports 4-7 */

/* PEFGH pin-mux control: a set bit hands the pin to a peripheral */
#define RTL8197F_PEFGH_CNR	0x1800351C
#define PIN_SDA			BIT(23)
#define PIN_SCK			BIT(24)
#define PIN_RESET		BIT(29)

static bool init = true;
module_param(init, bool, 0444);
MODULE_PARM_DESC(init, "Reset and initialise the switch at probe (default: yes)");

static int tx_delay = 1;
module_param(tx_delay, int, 0444);
MODULE_PARM_DESC(tx_delay, "RGMII TX delay of the CPU port (default: 1)");

static int rx_delay;
module_param(rx_delay, int, 0444);
MODULE_PARM_DESC(rx_delay, "RGMII RX delay of the CPU port (default: 0)");

static const rtk_port_t rtl8370b_port_id[RTL8370B_NUM_PORTS] = {
	UTP_PORT0, UTP_PORT1, UTP_PORT2, UTP_PORT3,
	UTP_PORT4, UTP_PORT5, UTP_PORT6, UTP_PORT7,
	EXT_PORT0, EXT_PORT1,
};

struct rtl8370b_priv {
	struct switch_dev swdev;
	struct device *dev;
	struct gpio_desc *sck;
	struct gpio_desc *sda;
	struct gpio_desc *reset;
	bool vlan_enable;
	bool mirror_rx;
	bool mirror_tx;
	int mirror_source;
	int mirror_monitor;
	bool igmp_snooping;
	bool loop_detect;
	u32 trunk[RTL8370B_NUM_TRUNKS];		/* swconfig port masks */
	bool port_disable[RTL8370B_NUM_PHY_PORTS];
	u32 port_led[RTL8370B_NUM_PHY_PORTS];
	struct delayed_work led_work;
	u64 led_octets[RTL8370B_NUM_PHY_PORTS];
	u16 led_force[3];			/* last written 0x1b08/a/c */
	u32 igr_rate[RTL8370B_NUM_PHY_PORTS];	/* kbit/s, 0 = unlimited */
	u32 egr_rate[RTL8370B_NUM_PHY_PORTS];
	char buf[4096];
};

/* ------------------------------------------------------------------------
 * SMI bus. The SDK calls smi_read()/smi_write() without any context, so
 * the bus state is global; there is only one such switch on the board.
 */
static struct gpio_desc *smi_sck, *smi_sda;
static int smi_sda_val;
static DEFINE_MUTEX(smi_lock);

static inline void smi_delay(void)
{
	udelay(2);
}

static inline void smi_sck_set(int v)
{
	gpiod_set_value(smi_sck, v);
}

static inline void smi_sda_set(int v)
{
	smi_sda_val = v;
	gpiod_set_value(smi_sda, v);
}

static void smi_start(void)
{
	gpiod_direction_output(smi_sck, 0);
	smi_sda_val = 1;
	gpiod_direction_output(smi_sda, 1);
	smi_delay();
	smi_sck_set(1); smi_delay(); smi_sck_set(0); smi_delay();
	smi_sck_set(1); smi_delay(); smi_sda_set(0); smi_delay();
	smi_sck_set(0); smi_delay(); smi_sda_set(1);
}

static void smi_stop(void)
{
	smi_delay(); smi_sda_set(0); smi_sck_set(1); smi_delay();
	smi_sda_set(1); smi_delay();
	smi_sck_set(1); smi_delay(); smi_sck_set(0); smi_delay();
	smi_sck_set(1); smi_delay(); smi_sck_set(0); smi_delay();
	smi_sck_set(1);
	gpiod_direction_input(smi_sda);
	gpiod_direction_input(smi_sck);
}

static void smi_write_bits(u32 data, int n)
{
	gpiod_direction_output(smi_sda, smi_sda_val);
	for (; n > 0; n--) {
		smi_delay();
		smi_sda_set(!!(data & BIT(n - 1)));
		smi_delay();
		smi_sck_set(1);
		smi_delay();
		smi_sck_set(0);
	}
}

static u32 smi_read_bits(int n)
{
	u32 u = 0;

	gpiod_direction_input(smi_sda);
	for (; n > 0; n--) {
		smi_delay();
		smi_sck_set(1);
		smi_delay();
		u = (u << 1) | !!gpiod_get_value(smi_sda);
		smi_sck_set(0);
	}
	gpiod_direction_output(smi_sda, smi_sda_val);
	return u;
}

static int smi_write_byte(u32 data)
{
	int i;

	smi_write_bits(data, 8);
	for (i = 0; i < 50; i++)
		if (smi_read_bits(1) == 0)
			return 0;
	return -EIO;
}

rtk_int32 smi_read(rtk_uint32 mAddrs, rtk_uint32 *rData)
{
	u32 lo, hi;
	int err = 0;

	if (!smi_sck)
		return RT_ERR_FAILED;

	mutex_lock(&smi_lock);
	smi_start();
	err |= smi_write_byte(0xb9);
	err |= smi_write_byte(mAddrs & 0xff);
	err |= smi_write_byte(mAddrs >> 8);
	lo = smi_read_bits(8);
	smi_write_bits(0, 1);
	hi = smi_read_bits(8);
	smi_write_bits(1, 1);
	smi_stop();
	mutex_unlock(&smi_lock);

	*rData = (hi << 8) | lo;
	return err ? RT_ERR_FAILED : RT_ERR_OK;
}

rtk_int32 smi_write(rtk_uint32 mAddrs, rtk_uint32 rData)
{
	int err = 0;

	if (!smi_sck)
		return RT_ERR_FAILED;

	mutex_lock(&smi_lock);
	smi_start();
	err |= smi_write_byte(0xb8);
	err |= smi_write_byte(mAddrs & 0xff);
	err |= smi_write_byte(mAddrs >> 8);
	err |= smi_write_byte(rData & 0xff);
	err |= smi_write_byte(rData >> 8);
	smi_stop();
	mutex_unlock(&smi_lock);

	return err ? RT_ERR_FAILED : RT_ERR_OK;
}

/* ------------------------------------------------------------------------
 * Chip set-up
 */
static int rtl8370b_hw_init(struct rtl8370b_priv *priv)
{
	rtk_port_mac_ability_t mac;
	int ret;

	ret = rtk_switch_init();
	if (ret) {
		dev_err(priv->dev, "rtk_switch_init failed: %d\n", ret);
		return ret;
	}

	memset(&mac, 0, sizeof(mac));
	mac.forcemode = 1;
	mac.speed = PORT_SPEED_1000M;
	mac.duplex = PORT_FULL_DUPLEX;
	mac.link = PORT_LINKUP;
	mac.nway = DISABLED;
	mac.txpause = ENABLED;
	mac.rxpause = ENABLED;
	ret = rtk_port_macForceLinkExt_set(EXT_PORT1, MODE_EXT_RGMII, &mac);
	if (ret) {
		dev_err(priv->dev, "CPU port RGMII set-up failed: %d\n", ret);
		return ret;
	}

	ret = rtk_port_rgmiiDelayExt_set(EXT_PORT1, tx_delay, rx_delay);
	if (ret) {
		dev_err(priv->dev, "CPU port RGMII delay failed: %d\n", ret);
		return ret;
	}

	ret = rtk_port_phyEnableAll_set(ENABLED);
	if (ret) {
		dev_err(priv->dev, "enabling the PHYs failed: %d\n", ret);
		return ret;
	}

	/* CPU port mask and CPU port control, as the bootloader sets them */
	smi_write(0x1219, 0x0200);
	smi_write(0x121a, 0x048d);

	return 0;
}

/* ------------------------------------------------------------------------
 * The RTL8197F internal switch sits between the CPU and the RTL8370B and
 * drops tagged frames of VLANs it does not know. The ethernet driver
 * (rtl819x_eth.c) exports a hook that adds such a VLAN to its table. It is
 * looked up at run time, so this module still loads on a kernel without it;
 * VLANs that reach the CPU untagged work either way.
 */
int rtl819x_intsw_cpu_vlan(u16 vid, bool tagged);

static DECLARE_BITMAP(rtl8370b_intsw_vids, RTL8370B_NUM_VIDS);

static void rtl8370b_intsw_vlan(struct device *dev, u16 vid, bool tagged)
{
	int (*hook)(u16 vid, bool tagged);
	int ret;

	if (!tagged && !test_bit(vid, rtl8370b_intsw_vids))
		return;

	hook = symbol_get(rtl819x_intsw_cpu_vlan);
	if (!hook) {
		dev_warn_once(dev, "kernel lacks rtl819x_intsw_cpu_vlan: VLANs tagged on the CPU port will not reach eth0\n");
		return;
	}
	ret = hook(vid, tagged);
	symbol_put(rtl819x_intsw_cpu_vlan);

	if (ret) {
		dev_warn(dev, "internal switch VLAN %u update failed: %d\n", vid, ret);
		return;
	}
	if (tagged)
		set_bit(vid, rtl8370b_intsw_vids);
	else
		clear_bit(vid, rtl8370b_intsw_vids);
}

static void rtl8370b_intsw_clear(struct device *dev)
{
	unsigned int vid;

	for_each_set_bit(vid, rtl8370b_intsw_vids, RTL8370B_NUM_VIDS)
		rtl8370b_intsw_vlan(dev, vid, false);
}

/* ------------------------------------------------------------------------
 * swconfig
 */
static inline rtk_port_t sw_to_rtk(int port)
{
	return rtl8370b_port_id[port];
}

static u32 rtk_mask_to_sw(rtk_portmask_t *mask)
{
	u32 sw = 0;
	int i;

	for (i = 0; i < RTL8370B_NUM_PORTS; i++)
		if (RTK_PORTMASK_IS_PORT_SET(*mask, sw_to_rtk(i)))
			sw |= BIT(i);
	return sw;
}

static const char * const rtl8370b_mib_names[] = {
	"ifInOctets",
	"dot3StatsFCSErrors",
	"dot3StatsSymbolErrors",
	"dot3InPauseFrames",
	"dot3ControlInUnknownOpcodes",
	"etherStatsFragments",
	"etherStatsJabbers",
	"ifInUcastPkts",
	"etherStatsDropEvents",
	"etherStatsOctets",
	"etherStatsUndersizePkts",
	"etherStatsOversizePkts",
	"etherStatsPkts64Octets",
	"etherStatsPkts65to127Octets",
	"etherStatsPkts128to255Octets",
	"etherStatsPkts256to511Octets",
	"etherStatsPkts512to1023Octets",
	"etherStatsPkts1024toMaxOctets",
	"etherStatsMcastPkts",
	"etherStatsBcastPkts",
	"ifOutOctets",
	"dot3StatsSingleCollisionFrames",
	"dot3StatsMultipleCollisionFrames",
	"dot3StatsDeferredTransmissions",
	"dot3StatsLateCollisions",
	"etherStatsCollisions",
	"dot3StatsExcessiveCollisions",
	"dot3OutPauseFrames",
	"dot1dBasePortDelayExceededDiscards",
	"dot1dTpPortInDiscards",
	"ifOutUcastPkts",
	"ifOutMulticastPkts",
	"ifOutBrocastPkts",
};

static int rtl8370b_get_vlan(u16 vid, u32 *member, u32 *untag, u32 *fid)
{
	rtk_vlan_cfg_t cfg;

	if (vid == 0 || vid >= RTL8370B_NUM_VIDS)
		return -EINVAL;

	memset(&cfg, 0, sizeof(cfg));
	if (rtk_vlan_get(vid, &cfg))
		return -EIO;

	*member = rtk_mask_to_sw(&cfg.mbr);
	*untag = rtk_mask_to_sw(&cfg.untag);
	*fid = cfg.fid_msti;
	return 0;
}

static int rtl8370b_sw_set_vlan_enable(struct switch_dev *dev,
				       const struct switch_attr *attr,
				       struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);

	priv->vlan_enable = !!val->value.i;
	return 0;
}

static int rtl8370b_sw_get_vlan_enable(struct switch_dev *dev,
				       const struct switch_attr *attr,
				       struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);

	val->value.i = priv->vlan_enable;
	return 0;
}

static int rtl8370b_sw_reset_mibs(struct switch_dev *dev,
				  const struct switch_attr *attr,
				  struct switch_val *val)
{
	return rtk_stat_global_reset() ? -EIO : 0;
}

static int rtl8370b_sw_reset_port_mibs(struct switch_dev *dev,
				       const struct switch_attr *attr,
				       struct switch_val *val)
{
	if (val->port_vlan >= RTL8370B_NUM_PORTS)
		return -EINVAL;

	return rtk_stat_port_reset(sw_to_rtk(val->port_vlan)) ? -EIO : 0;
}

static int rtl8370b_sw_get_port_mib(struct switch_dev *dev,
				    const struct switch_attr *attr,
				    struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);
	unsigned long long counter;
	int i, len = 0;

	if (val->port_vlan >= RTL8370B_NUM_PORTS)
		return -EINVAL;

	len += scnprintf(priv->buf + len, sizeof(priv->buf) - len,
			 "Port %d MIB counters\n", val->port_vlan);

	for (i = 0; i < ARRAY_SIZE(rtl8370b_mib_names); i++) {
		counter = 0;
		len += scnprintf(priv->buf + len, sizeof(priv->buf) - len,
				 "%-36s: ", rtl8370b_mib_names[i]);
		if (!rtk_stat_port_get(sw_to_rtk(val->port_vlan), i, &counter))
			len += scnprintf(priv->buf + len, sizeof(priv->buf) - len,
					 "%llu\n", counter);
		else
			len += scnprintf(priv->buf + len, sizeof(priv->buf) - len,
					 "N/A\n");
	}

	val->value.s = priv->buf;
	val->len = len;
	return 0;
}

static int rtl8370b_sw_get_vlan_info(struct switch_dev *dev,
				     const struct switch_attr *attr,
				     struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);
	u32 member, untag, fid;
	int i, len = 0, err;

	err = rtl8370b_get_vlan(val->port_vlan, &member, &untag, &fid);
	if (err)
		return err;

	len += scnprintf(priv->buf + len, sizeof(priv->buf) - len,
			 "VLAN %d: Ports: '", val->port_vlan);
	for (i = 0; i < RTL8370B_NUM_PORTS; i++) {
		if (!(member & BIT(i)))
			continue;
		len += scnprintf(priv->buf + len, sizeof(priv->buf) - len,
				 "%d%s", i, (untag & BIT(i)) ? "" : "t");
	}
	len += scnprintf(priv->buf + len, sizeof(priv->buf) - len,
			 "', members=%04x, untag=%04x, fid=%u",
			 member, untag, fid);

	val->value.s = priv->buf;
	val->len = len;
	return 0;
}

static int rtl8370b_sw_get_vlan_ports(struct switch_dev *dev,
				      struct switch_val *val)
{
	struct switch_port *port = &val->value.ports[0];
	u32 member, untag, fid;
	int i, err;

	err = rtl8370b_get_vlan(val->port_vlan, &member, &untag, &fid);
	if (err)
		return err;

	val->len = 0;
	for (i = 0; i < RTL8370B_NUM_PORTS; i++) {
		if (!(member & BIT(i)))
			continue;
		port->id = i;
		port->flags = (untag & BIT(i)) ? 0 : BIT(SWITCH_PORT_FLAG_TAGGED);
		val->len++;
		port++;
	}
	return 0;
}

static int rtl8370b_sw_set_vlan_ports(struct switch_dev *dev,
				      struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);
	struct switch_port *port = &val->value.ports[0];
	bool cpu_tagged = false;
	rtk_vlan_cfg_t cfg;
	int i;

	if (val->port_vlan == 0 || val->port_vlan >= RTL8370B_NUM_VIDS)
		return -EINVAL;

	memset(&cfg, 0, sizeof(cfg));
	for (i = 0; i < val->len; i++, port++) {
		bool tagged = port->flags & BIT(SWITCH_PORT_FLAG_TAGGED);

		if (port->id >= RTL8370B_NUM_PORTS)
			return -EINVAL;
		RTK_PORTMASK_PORT_SET(cfg.mbr, sw_to_rtk(port->id));
		if (!tagged)
			RTK_PORTMASK_PORT_SET(cfg.untag, sw_to_rtk(port->id));
		else if (port->id == RTL8370B_CPU_PORT)
			cpu_tagged = true;
	}
	cfg.ivl_en = 1;

	if (rtk_vlan_set(val->port_vlan, &cfg))
		return -EIO;

	rtl8370b_intsw_vlan(priv->dev, val->port_vlan, cpu_tagged);
	return 0;
}

static int rtl8370b_sw_get_port_pvid(struct switch_dev *dev, int port, int *val)
{
	rtk_vlan_t pvid = 0;
	rtk_pri_t prio = 0;

	if (port < 0 || port >= RTL8370B_NUM_PORTS)
		return -EINVAL;

	if (rtk_vlan_portPvid_get(sw_to_rtk(port), &pvid, &prio))
		return -EIO;

	*val = pvid;
	return 0;
}

static int rtl8370b_sw_set_port_pvid(struct switch_dev *dev, int port, int val)
{
	if (port < 0 || port >= RTL8370B_NUM_PORTS ||
	    val <= 0 || val >= RTL8370B_NUM_VIDS)
		return -EINVAL;

	return rtk_vlan_portPvid_set(sw_to_rtk(port), val, 0) ? -EIO : 0;
}

static int rtl8370b_sw_get_port_link(struct switch_dev *dev, int port,
				     struct switch_port_link *link)
{
	rtk_port_mac_ability_t st;

	if (port < 0 || port >= RTL8370B_NUM_PORTS)
		return -EINVAL;

	memset(&st, 0, sizeof(st));
	if (rtk_port_macStatus_get(sw_to_rtk(port), &st))
		return -EIO;

	link->link = st.link == PORT_LINKUP;
	if (!link->link)
		return 0;

	link->duplex = st.duplex == PORT_FULL_DUPLEX;
	link->aneg = !!st.nway;
	link->tx_flow = !!st.txpause;
	link->rx_flow = !!st.rxpause;
	switch (st.speed) {
	case PORT_SPEED_10M:
		link->speed = SWITCH_PORT_SPEED_10;
		break;
	case PORT_SPEED_100M:
		link->speed = SWITCH_PORT_SPEED_100;
		break;
	case PORT_SPEED_1000M:
		link->speed = SWITCH_PORT_SPEED_1000;
		break;
	default:
		link->speed = SWITCH_PORT_SPEED_UNKNOWN;
		break;
	}
	return 0;
}

static int rtl8370b_sw_reset_switch(struct switch_dev *dev)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);
	int ret;

	/*
	 * Clear the VLAN table and start again from a single VLAN 1 with every
	 * port untagged. The chip itself is not reset: that would drop every
	 * link and redo the PHY patches each time the network is reloaded.
	 */
	ret = rtk_vlan_reset();
	if (!ret) {
		msleep(10);
		ret = rtk_vlan_init();
	}
	if (ret)
		dev_err(priv->dev, "VLAN reset failed: %d\n", ret);

	rtl8370b_intsw_clear(priv->dev);
	priv->vlan_enable = false;
	priv->mirror_rx = false;
	priv->mirror_tx = false;
	priv->mirror_source = 0;
	priv->mirror_monitor = 0;
	priv->igmp_snooping = false;
	priv->loop_detect = false;
	memset(priv->trunk, 0, sizeof(priv->trunk));
	memset(priv->port_disable, 0, sizeof(priv->port_disable));
	memset(priv->igr_rate, 0, sizeof(priv->igr_rate));
	memset(priv->egr_rate, 0, sizeof(priv->egr_rate));
	memset(priv->port_led, 0, sizeof(priv->port_led));
	return ret ? -EIO : 0;
}

/*
 * Port mirroring: copy what one port receives and/or sends to a monitor
 * port. The attributes only store the wanted state; apply_config writes
 * it, so the source and monitor port can be changed in any order.
 * swconfig does not enforce the .max of an attribute, and the ports index
 * rtl8370b_port_id[], so the setter checks the range itself.
 */
#define RTL8370B_MIRROR_ATTR(_name, _field, _max)			\
static int rtl8370b_sw_set_##_name(struct switch_dev *dev,		\
				   const struct switch_attr *attr,	\
				   struct switch_val *val)		\
{									\
	struct rtl8370b_priv *priv =					\
		container_of(dev, struct rtl8370b_priv, swdev);	\
	if (val->value.i > (_max))					\
		return -EINVAL;						\
	priv->_field = val->value.i;					\
	return 0;							\
}									\
static int rtl8370b_sw_get_##_name(struct switch_dev *dev,		\
				   const struct switch_attr *attr,	\
				   struct switch_val *val)		\
{									\
	struct rtl8370b_priv *priv =					\
		container_of(dev, struct rtl8370b_priv, swdev);	\
	val->value.i = priv->_field;					\
	return 0;							\
}

RTL8370B_MIRROR_ATTR(mirror_rx, mirror_rx, 1)
RTL8370B_MIRROR_ATTR(mirror_tx, mirror_tx, 1)
RTL8370B_MIRROR_ATTR(mirror_source, mirror_source, RTL8370B_NUM_PORTS - 1)
RTL8370B_MIRROR_ATTR(mirror_monitor, mirror_monitor, RTL8370B_NUM_PORTS - 1)

static int rtl8370b_mirror_apply(struct rtl8370b_priv *priv)
{
	rtk_portmask_t rx, tx;
	bool on = priv->mirror_rx || priv->mirror_tx;
	int ret;

	memset(&rx, 0, sizeof(rx));
	memset(&tx, 0, sizeof(tx));

	if (on && priv->mirror_source == priv->mirror_monitor) {
		dev_warn(priv->dev, "mirror source and monitor port are both %d, mirroring off\n",
			 priv->mirror_source);
		on = false;
	}
	if (on) {
		if (priv->mirror_rx)
			RTK_PORTMASK_PORT_SET(rx, sw_to_rtk(priv->mirror_source));
		if (priv->mirror_tx)
			RTK_PORTMASK_PORT_SET(tx, sw_to_rtk(priv->mirror_source));
	}

	/* With both masks empty the SDK turns RX and TX mirroring off. */
	ret = rtk_mirror_portBased_set(sw_to_rtk(on ? priv->mirror_monitor : 0),
				       &rx, &tx);
	if (ret)
		dev_err(priv->dev, "setting port mirror failed: %d\n", ret);
	return ret ? -EIO : 0;
}

RTL8370B_MIRROR_ATTR(igmp_snooping, igmp_snooping, 1)
RTL8370B_MIRROR_ATTR(loop_detect, loop_detect, 1)

/*
 * Per-port settings. Only the eight front ports have them; the RGMII ports
 * 8 and 9 read as 0 and refuse a change.
 */
static u32 *rtl8370b_port_field(struct rtl8370b_priv *priv,
				const struct switch_attr *attr, int port)
{
	if (port < 0 || port >= RTL8370B_NUM_PHY_PORTS)
		return NULL;
	if (!strcmp(attr->name, "igr_rate"))
		return &priv->igr_rate[port];
	if (!strcmp(attr->name, "egr_rate"))
		return &priv->egr_rate[port];
	return NULL;
}

static int rtl8370b_sw_set_port_rate(struct switch_dev *dev,
				     const struct switch_attr *attr,
				     struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);
	u32 *field = rtl8370b_port_field(priv, attr, val->port_vlan);

	if (!field || val->value.i < 0 ||
	    val->value.i > RTL8367C_QOS_RATE_INPUT_MAX)
		return -EINVAL;
	*field = val->value.i;
	return 0;
}

static int rtl8370b_sw_get_port_rate(struct switch_dev *dev,
				     const struct switch_attr *attr,
				     struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);
	u32 *field = rtl8370b_port_field(priv, attr, val->port_vlan);

	val->value.i = field ? *field : 0;
	return 0;
}

static int rtl8370b_sw_set_port_disable(struct switch_dev *dev,
					const struct switch_attr *attr,
					struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);

	if (val->port_vlan >= RTL8370B_NUM_PHY_PORTS)
		return -EINVAL;
	priv->port_disable[val->port_vlan] = !!val->value.i;
	return 0;
}

static int rtl8370b_sw_get_port_disable(struct switch_dev *dev,
					const struct switch_attr *attr,
					struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);

	val->value.i = val->port_vlan < RTL8370B_NUM_PHY_PORTS ?
		       priv->port_disable[val->port_vlan] : 0;
	return 0;
}

/*
 * Front port LEDs.
 *
 * The board wires its front LEDs to RTL8370B parallel LED pins, but not to
 * the pins of their own ports, so the chip's link/activity logic would
 * light the wrong LED. Mapped on the test unit by forcing each pin:
 *
 *   front port      1   2   3   4   5   6   7   8
 *   switch port     0   1   2   3   4   5   6   7
 *   LED pin (p,g)  2,0 2,2 3,0 3,2 3,1 4,1 4,0  -
 *
 * The pins of ports 5-7 are shared with the RGMII link to the CPU
 * (enabling any of them stops CPU traffic), so only the pins of ports 0-4
 * are enabled, and front port 8 has no LED we can drive. The LEDs are
 * active high. Every pin is in force mode and a work item drives it from
 * the port's link state, blinking (chip blink generator) while the port's
 * octet counters move.
 */
#define RTL8370B_LED_PERIOD	msecs_to_jiffies(500)
#define RTL8370B_LED_FORCE_BASE	0x1b08	/* + 2 * group, 2 bits per port */

static const struct { s8 pin; s8 group; } rtl8370b_front_led[] = {
	{ 2, 0 }, { 2, 2 }, { 3, 0 }, { 3, 2 }, { 3, 1 }, { 4, 1 }, { 4, 0 },
	{ -1, -1 },
};

static void rtl8370b_led_write(struct rtl8370b_priv *priv, const u16 *force)
{
	int g;

	for (g = 0; g < 3; g++) {
		if (force[g] == priv->led_force[g])
			continue;
		if (!smi_write(RTL8370B_LED_FORCE_BASE + 2 * g, force[g]))
			priv->led_force[g] = force[g];
	}
}

static void rtl8370b_led_work(struct work_struct *work)
{
	struct rtl8370b_priv *priv = container_of(to_delayed_work(work),
						  struct rtl8370b_priv, led_work);
	u16 force[3] = { 0xaaaa, 0xaaaa, 0xaaaa };	/* every pin off */
	int i;

	/*
	 * The SDK's MIB read is several SMI transactions through shared
	 * indirect-access registers; swconfig calls hold sw_mutex, so skip
	 * this round instead of interleaving with one.
	 */
	if (!mutex_trylock(&priv->swdev.sw_mutex))
		goto out;

	for (i = 0; i < ARRAY_SIZE(rtl8370b_front_led); i++) {
		int pin = rtl8370b_front_led[i].pin;
		int g = rtl8370b_front_led[i].group;
		rtk_port_mac_ability_t st;
		unsigned long long rx = 0, tx = 0;
		u32 mode = LED_FORCE_OFF;

		if (pin < 0)
			continue;

		if (priv->port_led[i]) {
			mode = priv->port_led[i];
		} else {
			memset(&st, 0, sizeof(st));
			if (!rtk_port_macStatus_get(sw_to_rtk(i), &st) &&
			    st.link == PORT_LINKUP) {
				rtk_stat_port_get(sw_to_rtk(i), STAT_IfInOctets, &rx);
				rtk_stat_port_get(sw_to_rtk(i), STAT_IfOutOctets, &tx);
				mode = rx + tx != priv->led_octets[i] ?
				       LED_FORCE_BLINK : LED_FORCE_ON;
				priv->led_octets[i] = rx + tx;
			}
		}

		force[g] &= ~(3 << (pin * 2));
		force[g] |= mode << (pin * 2);
	}

	rtl8370b_led_write(priv, force);
	mutex_unlock(&priv->swdev.sw_mutex);
out:
	schedule_delayed_work(&priv->led_work, RTL8370B_LED_PERIOD);
}

static void rtl8370b_led_init(struct rtl8370b_priv *priv)
{
	static const u16 off[3] = { 0xaaaa, 0xaaaa, 0xaaaa };

	/* Force every pin off before the pins are enabled */
	priv->led_force[0] = priv->led_force[1] = priv->led_force[2] = 0;
	rtl8370b_led_write(priv, off);
	/* Active high on ports 0-4; ports 5-7 keep the reset value */
	smi_write(0x1b0e, 0x0000);
	smi_write(0x1b0f, 0x7400);
	/* PARA_LED_IO_EN1 (groups 0, 1) and EN2 (group 2): ports 0-4 only */
	smi_write(0x1b24, 0x1f1f);
	smi_write(0x1b25, 0x001f);

	INIT_DELAYED_WORK(&priv->led_work, rtl8370b_led_work);
	schedule_delayed_work(&priv->led_work, 0);
}

/*
 * Port LED override: 0 = normal (link/activity), 1 = blink, 2 = off,
 * 3 = on, for the front LED of the port (none on front port 8). The LED
 * work item applies it within half a second, without "set apply".
 */
static int rtl8370b_sw_set_port_led(struct switch_dev *dev,
				    const struct switch_attr *attr,
				    struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);

	if (val->port_vlan >= RTL8370B_NUM_PHY_PORTS ||
	    val->value.i < LED_FORCE_NORMAL || val->value.i >= LED_FORCE_END)
		return -EINVAL;

	priv->port_led[val->port_vlan] = val->value.i;
	return 0;
}

static int rtl8370b_sw_get_port_led(struct switch_dev *dev,
				    const struct switch_attr *attr,
				    struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);

	val->value.i = val->port_vlan < RTL8370B_NUM_PHY_PORTS ?
		       priv->port_led[val->port_vlan] : 0;
	return 0;
}

/* 1 while the loop detection sees this port in a loop */
static int rtl8370b_sw_get_port_loop(struct switch_dev *dev,
				     const struct switch_attr *attr,
				     struct switch_val *val)
{
	rtk_rldp_portStatus_t st;

	val->value.i = 0;
	if (val->port_vlan >= RTL8370B_NUM_PHY_PORTS)
		return 0;
	memset(&st, 0, sizeof(st));
	if (rtk_rldp_portStatus_get(sw_to_rtk(val->port_vlan), &st))
		return -EIO;
	val->value.i = st.loop_status == RTK_RLDP_LOOPSTS_LOOPING;
	return 0;
}

/*
 * Link aggregation: trunkN holds a list of ports, e.g. "2 3". The chip
 * ties each group to four ports: trunk0 to ports 0-3, trunk1 to 4-7.
 */
static int rtl8370b_trunk_index(const struct switch_attr *attr)
{
	return attr->name[5] - '0';	/* "trunk0" or "trunk1" */
}

static int rtl8370b_sw_set_trunk(struct switch_dev *dev,
				 const struct switch_attr *attr,
				 struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);
	const char *s = val->value.s;
	u32 mask = 0;

	while (s && *s) {
		if (*s >= '0' && *s <= '9') {
			int port = *s - '0';

			if (port >= RTL8370B_NUM_PHY_PORTS)
				return -EINVAL;
			mask |= BIT(port);
		} else if (*s != ' ' && *s != ',') {
			return -EINVAL;
		}
		s++;
	}
	priv->trunk[rtl8370b_trunk_index(attr)] = mask;
	return 0;
}

static int rtl8370b_sw_get_trunk(struct switch_dev *dev,
				 const struct switch_attr *attr,
				 struct switch_val *val)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);
	u32 mask = priv->trunk[rtl8370b_trunk_index(attr)];
	int i, len = 0;

	priv->buf[0] = '\0';
	for (i = 0; i < RTL8370B_NUM_PHY_PORTS; i++)
		if (mask & BIT(i))
			len += scnprintf(priv->buf + len, sizeof(priv->buf) - len,
					 "%s%d", len ? " " : "", i);
	val->value.s = priv->buf;
	val->len = len;
	return 0;
}

static int rtl8370b_features_apply(struct rtl8370b_priv *priv)
{
	static bool igmp_ready;
	rtk_rldp_config_t rldp;
	rtk_rldp_portConfig_t rldp_port;
	rtk_portmask_t mask;
	int i, g, err = 0;

	/* IGMP/MLD snooping: multicast only goes to ports that asked for it */
	if (priv->igmp_snooping && !igmp_ready) {
		if (rtk_igmp_init())
			err |= BIT(0);
		else
			igmp_ready = true;
	}
	if (igmp_ready &&
	    rtk_igmp_state_set(priv->igmp_snooping ? ENABLED : DISABLED))
		err |= BIT(0);

	/* Realtek loop detection (RLDP) on the front ports */
	memset(&rldp, 0, sizeof(rldp));
	rldp.rldp_enable = priv->loop_detect ? ENABLED : DISABLED;
	rldp.trigger_mode = RTK_RLDP_TRIGGER_PERIOD;
	rldp.magic.octet[0] = 0x00;
	rldp.magic.octet[1] = 0xe0;
	rldp.magic.octet[2] = 0x4c;
	rldp.magic.octet[3] = 0x83;
	rldp.magic.octet[4] = 0x70;
	rldp.magic.octet[5] = 0x0b;
	rldp.compare_type = RTK_RLDP_CMPTYPE_MAGIC;
	rldp.interval_check = 100;
	rldp.num_check = 3;
	rldp.interval_loop = 1000;
	rldp.num_loop = 3;
	if (rtk_rldp_config_set(&rldp))
		err |= BIT(1);
	rldp_port.tx_enable = priv->loop_detect ? ENABLED : DISABLED;
	for (i = 0; i < RTL8370B_NUM_PHY_PORTS; i++)
		if (rtk_rldp_portConfig_set(sw_to_rtk(i), &rldp_port))
			err |= BIT(1);

	for (i = 0; i < RTL8370B_NUM_PHY_PORTS; i++) {
		rtk_enable_t en, ifg, fc;
		rtk_rate_t rate;
		u32 want;

		/* Only touch the PHY when the state changes: re-enabling
		 * restarts autonegotiation and drops the link. */
		en = priv->port_disable[i] ? DISABLED : ENABLED;
		if (rtk_port_adminEnable_get(sw_to_rtk(i), &en) ||
		    en != (priv->port_disable[i] ? DISABLED : ENABLED)) {
			if (rtk_port_adminEnable_set(sw_to_rtk(i),
					priv->port_disable[i] ? DISABLED : ENABLED))
				err |= BIT(2);
		}

		/* Rate limits, keeping the chip's IFG and flow control modes */
		want = priv->igr_rate[i] ? priv->igr_rate[i] :
					   RTL8367C_QOS_RATE_INPUT_MAX;
		ifg = DISABLED;
		fc = ENABLED;
		rtk_rate_igrBandwidthCtrlRate_get(sw_to_rtk(i), &rate, &ifg, &fc);
		if (rtk_rate_igrBandwidthCtrlRate_set(sw_to_rtk(i), want, ifg, fc))
			err |= BIT(3);

		want = priv->egr_rate[i] ? priv->egr_rate[i] :
					   RTL8367C_QOS_RATE_INPUT_MAX;
		ifg = DISABLED;
		rtk_rate_egrBandwidthCtrlRate_get(sw_to_rtk(i), &rate, &ifg);
		if (rtk_rate_egrBandwidthCtrlRate_set(sw_to_rtk(i), want, ifg))
			err |= BIT(3);
	}

	for (g = 0; g < RTL8370B_NUM_TRUNKS; g++) {
		memset(&mask, 0, sizeof(mask));
		for (i = 0; i < RTL8370B_NUM_PHY_PORTS; i++)
			if (priv->trunk[g] & BIT(i))
				RTK_PORTMASK_PORT_SET(mask, sw_to_rtk(i));
		if (rtk_trunk_port_set(g, &mask)) {
			dev_err(priv->dev, "trunk%d: ports 0x%x not accepted by the chip\n",
				g, priv->trunk[g]);
			err |= BIT(4);
		}
	}

	if (err)
		dev_err(priv->dev, "applying switch features failed (mask 0x%x: 1 igmp, 2 loop, 4 port, 8 rate, 16 trunk)\n",
			err);
	return err ? -EIO : 0;
}

static int rtl8370b_sw_apply_config(struct switch_dev *dev)
{
	struct rtl8370b_priv *priv = container_of(dev, struct rtl8370b_priv, swdev);
	int i, ret = 0;

	/*
	 * With enable_vlan set, a port only accepts frames of VLANs it is a
	 * member of. Without it every port accepts every VLAN, which is what
	 * a plain unmanaged switch does.
	 */
	for (i = 0; i < RTL8370B_NUM_PORTS; i++)
		ret |= rtk_vlan_portIgrFilterEnable_set(sw_to_rtk(i),
				priv->vlan_enable ? ENABLED : DISABLED);

	if (rtl8370b_mirror_apply(priv))
		ret = -EIO;
	if (rtl8370b_features_apply(priv))
		ret = -EIO;

	return ret ? -EIO : 0;
}

/*
 * Raw register access for bring-up work: set reg_addr, then get or set
 * reg_val. Writing the wrong register can break the switch until reboot.
 */
static u32 rtl8370b_dbg_addr;

static int rtl8370b_sw_set_reg_addr(struct switch_dev *dev,
				    const struct switch_attr *attr,
				    struct switch_val *val)
{
	rtl8370b_dbg_addr = val->value.i & 0xffff;
	return 0;
}

static int rtl8370b_sw_get_reg_addr(struct switch_dev *dev,
				    const struct switch_attr *attr,
				    struct switch_val *val)
{
	val->value.i = rtl8370b_dbg_addr;
	return 0;
}

static int rtl8370b_sw_set_reg_val(struct switch_dev *dev,
				   const struct switch_attr *attr,
				   struct switch_val *val)
{
	return rtl8367c_setAsicReg(rtl8370b_dbg_addr, val->value.i & 0xffff) ?
	       -EIO : 0;
}

static int rtl8370b_sw_get_reg_val(struct switch_dev *dev,
				   const struct switch_attr *attr,
				   struct switch_val *val)
{
	rtk_uint32 v = 0;

	if (rtl8367c_getAsicReg(rtl8370b_dbg_addr, &v))
		return -EIO;
	val->value.i = v;
	return 0;
}

static struct switch_attr rtl8370b_globals[] = {
	{
		.type = SWITCH_TYPE_INT,
		.name = "reg_addr",
		.description = "Debug: switch register address for reg_val",
		.set = rtl8370b_sw_set_reg_addr,
		.get = rtl8370b_sw_get_reg_addr,
		.max = 0xffff,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "reg_val",
		.description = "Debug: read or write the register at reg_addr",
		.set = rtl8370b_sw_set_reg_val,
		.get = rtl8370b_sw_get_reg_val,
		.max = 0xffff,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "enable_vlan",
		.description = "Enable VLAN mode",
		.set = rtl8370b_sw_set_vlan_enable,
		.get = rtl8370b_sw_get_vlan_enable,
		.max = 1,
	}, {
		.type = SWITCH_TYPE_NOVAL,
		.name = "reset_mibs",
		.description = "Reset all MIB counters",
		.set = rtl8370b_sw_reset_mibs,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "enable_mirror_rx",
		.description = "Enable mirroring of RX packets",
		.set = rtl8370b_sw_set_mirror_rx,
		.get = rtl8370b_sw_get_mirror_rx,
		.max = 1,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "enable_mirror_tx",
		.description = "Enable mirroring of TX packets",
		.set = rtl8370b_sw_set_mirror_tx,
		.get = rtl8370b_sw_get_mirror_tx,
		.max = 1,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "mirror_source_port",
		.description = "Mirror source port",
		.set = rtl8370b_sw_set_mirror_source,
		.get = rtl8370b_sw_get_mirror_source,
		.max = RTL8370B_NUM_PORTS - 1,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "mirror_monitor_port",
		.description = "Mirror monitor port",
		.set = rtl8370b_sw_set_mirror_monitor,
		.get = rtl8370b_sw_get_mirror_monitor,
		.max = RTL8370B_NUM_PORTS - 1,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "enable_igmp_snooping",
		.description = "Enable IGMP/MLD snooping",
		.set = rtl8370b_sw_set_igmp_snooping,
		.get = rtl8370b_sw_get_igmp_snooping,
		.max = 1,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "enable_loop_detect",
		.description = "Enable loop detection (RLDP) on the front ports",
		.set = rtl8370b_sw_set_loop_detect,
		.get = rtl8370b_sw_get_loop_detect,
		.max = 1,
	},
#define RTL8370B_TRUNK_ATTR(n) {					\
		.type = SWITCH_TYPE_STRING,				\
		.name = "trunk" #n,					\
		.description = "Ports of link aggregation group " #n,	\
		.set = rtl8370b_sw_set_trunk,				\
		.get = rtl8370b_sw_get_trunk,				\
	}
	RTL8370B_TRUNK_ATTR(0),
	RTL8370B_TRUNK_ATTR(1),
};

static struct switch_attr rtl8370b_port_attrs[] = {
	{
		.type = SWITCH_TYPE_NOVAL,
		.name = "reset_mib",
		.description = "Reset single port MIB counters",
		.set = rtl8370b_sw_reset_port_mibs,
	}, {
		.type = SWITCH_TYPE_STRING,
		.name = "mib",
		.description = "Get MIB counters for port",
		.get = rtl8370b_sw_get_port_mib,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "disable",
		.description = "Turn the port off",
		.set = rtl8370b_sw_set_port_disable,
		.get = rtl8370b_sw_get_port_disable,
		.max = 1,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "igr_rate",
		.description = "Ingress rate limit in kbit/s (0 = none, steps of 8)",
		.set = rtl8370b_sw_set_port_rate,
		.get = rtl8370b_sw_get_port_rate,
		.max = RTL8367C_QOS_RATE_INPUT_MAX,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "egr_rate",
		.description = "Egress rate limit in kbit/s (0 = none, steps of 8)",
		.set = rtl8370b_sw_set_port_rate,
		.get = rtl8370b_sw_get_port_rate,
		.max = RTL8367C_QOS_RATE_INPUT_MAX,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "loop",
		.description = "1 while loop detection sees a loop on the port",
		.get = rtl8370b_sw_get_port_loop,
	}, {
		.type = SWITCH_TYPE_INT,
		.name = "led",
		.description = "Port LED: 0 normal, 1 blink, 2 off, 3 on",
		.set = rtl8370b_sw_set_port_led,
		.get = rtl8370b_sw_get_port_led,
		.max = 3,
	},
};

static struct switch_attr rtl8370b_vlan_attrs[] = {
	{
		.type = SWITCH_TYPE_STRING,
		.name = "info",
		.description = "Get VLAN information",
		.get = rtl8370b_sw_get_vlan_info,
	},
};

static const struct switch_dev_ops rtl8370b_sw_ops = {
	.attr_global = {
		.attr = rtl8370b_globals,
		.n_attr = ARRAY_SIZE(rtl8370b_globals),
	},
	.attr_port = {
		.attr = rtl8370b_port_attrs,
		.n_attr = ARRAY_SIZE(rtl8370b_port_attrs),
	},
	.attr_vlan = {
		.attr = rtl8370b_vlan_attrs,
		.n_attr = ARRAY_SIZE(rtl8370b_vlan_attrs),
	},
	.get_vlan_ports = rtl8370b_sw_get_vlan_ports,
	.set_vlan_ports = rtl8370b_sw_set_vlan_ports,
	.get_port_pvid = rtl8370b_sw_get_port_pvid,
	.set_port_pvid = rtl8370b_sw_set_port_pvid,
	.get_port_link = rtl8370b_sw_get_port_link,
	.reset_switch = rtl8370b_sw_reset_switch,
	.apply_config = rtl8370b_sw_apply_config,
};

/* ------------------------------------------------------------------------
 * Platform device
 */
static void rtl8370b_pinmux(void)
{
	void __iomem *cnr = ioremap(RTL8197F_PEFGH_CNR, 4);

	if (!cnr)
		return;
	writel(readl(cnr) & ~(PIN_SDA | PIN_SCK | PIN_RESET), cnr);
	iounmap(cnr);
}

static int rtl8370b_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct rtl8370b_priv *priv;
	switch_chip_t chip;
	u32 id = 0;
	int i, ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;
	priv->dev = dev;

	/*
	 * Claim the reset line first, and always as a high output (switch
	 * running). The generic GPIO driver keeps a shadow copy of the DIR and
	 * DAT registers and writes the whole word back on every change. If
	 * anything changed the reset line behind its back (the old userspace
	 * rtl8370init did, through /dev/mem), the shadow still says "input,
	 * low", and the first SCK/SDA change would put the switch into reset.
	 */
	priv->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(priv->reset))
		return dev_err_probe(dev, PTR_ERR(priv->reset), "no reset GPIO\n");
	priv->sck = devm_gpiod_get(dev, "sck", GPIOD_IN);
	if (IS_ERR(priv->sck))
		return dev_err_probe(dev, PTR_ERR(priv->sck), "no SCK GPIO\n");
	priv->sda = devm_gpiod_get(dev, "sda", GPIOD_IN);
	if (IS_ERR(priv->sda))
		return dev_err_probe(dev, PTR_ERR(priv->sda), "no SDA GPIO\n");

	rtl8370b_pinmux();
	smi_sck = priv->sck;
	smi_sda = priv->sda;

	if (init) {
		gpiod_set_value(priv->reset, 0);
		msleep(100);
		gpiod_set_value(priv->reset, 1);
		msleep(1000);
	}

	/* The chip ID only reads back after this magic write */
	for (i = 0; i < 50; i++) {
		smi_write(0x13c2, 0x0249);
		if (!smi_read(0x1300, &id) && id == RTL8370B_CHIP_ID)
			break;
		msleep(100);
	}
	if (id != RTL8370B_CHIP_ID) {
		dev_err(dev, "RTL8370B not found (chip id 0x%04x)\n", id);
		ret = -ENODEV;
		goto err;
	}

	if (init) {
		ret = rtl8370b_hw_init(priv);
	} else {
		ret = rtk_switch_probe(&chip);
		if (!ret)
			ret = rtk_switch_initialState_set(INIT_COMPLETED);
	}
	if (ret) {
		ret = -EIO;
		goto err;
	}

	ret = rtk_vlan_init();
	if (ret) {
		dev_err(dev, "rtk_vlan_init failed: %d\n", ret);
		ret = -EIO;
		goto err;
	}

	priv->swdev.name = "RTL8370B";
	priv->swdev.alias = "rtl8370b";
	priv->swdev.cpu_port = RTL8370B_CPU_PORT;
	priv->swdev.ports = RTL8370B_NUM_PORTS;
	priv->swdev.vlans = RTL8370B_NUM_VIDS;
	priv->swdev.ops = &rtl8370b_sw_ops;

	ret = register_switch(&priv->swdev, NULL);
	if (ret) {
		dev_err(dev, "register_switch failed: %d\n", ret);
		goto err;
	}

	platform_set_drvdata(pdev, priv);
	rtl8370b_led_init(priv);
	dev_info(dev, "RTL8370B at chip id 0x%04x, %s, CPU port %d, registered as %s\n",
		 id, init ? "initialised" : "attached", RTL8370B_CPU_PORT,
		 priv->swdev.devname);
	return 0;

err:
	smi_sck = NULL;
	smi_sda = NULL;
	return ret;
}

static void rtl8370b_remove(struct platform_device *pdev)
{
	struct rtl8370b_priv *priv = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&priv->led_work);
	unregister_switch(&priv->swdev);
	rtl8370b_intsw_clear(priv->dev);
	smi_sck = NULL;
	smi_sda = NULL;
}

static struct platform_driver rtl8370b_driver = {
	.probe = rtl8370b_probe,
	.remove = rtl8370b_remove,
	.driver = {
		.name = "rtl8370b",
	},
};

static struct gpiod_lookup_table rtl8370b_gpios = {
	.dev_id = "rtl8370b",
	.table = {
		GPIO_LOOKUP("1800351c.gpio-controller", 24, "sck", GPIO_ACTIVE_HIGH),
		GPIO_LOOKUP("1800351c.gpio-controller", 23, "sda", GPIO_ACTIVE_HIGH),
		GPIO_LOOKUP("1800351c.gpio-controller", 29, "reset", GPIO_ACTIVE_HIGH),
		{ }
	},
};

static struct platform_device *rtl8370b_pdev;

static int __init rtl8370b_module_init(void)
{
	int ret;

	if (!of_machine_is_compatible("comtrend,jrdu4311"))
		return -ENODEV;

	gpiod_add_lookup_table(&rtl8370b_gpios);

	ret = platform_driver_register(&rtl8370b_driver);
	if (ret)
		goto err_table;

	rtl8370b_pdev = platform_device_register_simple("rtl8370b", -1, NULL, 0);
	if (IS_ERR(rtl8370b_pdev)) {
		ret = PTR_ERR(rtl8370b_pdev);
		goto err_driver;
	}
	return 0;

err_driver:
	platform_driver_unregister(&rtl8370b_driver);
err_table:
	gpiod_remove_lookup_table(&rtl8370b_gpios);
	return ret;
}
module_init(rtl8370b_module_init);

static void __exit rtl8370b_module_exit(void)
{
	platform_device_unregister(rtl8370b_pdev);
	platform_driver_unregister(&rtl8370b_driver);
	gpiod_remove_lookup_table(&rtl8370b_gpios);
}
module_exit(rtl8370b_module_exit);

MODULE_DESCRIPTION("Realtek RTL8370B swconfig driver for the Comtrend JRDU4311");
MODULE_LICENSE("GPL");
