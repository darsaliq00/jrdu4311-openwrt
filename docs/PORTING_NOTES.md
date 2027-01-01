# JRDU4311 (Comtrend/Jio RMDU) - OpenWRT Porting Spec

> Bring-up log, written as the work happened. Paths such as `openwrt-port/X` refer to `X` in this repository (helper scripts are now in `tools/`); `~/owrt618/openwrt` is the OpenWrt build tree that `build/build.sh` now recreates. The `owrt_bank2*.img` files named here were test images and are not part of the repository.

## SoC / board
- SoC: RTL8197F, MIPS 24Kc V8.5, ~400 MHz (BogoMIPS 666), isa mips32r2, mips16 ASE
- Machine string: "Unknown" (no board profile in stock)
- Switch: RTL8370B external gigabit ASIC, Realtek "Switch v1.4 API" (rtl8367/8370 SDK). igmp snooping active in stock.
- Console: ttyS0, 38400 8N1

## Flash: SPI NAND (Macronix MX35LF1GE4AB, 128 MiB), erase 0x20000 (128 KB)
- Stock rootfs = YAFFS2, flags "tags-ecc-off,inband-tags" (controller ECC, inband tags)
- cmdline: console=ttyS0,38400 root=/dev/mtdblock3

### MTD partition map (A/B dual-image)
| mtd | size      | name       | role                 |
|-----|-----------|------------|----------------------|
| 0   | 0x500000  | boot       | bootloader (slot A)  |
| 1   | 0x300000  | setting    | config A             |
| 2   | 0x600000  | linux      | kernel A             |
| 3   | 0x1a00000 | rootfs     | rootfs A (ACTIVE)    |
| 4   | 0x500000  | boot2      | bootloader (slot B)  |
| 5   | 0x300000  | setting2   | config B             |
| 6   | 0x600000  | linux2     | kernel B             |
| 7   | 0x1a00000 | rootfs2    | rootfs B             |
| 8   | 0x800000  | data       | /hw_setting etc.     |
| 9   | 0x100000  | CFG        | config               |
| 10  | 0x1000000 | fw-backup  | firmware backup      |
| 11  | 0x100000  | MP_DATA    | MAC / calibration    |

## Strategy
- Stock kernel = Linux 3.10.90 (Realtek MSDK-4.4.7, gcc 4.4.7), built 2024-07-15.
- Base fork: ggbruno/openwrt branch Realtek @ 8a0ccb9 (RTL8197F target).
- SAFETY: flash OpenWRT into SLOT B (mtd6 linux2 + mtd7 rootfs2); keep slot A as recovery; rely on bootloader A/B fallback. Verify bootloader fallback before trusting.
- Mgmt IP (stock): 192.168.33.1

## Open unknowns to resolve
1. Does ggbruno fork have NAND MTD driver for RTL8197F? Stock uses NAND; most RTL8197F OpenWRT ports are NOR-only -- CRITICAL blocker.
2. RTL8370B switch driver present in fork (swconfig/DSA)?
3. Bootloader: type + does it honor A/B? Read boot env at bootloader prompt over UART.
4. Kernel version in fork target (3.10 rtkmipsel vs 4.14 realtek).

## RAM-boot milestone (2026-12-03)
- RAM: 64 MiB. Bootloader: Realtek SDK v3.4.14b, prompt `<RealTek>`, stock kernel at 0x80a00000.
- ESC break is gated by bootinfo flag: `boot-cfg set_bootrstop 1` (stock Linux) makes bootloader pause; ESC then gives prompt, Enter continues normal boot. Undo: `boot-cfg set_bootrstop 0`.
- Prompt commands seen: `IPCONFIG [ip]` (default 192.168.1.6, RAM-only change), `LOADADDR` (TFTP load 0xa0a00000), `J <hex>`. `HELP` output resets the ESP32 bridge.
- Bootloader is a TFTP server: PUT image, prints `Success!`, unsigned raw image is NOT flashed. Then `J 80a00000`.
- DTS must include RTL8197FVG.dtsi (ns16550a UART); generic RTL8197F.dtsi (dw-apb-uart) hangs at console handover.
- Kernel cmdline comes from DTB bootargs (CONFIG_MIPS_CMDLINE_FROM_DTB).
- Result: OpenWrt 4.14.187 initramfs boots to root shell over UART. No MTD (no NAND driver), no ethernet driver yet.
- Pyserial: open COM5 with dtr=False, rts=False or the ESP32 resets.

## OpenWrt 6.18 bring-up (2026-12-03, evening)
- Tree: ~/owrt618/openwrt = openwrt master 82e2e4f + rastral-null/openwrt-ts7022 overlay (target rtl819x).
  Device comtrend_jrdu4311 (dts/rtl8197f_comtrend_jrdu4311.dts), initramfs without cvimg header.
  Build: docker image owrt618-build (ubuntu 24.04), -j8; needs WSL memory=12GB (see ~/.wslconfig).
- RAM boot works; rtl819x-eth probes (18010000.ethernet, irq 4), TX reaches the PC (PC learns the MAC).
- RX to CPU fails. Facts gathered live:
  - Driver forces P0GMIICR (0xBB80414C) = 0x02037D57 (bit 25 = strip RTL8367 CPU tag on RX);
    bootloader value is 0x00037D57. Reverting live did not fix RX.
  - Driver sets port 0 as tagged trunk: PVID 8 (WAN), LAN = VLAN 9 tagged. That layout assumes the
    rtl8367b switch driver tags LAN=9/WAN=8 on the external switch. Setting PVCR0 to 0x00090009 live
    did not fix RX.
  - Switch L2 "to CPU" entry used a different, locally administered MAC from eth0's random MAC; aligning
    the MAC did not fix RX.
  - PC's MAC IS learned in the internal switch L2 table, so frames reach internal port 0 but are not
    forwarded to the CPU port. Most likely the RTL8370B (left as the bootloader configured it) sends
    frames with a VLAN tag that the internal VLAN table does not contain.
- Next: drive the RTL8370B ourselves with the rtl8367b driver (needs its SMI SCK/SDA GPIOs and reset
  GPIO 29 from the stock kernel), so tagging matches the driver's VLAN 8/9 design.
- devmem: switch core physical base is 0x1B800000 (KSEG1 0xBB800000).

## 2026-12-03: Ethernet RX fixed (6.18)

- RTL8370B SMI pins (from stock kernel smi_SCK/smi_SDA, encoding group<<8|bit):
  SCK = GPIO H0 (line 56, gpio1 24), SDA = GPIO G7 (line 55, gpio1 23), reset = line 29 (D5).
- RTL8370B reads chip_num 0x6368, chip_ver 0x0010. CPU port = port 9 (0x1219 = 0x0200),
  ext RGMII forced 1G (0x13c3 = 0x0001, 0x13c4 = 0x1076, 0x13c5 = 0x0008), CPU tag insert = none.
- Tool: rtlsmi (userspace GPIO bit-bang over /dev/mem), source in ~/owrt618/tools/rtlsmi.c.
- Bootloader `DW bb804000` dump vs kernel devmem dump: only PVIDs differed after fixing P0GMIICR.
  Working values: P0GMIICR (0xBB80414C) = 0x00037D50 (ts7022 driver forces 0x02037D57),
  PVID 8 on ports 0-5, PVID 1 on CPU port 8. Frames then reach plain eth0 untagged.
- Driver patch: rtl819x_jrdu4311_fixup() in rtl819x_eth.c, called after switch setup and
  after router mode off. Network default via files/etc/uci-defaults/99-jrdu4311-network
  (br-lan on eth0, 192.168.33.10/24, no wan).
- Verified live: PC ping 192.168.33.10 0% loss. OpenWrt -> PC ping blocked by Windows firewall only.

## 2026-12-03: SPI-NAND read works (6.18)

- Stock driver (rtknflash / __spi_nand_pio_cmd) talks to a controller at 0xB801A400:
  CS 0x04, write cmd 0x08, read data 0x10, write data 0x14, status 0x40 (bit 3 busy).
  Same layout as the RTL930x SPI-NAND controller, mainline drivers/spi/spi-realtek-rtl-snand.c.
- Changes: compatible "realtek,rtl8197f-snand"; PIO data byte order fixed for little-endian
  (controller is MSB-first); IRQ optional; PIO only when no IRQ (DMA completion never set
  SNAFDIR on 8197F, every DMA op timed out with -145). Kconfig patch
  950-spi-realtek-snand-allow-rtl819x.patch (depends SOC_RTL8197F, select REGMAP_MMIO).
- DTS: spi@1801a400, flash@0 spi-nand at 25 MHz single-bit, one read-only partition "nand-all".
- Result: MX35LF1GE4AB detected (128 MiB, 2048+64), page 0 reads "toob" bootloader header.
  PIO read speed about 0.8 MB/s (1 MiB in 1.31 s), no transfer errors.
- Not done: stock layout uses Realtek's own bad-block remap (v2r table, RBA 5%), so stock
  partition offsets are logical. Must decode that before any write or slot-B install.
  (Done 2026-12-28, see "Flash safety review" at the end.)

## Flash boot from bank 2: RTL8370B bring-up (2026-12-03, paused)

- OpenWrt (owrt618e as cvimg) is written to linux2 and bootbank = 1, so the box boots OpenWrt from flash. It has no network on a flash boot.
- On a flash boot the bootloader holds the RTL8370B in reset ("RT8370 RST PIN is pulled low here") and only runs "RT8370 init" when it drops to the <RealTek> prompt.
- The reset line is GPIO H5 (EFGH bank, bit 29 of DAT 0x18003528, line 61). Setting it high makes the chip answer on SMI (chip_num 0x6368).
- After the reset is released, the ext port 9 writes (0x13c3=1, 0x13c4=0x1076, 0x13c5=8, 0x1219=0x200, 0x121a=0x48d) are not enough: eth0 still receives nothing.
- Dumps of all non-zero registers 0x0000-0x3fff: sw_cold.txt, sw_warm.txt, sw_cold2.txt (after replay); diff in sw_diff.txt; replay list in replay.txt.
- After replaying the 69 differing values, about 60 registers still differ. Several of them did not take: 13c4 reads 0x0066, not 0x1076, and the 0x1dxx block (SerDes/ext interface) differs too.
- The 8370B needs the vendor init sequence: PHY/SerDes patches through indirect access (0x1f00-0x1f03). A plain register replay cannot reproduce that.
- Next step: port the RTL8367C/8370B SDK init (rtk_switch_init plus the ext port 9 RGMII setup) as a kernel driver or a userspace tool. Alternatively, capture the bootloader's SMI write sequence.
- The boot counter climbs on each flash boot (bootcnt=3 now, bootmaxcnt 10) because nothing resets it under OpenWrt. Expect fallback to stock bank 1 after about 10 boots.

## Flash boot networking fixed (2026-12-03)

- `rtl8370init` (source: openwrt-port/rtl8370init.c) runs the Realtek RTL8367C-family SDK on top of a userspace GPIO bit-banged SMI bus. It does four things in order:
  - releases the switch reset (GPIO H5)
  - calls `rtk_switch_init()`, which applies the 8370B PHY patches
  - forces EXT_PORT1 (physical port 9, registers 0x13c3/0x13c4/0x13c5) to RGMII 1000/full, with TX delay 1 and RX delay 0
  - writes CPU mask 0x1219 = 0x0200 and 0x121a = 0x048d
- The SDK source is the copy in `target/linux/mediatek/files/drivers/net/phy/rtk/rtl8367c`. It is built with every SDK file except `smi.c`, `i2c.c`, `rtl8367c_asicdrv_i2c.c` and `rtk_hal.c`.
- Gotcha: chip ID register 0x1300 reads 0 unless magic 0x0249 is first written to 0x13c2. The SCK/SDA pins must also be switched to GPIO in the PEFGH CNR register first.
- `/etc/init.d/rtl8370init` (START=15) runs the tool at boot, before the network starts.
- Writing bank 2 does not need stock. From the `<RealTek>` prompt:
  1. `AUTOBURN 0`, `LOADADDR 81000000`, `IPCONFIG 192.168.33.6`
  2. TFTP the cr6c image
  3. `NANDBE 3000000 600000`
  4. `NANDW 3000000 81000000 <len rounded up to 0x800>`
  5. `NANDR` the area back and `CMP` it against the TFTP'd copy
- Verified with a real power cycle: OpenWrt boots from bank 2 and answers ping on 192.168.33.10.
- Still open:
  - bootcnt rises on every OpenWrt boot (max 10)
  - no persistent overlay (initramfs only)
  - the boot-stop flag is still set

## Boot counter (2026-12-03)

- Boot config lives in NAND page 0x5800000. It is the only used page in its 128 KiB block, and the record starts with the magic "hwbt" (stock byte order).
- Bytes 8-10 are bootbank, bootmaxcnt (0x0a) and bootcnt. No checksum covers them: a bootcnt change alters only that byte.
- Observed across OpenWrt boots: bootcnt ran 4, 5 ... 9. On the next boot it went back to 1, and the word at offset 0x44 went from 1 to 2.
- The bootloader kept booting bank 2 (OpenWrt) and did not fall back to stock.
- Open question: what the 0x44 field means, and whether a later rollover behaves differently.

## WARNING: stock kernel in bank 1 was overwritten (found 2026-12-03)

- Reading NAND with a userspace PIO tool (openwrt-port/snand.c, correct byte order) shows the OpenWrt cr6c image in BOTH 0x800000 (linux, bank 1) and 0x3000000 (linux2, bank 2). Their md5 matches owrt_bank2f.img.
- Cause: TFTPing the cr6c image to the bootloader. It auto-burned the image to bank 1, even though `AUTOBURN 0` and `LOADADDR 81000000` had been set in that session. Never send a cr6c image to this bootloader.
- Still intact: stock squashfs rootfs at 0xE00000 and 0x3600000, the bootloader, the boot config (0x5800000), and the data areas.
- No copy of the stock bank-1 kernel survives on the PC: the earlier dump k1.bin was in a scratch directory that was cleared.
- To restore stock, a stock kernel image is needed, from another JRDU4311 unit (dump 0x800000, about 1.7 MB) or from a Jio/Comtrend firmware file.
- The intact stock rootfs (both banks) is firmware JRDU4301_R1.0.13, Realtek SDK v3.4.14, built Mon Jul 15 2024, kernel 3.10.90, squashfs with xz. It has no loadable kernel modules (lib/modules holds only modules.builtin and modules.order), so the replacement kernel should come from R1.0.13 to be safe. A donor can dump it from stock with `cat /dev/mtd2` (partition "linux"); that partition holds no per-unit data, unlike setting, data, CFG and MP_DATA.

## Persistent settings and flashing from OpenWrt (2026-12-04)

- Flashing without serial: `openwrt-port/snand.c` drives the SNAFC controller over /dev/mem in PIO mode.
  - Byte order: the 32-bit data register value is stored little-endian, which matches what the bootloader and stock write. The in-kernel driver's view is word-swapped.
  - ECC: the bootloader and stock use the chip's on-die ECC (feature B0 bit 4). Their pages read back with ECC status 0 when it is on. Set `snand setfeat 0xb0 0x10` before erase/write, and restore 0x00 afterwards (the state the kernel left).
  - Bank 2 write sequence:
    ```
    snand setfeat 0xb0 0x10
    snand erase 0x3000000 0x600000
    snand write 0x3000000 img
    snand read 0x3000000 <len> | md5sum    # compare
    snand setfeat 0xb0 0x00
    ```
  - Update 2026-12-28: use `snand eccon` instead of `setfeat 0xb0 0x10`, which also clears the other bits of that register, and skip the last `setfeat 0xb0 0x00` on a kernel that has UBI on /persist. The kernel caches this register and only writes it when its cached value changes, so clearing the bit behind its back can leave /persist running without ECC.
- Bank layout now:
  - bank 1 (0x800000): the earlier OpenWrt build, kept as a fallback (openwrt-port/owrt_bank1_fallback.img)
  - bank 2 (0x3000000): the current build with persistence (openwrt-port/owrt_bank2h.img)
- Persistence:
  - DTS partition "persist" at 0x4000000, 16 MiB (mtd1). This was erased space inside the stock rootfs2 area.
  - Kernel has MTD_UBI and UBIFS built in; busybox provides ubiattach, ubidetach and ubimkvol (ubi-utils needs NAND_SUPPORT, which this target lacks).
  - `/etc/init.d/jrdu-persist` (S05) attaches UBI, creates the volume "data" on first use, mounts it at /persist, and overlays /etc and /root on it. Its messages go to dmesg ("persist:").
  - Busybox ubiattach needs `/dev/ubi_ctrl` as its last argument.
  - Verified: a uci hostname change and files in /root survive reboot, and the dropbear host key now stays the same.
- Caveat: upper-layer files in /persist/etc shadow the same files in a newer image. That includes /etc/rc.d links, and the uci-defaults scripts already run (recorded as deletions). If a new image needs fresh defaults, remove the matching files under /persist/etc or wipe the volume (`ubirmvol`, or `mtd erase persist` with UBI detached).

## LuCI (2026-12-04)

- Installed the luci and packages feeds in the build tree (`./scripts/feeds update luci packages`, `./scripts/feeds install luci-light luci-theme-bootstrap`) and enabled CONFIG_PACKAGE_luci-light.
- The image is 4,978,050 bytes with its cr6c header, which fits the 6 MiB bank (0x600000). It is written to bank 2 with snand: openwrt-port/owrt_bank2i.img, md5 56879f54eba75969dcbde61b0ad3c2ab.
- uhttpd and rpcd run, and LuCI answers at http://192.168.33.10/cgi-bin/luci/. Settings made in LuCI land in /etc, so they persist through the overlay.
- Root had no password at first; a password was set on 2026-12-04, so SSH and LuCI now ask for it.

## ESP32 serial bridge (2026-12-04)

- The bridge on COM5 (CP210x) works in both directions at 38400: text echoed to /dev/ttyS0 on the switch reaches the PC, and commands typed from the PC run on the switch.
- The ESP32 board has the usual auto-reset wiring (RTS to EN, DTR to GPIO0). Opening COM5 with DTR and RTS asserted, which is pyserial's default, resets the ESP32: the ROM banner appears at 115200 and shows up as a burst of 0xFF bytes at 38400. Anything sent during the restart is lost. A badly timed DTR/RTS pair can leave the ESP32 in download mode, where the bridge firmware never runs; that matches the earlier "dead console" episodes.
- The OpenWrt console starts inactive ("Please press Enter to activate this console"). The first Enter only wakes it, so the first characters of a command sent straight after opening the port are dropped.
- openwrt-port/console.py handles both: it opens the port with DTR and RTS released, waits 1.5 s and drains the noise, sends a lone CR to wake the console, then sends the command. `--reset` pulses RTS alone (EN low, GPIO0 high) for a clean bridge restart into normal mode. Usage: `python console.py "<command>" [seconds]`. Five back-to-back runs, including one with `--reset`, all worked.
- If the bridge goes silent again, run `python console.py --reset`; if that does not help, press EN on the ESP32 board or replug its USB.

## RTL8370B swconfig driver (2026-12-04)

- New kernel package `kmod-switch-rtl8370b` (build tree: package/kernel/rtl8370b; source: openwrt-port/rtl8370b). It builds the Realtek RTL8367C SDK copied at build time from target/linux/mediatek/files/drivers/net/phy/rtk/rtl8367c, minus smi.c, i2c.c, rtl8367c_asicdrv_i2c.c and rtk_hal.c. The SDK needs `-I$(srctree)/include/linux` for its `<string.h>`.
- SMI is bit-banged through gpiolib: a GPIO lookup table on chip "1800351c.gpio-controller" gives SCK = line 24, SDA = line 23, reset = line 29. The module only registers on `comtrend,jrdu4311` and creates its own platform device, so no DTS change was needed. It autoloads at boot (modules-boot.d, priority 30).
- Probe: release and pulse the reset (100 ms low, 1 s wait), check chip ID 0x6368 (after the 0x13c2 = 0x0249 magic), run rtk_switch_init, force EXT_PORT1 (port 9) to RGMII 1000/full with TX delay 1 and RX delay 0, enable the PHYs, write 0x1219/0x121a, then rtk_vlan_init. Module parameter `init=0` attaches to a switch that is already running, without a reset.
- swconfig layout: switch0 "rtl8370b", ports 0-7 are the UTP ports, 8 is EXT_PORT0 (not wired), 9 is the CPU. VLAN membership and PVIDs go straight to the chip. `reset` clears only the VLAN table (rtk_vlan_reset + rtk_vlan_init), not the chip. `apply` turns ingress filtering on for all ports when enable_vlan is 1. Link state comes from rtk_port_macStatus_get, plus a `mib` port attribute. LuCI's getSwconfigFeatures and getSwconfigPortState both answer.
- GPIO gotcha: the generic GPIO driver keeps shadow copies of DIR and DAT and writes whole words back. The userspace rtl8370init changed the reset line through /dev/mem, so the shadow still said "reset low, input". The first SCK change then put the switch back into reset (network down, chip ID read 0xffff; recovered over serial). The driver now claims the reset line first, as a high output.
- Tagged VLANs on the CPU port: the RTL8197F internal switch drops tagged frames whose VID is not in its own VLAN table. Proven live with VLAN 2: a devmem-written row (port 0 + CPU, both tagged) let eth0.2 receive 111 frames and send 22; 14 of 14 pings went through. rtl819x_eth.c now exports `rtl819x_intsw_cpu_vlan(vid, tagged)` (patch: openwrt-port/rtl819x_eth-cpu-vlan-hook.patch). The switch driver calls it, through symbol_get, for every VLAN where port 9 is tagged. VLAN 8 is left alone (already port 0 + CPU tagged, PVID of untagged frames). VLAN 9 only has its CPU untag bit flipped, because all transmitted frames use it.
- Board defaults:
  - board.d/02_network now has a JRDU4311 branch: ports 0-7 as LAN 1-8 and `9u@eth0`, so the CPU is untagged in VLAN 1 and LAN stays on plain eth0.
  - uci-defaults/98-jrdu4311-switch rebuilds board.json and the swconfig sections on installs that still carry the old TS-7022 layout.
  - /etc/init.d/rtl8370init is now only a fallback: it runs when the driver has not bound the switch.
- Tested live on the running box without flashing:
  - attach mode
  - `swconfig dev switch0 load network` in 0.15 s
  - full driver init (reset + SDK init) in 2.3 s, with 2 lost pings
  - LuCI RPC port state
- Image: openwrt-port/owrt_bank2j.img, 5,024,322 bytes, md5 6a332253ec09eba6a0e6845f007979c2. Written to bank 2 with snand on 2026-12-04. The readback md5 matches, and bank 1 still reads 731074447e49ba292eb9a44a3e676d12.
- After a reboot (bootbank = 1, bootcnt = 7):
  - the driver initialised the switch 4.8 s into the kernel
  - 98-jrdu4311-switch ran, and rtl8370init skipped itself
  - switch0 came up with VLAN 1 = ports 0-7 + 9 untagged; the persist overlay mounted, LuCI's Network > Switch page loads, and the PC links on port 0 at 1000/full
- Tagged CPU VLAN tested through the driver on the new kernel. With `vlan 2 ports "0 9t"` the hook wrote the internal row 0x00000101, and eth0.2 counted rx 125 / tx 110. `load network` cleared the row again.
- Pings to an eth0.2 address that is in no firewall zone come back as ICMP port unreachable from fw4. Put new VLAN interfaces into a zone.
- Front panel, confirmed by plugging in cables: front port 1 = switch port 0 (PC, 1000/full) and front port 2 = switch port 1 (home router, came up at 100/full). This matches the labels (switch port N = LAN N+1). A port walk on 2026-12-04 also confirmed front port 3 = switch port 2, front port 4 = switch port 3, front port 5 = switch port 4 and front port 6 = switch port 5 (router at 100/full each time). Front port 7 = switch port 6 was confirmed later the same day (router at 100/full, after the PoE injector was moved off it). The injector shows no link on any port, so it has no data side. On this unit PoE input on front port 6 does not power the box, although data on front port 6 works; the other PoE inputs tried do power it. Front port 6's PD circuit is probably faulty. Front port 8 (blue) = switch port 7 was confirmed too (router at 100/full; the router is not a PoE device and was unaffected). All eight front ports now pass data.
- PoE (from the README): front ports 1-7 (yellow) are diode-isolated PoE inputs (48-56 V), so any of them can power the box and still carry data. Front port 8 (blue) is the only PoE output. The README calls it an 802.3af/at active PSE (MSP430 + eFuse), about 15-18 W with the stock 30 W injector, safe for non-PoE clients; testing found no software control for it (see the Power/PoE MCU section). Never plug 24 V passive PoE gear into it. Under OpenWrt a PoE camera on port 8 is powered (tested 2026-12-04).
- Watching links: `swconfig dev switch0 show` takes about 35 s over the bit-banged SMI, because it reads every MIB counter. Use `swconfig dev switch0 port N get link` per port instead, which is fast.
- Before the box joined the home LAN, its DHCP server and IPv6 RA were turned off (`dhcp.lan.ignore=1`, `ra` and `dhcpv6` disabled, saved in /etc). Otherwise dnsmasq would have handed out 192.168.33.x leases next to the router's DHCP.

## Port mirroring (2026-12-04)

- The rtl8370b driver now has the standard swconfig mirror attributes: `enable_mirror_rx`, `enable_mirror_tx`, `mirror_source_port` and `mirror_monitor_port` (swconfig port numbers, so front port N is N-1). They only store the wanted state; `apply` (or a network reload) writes it through `rtk_mirror_portBased_set`. If source and monitor are the same port, mirroring stays off and the driver logs a warning. `reset_switch` turns mirroring off, so it is set again from uci on every reload. LuCI's switch page shows the mirror options because the attributes exist.
- Persistent setup, in /etc/config/network on the `config switch` section: `option enable_mirror_rx '1'`, `option enable_mirror_tx '1'`, `option mirror_source_port '7'`, `option mirror_monitor_port '0'`. Live: `swconfig dev switch0 set enable_mirror_rx 1; ...; swconfig dev switch0 set apply`.
- Tested live by loading the new module with insmod (init=0) and measuring MIB counters while the box sent 300 ICMPv6 pings of 1400 bytes to the router on switch port 7. The test value was port 7 ifInOctets minus port 0 ifOutOctets: the PC's own traffic shows up on both sides, so only the ping replies (which go to the CPU) remain. Mirroring off: about 429 KiB, every time. RX mirroring of port 7 to port 0 on: 0 KiB, and with the line quiet port 0 sent 451 KiB against 12 KiB with mirroring off. No errors in dmesg.
- Flashed: openwrt-port/owrt_bank2k.img (5,024,002 bytes, md5 c524bca888870e9c0056a1cc2aba2eca, same rtl8370b.ko md5 912544aa... as the live test) was written to bank 2 with snand on 2026-12-04. Readback md5 matches; bank 1 still reads 731074447e49ba292eb9a44a3e676d12. The files reached the box by the user running `scp -O` with their own password to a temporary second address (192.168.1.250 on br-lan, removed afterwards); dropbear only speaks the legacy scp protocol, hence `-O`.
- Getting files onto the box without SSH: busybox has no base64, uudecode or xxd, and the box is not on the PC's subnet. Sending the gzipped file as `printf '\ooo...' >> file` lines over the serial console works (60 bytes per line; longer lines overflow the shell's line editor). 83 KB took 4 minutes; check the md5 afterwards.
- Building: always run the OpenWrt make inside the owrt618-build Docker container. A make run straight in WSL as root left root-owned host package directories (lua, apk) that the container's builder user then could not overwrite; `chown -R 1000:1000` on them fixed it.

## Management address on the home LAN (2026-12-04)

- network.lan now has two addresses: 192.168.1.250/24 (home LAN, checked free beforehand) and 192.168.33.10/24 kept as a fallback, plus gateway and DNS 192.168.1.1. Saved in /etc, so it persists. LuCI answers at http://192.168.1.250 from the PC. The DHCP server on lan stays off.
- From the box, the router (192.168.1.1) and DNS work, but the internet does not: pings to 8.8.8.8 and 1.1.1.1 get no reply, traceroute stops after the router, and an HTTP fetch to 1.1.1.1 fails with "Operation not permitted". The PC on the same LAN reaches the internet, and the box's own firewall output chain accepts everything, so the router is probably refusing to forward for an address it did not lease (some ISP routers only NAT DHCP clients). Not needed for switching; it only matters for installing packages from the box.

## More switch features (2026-12-04)

The rtl8370b driver gained five more features, all off by default and applied on `swconfig dev switch0 set apply` or a network reload (reset_switch turns them all off first, then uci sets them again):

- IGMP/MLD snooping: global `enable_igmp_snooping`. Calls `rtk_igmp_init` once, then `rtk_igmp_state_set`.
- Loop detection: global `enable_loop_detect` turns on Realtek RLDP (periodic, magic 00:e0:4c:83:70:0b) and RLDP transmit on the front ports. Per-port `loop` reads 1 while a port is looping. Not yet tested with a real loop (connect two empty ports with one cable to try it).
- Turning a port off: per-port `disable` (front ports only). The PHY is only touched when the state changes, because re-enabling restarts autonegotiation; the link came back about 13 s after `disable 0`.
- Rate limits: per-port `igr_rate` and `egr_rate` in kbit/s, steps of 8, 0 = no limit (written as the chip maximum, 1048568). The chip's IFG and flow-control modes are kept. Tested: 64 kbit/s egress on port 7 cut 1400-byte pings to the router to 46/100 replies, against 100/100 without the limit.
- Link aggregation: globals `trunk0` and `trunk1`, each a list of ports such as "2 3". The RTL8370B has three trunk groups and ties each to four ports: group 0 to switch ports 0-3, group 1 to 4-7, group 2 to the RGMII ports, so only two are offered. Asking for group 3 fails in the SDK. Member ports need the same VLAN setup.
- LuCI only shows its known attributes (VLANs, mirroring). Set the rest in /etc/config/network: globals on the `config switch` section, per-port ones in a `config switch_port` section with `option device 'switch0'` and `option port 'N'`.
- Image: openwrt-port/owrt_bank2m.img, 5,025,378 bytes, md5 f150c8cfc6ad67ddcd3a16abf2a145d8, rtl8370b.ko md5 0641887a3063fb24bcc425e57d25098e. Written to bank 2 on 2026-12-04; readback matches, bank 1 unchanged. After a power cycle: the new module loaded, all 12 attributes present, both LAN addresses kept, no feature errors in dmesg.

## Front status LED (2026-12-04, partly mapped)

- Stock drove a red/green status LED through /proc/comtrend/LED_R and LED_G, provided by Comtrend's kernel module (lost with the stock kernel). Tools that use it: ledtest, ctBlink, ctEthBlink, warmtest.
- Red = GPIO bank E-H (gpiochip1 "1800351c.gpio-controller") line 9, active high: data bit 9 set lights red, clear is dark. The bootloader leaves the pin as an output in peripheral mode (CNR bit 9 set) with the bit set, which is why the LED is red after boot. To drive it as GPIO, clear CNR bit 9 (0x1800351C) and set/clear bit 9 of the data register 0x18003528.
- Line 8 is also an output after boot, but neither level changed the LED with red off. Line 26 (an output, driven low) did not light green with red off either.
- Do not toggle lines 22 and 25: the stock `mcu` tool uses them as NRST and BSL of the MSP430 PoE controller. Lines 23, 24 and 29 are the RTL8370B SMI and reset.
- Green is still unknown. Candidates: the remaining bank E-H pins in peripheral mode, or an RTL8370B LED pin (the SDK can force switch LEDs on or off).

## Persistent root and local package feed (2026-12-04)

- Image owrt_bank2n.img (md5 a27297fcc3b4dbe11119d94232f95ba9) is in bank 2. It adds openssh-sftp-server, luci-ssl (HTTPS on 443), and a fuller BusyBox (base64, xxd, od, diff, patch, wget, telnet, i2c tools, watch, pkill, lsof and more).
- `/etc/init.d/jrdu-persist` (START=05) now overlays /etc, /root, /bin, /sbin, /lib, /usr and /www from the UBIFS persist volume, so packages installed with `apk add` survive a reboot. This was verified: tcpdump, nano, htop, iperf3 and ethtool were still there after a reboot.
- When a different image boots, the package overlays (bin, sbin, lib, usr, www) are cleared, because older packages and kmods may not match. /etc and /root are kept, and `/etc/apk/world` still lists the installed packages.
- Factory reset: `/etc/init.d/jrdu-persist reset`, then reboot. Space check: `/etc/init.d/jrdu-persist status`.
- Persist is 16 MiB (about 9.7 MiB usable as UBIFS). Only about 6 MiB more is free below it (0x3A20000-0x4000000; rootfs2's stock squashfs ends near 0x3A00000), so it was not grown.
- Local feed: the build's bin/packages and target packages are copied to a `feed/` folder on the PC and served with `python -m http.server 8088 --directory feed`. The box uses /etc/apk/repositories.d/customfeeds.list pointing at http://<PC>:8088/{target,base,packages,luci}/packages.adb, and the snapshot lines in distfeeds.list are commented out. Packages are signed with the build key, which the image already trusts.
- Failed to build and not in the feed: i2c-tools (needs python3), glib2, bluez.

## Port LEDs (2026-12-04)

- The port LEDs are driven by the RTL8370B parallel LED pins, but those pins are disabled at boot (PARA_LED_IO_EN1/2, registers 0x1b24/0x1b25, read 0). Enabling them (0xffff/0x00ff) made the forced LED modes visible, but it also broke CPU-to-switch traffic, so some of those pins are shared with the RGMII link to the CPU. They are left disabled.
- Forced "on" also needs the polarity registers 0x1b0e/0x1b0f cleared (stock 0x7777/0x7407), while normal link indication seems to need the stock values.
- Next step: find which bits of 0x1b24/0x1b25 are safe to enable (one LED group at a time) before enabling the `led` port attribute for real.
- The driver now has a `led` port attribute (0 normal, 1 blink, 2 off, 3 on) and debug `reg_addr`/`reg_val` attributes for raw switch register access.

## Donor dump and own-unit backup (2026-12-04)

- A full 128 MiB dump of another JRDU4311 on stock R1.0.8 was supplied. It was stored with every 32-bit word byte-swapped. The fixed copy is backups/donor_R1.0.8/donor_full_swapped_fixed.bin (git-ignored; it contains the donor's MP_DATA, so do not share it).
- Its stock kernel (Linux 3.10.90, built 2024-01-10, 1,730,580 bytes with the cr6c header) is backups/donor_R1.0.8/linux_R1.0.8_kernel.img. The matching R1.0.8 rootfs is in the same dump, so bank 1 can be restored to complete stock R1.0.8.
- The stock kernel has EfuseContrlEnable/EfuseContrlDisable and mcu_* code built in (not a module). This is where the PoE-out control protocol can be read from.
- The donor's MCU firmware (etc/ti_load) is identical to ours: a TI MSP430, not an STM part.
- Own unit fully backed up to backups/own_unit/: c1 (0x0-0xE00000, md5 e178e757...), c2 (0x2800000-0x3000000, d04612a8...), c3 data+CFG (0x5000000-0x5900000, d2bdf0bc...), c4 fw-backup (0x5900000-0x6900000, d3cc6e3c...), c5 MP_DATA (0x6900000-0x6A00000, 0835a9f5...), plus rootfs1/rootfs2.

## Power/PoE MCU (2026-12-04)

The TI MSP430 next to the switch handles PoE input on ports 1–7 and PoE output on
port 8 (through an eFuse). The stock R1.0.8 kernel talks to it over bit-banged
I2C, and the protocol was recovered from that kernel's disassembly.

- Pins are on gpiochip1 (controller 1800351c, sysfs base 544): line 1 SCK,
  line 2 SDA, line 3 INT_MCU (output low), line 4 an input, line 22 NRST,
  line 25 BSL. Pinmux register 0x18000844 must be (x & 0xff0) | 0x11111001,
  or the I2C pins stay in peripheral mode and every reply reads 0.
- This unit answers at 7-bit address 0x48 (stock uses 0x48 on the ES-7226
  variant, otherwise 0x16), and needs about 50 ms between command and read.
- The MCU stays in reset until NRST is released with BSL held low.
  /etc/init.d/jrdu-mcu (START=11) does the stock sequence at every boot and
  sends nothing else, so the eFuse stays at the MCU's default. Never drive BSL
  high: that starts the MCU's bootloader.
- Replies are two bytes, b0 then b1. Voltages, durations and the supply port
  are little-endian (b0 | b1 << 8); the firmware version is "b0.b1"; command
  0xA9 gives reset flags (bit 0 low voltage, bit 1 watchdog, bit 2 not enough
  power for PoE out). Celsius (0xAC) puts whole degrees in b1 with bit 7 as
  the sign, but it reads 7–8 °C indoors, so it is not trusted yet.
- /usr/sbin/jrdu-mcu status reads everything. eFuse enable/disable (0xB9/0xBA)
  and cold boot (0x81) need -f. With PoE in on front port 7, p6_mv reads
  52.1 V and cur_supply_port reads 6; unused ports float near 1.85 V.
- eFuse commands, from the stock kernel's proc write handler (0x801ee6e8 in
  the R1.0.8 vmlinux): the /proc ids 0xB9/0xBA are not MCU commands.
  EfuseContrlEnable sends 0x89 followed by a data byte in the same I2C write
  (stock writes 0xFF); EfuseContrlDisable sends 0x8A. The MCU answers 89 01 /
  8A 01. Other writes in the same handler: 0x87 + byte (decimal, probably the
  supply change interval), 0x80, 0x81, and 0xAA/0xAB.
- Tested 2026-12-04 with a PoE camera (802.3af) on front port 8: none of these
  switch port 8. 0xB9/0xBA and 0x8A have no visible effect. 0x89 with data
  0x00 or 0x02 cuts power to the whole box: it browns out and reboots, and
  the MCU then reports the low-voltage reset flag and is back at its 0xFF
  default. So the "eFuse" sits in the power input path, and PoE out on port 8
  is always on (passed through in hardware); it has no software switch that we
  know of. The LuCI page lost its PoE buttons for this reason.
- A brownout loses files written to the persist overlay that were not yet
  synced (an upload to /usr/sbin was lost this way); run sync after copying.
- The box's dropbear only offers rsa-sha2-256, so SSH keys must be RSA.
- LuCI shows the readings under Status > Power / PoE (openwrt-port/luci-jrdu-mcu:
  a JS view, its menu entry and an rpcd ACL that allows only
  "/usr/sbin/jrdu-mcu status"). It refreshes every 10 seconds and has no
  PoE buttons.

## Firmware upgrade from LuCI (2026-12-04)

System > Backup / Flash Firmware (and `sysupgrade` on the shell) now write
boot bank 2 directly, so a new image needs no scp, snand commands or serial.

- openwrt-port/upgrade/jrdu4311.sh goes to /lib/upgrade/ in the image, and
  platform.sh.patch.py hooks it into the rtl819x platform.sh (the diff is in
  platform.sh.diff). For board comtrend,jrdu4311 it turns off the fwtool
  metadata requirement and adds /usr/sbin/snand to the stage2 ramdisk.
- The image check is `snand cvcheck`: cr6c magic, start/burn addresses, body
  length, at most 6 MiB, and the bootloader's 16-bit checksum.
- The upgrade erases bank 2 (0x3000000, 6 MiB), writes it with snand, reads
  it back and compares md5, up to three tries. Bank 1 and the bootloader are
  never touched. Each step is appended to /persist/.upgrade.log.
- "Keep settings" leaves the persist partition alone; without it, persist is
  wiped at the next boot. Installed packages are cleared on every new image,
  as before.
- package/base-files/files/lib/upgrade/do_stage2 had lost its execute bit in
  this build tree, so stage2 died with "ash: line 0: /lib/upgrade/do_stage2"
  and the box rebooted without writing anything. It must be mode 755.
- If all three tries fail, stage2 exits and procd reboots the box; after a
  failed erase bank 2 is empty and recovery is over the serial console.
- Tested: owrt_bank2q.img flashed with `sysupgrade -v` and again from LuCI
  (System > Backup / Flash Firmware); both times bank 2 verified on
  the first try, the box rebooted into it with settings kept.

## Hardware watchdog boot loop and recovery (2026-12-04)

- Image t had the rtl819x-wdt driver built in (openwrt-port/rtl819x-wdt). It relied on the watchdog core's kworker to kick the hardware (period 1174 ms). During boot the rtl819x-sw register dump on the console starves that kworker, so the box reset about 7.5 s into every boot.
- After bootcnt reached its maximum (10) the bootloader printed "checksum error switch to backup bank1" and copied 32 MiB from 0x3000000 over 0x800000. Bank 1 then held the same bad image, and the loop continued. The same copy also runs on a boot where bootcnt is at the maximum, so whatever is in bank 2 then ends up in bank 1 as well.
- Recovery: ESC at the boot pause, TFTP the raw (not cr6c) initramfs kernel owrt_raw_u.bin to 192.168.1.6, `J 80a00000`. From that RAM-booted system, owrt_bank2u.img (no watchdog) was written with snand to 0x3000000 and 0x800000; both read back with md5 7757ef98ee678e9c59a47dabe2f0f3b1. A reboot from flash came up, bootcnt went back to 1.
- Before re-enabling a watchdog: kick the hardware from an hrtimer (interrupt context), keep the 30 s userspace deadline in the driver, and test it as a module or behind a boot parameter, never built in and enabled by default first.

## Wi-Fi (checked 2026-12-04)

- The board has no Wi-Fi: no antenna connectors, antenna wires, RF shield cans or RF front-end parts, and no RF traces leaving the SoC (board photos). The stock web UI has no wireless pages; the wlan scripts in the stock rootfs are generic Realtek SDK leftovers. OpenWrt shows no wlan or PCI device.
- Do not read the SoC's WLAN register block (0x18640000) with devmem: it is unclocked and the read stalls the bus. The box kept answering ping but userspace and the console hung until a power cycle.

## Speed and soak test (2026-12-04, image u)

- Throughput to and from the box CPU (one TCP stream, PC on the same LAN):
  - PC to box: 207 Mbit/s (busybox nc into /dev/null).
  - Box to PC: 30 Mbit/s with busybox nc, 55 Mbit/s as an HTTP download from uhttpd.
  - Sending is CPU-bound: 100% CPU (58% sys, 33% softirq). The rtl819x-eth driver probably lacks TX checksum offload and scatter-gather; worth a look.
  - Port-to-port traffic is switched inside the RTL8370MB and never reaches the CPU; it was not measured (needs two hosts on two ports).
- 60-minute soak with load (alternating 30 s upload / 30 s HTTP download, 30 s gaps; ping and LuCI fetch every 10 s; serial check every 5 min):
  - ping 345/345, LuCI HTTP 345/345, no transfer errors; about 26 GB received and 6 GB sent by the box.
  - No reboot (uptime 1:08 at the end), memory use flat, no errors in dmesg.

## Watchdog as a module, hrtimer kick (2026-12-06)

- `kmod-rtl819x-wdt` (rtl819x-wdt/) kicks WDTCNR from a hard-irq hrtimer every 400 ms while the last user-space ping is younger than `timeout`. It is built as a module and is not loaded at boot.
- Test 1, insmod with nowayout=0: /dev/watchdog opened, pinged every 5 s for 15 s (the hardware period is 1174 ms), WDTCNR read 0x00240000 (running), no reset. Magic close set it back to 0xA5240000. rmmod was clean.
- Test 2, insmod timeout=10: opened, pinged twice, closed without the magic 'V'. The core printed "watchdog did not stop!", the module printed "no ping for 10 s, the board will reset" 10.4 s after the last ping, and the board reset 0.8 s later. The bootloader printed "Reboot Result from Watchdog Timeout!", booted bank 2 normally (bootcnt 9) and OpenWrt came back without the module (WDTCNR 0xA5000000).
- Then built into the image with AutoLoad priority 10 in modules-boot.d. On boot it loads at 2.6 s and procd logs "- watchdog -" at 20 s; `ubus call system watchdog` shows running, timeout 30, frequency 5, and WDTCNR reads 0x00240000. No reset over 20 minutes of normal use.
- Hang test: `kill -STOP 1` does nothing (the kernel ignores SIGSTOP to init), and procd caps the ping interval at timeout/2, so neither simulates a hang. A static SCHED_FIFO 99 busy loop (raw syscall; musl's sched_setscheduler() is a stub) with sched_rt_runtime_us = -1 still left procd 5 % through the 6.18 fair server. With /sys/kernel/debug/sched/fair_server/cpu0/runtime = 0 user space starved completely: 30 s later the module printed "no ping for 30 s", the board reset ("Reboot Result from Watchdog Timeout!"), and it came back with the watchdog running again.

## sysupgrade from v0.1.0 fails: do_stage2 not executable (2026-12-06)

- `sysupgrade -v` on v0.1.0 got to "Switching to ramdisk..." and then the board rebooted into the old image without writing anything. The serial console showed `ash: line 0: /lib/upgrade/do_stage2` just before the reboot; /persist/.upgrade.log had no "Upgrade:" line.
- Cause: openwrt-ts7022 carries its own `package/base-files/files/lib/upgrade/do_stage2` with git mode 100644, and build.sh copies it over OpenWrt's (100755). stage2 runs `ash -c /lib/upgrade/do_stage2`, which needs the execute bit. The older image u came from a tree where the file was still executable, so the v0.1.0 install itself worked.
- Fix: build.sh now runs `chmod 755` on it after applying the overlay. On a running v0.1.0 box, `chmod 755 /lib/upgrade/do_stage2` (stored on the /lib overlay) before upgrading.
- With that, the upgrade wrote and verified bank 2 (md5 0cf04f865722ad8fcd42184da293fcae, 5,060,802 bytes) in 8 s. bootcnt had reached 10 (the watchdog test added a boot), so the bootloader printed "checksum error switch to backup bank1", copied bank 2 to bank 1 ("Copy bank2 to bank1 successfully!", about 100 s) and booted with bootcnt 1. Both banks now read back the same md5 with snand.
- Reading the banks through /dev/mtd0 with dd gives a different md5 than snand for the same range; use `snand read` to verify banks.

## Image with the watchdog at boot (2026-12-06)

- Bank image 5,062,914 bytes, sha256 9ff72700efb1c750bbd470a6129c5abfb36239fd36630086d5522fc9383850e7, md5 d81e49598824330314e9e8b1c66f11cc. Upgraded from the previous image with sysupgrade (settings kept); the new /etc/jrdu4311-build stamp made jrdu-persist clear the old package overlays as intended.

## LuCI backup downloads an empty file (2026-12-06)

- System > Backup / Flash Firmware > "Generate archive" saved a 0-byte file. cgi-backup runs `sysupgrade --create-backup -`, and sysupgrade's do_save_conffiles refuses when the root is tmpfs ("Cannot save config while running from ramdisk.") but still exits 0, so LuCI streams nothing.
- On this board the root is always an initramfs, while settings live on /persist behind an overlay on /etc, so a backup of /etc is correct. build.sh now patches the check in package/base-files/files/sbin/sysupgrade to skip it when /persist/.work-etc exists.
- Tested live on v0.2.0: `sysupgrade -b` and `sysupgrade --create-backup -` give a 7.7 KB archive with the uci configs, dropbear keys, passwd/shadow and uhttpd certificate; `sysupgrade -r` restores it with unchanged checksums.
- Second cause, found with a download manager: two backups at once. sysupgrade keeps its file list in the fixed path /tmp/sysupgrade.conffiles, so a second run (the download manager re-sending LuCI's request) truncates the first run's list. tar then stops after the first file and the archive is 171 bytes: one entry followed by "Failed to create the configuration backup.". Reproduced with two parallel POSTs to cgi-backup (7683 and 171 bytes). build.sh now gives each run its own list (/tmp/sysupgrade.conffiles.$$); three parallel requests then all returned 7683 bytes.

## Random MAC, clock at 1970, packages after upgrade (2026-12-08)

- The Ethernet driver logs `MAC: nvmem 2, dt -2 - random`: there is no nvmem cell or device tree address, so eth0 and br-lan get a new random MAC on every boot. The stock MP_DATA partition holds the PCB ID and two seeds, not a MAC, and the stock setting area did not show a readable one either. (Wrong, see "Factory MAC, boot flags and shutdown order" at the end: the kernel's word-swapped view hid it.) Instead `/etc/uci-defaults/96-jrdu4311-mac` sets a random, locally administered `network.@device[0].macaddr` once (only when none is set); /etc is on /persist, so it stays across reboots and upgrades.
- No RTC, so the clock started at 1970 until NTP answered (OpenWrt's sysfixtime runs at START=00, before the /etc overlay exists, so it has no newer file to go by). jrdu-persist now keeps the last known time as the mtime of /persist/.clock: it is touched at shutdown (STOP=99) and by `/etc/hotplug.d/ntp/20-jrdu-clock` on every NTP stratum change, and read back right after /persist is mounted.
- Packages installed with apk are cleared when a new image boots (by design, see jrdu-persist); the README now says how to reinstall them from /etc/apk/world.

## Port LEDs working (2026-12-08)

- PARA_LED_IO_EN1/2 (0x1b24/0x1b25) enable the parallel LED pins, one byte per LED group (group 0, group 1 in 0x1b24; group 2 in 0x1b25), one bit per port 0-7. Tested one bit at a time with an automatic revert after 6 s while pinging the box: bits 5-7 of every group (the pins of ports 5-7) stop CPU traffic, every other bit is safe. The driver enables 0x1f1f / 0x001f, and ran 25 s with all of them on without a lost ping.
- The LEDs are active high, but LED_ACTIVE_LOW_CFG0/1 (0x1b0e/0x1b0f) read 0x7777/0x7407 after init, so with the pins enabled idle LEDs were lit. The driver writes 0x0000/0x7400 (ports 0-4 active high, ports 5-7 unchanged).
- The front LEDs are not wired to their own ports' pins. Mapped by forcing pins through CPU_FORCE_LED0_CFG0 (0x1b08 + 2 x group, 2 bits per port: 0 normal, 1 blink, 2 off, 3 on) in three patterns and reading the front panel each time:
  front 1 = pin (2, g0), 2 = (2, g2), 3 = (3, g0), 4 = (3, g2), 5 = (3, g1), 6 = (4, g1), 7 = (4, g0); front 8 has no reachable pin. The pins of ports 0 and 1, (2, g1) and (4, g2) light nothing.
- So the driver keeps every pin in force mode and a delayed work item (every 500 ms) sets each front LED from its own port: on while linked, blink while the port's IfInOctets + IfOutOctets changed since the last round, off otherwise. It takes the swconfig sw_mutex (trylock) because the MIB read uses shared indirect-access registers. The `led` port attribute now overrides that front LED. Cost: about 2 % CPU.
- Tested on the box: PC on front 3 and router on front 7 blink with traffic, idle ports are dark, and front 1 (PoE input) lights and blinks when it also carries data.

## Status LED: green found (2026-12-08)

- The stock R1.0.8 kernel's Comtrend LED code (/proc/comtrend/LED_G, LED_R) takes its GPIO numbers from a table at 0x804c9510: 8, 5 (LED_G), 9 (LED_R), 22, 25, 3, 4, -1, all on the E-H bank (0x1800351c). Found by decompressing the kernel (LZMA at offset 0x2818 of the bank image), following the proc_create_data calls for "LED_G"/"LED_R" to their data pointers, and reading the table they index. The write handler only sets DIR (0x18003524) and DAT (0x18003528) bits.
- GPIO 5 driven high turns the LED green (active high, like red on GPIO 9). Writing DIR/DAT with devmem does not stick: the gpio driver rewrites the whole register from its shadow on the next change. Through the gpio API (which also clears the CNR peripheral bit on request) it works.
- The board DTS now has a gpio-leds node with green:status (GPIO 5) and red:status (GPIO 9, default on) and the led-boot/failsafe/upgrade (red) and led-running (green) aliases, so OpenWrt's diag.sh blinks red while booting and shows green once up. Checked after a flash: green on, red off, both listed under /sys/class/leds and in LuCI System > LED Configuration.
- The port LED override is also an option in LuCI (Network > Switch features, LED column, stored as the `led` option of the switch_port sections). `swconfig dev switch0 load network` applies it and clears it again when the option is removed.

## TX checksum offload, scatter-gather and TSO (2026-12-08)

- Baseline on image c0d6e87: the box sent at about 24 Mbit/s through busybox nc and 54 Mbit/s as an HTTP download from uhttpd, with the CPU fully busy (about 52% system, 43% softirq). It received at about 206 Mbit/s.
- The transmit descriptor bits come from the vendor SDK (rtl819x_swNic.h, struct tx_desc, and the RTL8197F TSO path in rtl819x_swNic.c, as published in vladisslav2011/openwrt-AC10). opts1 [31:29] holds the frame type (5 TCP, 6 UDP). opts3 bits 16/17 mark IPv4, and bits 19/20 ask for the L4/L3 checksums. opts4 bit 31 asks for LSO. opts5 holds the MSS [29:16], the IPv4 header length [7:4] and the TCP header length [3:0], in 4-byte words. In a frame spread over several descriptors, every descriptor carries the whole frame length in opts1 and its own piece length in opts2. The last piece also counts the 4-byte FCS. FS goes on the first descriptor and LS on the last, and the first is handed over last.
- The first test sent garbage. The frames had the right length and valid checksums, so the PC accepted them, but every payload byte was random memory: dnsmasq strings, runs of 0xff, and the same bytes at the start of every 64 KiB chunk. The NIC only reads multi-descriptor frames when CPUICR1 bit 6 (CF_TX_GATHER) is set, and the vendor sets it for the RTL8197F with TSO. The live CPUICR1 was 0x00186182: the shortcut/LSO header type (bit 8) and the gather interrupt (bit 7) were already on, but gather itself was off. Bit 4 (CF_TSO_ID_SEL) makes each TSO segment carry the next IP ID.
- The driver now has a run-time bit mask, /sys/module/rtl819x/parameters/tx_offload: 1 checksum, 2 scatter-gather, 4 TSO. Changing it updates the netdev features and the CPUICR1 bits, so each part can be tested on its own with a timed revert. VLAN uppers get none of the offloads, because only untagged IPv4 is parsed, and other frames get their checksum in software. The default is 7.
- After the fix, a 1.3 MB pattern came through byte-for-byte at masks 1, 3 and 7. DNS over UDP and LuCI also worked with all offloads on, and ethtool showed checksum, SG and TSO on eth0 and br-lan. Speed: uhttpd download 54 to 58 Mbit/s, nc 24 to 27 Mbit/s. The CPU stays saturated, so the cost is somewhere else. The kernel has no perf events, so it was not profiled further. BogoMIPS reads 663, which suggests the CPU runs near 660 MHz rather than the 1 GHz the RTL8197F is rated for. Not checked against stock.

## Flash safety review (2026-12-28)

Written from code review. What has run on the board since is listed under "Board test" at the end.

- Stock bad-block tables, checked against the NAND backups of the test unit and the R1.0.8 donor: 32-bit little-endian physical block numbers, one per logical block, at NAND 0x100000, and 8-byte replacement records at 0x160000 (bad block in bytes 2-3, replacement in bytes 6-7, ended by 0xfffe or 0xffff). On a chip without bad blocks the first table is the identity. Neither chip has a bad block, so a real replacement record has not been seen yet.
- A bad block ahead of bank 2 can therefore move the whole bank for the bootloader although bank 2 itself is clean. sysupgrade now refuses when either table touches blocks 384-431. It reads them through the kernel, whose word-swapped view prints a table word as its plain value. If 0x100000 does not hold a plausible table (48 different numbers below 1024) the check is skipped.
- `snand erase` and `snand write` look for bad-block marks over the whole range first and change nothing if there is one. The DTS has a `bank2` partition so the kernel's own count (`/sys/class/mtd/mtdN/bad_blocks`) can be checked while the system is still up.
- snand and the kernel's NAND driver share one controller with no locking between them. sysupgrade now remounts /persist read-only, waits 2 s for UBI's background thread and logs to /tmp until the bank is verified. By hand: do not run snand while /persist is being written.
- `jrdu-persist` erased the settings partition whenever `ubiattach` failed. That included a second `start`, which LuCI's System > Startup page offers as a button, because UBI refuses to attach the same partition twice. It now returns early when /persist is mounted, and erases only a partition without any UBI header.
- `sysupgrade -n` marks the settings for reset only after bank 2 has been verified.

## Factory MAC, boot flags and shutdown order (2026-12-28)

Worked out from the NAND backups of the test unit (R1.0.13) and the R1.0.8 donor. The scripts were run against both backups on a PC first; see "Board test" at the end for the board.

- The factory MAC is in the raw hardware settings record at the start of stock partition setting2 (NAND 0x2D00000) on both units: "H601", a big-endian 16-bit length (2065), then the body, whose bytes add up to 0 modulo 256. Body byte 0 is the board version and bytes 1-6 are the LAN MAC. It was missed on 2026-12-08 because /dev/mtdN shows it as "106H": the kernel driver swaps every 32-bit word.
- `jrdu-info mac` prints it and `/etc/uci-defaults/96-jrdu4311-mac` uses it on fresh installs. Existing installs keep the random address they already have.
- `jrdu-info boot` prints the "hwbt" record: bytes 8-10 as described under "Boot counter", and byte 76, which is the dual-image flag (`boot-cfg get_fw_dual`). It was 1 on both units, with bootmaxcnt 10. The test unit's backup shows bootbank 1 and bootcnt 10.
- `boot-cfg` in R1.0.8 and in R1.0.13 has `set_cnt` and `set_fw_dual`, but no command to change bootmaxcnt. Stock background services run `boot-cfg set_cnt 0` by themselves, so the install steps stop `timelycheck` first.
- Why bank 1 was overwritten: the bootloader's second stage is gzip data at NAND 0x9D60, loaded at 0xA0000000, and is the same on both units (md5 01e1ca038d7f70a4c24f0e926c6e925d unpacked). The bank selection is at 0xA000FD50. With bootmode 0 it checks the image in the active bank. If the image is good and bootcnt is below bootmaxcnt, or the dual-image flag is 0, it boots that bank. If the flag is not 0 and bootcnt has reached bootmaxcnt, it prints "checksum error switch to backup bank%d" although the image is good, sets bootcnt to 0, checks bank 2 and copies it over bank 1. That matches the logs from 2026-12-04 and 2026-12-06.
- With the flag at 0 the counter keeps climbing past 10 (it is one byte and wraps to 0) and nothing is copied. The install steps now clear the flag. Confirmed on the board on 2026-12-28, see "Turning the bank copy off from OpenWrt".
- `jrdu-persist` ran its shutdown step at STOP=99, after OpenWrt's umount (STOP=90) had already made /persist read-only, so the clock was never saved at shutdown, only on NTP changes. It is STOP=89 now.

## Bank writes through the kernel, other NAND chips, install from stock (2026-12-28)

Tested on a PC first (simulated chips and stock commands, and the real NAND backups). The sysupgrade part has since run on the board, see "Board test" below.

- sysupgrade now writes bank 2 with `snand swab <image> | mtd write - bank2` instead of raw register access, so the kernel's NAND driver does the writing and nothing else can use the controller in between. The result is still read back with `snand`, which shows the bootloader's byte order and does not depend on the kernel's. If two kernel writes do not verify, the third try is the old way, `snand erase` and `snand write`.
- The byte order was checked on real data: bank 1 in the test unit's backup, which was read through the kernel, starts with "c6rc", and with every 32-bit word swapped it is identical to owrt_bank1_fallback.img.
- Winbond (issue #1): register 0xB0 also holds BUF (bit 3) on the W25N01GV, which must stay 1. `setfeat 0xb0 0x10` cleared it and put the chip into continuous read mode, where the column address is ignored. Anything that then reads the spare area gets page data instead, so good blocks look bad. `snand eccon` only sets bit 4.
- `snand read` exits with 2 when the chip reports a page it could not correct.
- `tools/install-from-stock.sh` writes bank 2 from the running stock firmware with its own `flash_erase` and `dd` to the "linux2" partition. Stock writes in the bootloader's byte order, so the image is not swapped there. The 48 entries for bank 2 in the block table at 0x100000 must be the identity; the script compares their md5, because stock has no hex dump tool. Both backups have that md5.
- To check an upgrade: `cat /persist/.upgrade.log`. It should say "Writing bank 2 (kernel)..." once, followed by "verified".

## Board test (2026-12-28)

Test unit with Macronix flash, image built from commit 4528447 (5,065,634 bytes, md5 5ac44d1aaa74336c7b6e68eca05fa9ae). No serial cable was connected.

- First `sysupgrade` ran from the previous version (80131bd), so with the old snand code. The new image booted from bank 2.
- Second `sysupgrade`, from the new image, went through the new code: one "Writing bank 2 (kernel)..." and then "verified", about 11 seconds later. Read back separately, bank 2 was identical to the image and bank 1 had not changed.
- The 12 files compared from /etc/config, /etc/dropbear and /etc/shadow were the same before and after. Link on the two connected ports, ping to the router and the LuCI login page worked.
- `jrdu-info mac` and `jrdu-info boot` work on the board. bootcnt went from 6 to 8 over the two boots, with the dual-image flag still 1 on this unit.
- The kernel counts 192 bad blocks on the whole chip, 0 in bank2 and 0 in persist. They are blocks 640-703 and 712-839, in stock areas OpenWrt does not use. Probably these are JFFS2 clean markers in the spare area rather than bad blocks; not checked.
- UBIFS reported "recovery needed" and then "recovery completed" on the boot after the second upgrade. Not checked whether older versions do the same.
- Not tested: `tools/install-from-stock.sh`, Winbond flash, a fresh install (factory MAC, DHCP off), PoE, and the ports with nothing connected.

## Turning the bank copy off from OpenWrt (2026-12-28)

`jrdu-bootcfg copy-off` sets the dual-image flag and the boot counter to 0, for units that no longer have a stock kernel to run `boot-cfg` from. Tested on a PC first, then on the test unit, see the last points.

- The "hwbt" record is 80 bytes at 0x5800000, alone in its erase block, without a checksum. Between the test unit's backup and the live chip only byte 10, the counter, differs.
- The bootloader (0xA000F8A0) only checks the four magic bytes. If they are missing it uses defaults: bootbank 0, bootcnt 0, bootmaxcnt 10, flag 0. So a lost record starts bank 1 with the copy off.
- The bootloader adds 1 to bootcnt and rewrites the record before each jump to an image (0xA000FA80), so this block is erased at every boot anyway.
- The flag is the word at byte 76. It is read at 0xA000FE34, only once bootcnt has reached bootmaxcnt; 0 boots the active bank as usual.
- The device tree has a writable `bootcfg` partition for this one block. The tool refuses if the block is bad or moved, if the record does not look as expected, or if anything else is in the block. The old record is saved to /persist/bootcfg-before.bin, in the kernel's byte order.
- Run on the test unit (image md5 5889447ab151e309a8f0329ac7188b22): one write, verified. In the whole block only byte 10 (9 to 0) and byte 76 (1 to 0) changed.
- Then 12 reboots, each back on the network in about 60 seconds. bootcnt went from 0 to 12, past bootmaxcnt, with bootbank still 1; bank 1 had the same md5 after every boot, and bank 2 and the 12 settings files compared were unchanged at the end.
- The clock survives a normal reboot: each boot's first log line was 4 or 5 seconds after the time the reboot was started.
- UBIFS reports "recovery needed" on every boot, also after a normal reboot, so /persist is not cleanly unmounted at shutdown. The recovery completed on the boots where it was looked at, and no settings were lost.

## Port 8 LED and PoE out switch (2027-01-01)

Corrects the 2026-12-04 and 2026-12-08 notes above. Worked out on a second unit: stock built Mon Jul 15 2024, label "HW Ver 1.1", boards 50XX16-371 and DE193-316A-4.

- Front port 8's LED is pin (2, g1). The stock kernel's `ct_led_set` holds the whole map: ports 2,2,3,3,3,4,4,2 and groups 0,2,0,2,1,1,0,1 for front ports 1-8, the same as the seven found by hand. Forcing that pin to blink blinked the LED on this unit.
- The MCU is marked MSPM0L1105T, not MSP430, and /etc/ti_load/ti_mcu_fw_0401.txt is Arm Thumb code.
- In that firmware, command 0x89 starts a manual mode and stores its data byte as one enable bit per power switch: bit 7 is front port 1's input, down to bit 1 for front port 7, and bit 0 is PA5. A set bit is on. 0xB9 reads back the mode flag and the byte. 0x8A ends manual mode, and the automatic loop then sets PA5 again on every pass, which is why 0x8A seemed to do nothing.
- The earlier tests used 0x00 and 0x02. Both clear input bits as well as bit 0, so they could not show what bit 0 does alone.
- 0xFE, with PoE in on front port 7 and a PoE device on front port 8: the device lost power and its link for 18 s, the box stayed up, and 0xFF brought both back.
- The PoE output's switch is marked 26600 (probably a TPS26600 eFuse, which does no PoE detection). Footprint U11 next to it is empty, so other units may be built differently.
- LuCI loads views with a version tag that only changes with the LuCI feed commit, and uhttpd sends a Last-Modified of 1970, so browsers keep an old view after an upgrade. Give a view a new file name when it changes.
