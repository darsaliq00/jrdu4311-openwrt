// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Watchdog for the RTL8197F (Comtrend JRDU4311), as a loadable module.
 *
 * History: an earlier version, built into the kernel, boot-looped the board.
 * It let the watchdog core kick the hardware from a kworker, and console
 * output early in boot starved that kworker for longer than the 1.17 s
 * hardware period. This version kicks the hardware from a hard-irq hrtimer
 * every 400 ms instead, so only a kernel that stops taking interrupts misses
 * a kick. It is a module, loaded early in boot (modules-boot.d) so that procd
 * opens /dev/watchdog and pings it.
 *
 * How it works: user space opens /dev/watchdog and pings it as usual. The
 * hrtimer keeps the hardware alive as long as the last ping is less than
 * "timeout" seconds old. When user space stops pinging, the hrtimer stops
 * kicking and the hardware resets the board about 1.2 s later. Closing the
 * device with the magic 'V' (or stopping it from procd) stops the hardware.
 *
 * WDTCNR at 0x1800311C, values taken from the stock Comtrend R1.0.8 kernel:
 *   bits 31:24  0xA5 stops the watchdog, anything else runs it
 *   bit  23     write 1 to restart the count (kick)
 *   bits 22:21  OVSEL low bits, bits 18:17 OVSEL high bits; the watchdog
 *               fires after 2^(15 + OVSEL) ticks
 * The tick is the 200 MHz bus clock divided by the CDBR divisor (0x18003118,
 * bits 31:16; 14 on this board). Stock uses 2^24 ticks (0x00240000), about
 * 1.17 s, the longest it offers.
 *
 * Module parameters: timeout=<seconds> (default 30), nowayout=<0|1>.
 */
#include <linux/hrtimer.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/math64.h>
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
#define KICK_MS			400

static bool nowayout = WATCHDOG_NOWAYOUT;
module_param(nowayout, bool, 0);
MODULE_PARM_DESC(nowayout, "Watchdog cannot be stopped once started");

static unsigned int timeout = DEFAULT_TIMEOUT;
module_param(timeout, uint, 0);
MODULE_PARM_DESC(timeout, "Watchdog timeout in seconds (default 30)");

static void __iomem *base;
static struct hrtimer kick_timer;
static unsigned long last_ping;		/* jiffies of the last user-space ping */
static bool running;

static void hw_kick(void)
{
	writel(readl(base + WDTCNR_OFF) | WDT_KICK, base + WDTCNR_OFF);
}

static void hw_stop(void)
{
	writel(WDT_STOP | WDT_OVSEL_2_24, base + WDTCNR_OFF);
}

static struct watchdog_device rtl819x_wdt_dev;

static enum hrtimer_restart kick_fn(struct hrtimer *t)
{
	unsigned long limit;

	if (!READ_ONCE(running))
		return HRTIMER_NORESTART;

	limit = READ_ONCE(last_ping) + READ_ONCE(rtl819x_wdt_dev.timeout) * HZ;
	if (time_after(jiffies, limit)) {
		pr_emerg("rtl819x-wdt: no ping for %u s, the board will reset\n",
			 rtl819x_wdt_dev.timeout);
		return HRTIMER_NORESTART;
	}

	hw_kick();
	hrtimer_forward_now(t, ms_to_ktime(KICK_MS));
	return HRTIMER_RESTART;
}

static int rtl819x_wdt_start(struct watchdog_device *wdd)
{
	WRITE_ONCE(last_ping, jiffies);
	writel(WDT_OVSEL_2_24 | WDT_KICK, base + WDTCNR_OFF);
	WRITE_ONCE(running, true);
	hrtimer_start(&kick_timer, ms_to_ktime(KICK_MS), HRTIMER_MODE_REL_HARD);
	return 0;
}

static int rtl819x_wdt_stop(struct watchdog_device *wdd)
{
	WRITE_ONCE(running, false);
	hrtimer_cancel(&kick_timer);
	hw_stop();
	return 0;
}

static int rtl819x_wdt_ping(struct watchdog_device *wdd)
{
	WRITE_ONCE(last_ping, jiffies);
	return 0;
}

static int rtl819x_wdt_set_timeout(struct watchdog_device *wdd, unsigned int t)
{
	WRITE_ONCE(last_ping, jiffies);
	WRITE_ONCE(wdd->timeout, t);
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
	if (hw_ms < 2 * KICK_MS) {
		pr_err("rtl819x-wdt: hardware period %u ms is too short\n", hw_ms);
		iounmap(base);
		return -EINVAL;
	}

	hrtimer_setup(&kick_timer, kick_fn, CLOCK_MONOTONIC, HRTIMER_MODE_REL_HARD);

	rtl819x_wdt_dev.timeout = clamp(timeout, rtl819x_wdt_dev.min_timeout,
					rtl819x_wdt_dev.max_timeout);
	watchdog_set_nowayout(&rtl819x_wdt_dev, nowayout);
	watchdog_stop_on_reboot(&rtl819x_wdt_dev);
	watchdog_stop_on_unregister(&rtl819x_wdt_dev);

	/* Stopped until someone opens /dev/watchdog. */
	hw_stop();

	ret = watchdog_register_device(&rtl819x_wdt_dev);
	if (ret) {
		iounmap(base);
		return ret;
	}
	pr_info("rtl819x-wdt: hardware period %u ms (divisor %u), kick every %u ms, timeout %u s\n",
		hw_ms, div, KICK_MS, rtl819x_wdt_dev.timeout);
	return 0;
}

static void __exit rtl819x_wdt_exit(void)
{
	watchdog_unregister_device(&rtl819x_wdt_dev);
	WRITE_ONCE(running, false);
	hrtimer_cancel(&kick_timer);
	hw_stop();
	iounmap(base);
}

module_init(rtl819x_wdt_init);
module_exit(rtl819x_wdt_exit);

MODULE_DESCRIPTION("RTL8197F watchdog (Comtrend JRDU4311)");
MODULE_LICENSE("GPL");
