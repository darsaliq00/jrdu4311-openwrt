#!/bin/sh
# Install OpenWrt on a Comtrend JRDU4311 from its stock firmware, without a
# serial cable. Copy this file and jrdu4311-bank.img to /tmp on the stock
# system and run it there as root:
#
#   sh /tmp/install-from-stock.sh /tmp/jrdu4311-bank.img <md5 of the image>
#
# It writes the image to boot bank 2, reads it back, and only then tells the
# bootloader to start bank 2. Bank 1, the running stock firmware, is not
# touched. Stops without changing the boot settings if anything looks wrong.
#
# Written for the stock BusyBox 1.13: no printf, cmp, hexdump or sha256sum.

IMG=$1
WANT=$2
BLOCK=131072
BANK_SIZE=6291456

say() { echo "== $*"; }
die() { echo "STOP: $*" >&2; exit 1; }

# Number of the stock partition with this name and size (both as in /proc/mtd).
part() { sed -n "s/^mtd\([0-9]*\): $2 00020000 \"$1\"\$/\1/p" /proc/mtd; }

# One value from the bootloader settings.
setting() { boot-cfg get_all 2>/dev/null | sed -n "s/^$1=\([0-9]*\).*/\1/p"; }

[ -n "$WANT" ] || die "usage: $0 <jrdu4311-bank.img> <md5>"

say "Checking the system"
BANK=$(part linux2 00600000)
CHIP=$(part boot 00500000)
[ -n "$BANK" ] && [ "$CHIP" = 0 ] || die "this is not the stock JRDU4311 firmware"
grep -q 'root=/dev/mtdblock3' /proc/cmdline && [ "$(setting bootbank)" = 0 ] ||
	die "stock is not running from bank 1, so bank 2 is in use"
[ -n "$(setting is_fw_dual_image)" ] || die "boot-cfg does not show the dual-image flag"

# The stock firmware and the bootloader look up every flash block in a table.
# OpenWrt does not, so bank 2 (blocks 384-431) must not have been moved: these
# 48 table entries have to be the numbers 384 to 431.
[ "$(dd if=/dev/mtdblock0 bs=64 skip=16408 count=3 2>/dev/null | md5sum | cut -c1-32)" = \
	5b84a4649513015eaf3c7722182a244e ] ||
	die "bank 2 has replaced flash blocks (or an unknown table); OpenWrt cannot use it"

say "Checking the image"
[ -f "$IMG" ] || die "$IMG not found"
SIZE=$(wc -c < "$IMG")
SIZE=$((SIZE))
[ "$(dd if="$IMG" bs=4 count=1 2>/dev/null)" = cr6c ] ||
	die "not a bank image; use jrdu4311-bank.img"
[ $SIZE -gt 1000000 ] && [ $SIZE -le $BANK_SIZE ] || die "image size $SIZE is wrong"
[ "$(md5sum < "$IMG" | cut -c1-32)" = "$WANT" ] || die "md5 does not match; copy the image again"

echo
echo "This replaces boot bank 2 (/dev/mtd$BANK) with OpenWrt and makes it the"
echo "bank that starts. Have a backup of every /dev/mtdN on your PC first: if"
echo "OpenWrt does not start, you need a serial cable to get back."
echo "Type yes to go on:"
read ANSWER
[ "$ANSWER" = yes ] || die "nothing was changed"

for TRY in 1 2; do
	say "Writing bank 2, try $TRY"
	flash_erase /dev/mtd$BANK 0 0 >/dev/null || continue
	dd if="$IMG" of=/dev/mtdblock$BANK bs=$BLOCK 2>/dev/null || continue
	sync
	# Without this the check would read the copy in RAM, not the flash.
	echo 3 > /proc/sys/vm/drop_caches
	GOT=$(dd if=/dev/mtdblock$BANK bs=$SIZE count=1 2>/dev/null | md5sum | cut -c1-32)
	[ "$GOT" = "$WANT" ] && break
	echo "read back $GOT, expected $WANT"
done
[ "$GOT" = "$WANT" ] || die "bank 2 could not be written; stock still starts from bank 1"

say "Bank 2 verified, changing the boot settings"

# The stock timelycheck daemon rewrites the dual-image flag back to 1, so
# set_fw_dual looks like it worked but does not stick while the daemon runs.
# (The matching pattern is bracketed so this check never matches its own grep.)
tl_running() { ps 2>/dev/null | grep '[t]imelycheck' >/dev/null 2>&1; }
stop_timelycheck() {
	n=0	# not i: the loop below counts its tries with it
	while [ $n -lt 10 ]; do
		tl_running || return 0
		killall timelycheck 2>/dev/null
		killall -9 timelycheck 2>/dev/null
		sleep 1
		n=$((n + 1))
	done
	tl_running && return 1
	return 0
}
stop_timelycheck || die "could not stop timelycheck; the copy flag will not stay 0"

boot-cfg set_bootrstop 1 >/dev/null	# keep the serial console usable

# Clear the bank-copy flag and confirm it holds: if the daemon came back and
# re-armed it, stop it again and retry. This is the safety-critical value -
# with it 0 the bootloader never copies bank 2 over the stock bank 1.
i=0
while [ $i -lt 5 ]; do
	# Counter first: on stock R1.0.13 set_cnt also sets the flag back to 1.
	boot-cfg set_cnt 0 >/dev/null
	boot-cfg set_fw_dual 0 >/dev/null	# no copy of bank 2 over stock
	sleep 1
	[ "$(setting is_fw_dual_image)" = 0 ] && break
	stop_timelycheck
	i=$((i + 1))
done
[ "$(setting is_fw_dual_image)" = 0 ] ||
	die "the dual-image copy flag will not clear; stopping so stock stays safe"

[ "$(setting is_boot_stop)$(setting is_fw_dual_image)$(setting bootcnt)" = 100 ] ||
	die "the boot settings did not change; stock still starts from bank 1"
boot-cfg set_bank 1 >/dev/null
[ "$(setting bootbank)" = 1 ] || {
	boot-cfg set_bank 0 >/dev/null
	die "could not select bank 2; stock still starts from bank 1"
}

say "Done. Type reboot. OpenWrt answers at 192.168.33.10 after about a minute."
echo "It runs no DHCP server: give your PC an address such as 192.168.33.2/24."
