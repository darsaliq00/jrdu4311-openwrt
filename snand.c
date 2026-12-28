/*
 * snand - raw SPI-NAND access on the RTL8197F SNAFC controller (0x1801A400)
 * from userspace via /dev/mem, PIO only. Used on the Comtrend JRDU4311 to
 * write a boot bank from OpenWrt when no serial console is available.
 *
 * For 1 Gbit chips with 2048-byte pages, 128 KiB blocks and on-die ECC, such
 * as Macronix MX35LF1GE4AB (tested) or Winbond W25N01GV. On-die ECC is left as
 * it is; the bootloader needs it on, so run "snand eccon" before writing.
 *
 *   snand id
 *   snand feat                      show feature registers A0/B0/C0
 *   snand eccon                     turn on-die ECC on, keep the other settings
 *   snand read  <addr> <len> [s]    dump to stdout (s = byte-swap each word),
 *                                   exit 2 if a page could not be corrected
 *   snand erase <addr> <len>        block erase (addr/len multiple of 128 KiB)
 *   snand write <addr> <file> [s]   program pages (addr page aligned)
 *   snand badblocks <addr> <len>    list blocks marked bad (exit 3 if any)
 *   snand cvcheck <file>            check a cr6c bank image before writing it
 *   snand swab <file>               byte-swap each word of a file to stdout,
 *                                   the order /dev/mtdN needs to get the same
 *                                   data on the chip as "snand write"
 *
 * Without 's' the 32-bit data register value is stored little-endian.
 *
 * erase and write look for bad-block marks first and change nothing if the
 * range has one (exit 3): the bootloader reads a bank as one contiguous run,
 * so skipping a block would not help, and erasing it could lose the mark.
 *
 * The kernel's NAND driver uses the same controller and does not know about
 * this program. Nothing may use an MTD or UBI device while it runs.
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define BASE  0x1801A000
#define OFF   0x400
#define CCR   (OFF + 0x04)
#define WCMR  (OFF + 0x08)
#define RCMR  (OFF + 0x0c)
#define RDR   (OFF + 0x10)
#define WDR   (OFF + 0x14)
#define SR    (OFF + 0x40)
#define PAGE  2048
#define BLOCK 0x20000
#define EXIT_BAD 3

static volatile uint8_t *m;
static int swapw;
static int eccfail;

static uint32_t rr(int o) { return *(volatile uint32_t *)(m + o); }
static void wr(int o, uint32_t v) { *(volatile uint32_t *)(m + o) = v; }

static int busy(void)
{
	int i;
	for (i = 0; i < 1000000; i++)
		if (!(rr(SR) & 8))
			return 0;
	fprintf(stderr, "controller timeout\n");
	return -1;
}

static void cs(int on) { wr(CCR, on ? ~1u : ~0u); }

/* command byte plus up to 3 address bytes */
static void head(uint8_t cmd, uint32_t addr, int naddr)
{
	uint32_t v = (uint32_t)cmd << 24;
	if (naddr)
		v |= addr << ((3 - naddr) * 8);
	busy();
	wr(WCMR, naddr);	/* length - 1 */
	wr(WDR, v);
	busy();
}

static void dummy(void) { wr(WCMR, 0); wr(WDR, 0); busy(); }

static uint32_t rd4(int n)
{
	busy();
	wr(RCMR, n - 1);
	busy();
	return rr(RDR);
}

static void wd4(uint32_t v, int n) { wr(WCMR, n - 1); wr(WDR, v); busy(); }

static uint32_t sw(uint32_t v)
{
	return (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24);
}

static uint8_t getfeat(uint8_t a)
{
	uint32_t v;
	cs(1); head(0x0f, a, 1); v = rd4(1); cs(0);
	return v >> 24;
}

static int wait_oip(uint8_t *st)
{
	int i;
	uint8_t s = 0;
	for (i = 0; i < 100000; i++) {
		s = getfeat(0xc0);
		if (!(s & 1)) { if (st) *st = s; return 0; }
	}
	fprintf(stderr, "flash busy timeout\n");
	return -1;
}

static void wren(void) { cs(1); head(0x06, 0, 0); cs(0); }

static void setfeat(uint8_t a, uint8_t v)
{
	wren();
	cs(1); head(0x1f, a, 1); wd4((uint32_t)v << 24, 1); cs(0);
}

static int read_page(uint32_t row, uint8_t *buf)
{
	int i;
	uint32_t v;
	uint8_t st;
	cs(1); head(0x13, row, 3); cs(0);
	if (wait_oip(&st)) return -1;
	if (getenv("SNAND_STAT"))
		fprintf(stderr, "row 0x%x status %02x ecc %d\n", row, st, (st >> 4) & 3);
	if (st & 0x20) {
		fprintf(stderr, "uncorrectable data at 0x%x\n", row * PAGE);
		eccfail = 1;
	}
	cs(1); head(0x03, 0, 2); dummy();
	for (i = 0; i < PAGE; i += 4) {
		v = rd4(4);
		if (swapw) v = sw(v);
		memcpy(buf + i, &v, 4);
	}
	cs(0);
	return 0;
}

static int prog_page(uint32_t row, const uint8_t *buf)
{
	int i;
	uint32_t v;
	uint8_t st;
	wren();
	cs(1); head(0x02, 0, 2);
	for (i = 0; i < PAGE; i += 4) {
		memcpy(&v, buf + i, 4);
		if (swapw) v = sw(v);
		wd4(v, 4);
	}
	cs(0);
	cs(1); head(0x10, row, 3); cs(0);
	if (wait_oip(&st)) return -1;
	if (st & 8) { fprintf(stderr, "program fail row 0x%x st %02x\n", row, st); return -1; }
	return 0;
}

static int erase_block(uint32_t row)
{
	uint8_t st;
	wren();
	cs(1); head(0xd8, row, 3); cs(0);
	if (wait_oip(&st)) return -1;
	if (st & 4) { fprintf(stderr, "erase fail row 0x%x st %02x\n", row, st); return -1; }
	return 0;
}

/*
 * A block is bad when either of the first two spare bytes of its first page
 * is not 0xff, the same test the kernel uses (spinand_isbad). The controller
 * shifts data in MSB first, so those are the top two bytes of the word.
 */
static int block_bad(uint32_t row)
{
	uint32_t v;
	cs(1); head(0x13, row, 3); cs(0);
	if (wait_oip(NULL)) return -1;
	cs(1); head(0x03, PAGE, 2); dummy(); v = rd4(4); cs(0);
	return (v >> 16) != 0xffff;
}

/* 0 = no bad block in the range, else the exit code to use */
static int check_range(uint32_t a, uint32_t n)
{
	uint32_t p;
	int bad, ret = 0;
	for (p = a & ~(BLOCK - 1); p < a + n; p += BLOCK) {
		bad = block_bad(p / PAGE);
		if (bad < 0) return 1;
		if (bad) { fprintf(stderr, "bad block at 0x%x\n", p); ret = EXIT_BAD; }
	}
	return ret;
}

/*
 * Check a "cr6c" bank image as mkcvimg.py builds it: 16-byte big-endian
 * header (magic, start 0x80A00000, burn 0x00900000, body length), the body
 * exactly fills the rest of the file, the whole image fits in a 6 MiB bank,
 * and the body's big-endian 16-bit words sum to 0 (the bootloader's check).
 */
#define BANK_SIZE 0x600000

static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static int cvcheck(const char *path)
{
	FILE *f = fopen(path, "rb");
	uint8_t hdr[16], b[4096];
	uint32_t len, done = 0;
	uint16_t sum = 0;
	long size;
	size_t r, i;

	if (!f || fread(hdr, 1, 16, f) != 16) {
		fprintf(stderr, "cvcheck: cannot read %s\n", path);
		return 1;
	}
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	fseek(f, 16, SEEK_SET);
	len = be32(hdr + 12);
	if (memcmp(hdr, "cr6c", 4)) {
		fprintf(stderr, "cvcheck: no cr6c header\n");
		return 1;
	}
	if (be32(hdr + 4) != 0x80A00000 || be32(hdr + 8) != 0x00900000) {
		fprintf(stderr, "cvcheck: start/burn address %08x/%08x, expected 80a00000/00900000\n",
			be32(hdr + 4), be32(hdr + 8));
		return 1;
	}
	if ((long)len + 16 != size || (len & 1) || size > BANK_SIZE) {
		fprintf(stderr, "cvcheck: size %ld does not match body length %u or is over %u\n",
			size, len, BANK_SIZE);
		return 1;
	}
	while ((r = fread(b, 1, sizeof(b), f)) > 0) {
		for (i = 0; i + 1 < r; i += 2)
			sum += b[i] << 8 | b[i + 1];
		done += r;
	}
	fclose(f);
	if (done != len || sum) {
		fprintf(stderr, "cvcheck: checksum 0x%04x, expected 0\n", sum);
		return 1;
	}
	printf("cvcheck: ok, %ld bytes\n", size);
	return 0;
}

static int swab_file(const char *path)
{
	FILE *f = fopen(path, "rb");
	uint8_t b[4];
	size_t r;

	if (!f) { perror(path); return 1; }
	while ((r = fread(b, 1, 4, f)) > 0) {
		memset(b + r, 0xff, 4 - r);
		putchar(b[3]); putchar(b[2]); putchar(b[1]); putchar(b[0]);
	}
	r = ferror(f);
	fclose(f);
	return r || fflush(stdout) ? 1 : 0;
}

int main(int argc, char **argv)
{
	int fd;
	uint8_t buf[PAGE];

	if (argc < 2) goto usage;
	if (!strcmp(argv[1], "cvcheck") && argc >= 3)
		return cvcheck(argv[2]);
	if (!strcmp(argv[1], "swab") && argc >= 3)
		return swab_file(argv[2]);
	fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) { perror("/dev/mem"); return 1; }
	m = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, BASE);
	if (m == MAP_FAILED) { perror("mmap"); return 1; }

	if (!strcmp(argv[1], "id")) {
		uint32_t v;
		cs(1); head(0x9f, 0, 0); dummy(); v = rd4(2); cs(0);
		printf("id raw 0x%08x\n", v);
		return 0;
	}
	if (!strcmp(argv[1], "oob") && argc >= 3) {
		/* dump the 64 spare bytes of one page */
		uint32_t a = strtoul(argv[2], NULL, 0), v;
		int i;
		cs(1); head(0x13, a / PAGE, 3); cs(0);
		if (wait_oip(NULL)) return 1;
		cs(1); head(0x03, PAGE, 2); dummy();
		for (i = 0; i < 64; i += 4) {
			v = rd4(4);
			printf("%02x %02x %02x %02x ", v & 0xff, (v >> 8) & 0xff, (v >> 16) & 0xff, v >> 24);
		}
		cs(0);
		putchar(10);
		return 0;
	}
	if (!strcmp(argv[1], "setfeat") && argc >= 4) {
		uint32_t a = strtoul(argv[2], NULL, 0), v = strtoul(argv[3], NULL, 0);
		setfeat(a, v);
		printf("%02x = %02x\n", a, getfeat(a));
		return 0;
	}
	if (!strcmp(argv[1], "eccon")) {
		/* Other bits matter too: on Winbond, bit 3 selects normal reads. */
		setfeat(0xb0, getfeat(0xb0) | 0x10);
		if (getfeat(0xb0) & 0x10) return 0;
		fprintf(stderr, "on-die ECC does not turn on\n");
		return 1;
	}
	if (!strcmp(argv[1], "feat")) {
		printf("A0 %02x B0 %02x C0 %02x\n", getfeat(0xa0), getfeat(0xb0), getfeat(0xc0));
		return 0;
	}
	if (!strcmp(argv[1], "read") && argc >= 4) {
		uint32_t a = strtoul(argv[2], NULL, 0), n = strtoul(argv[3], NULL, 0), p;
		swapw = argc > 4;
		for (p = a & ~(PAGE - 1); p < a + n; p += PAGE) {
			uint32_t s = p < a ? a - p : 0, e = PAGE;
			if (p + e > a + n) e = a + n - p;
			if (read_page(p / PAGE, buf)) return 1;
			fwrite(buf + s, 1, e - s, stdout);
		}
		return eccfail ? 2 : 0;
	}
	if (!strcmp(argv[1], "badblocks") && argc >= 4)
		return check_range(strtoul(argv[2], NULL, 0), strtoul(argv[3], NULL, 0));
	if (!strcmp(argv[1], "erase") && argc >= 4) {
		uint32_t a = strtoul(argv[2], NULL, 0), n = strtoul(argv[3], NULL, 0), p;
		int ret;
		if ((a | n) & (BLOCK - 1)) { fprintf(stderr, "not block aligned\n"); return 1; }
		ret = check_range(a, n);
		if (ret) { fprintf(stderr, "nothing erased\n"); return ret; }
		for (p = a; p < a + n; p += BLOCK)
			if (erase_block(p / PAGE)) return 1;
		fprintf(stderr, "erased 0x%x+0x%x\n", a, n);
		return 0;
	}
	if (!strcmp(argv[1], "write") && argc >= 4) {
		uint32_t a = strtoul(argv[2], NULL, 0), p = 0;
		FILE *f = fopen(argv[3], "rb");
		size_t r;
		long size;
		int ret;
		swapw = argc > 4;
		if (!f || (a & (PAGE - 1))) { fprintf(stderr, "bad file or address\n"); return 1; }
		if (fseek(f, 0, SEEK_END) || (size = ftell(f)) <= 0) { fprintf(stderr, "empty file\n"); return 1; }
		rewind(f);
		ret = check_range(a, size);
		if (ret) { fprintf(stderr, "nothing written\n"); return ret; }
		while ((r = fread(buf, 1, PAGE, f)) > 0) {
			if (r < PAGE) memset(buf + r, 0xff, PAGE - r);
			if (prog_page((a + p) / PAGE, buf)) return 1;
			p += PAGE;
		}
		fprintf(stderr, "wrote 0x%x bytes at 0x%x\n", p, a);
		return 0;
	}
usage:
	fprintf(stderr, "usage: snand id|feat|eccon|read a n [s]|erase a n|write a file [s]|badblocks a n|cvcheck file|swab file\n");
	return 1;
}
