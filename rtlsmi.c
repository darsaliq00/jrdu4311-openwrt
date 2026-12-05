/*
 * rtlsmi - read/write RTL8367C-family (RTL8370B) registers over the GPIO
 * bit-banged SMI bus of the Comtrend JRDU4311, from userspace via /dev/mem.
 *
 * Pins (from the stock kernel's smi_SCK/smi_SDA variables):
 *   SCK = GPIO H0 (line 56) = PEFGH bit 24
 *   SDA = GPIO G7 (line 55) = PEFGH bit 23
 *
 * Usage: rtlsmi r <reg> [count]
 *        rtlsmi w <reg> <val>
 *        rtlsmi id
 * Protocol follows OpenWrt rtl8366_smi.c (read cmd 0xb9, write cmd 0xb8).
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define GPIO_PHYS 0x18003000
#define CNR  (0x51C / 4)	/* PEFGH control: 1 = peripheral, 0 = GPIO */
#define PTYPE (0x520 / 4)
#define DIR  (0x524 / 4)	/* 1 = output */
#define DAT  (0x528 / 4)
#define SCK  (1u << 24)
#define SDA  (1u << 23)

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

static int rreg(uint32_t a, uint32_t *v)
{
	uint32_t lo, hi;
	int e = 0;
	start();
	e |= wbyte(0xb9); e |= wbyte(a & 0xff); e |= wbyte(a >> 8);
	lo = rbits(8); wbits(0, 1);
	hi = rbits(8); wbits(1, 1);
	stop();
	*v = (hi << 8) | lo;
	return e;
}

static int wreg(uint32_t a, uint32_t v)
{
	int e = 0;
	start();
	e |= wbyte(0xb8); e |= wbyte(a & 0xff); e |= wbyte(a >> 8);
	e |= wbyte(v & 0xff); e |= wbyte(v >> 8);
	stop();
	return e;
}

int main(int argc, char **argv)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	uint32_t v, a;
	int i, n;

	if (fd < 0) { perror("/dev/mem"); return 1; }
	g = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, GPIO_PHYS);
	if (g == MAP_FAILED) { perror("mmap"); return 1; }
	g[CNR] &= ~(SCK | SDA);		/* pins as GPIO */

	if (argc >= 2 && argv[1][0] == 'i') {
		wreg(0x13c2, 0x0249);
		rreg(0x1300, &v); printf("chip_num 0x%04x\n", v);
		rreg(0x1301, &v); printf("chip_ver 0x%04x\n", v);
		rreg(0x1302, &v); printf("0x1302   0x%04x\n", v);
		return 0;
	}
	if (argc >= 3 && argv[1][0] == 'r') {
		a = strtoul(argv[2], NULL, 0);
		n = argc > 3 ? atoi(argv[3]) : 1;
		for (i = 0; i < n; i++) {
			int e = rreg(a + i, &v);
			printf("0x%04x = 0x%04x%s\n", a + i, v, e ? " (noack)" : "");
		}
		return 0;
	}
	if (argc >= 4 && argv[1][0] == 'w') {
		a = strtoul(argv[2], NULL, 0); v = strtoul(argv[3], NULL, 0);
		printf("write 0x%04x = 0x%04x %s\n", a, v, wreg(a, v) ? "noack" : "ok");
		return 0;
	}
	fprintf(stderr, "usage: rtlsmi id | r <reg> [n] | w <reg> <val>\n");
	return 2;
}
