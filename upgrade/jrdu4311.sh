# sysupgrade for the Comtrend JRDU4311 (RTL8197F + RTL8370B).
#
# The board runs an initramfs image (kernel with built-in root) from boot
# bank 2 at NAND 0x3000000, 6 MiB. The image is a "cr6c" bank image made by
# mkcvimg.py; the bootloader loads it into RAM, so nothing in bank 2 is in use
# while OpenWrt runs and it can be rewritten in place. The kernel has no MTD
# partition for the bank, so it is written with snand (raw SPI-NAND access
# through /dev/mem), the same way it was first installed.
#
# Bank 1 (stock firmware) and the bootloader are never touched. Settings and
# packages live on the "persist" partition (see /etc/init.d/jrdu-persist), so
# "keep settings" needs no backup; without it, persist is wiped at the next
# boot. The root is an initramfs, so stage2 does not switch to a ramdisk and
# /persist stays mounted where it is. Each step is also appended to
# /persist/.upgrade.log, which survives the reboot. If the write cannot be
# verified after three tries, stage2 exits and the board reboots; when that
# happens after the erase, bank 2 is empty and the board is recovered over the
# serial console.

JRDU_BANK=0x3000000
JRDU_BANK_SIZE=0x600000

jrdu_board() {
	[ "$(cat /tmp/sysinfo/board_name 2>/dev/null)" = "comtrend,jrdu4311" ]
}

jrdu_board && RAMFS_COPY_BIN="$RAMFS_COPY_BIN /usr/sbin/snand"

# Old root under /mnt if stage2 switched to a ramdisk, else where it is.
jrdu_persist() {
	if [ -d /mnt/persist/.work-etc ]; then echo /mnt/persist; else echo /persist; fi
}

jrdu_log() {
	v "$@"
	echo "$(date '+%F %T') $*" >> "$(jrdu_persist)/.upgrade.log" 2>/dev/null
}

jrdu_check_image() {
	[ "$#" -gt 1 ] && return 1
	[ -x /usr/sbin/snand ] || {
		v "snand is missing, cannot write bank 2."
		return 1
	}
	/usr/sbin/snand cvcheck "$1" >/dev/null 2>/tmp/jrdu-cvcheck.err || {
		v "Not a JRDU4311 bank image: $(cat /tmp/jrdu-cvcheck.err)"
		v "Use the owrt_bank2*.img made by mkcvimg.py."
		return 1
	}
	jrdu_log "Image check passed: $1"
	return 0
}

jrdu_do_upgrade() {
	local img="$1" size want got try p

	p=$(jrdu_persist)
	size=$(wc -c < "$img")
	want=$(md5sum "$img" | cut -d' ' -f1)
	jrdu_log "Upgrade: $img, $size bytes, md5 $want, persist at $p"

	# Wipe settings at the next boot unless they are to be kept.
	if [ -z "$UPGRADE_BACKUP" ]; then
		if touch "$p/.reset"; then
			jrdu_log "Settings will be reset at the next boot."
		else
			jrdu_log "Could not mark persist for reset; settings are kept."
		fi
	fi

	# The upgrade takes about as long as the 30 s watchdog timeout. Stop the
	# hardware watchdog (WDTCNR 0xA5xxxxxx) so it cannot reset the board
	# halfway through the write; the reboot afterwards resets it anyway.
	busybox devmem 0x1800311C 32 0xA5240000 2>/dev/null &&
		jrdu_log "Hardware watchdog stopped for the write."

	for try in 1 2 3; do
		jrdu_log "Writing bank 2, try $try..."
		sync
		snand setfeat 0xb0 0x10 >/dev/null &&
		snand erase $JRDU_BANK $JRDU_BANK_SIZE &&
		snand write $JRDU_BANK "$img" || {
			jrdu_log "snand failed (exit $?)."
			continue
		}
		got=$(snand read $JRDU_BANK "$size" | md5sum | cut -d' ' -f1)
		[ "$got" = "$want" ] && {
			jrdu_log "Bank 2 verified (md5 $want)."
			sync
			return 0
		}
		jrdu_log "Verify failed: read back $got, expected $want."
	done

	jrdu_log "Bank 2 could not be written; recover over the serial console."
	sync
	exit 1
}

jrdu_copy_config() {
	v "Settings stay on the persist partition."
}
