# OpenWrt for the Comtrend / Jio JRDU4311 (RMDU)

OpenWrt (Linux 6.18) for the Comtrend JRDU4311 eight-port PoE switch that Jio
used as an RMDU. It turns the box into a managed gigabit switch with LuCI.

**Status: experimental.** Everything below was built and tested on one unit
(stock firmware JRDU4301_R1.0.13). Installing it needs a UART console and some
comfort with a bootloader prompt. A mistake can leave the box needing serial
recovery, and the install overwrites the stock kernel (see "Risks").

## Hardware

| Part | Chip |
|------|------|
| SoC | Realtek RTL8197F-VG, MIPS 24Kc, about 400 MHz |
| Switch | Realtek RTL8370MB (RTL8370B family), 8 gigabit ports, RGMII to the SoC |
| RAM / flash | 64 MiB DDR2, 128 MiB SPI NAND (Macronix MX35LF1GE4AB) |
| Power MCU | TI MSPM0L1105 at I2C 0x48 |
| PoE | Front ports 1-7 are PoE inputs (any one powers the box), front port 8 is a PoE output that can be switched |
| Wi-Fi | None (no radio parts on the board) |

## What works

- Boots from NAND bank 2, using the stock A/B bank layout and bootloader.
- Ethernet between the SoC and the switch, including tagged VLANs on the CPU port.
- `kmod-switch-rtl8370b`, a swconfig driver for the RTL8370MB (bit-banged SMI,
  Realtek RTL8367C SDK): VLANs, port mirroring, IGMP/MLD snooping, loop
  detection (RLDP), per-port disable, ingress/egress rate limits, link
  aggregation, link state and MIB counters. LuCI's Network > Switch page works.
- LuCI Network > Switch features page for the extras LuCI does not show:
  IGMP/MLD snooping, loop detection, link aggregation, and per-port off switch
  and ingress/egress rate limits.
- All eight front ports pass data (front port N = switch port N-1).
- Settings and `apk` packages persist on a UBIFS partition (`/etc/init.d/jrdu-persist`).
- Firmware upgrade from LuCI (System > Backup / Flash Firmware) or `sysupgrade`.
  It writes bank 2 only, reads it back and checks the md5.
- LuCI Status > Power / PoE page: which port powers the box, PoE input voltages,
  MCU firmware and reset flags (`jrdu-mcu status` on the shell). It also
  switches PoE out on front port 8 on, off, or off and on again, and sets its
  state after a restart (`jrdu-poe` on the shell).
- Hardware watchdog (`kmod-rtl819x-wdt`): loaded at boot and pinged by procd
  (30 s timeout). A user-space hang resets the box.
- Port LEDs on all eight front ports: on while linked, blinking with traffic. The
  board wires them to other ports' LED pins, so the switch driver drives them
  itself. LuCI Network > Switch features sets each one to link/activity, off,
  on or blink.
- Red/green status LED: red while booting or upgrading, green once the box is
  up. LuCI System > LED Configuration can change it.
- Factory LAN MAC address: the first boot reads it from the stock hardware
  settings and stores it in `network.@device[0].macaddr`. Installs that started
  on v0.2.4 or older keep the random address they were given; to switch, run
  `uci set network.@device[0].macaddr=$(jrdu-info mac)`, `uci commit network`
  and reboot.
- No RTC on the board: the clock is restored at boot from the last shutdown
  or NTP sync, then NTP corrects it.
- 60-minute soak under load: no lost pings or HTTP requests, no errors.

## Known limits

- Port-to-port traffic is switched in hardware at gigabit speed. Traffic to the
  box itself is CPU-bound: about 200 Mbit/s in and about 58 Mbit/s out (HTTP
  download from uhttpd). The Ethernet driver now does TX checksum offload,
  scatter-gather and TSO, but they only gained about 7%; the CPU is still
  saturated elsewhere. They can be switched off at run time with
  `echo 0 > /sys/module/rtl819x/parameters/tx_offload`.
- PoE out on port 8 has no power reading. The one board looked at (HW Ver 1.1)
  shows no PoE detection chip, so assume the port always carries about 50 V
  while it is on. Switching it was tested on that one board only. With PoE off,
  port 8 works as a normal port; see Risks before connecting a non-PoE device.
- After a stock unit's boot-stop flag is set, every power-on pauses at the
  bootloader for a while before it continues.

## Risks

- **The stock kernel in bank 1 gets overwritten.** When the bootloader's boot
  counter reaches its maximum (10) it copies bank 2 over bank 1, and sending a
  `cr6c` bank image to the bootloader's TFTP server burns it into bank 1. Back
  up the whole NAND (every `/dev/mtdN` from stock Linux) before you start.
  Nothing resets the counter under OpenWrt, so the copy comes within 10 boots
  while the bootloader's dual-image flag is on, as it is from the factory. Step
  4 of the install turns the flag off. With the
  flag off, bank 1 was unchanged after 12 reboots on the test unit.
  `jrdu-info boot` shows the counter and the flag. If the flag is still 1,
  `jrdu-bootcfg copy-off` turns it off from OpenWrt (images after v0.2.4). It
  rewrites the flash block with the boot settings, so have the serial cable at
  hand.
- **Never TFTP a `cr6c` bank image to the bootloader.** Only the raw
  `initramfs-kernel.bin` goes over TFTP; the bank image is written from
  OpenWrt.
- **Do not plug 24 V passive PoE gear into port 8.** It supplies 48 V.
- **Before connecting a device that cannot take PoE to port 8, run
  `jrdu-poe off` and `jrdu-poe boot off`.** With both set, a multimeter on one
  board showed no PoE on the port during a restart or after a power cut. A
  pulse too short for the meter, and other boards, have not been checked. The
  stock firmware has no such setting, so expect PoE on port 8 there.
- **The power MCU can cut the box's power.** `jrdu-mcu -f` raw commands are for
  debugging; MCU command 0x89 with any data byte other than 0xFF or 0xFE can
  switch the box off. Use `jrdu-poe` to switch port 8.
- OpenWrt uses NAND 0x4000000-0x5000000 for its settings partition. On
  R1.0.13 that area lies unused inside the stock rootfs2 partition; it is
  formatted the first time OpenWrt boots, **including the first RAM boot** in
  step 2 of the install.
- **A bad NAND block in bank 2 rules this port out for that unit.** The
  bootloader reads the bank as one contiguous run. `sysupgrade` checks for bad
  or remapped blocks and stops before erasing anything if it finds one.
- The port is tested on units with Macronix flash only. Some units carry a
  Winbond chip. Since the versions after v0.2.4 the flash tool no longer
  assumes Macronix settings, but nobody has confirmed a Winbond unit yet. Do
  not use v0.2.4 or older on one.

## Install (as done on the test unit)

You need: a 3.3 V USB-UART adapter on the board's UART header (38400 8N1), a
root shell on the stock firmware, a PC with a TFTP client on the same LAN, and both files from a
release: `openwrt-...-comtrend_jrdu4311-initramfs-kernel.bin` (raw kernel) and
`jrdu4311-bank.img` (bank image).

### Getting a root shell on a stock (locked) unit

The steps below start from a root shell on the stock firmware. The simplest way
on a locked unit is over the same UART you use for the rest of the install:

1. Wire the 3.3 V adapter to the UART header (TX, RX, GND; 38400 8N1) and open a
   serial terminal. The header pinout and location are in the bring-up photos.
2. Power the unit and watch it boot stock Linux (kernel 3.10, `console=ttyS0`).
3. When the boot settles, press Enter. If the console drops straight to a shell
   prompt, you already have root. If it shows a `login:` prompt, log in as
   `root`.
4. If it asks for a password, the stock console root password is the same
   hardcoded value on every unit of this model:

   ```
   root
   YG*vd2!C2DL=LYXn3ni@
   ```

   It comes from the flash configuration (MIB variable
   `SUPER_ADMIN_USER_PASSWORD`, stored as the Base64 string
   `WUcqdmQyIUMyREw9TFlYbjNuaUA=`), which `/bin/sysconf` decodes and applies to
   the `root` account at boot. The same credentials work for the stock Dropbear
   SSH and Telnet servers once they are enabled.

The bootloader's own ESC break (needed in step 2 below) stays locked until you
set the boot-stop flag from this root shell, so this login is the way in; the
UART cannot interrupt a stock unit before Linux comes up. If you cannot get a
serial login, the stock web UI / SSH can also enable a root shell over the
network without opening the case, after which you continue from step 1.

### Install

1. **On stock Linux:** back up every `/dev/mtdN` to your PC. Then make the
   bootloader stop at power-on:

   ```
   boot-cfg set_bootrstop 1
   reboot
   ```

2. **At the bootloader pause,** press ESC to get the `<RealTek>` prompt. Give
   it an address on your PC's subnet and send the **raw** kernel to it over
   TFTP (the bootloader is the TFTP server), then start it:

   ```
   IPCONFIG 192.168.1.6
   (on the PC)  tftp -i 192.168.1.6 PUT openwrt-...-initramfs-kernel.bin
   J 80a00000
   ```

   OpenWrt now runs from RAM. The boot banks are still untouched, but this
   first boot already formats the settings partition (NAND
   0x4000000-0x5000000, see "Risks").

3. **In OpenWrt (RAM),** reachable at 192.168.33.10 (root, no password yet;
   there is no DHCP server, so give your PC an address such as
   192.168.33.2/24): copy the bank image over and write it to bank 2:

   ```
   scp -O jrdu4311-bank.img root@192.168.33.10:/tmp/
   sysupgrade -n /tmp/jrdu4311-bank.img
   ```

4. **Point the bootloader at bank 2.** The box reboots into stock (bank 1).
   From stock Linux:

   ```
   boot-cfg get_all        # note the current values
   killall timelycheck     # stock daemon, may reset these settings
   boot-cfg set_cnt 0      # restart the boot counter
   boot-cfg set_fw_dual 0  # no copy of bank 2 over bank 1
   boot-cfg set_bank 1     # bank 2; set_bank 0 is bank 1 (stock)
   boot-cfg get_all        # bootbank=1, bootcnt=0, is_fw_dual_image=0
   reboot
   ```

   After this power-on the box boots OpenWrt from flash.

5. Set a root password, then set the LAN address you want in LuCI
   (Network > Interfaces). On a fresh install the DHCP server and IPv6 router
   advertisements on lan are off, so the box does not fight your router.
   Installs that started on v0.2.4 or older keep the setting they have, and
   there the server is on unless you turned it off: LuCI Network > Interfaces
   > lan > DHCP Server > "Ignore interface".

### Install without a serial cable

> **Tested on a board.** This path installed OpenWrt on a JRDU4311 over
> Ethernet with no serial cable, on older stock (`RTL819xD v1.0`, kernel
> 3.10.90). If OpenWrt does not start afterwards you still need the serial cable
> to recover, so have one at hand.

`install-from-stock.sh` (in the release, or `tools/` here) replaces steps 1 to
4. It needs a root shell on the stock firmware, over the network is enough, and
stock must be running from bank 1, as it does from the factory.

1. Back up every `/dev/mtdN` to your PC.
2. Copy the script and `jrdu4311-bank.img` to `/tmp`. The stock firmware has no
   `scp`, so pipe them through SSH:

   ```
   ssh root@192.168.33.1 "cat > /tmp/jrdu4311-bank.img" < jrdu4311-bank.img
   ssh root@192.168.33.1 "cat > /tmp/install-from-stock.sh" < install-from-stock.sh
   ```

3. In the stock shell, run it with the md5 from `jrdu4311-bank.img.md5`:

   ```
   sh /tmp/install-from-stock.sh /tmp/jrdu4311-bank.img <md5>
   reboot
   ```

The script writes bank 2, reads it back, and changes the boot settings only if
the data matches. It refuses to start on units where bank 2 has replaced flash
blocks. On older stock the `timelycheck` daemon rewrites the bootloader's
dual-image flag back to 1, so the script stops it and confirms the flag stays 0
before it switches banks; if the flag will not clear it stops with stock still
bootable. Continue with step 5 above.

**On Windows:** `install.bat` (in the release) does all of the above for you:
it tags your Ethernet NIC into the management VLAN, enables stock SSH, flashes
bank 2 and switches to OpenWrt, then moves the NIC back to untagged and waits
for the box at 192.168.33.10. Double-click it (it asks for Administrator
itself) and keep it beside `install.ps1`, `jrdu4311-bank.img`,
`jrdu4311-bank.img.md5` and `install-from-stock.sh`. You type the stock root
password when ssh asks (its default is above, under "Getting a root shell").
It needs the Windows OpenSSH client (Settings > Apps > Optional features).

### Upgrades

Later upgrades: LuCI System > Backup / Flash Firmware with a new
`jrdu4311-bank.img`, or `sysupgrade` on the shell. Settings are kept, but
packages you added with `apk` are removed when a new image boots (they may not
match its kernel). On an image change the box resets `/etc/apk/world` to the
new image's own list and saves just the packages you had added to
`/etc/apk/world.user`, so re-add them with:

```
apk update && apk add $(cat /etc/apk/world.user)
```

Do not run `apk add $(cat /etc/apk/world)` after an upgrade: the old `world`
pins the previous build's kernel and `base-files` versions, which the new
image no longer has, so apk fails every add with "unable to select packages".
(Boxes imaged before this change still carry the old `world`; fix it once by
hand — drop the two version pins, delete packages the image dropped, and add
any `kmod-*` the new image ships — or reflash, which rebuilds it.)

**Upgrading from v0.1.0:** that release ships `/lib/upgrade/do_stage2`
without the execute bit, so its upgrade stops before writing anything (the box
just reboots into the old image). Run `chmod 755 /lib/upgrade/do_stage2`
first, then upgrade as usual. Later images are fixed.

## Recovery

If the box does not come up (boot loop, bad image), the bootloader still
works as long as the boot-stop flag is set:

1. Press ESC at the bootloader pause to get `<RealTek>`.
2. TFTP the raw `initramfs-kernel.bin` and run `J 80a00000` (step 2 above).
3. From that RAM-booted OpenWrt, write a good bank image with `sysupgrade -n`,
   or with `snand` directly (see [docs/PORTING_NOTES.md](docs/PORTING_NOTES.md), "Persistent settings and
   flashing from OpenWrt").

## Building

See [BUILD.md](BUILD.md). In short: `build/build.sh` clones OpenWrt and the
openwrt-ts7022 rtl819x target at pinned commits, applies this port and builds
both files.

## Layout

| Path | What |
|------|------|
| `build/` | Build script, pinned versions, target patch, kernel config, Dockerfile |
| `rtl8370b/` | `kmod-switch-rtl8370b`, the RTL8370MB swconfig driver |
| `snand.c` | Raw SPI-NAND tool, used by `sysupgrade` to check what it wrote |
| `mcu/` | `jrdu-mcu`, the power/PoE MCU tool, and its init script |
| `luci-jrdu-mcu/` | LuCI Power / PoE page |
| `luci-jrdu-switch/` | LuCI Switch features page |
| `upgrade/` | sysupgrade support (`jrdu4311.sh`) |
| `jrdu-persist` | Persistent settings and packages on UBIFS |
| `build/files/` | First-boot defaults and `jrdu-info` (factory MAC, boot counter) |
| `rtl8370init.c`, `rtlsmi.c` | Userspace switch init (fallback) and SMI register tool |
| `mkcvimg.py` | Wraps the kernel as a `cr6c` bank image |
| `tools/` | Serial console and bootloader helpers used during bring-up (`console.py`, `uart_*.py`, `tftp_put.py`, `bl.py`, `flashboot.py`), the no-serial `install-from-stock.sh`, and the Windows `install.bat` / `install.ps1` wrapper |
| `rtl819x-wdt/` | `kmod-rtl819x-wdt`, the hardware watchdog module |
| `docs/PORTING_NOTES.md` | Full bring-up log: registers, protocols, test results |
| `docs/switch-dumps/` | RTL8370B register dumps from the bring-up |

## Credits

- [darsaliq00](https://github.com/darsaliq00): this port — reverse
  engineering, drivers, flashing and documentation.
- [rastral-null/openwrt-ts7022](https://github.com/rastral-null/openwrt-ts7022):
  the OpenWrt 6.18 rtl819x target (RTL8197F Ethernet, switch and image code)
  this port builds on.
- The RTL8367C switch SDK that OpenWrt carries in its mediatek target.
- [Mayur](https://github.com/Mayur-U), for providing the build server.
- Claude (Anthropic's AI assistant) helped build this port — reverse
  engineering, driver code and documentation.

## License

The code in this repository is GPL-2.0-only (see [LICENSE](LICENSE)), as are
OpenWrt and the Linux kernel it builds on. A file whose header names another
license follows its header: the two kernel modules are GPL-2.0-or-later.
