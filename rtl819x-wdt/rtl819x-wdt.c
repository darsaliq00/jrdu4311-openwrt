// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Watchdog for the RTL8197F (Comtrend JRDU4311).
 *
 * NOT IN USE: built in, this driver boot-looped the board (image t). The
 * watchdog core kicks the hardware from a kworker, and console output early
 * in boot starved it for longer than the 1.17 s hardware period. Before
 * re-enabling it, kick the hardware from an hrtimer and test it as a module
 * or behind a boot parameter. See PORTING_NOTES.md.
 *
 * WDTCNR at 0x1800311C, values taken from the stock Comtrend R1.0.8 kernel:
 *   bits 31:24  0xA5 stops the watchdog, anything else runs it
 *   bit  23     write 1 to restart the count (kick)
 *   bits 22:21  OVSEL low bits, bits 18:17 OVSEL high bits; the watchdog
 *               fires after 2^(15 + OVSEL) ticks
 * The tick is the 200 MHz bus clock divided by the CDBR divisor (0x18003118,
 * bits 31:16; 14 on this board). Stock uses 2^24 ticks (0x00240000), about
 * 1.17 s, the longest it offers. That is shorter than the user-space ping
 * interval, so the watchdog core kicks the hardware twice a second while user
 * space (procd) keeps pinging /dev/watchdog. If user space stops pinging for
 * "timeout" seconds, or the kernel locks up, the board resets.
 *
 * Built into the kernel (arch/mips/realtek/, CONFIG_WATCHDOG_CORE): procd
 * opens /dev/watchdog early in boot, before modules are loaded, so a module
 * would never be used. Boot parameter: rtl819x_wdt.timeout=<seconds>.
 */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/watchdog.h>

#define RTL819X_CDBR		0x18003118
#define CDBR_OFF		0x0
#define WDTCNR_OFF		0x4

#define WDT_STOP		(0xa5u << 24)
#define WDT_KICK		BIT(23)
#define WDT_OVSEL_2_24		((2u << 17) | (1u << 21))	/* 0x00240000 */

#define BUS_HZ			200000000u
#define DEFAULT_TIMEOUT		30

static bool nowayout = WATCHDOG_NOWAYOUT;
module_param(nowayout, bool, 0);
MODULE_PARM_DESC(nowayout, "Watchdog cannot be stopped once started");

static unsigned int timeout = DEFAULT_TIMEOUT;
module_param(timeout, uint, 0);
MODULE_PARM_DESC(timeout, "Watchdog timeout in seconds (default 30)");

static void __iomem *base;

static int rtl819x_wdt_start(struct watchdog_device *wdd)
{
	writel(WDT_OVSEL_2_24 | WDT_KICK, base + WDTCNR_OFF);
	return 0;
}

static int rtl819x_wdt_stop(struct watchdog_device *wdd)
{
	writel(WDT_STOP | WDT_OVSEL_2_24, base + WDTCNR_OFF);
	return 0;
}

static int rtl819x_wdt_ping(struct watchdog_device *wdd)
{
	writel(readl(base + WDTCNR_OFF) | WDT_KICK, base + WDTCNR_OFF);
	return 0;
}

static int rtl819x_wdt_set_timeout(struct watchdog_device *wdd, unsigned int t)
{
	wdd->timeout = t;
	return 0;
}

static const struct watchdog_info rtl819x_wdt_info = {
	.options = WDIOF_KEEPALIVEPING | WDIOF_SETTIMEOUT | WDIOF_MAGICCLOSE,
	.identity = "RTL819x watchdog",
};

static const struct watchdog_ops rtl819x_wdt_ops = {
	.owner = THIS_MODULE,
	.start = rtl819x_wdt_start,
	.stop = rtl819x_wdt_stop,
	.ping = rtl819x_wdt_ping,
	.set_timeout = rtl819x_wdt_set_timeout,
};

static struct watchdog_device rtl819x_wdt_dev = {
	.info = &rtl819x_wdt_info,
	.ops = &rtl819x_wdt_ops,
	.min_timeout = 2,
	.max_timeout = 3600,
};

static int __init rtl819x_wdt_init(void)
{
	unsigned int div, hw_ms;
	int ret;

	base = ioremap(RTL819X_CDBR, 8);
	if (!base)
		return -ENOMEM;

	div = readl(base + CDBR_OFF) >> 16;
	if (!div)
		div = 14;
	/* 2^24 ticks of BUS_HZ / div, in ms */
	hw_ms = (u32)div_u64((u64)(1u << 24) * div * 1000, BUS_HZ);

	/* Kick at a third of the hardware period, well inside it. */
	rtl819x_wdt_dev.max_hw_heartbeat_ms = hw_ms * 2 / 3;
	rtl819x_wdt_dev.timeout = timeout;
	watchdog_set_nowayout(&rtl819x_wdt_dev, nowayout);
	watchdog_stop_on_reboot(&rtl819x_wdt_dev);

	/* Make sure it is stopped until someone opens it. */
	rtl819x_wdt_stop(&rtl819x_wdt_dev);

	ret = watchdog_register_device(&rtl819x_wdt_dev);
	if (ret) {
		iounmap(base);
		return ret;
	}
	pr_info("rtl819x-wdt: hardware period %u ms (divisor %u), timeout %u s\n",
		hw_ms, div, rtl819x_wdt_dev.timeout);
	return 0;
}

device_initcall(rtl819x_wdt_init);

MODULE_DESCRIPTION("RTL8197F watchdog (Comtrend JRDU4311)");
MODULE_LICENSE("GPL");
