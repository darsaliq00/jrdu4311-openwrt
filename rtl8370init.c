/*
 * rtl8370init - bring up the RTL8370B switch of the Comtrend JRDU4311 from
 * userspace, using the Realtek RTL8367C-family SDK (rtk_switch_init and the
 * external-port API) on top of a GPIO bit-banged SMI bus via /dev/mem.
 *
 * On a plain flash boot the bootloader leaves the switch in reset (GPIO H5
 * low) and never runs its own "RT8370 init", so OpenWrt has to do it.
 *
 * Pins: SCK = GPIO H0 (PEFGH bit 24), SDA = GPIO G7 (PEFGH bit 23),
 *       reset = GPIO H5 (PEFGH bit 29, active low).
 * The CPU link is external interface 2 (physical port 10) in RGMII mode,
 * forced 1000/full, TX delay 1, RX delay 0, as the bootloader programs it.
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <rtk_types.h>
#include <rtk_error.h>
#include <rtk_switch.h>
#include <port.h>
#include <smi.h>
#include <rtl8367c_asicdrv.h>

#define GPIO_PHYS 0x18003000
#define CNR  (0x51C / 4)
#define DIR  (0x524 / 4)
#define DAT  (0x528 / 4)
#define SCK  (1u << 24)
#define SDA  (1u << 23)
#define RST  (1u << 29)

static volatile uint32_t *g;

static void dly(void) { struct timespec t = {0, 2000}; nanosleep(&t, NULL); }
static void set(uint32_t pin, int v) { if (v) g[DAT] |= pin; else g[DAT] &= ~pin; }
static void out(uint32_t pin) { g[DIR] |= pin; }
static void in(uint32_t pin) { g[DIR] &= ~pin; }
static int get(uint32_t pin) { return !!(g[DAT] & pin); }

static void start(void)
{
	set(SCK, 0); set(SDA, 1); out(SCK); out(SDA); dly();
	set(SCK, 1); dly(); set(SCK, 0); dly();
	set(SCK, 1); dly(); set(SDA, 0); dly(); set(SCK, 0); dly(); set(SDA, 1);
}

static void stop(void)
{
	dly(); set(SDA, 0); set(SCK, 1); dly(); set(SDA, 1); dly();
	set(SCK, 1); dly(); set(SCK, 0); dly(); set(SCK, 1);
	dly(); set(SCK, 0); dly(); set(SCK, 1);
	in(SDA); in(SCK);
}

static void wbits(uint32_t d, int n)
{
	out(SDA);
	for (; n > 0; n--) {
		dly(); set(SDA, d & (1u << (n - 1))); dly();
		set(SCK, 1); dly(); set(SCK, 0);
	}
}

static uint32_t rbits(int n)
{
	uint32_t u = 0;
	in(SDA);
	for (; n > 0; n--) {
		dly(); set(SCK, 1); dly();
		u = (u << 1) | get(SDA);
		set(SCK, 0);
	}
	out(SDA);
	return u;
}

static int wbyte(uint32_t d)
{
	int i;
	wbits(d, 8);
	for (i = 0; i < 50; i++)
		if (rbits(1) == 0)
			return 0;
	return -1;
}

/* SDK hooks (replace the SDK's smi.c) */
rtk_int32 smi_read(rtk_uint32 a, rtk_uint32 *v)
{
	uint32_t lo, hi;
	int e = 0;
	start();
	e |= wbyte(0xb9); e |= wbyte(a & 0xff); e |= wbyte(a >> 8);
	lo = rbits(8); wbits(0, 1);
	hi = rbits(8); wbits(1, 1);
	stop();
	*v = (hi << 8) | lo;
	return e ? RT_ERR_FAILED : RT_ERR_OK;
}

rtk_int32 smi_write(rtk_uint32 a, rtk_uint32 v)
{
	int e = 0;
	start();
	e |= wbyte(0xb8); e |= wbyte(a & 0xff); e |= wbyte(a >> 8);
	e |= wbyte(v & 0xff); e |= wbyte(v >> 8);
	stop();
	return e ? RT_ERR_FAILED : RT_ERR_OK;
}

static void msleep(int ms) { usleep(ms * 1000); }

static void wr(uint32_t a, uint32_t v)
{
	if (smi_write(a, v))
		fprintf(stderr, "write 0x%04x noack\n", a);
}

int main(int argc, char **argv)
{
	rtk_port_mac_ability_t mac;
	uint32_t id = 0;
	int fd, r, tx = 1, rx = 0, reset = 1;

	if (argc > 1) tx = atoi(argv[1]);
	if (argc > 2) rx = atoi(argv[2]);
	if (argc > 3) reset = atoi(argv[3]);

	fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) { perror("/dev/mem"); return 1; }
	g = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, GPIO_PHYS);
	if (g == MAP_FAILED) { perror("mmap"); return 1; }

	if (reset) {
		g[CNR] &= ~RST;
		out(RST);
		set(RST, 0);
		msleep(100);
		set(RST, 1);
		msleep(1000);
	}

	g[CNR] &= ~(SCK | SDA);
	for (r = 0; r < 50 && (smi_write(0x13c2, 0x0249), smi_read(0x1300, &id), id != 0x6368); r++)
		msleep(100);
	printf("chip_num 0x%04x\n", id);
	if (id != 0x6368) { fprintf(stderr, "RTL8370B not answering\n"); return 2; }

	r = rtk_switch_init();
	printf("rtk_switch_init %d\n", r);

	memset(&mac, 0, sizeof(mac));
	mac.forcemode = 1;
	mac.speed = PORT_SPEED_1000M;
	mac.duplex = PORT_FULL_DUPLEX;
	mac.link = PORT_LINKUP;
	mac.nway = DISABLED;
	mac.txpause = ENABLED;
	mac.rxpause = ENABLED;
	r = rtk_port_macForceLinkExt_set(EXT_PORT1, MODE_EXT_RGMII, &mac);
	printf("ext1 force %d\n", r);
	r = rtk_port_rgmiiDelayExt_set(EXT_PORT1, tx, rx);
	printf("ext1 delay tx %d rx %d: %d\n", tx, rx, r);
	r = rtk_port_phyEnableAll_set(ENABLED);
	printf("phy enable %d\n", r);

	/* CPU port settings as left by the bootloader */
	wr(0x1219, 0x0200);
	wr(0x121a, 0x048d);

	{
		static const uint32_t regs[] = { 0x1305, 0x1311, 0x13c3, 0x13c4, 0x13c5, 0x1219, 0x121a, 0x1352, 0x135c };
		unsigned i;
		for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
			uint32_t v = 0;
			smi_read(regs[i], &v);
			printf("0x%04x = 0x%04x\n", regs[i], v);
		}
	}
	return 0;
}
