/*
 * jrdu-mcu: talk to the PoE/power MCU (TI MSPM0L1105) on the Comtrend JRDU4311.
 *
 * The protocol comes from the stock Comtrend kernel (Linux 3.10.90, firmware
 * R1.0.8), which bit-bangs I2C on two GPIOs:
 *   SCK = GPIO E1 (gpiochip1 line 1), SDA = GPIO E2 (gpiochip1 line 2)
 *   7-bit slave address 0x16 (0x48 on the ES-7226 board variant; this unit
 *   answers at 0x48, so that is the default here)
 * A command is one byte written to the MCU. After a short delay the host reads
 * two bytes back. Stock decodes them as follows (b0 = first byte read):
 *   voltages, durations, supply port: little-endian, b0 | b1 << 8
 *   firmware version: "b0.b1"
 *   celsius: b1 is the whole degrees with bit 7 as the sign; stock prints b0
 *   shifted left by 8 as the fraction, which is shown raw here
 *   0xA9 reset flags: bit 0 low voltage, bit 1 watchdog, bit 2 not enough
 *   power for PoE out
 *
 * Lines 22 (NRST) and 25 (BSL) also belong to the MCU and are never touched
 * here: driving them resets the MCU or puts it into its bootloader.
 *
 * Usage: jrdu-mcu [-a addr] [-f] <cmd> [cmd...]   cmd = hex byte or a name
 *        jrdu-mcu status                          read all known values
 * Commands that change MCU state (eFuse, cold boot) need -f.
 * Write commands send one more byte after the command (efuse_enable sends
 * 0x89 0xFF, as the stock kernel does).
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define CHIP "/dev/gpiochip1"
#define LINE_SCK 1
#define LINE_SDA 2

static int fd_sck = -1, fd_sda = -1, sda_out = 1;
static unsigned addr = 0x48;

static void delay_us(long us)
{
	struct timespec ts = { 0, us * 1000 };
	nanosleep(&ts, NULL);
}

static int line_request(int chip, unsigned line, const char *label)
{
	struct gpio_v2_line_request req;

	memset(&req, 0, sizeof(req));
	req.offsets[0] = line;
	req.num_lines = 1;
	req.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
	req.config.num_attrs = 1;
	req.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
	req.config.attrs[0].attr.values = 1;
	req.config.attrs[0].mask = 1;
	snprintf(req.consumer, sizeof(req.consumer), "%s", label);
	if (ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &req) < 0) {
		fprintf(stderr, "request line %u: %s\n", line, strerror(errno));
		exit(1);
	}
	return req.fd;
}

static void line_set(int fd, int v)
{
	struct gpio_v2_line_values lv = { .bits = v ? 1 : 0, .mask = 1 };

	ioctl(fd, GPIO_V2_LINE_SET_VALUES_IOCTL, &lv);
}

static int line_get(int fd)
{
	struct gpio_v2_line_values lv = { .bits = 0, .mask = 1 };

	ioctl(fd, GPIO_V2_LINE_GET_VALUES_IOCTL, &lv);
	return lv.bits & 1;
}

static void sda_dir(int out)
{
	struct gpio_v2_line_config cfg;

	if (out == sda_out)
		return;
	memset(&cfg, 0, sizeof(cfg));
	cfg.flags = out ? GPIO_V2_LINE_FLAG_OUTPUT : GPIO_V2_LINE_FLAG_INPUT;
	if (out) {
		cfg.num_attrs = 1;
		cfg.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
		cfg.attrs[0].attr.values = 1;
		cfg.attrs[0].mask = 1;
	}
	ioctl(fd_sda, GPIO_V2_LINE_SET_CONFIG_IOCTL, &cfg);
	sda_out = out;
}

/* Same sequences and 3 us half-periods as the stock driver. */
static void i2c_start(void)
{
	sda_dir(1);
	line_set(fd_sck, 1);
	line_set(fd_sda, 1);
	delay_us(3);
	line_set(fd_sda, 0);
	delay_us(1);
	line_set(fd_sck, 0);
}

static void i2c_stop(void)
{
	sda_dir(1);
	line_set(fd_sda, 0);
	delay_us(3);
	line_set(fd_sck, 1);
	delay_us(3);
	line_set(fd_sda, 1);
	delay_us(3);
}

static void send_bits(unsigned v, int n)
{
	sda_dir(1);
	while (n--) {
		delay_us(3);
		line_set(fd_sda, (v >> n) & 1);
		delay_us(3);
		line_set(fd_sck, 1);
		delay_us(3);
		line_set(fd_sck, 0);
	}
}

static unsigned read_bits(int n)
{
	unsigned v = 0;

	sda_dir(0);
	while (n--) {
		delay_us(3);
		line_set(fd_sck, 1);
		delay_us(3);
		v |= (unsigned)line_get(fd_sda) << n;
		line_set(fd_sck, 0);
	}
	return v;
}

/* Up to three tries for the ACK bit, as the stock driver does. */
static int got_ack(void)
{
	int i;

	for (i = 0; i < 3; i++)
		if (read_bits(1) == 0)
			return 1;
	return 0;
}

/* data < 0: command byte only; otherwise one data byte follows the command */
static int mcu_cmd(unsigned cmd, int data, unsigned *reply)
{
	unsigned hi, lo;

	i2c_start();
	send_bits(addr, 7);
	send_bits(0, 1);
	if (!got_ack()) {
		i2c_stop();
		return -1;
	}
	send_bits(cmd, 8);
	got_ack();
	if (data >= 0) {
		send_bits(data, 8);
		got_ack();
	}
	i2c_stop();

	delay_us(addr == 0x48 ? 49000 : 1000);

	i2c_start();
	send_bits(addr, 7);
	send_bits(1, 1);
	if (!got_ack()) {
		i2c_stop();
		return -2;
	}
	hi = read_bits(8);
	send_bits(0, 1);
	lo = read_bits(8);
	send_bits(1, 1);
	i2c_stop();
	*reply = hi << 8 | lo;
	return 0;
}

enum { T_RAW, T_MV, T_SEC, T_LE, T_VER, T_CEL, T_FLAGS, T_ACK };

struct cmd {
	const char *name;
	unsigned code;
	int writes;	/* changes MCU state */
	int type;
	int data;	/* data byte sent after the command, or -1 */
};

static const struct cmd cmds[] = {
	{ "fw_ver", 0xb0, 0, T_VER }, { "part_num", 0xb2 }, { "manufacturer", 0xb3 },
	{ "reset_flags", 0xa9, 0, T_FLAGS },
	{ "celsius", 0xac, 0, T_CEL }, { "cur_supply_port", 0xb1, 0, T_LE },
	{ "supply_change_interval", 0xb7, 0, T_SEC },
	{ "sys_mv", 0xa0, 0, T_MV },
	{ "p0_mv", 0xa7, 0, T_MV }, { "p1_mv", 0xa6, 0, T_MV }, { "p2_mv", 0xa5, 0, T_MV },
	{ "p3_mv", 0xa4, 0, T_MV }, { "p4_mv", 0xa3, 0, T_MV }, { "p5_mv", 0xa2, 0, T_MV },
	{ "p6_mv", 0xa1, 0, T_MV },
	{ "p0_supply_s", 0xc0, 0, T_SEC }, { "p1_supply_s", 0xc1, 0, T_SEC },
	{ "p2_supply_s", 0xc2, 0, T_SEC }, { "p3_supply_s", 0xc3, 0, T_SEC },
	{ "p4_supply_s", 0xc4, 0, T_SEC }, { "p5_supply_s", 0xc5, 0, T_SEC },
	{ "p6_supply_s", 0xc6, 0, T_SEC },
	{ "p0_pwrgood_s", 0xd0, 0, T_SEC }, { "p1_pwrgood_s", 0xd1, 0, T_SEC },
	{ "p2_pwrgood_s", 0xd2, 0, T_SEC }, { "p3_pwrgood_s", 0xd3, 0, T_SEC },
	{ "p4_pwrgood_s", 0xd4, 0, T_SEC }, { "p5_pwrgood_s", 0xd5, 0, T_SEC },
	{ "p6_pwrgood_s", 0xd6, 0, T_SEC },
	/*
	 * Stock /proc entries EfuseContrlEnable/EfuseContrlDisable (ids
	 * 0xB9/0xBA) send 0x89 plus a data byte (stock writes 0xFF) and 0x8A.
	 * The MCU answers with the command byte and 01. The data byte is one
	 * enable bit per power switch: bits 7-1 are the PoE inputs on front
	 * ports 1-7, bit 0 is the PoE output on front port 8 (0xFE turns only
	 * that off). Clearing input bits (0x00, 0x02 were tried) can cut power
	 * to the whole box. 0xFF is all on; 0x8A goes back to automatic mode,
	 * which always turns port 8 on. See jrdu-poe.
	 */
	{ "efuse_enable", 0x89, 1, T_ACK, 0xff },
	{ "efuse_disable", 0x8a, 1, T_ACK, -1 },
	{ "cold_boot", 0x81, 1, T_RAW, -1 },
	{ NULL, 0 }
};

static int force, raw_data = -1;

static int run(unsigned code, const char *name, int type, int data)
{
	unsigned r, b0, b1, le;
	int ret = mcu_cmd(code, data, &r);

	if (ret) {
		printf("%-24s 0x%02x: no ACK (%s phase)\n", name ? name : "", code,
		       ret == -1 ? "write" : "read");
		return 1;
	}
	b0 = r >> 8;
	b1 = r & 0xff;
	le = b1 << 8 | b0;
	printf("%-24s 0x%02x: %02x %02x  ", name ? name : "", code, b0, b1);
	switch (type) {
	case T_MV:
		printf("%u.%03u V\n", le / 1000, le % 1000);
		break;
	case T_SEC:
		printf("%u s\n", le);
		break;
	case T_LE:
		printf("%u\n", le);
		break;
	case T_VER:
		printf("%u.%u\n", b0, b1);
		break;
	case T_CEL:
		printf("%s%u C (fraction byte %u)\n", b1 & 0x80 ? "-" : "",
		       b1 & 0x7f, b0);
		break;
	case T_ACK:
		printf("%s\n", b0 == code && b1 == 1 ? "ok" : "not confirmed");
		return !(b0 == code && b1 == 1);
	case T_FLAGS:
		printf("%s%s%s%s\n", b0 & 1 ? "low-voltage-reset " : "",
		       b0 & 2 ? "watchdog-reset " : "",
		       b0 & 4 ? "not-enough-power-for-PoE " : "",
		       b0 & 7 ? "" : "none");
		break;
	default:
		printf("0x%04x\n", r);
	}
	return 0;
}

int main(int argc, char **argv)
{
	int chip, i, rc = 0;
	const struct cmd *c;

	for (;;) {
		if (argc > 2 && !strcmp(argv[1], "-a")) {
			addr = strtoul(argv[2], NULL, 0);
			argv += 2;
			argc -= 2;
		} else if (argc > 2 && !strcmp(argv[1], "-d")) {
			/*
			 * Data byte to send after a raw hex command. Careful:
			 * "-d <not 0xff or 0xfe> 89" can cut power to the box.
			 */
			raw_data = strtoul(argv[2], NULL, 0) & 0xff;
			argv += 2;
			argc -= 2;
		} else if (argc > 1 && !strcmp(argv[1], "-f")) {
			force = 1;
			argv++;
			argc--;
		} else {
			break;
		}
	}
	if (argc < 2) {
		fprintf(stderr, "usage: %s [-a addr] [-f] [-d byte] status | <cmd>...\n", argv[0]);
		for (c = cmds; c->name; c++)
			fprintf(stderr, "  %-24s 0x%02x%s\n", c->name, c->code,
				c->writes ? "  (changes state)" : "");
		return 1;
	}
	chip = open(CHIP, O_RDWR);
	if (chip < 0) {
		perror(CHIP);
		return 1;
	}
	fd_sck = line_request(chip, LINE_SCK, "mcu-sck");
	fd_sda = line_request(chip, LINE_SDA, "mcu-sda");

	if (!strcmp(argv[1], "status")) {
		for (c = cmds; c->name; c++)
			if (!c->writes)
				rc |= run(c->code, c->name, c->type, -1);
		return rc;
	}
	for (i = 1; i < argc; i++) {
		const char *name = NULL;
		unsigned code;
		int type = T_RAW, data = -1;

		for (c = cmds; c->name; c++)
			if (!strcmp(c->name, argv[i]))
				break;
		if (c->name) {
			code = c->code;
			name = c->name;
			type = c->type;
			if (c->writes)
				data = c->data;
			if (c->writes && !force) {
				fprintf(stderr, "%s changes MCU state; add -f\n", name);
				rc = 1;
				continue;
			}
		} else {
			code = strtoul(argv[i], NULL, 16);
			data = raw_data;
			if (data >= 0 && !force) {
				fprintf(stderr, "a data byte changes MCU state; add -f\n");
				rc = 1;
				continue;
			}
			for (c = cmds; c->name; c++)
				if (c->code == code && c->writes && !force) {
					fprintf(stderr, "0x%02x changes MCU state; add -f\n", code);
					break;
				}
			if (c->name) {
				rc = 1;
				continue;
			}
		}
		rc |= run(code, name, type, data);
	}
	return rc;
}
