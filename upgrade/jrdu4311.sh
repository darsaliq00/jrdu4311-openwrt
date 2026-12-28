# sysupgrade for the Comtrend JRDU4311 (RTL8197F + RTL8370B).
#
# The board runs an initramfs image (kernel with built-in root) from boot
# bank 2 at NAND 0x3000000, 6 MiB. The image is a "cr6c" bank image made by
# mkcvimg.py; the bootloader loads it into RAM, so nothing in bank 2 is in use
# while OpenWrt runs and it can be rewritten in place. It is written through
# the kernel's NAND driver (partition "bank2"). That driver orders the bytes of
# each 32-bit word the other way round than the bootloader, so the image is
# byte-swapped on the way in ("snand swab").
#
# The result is read back with snand, which uses the bootloader's byte order
# and does not go through the kernel (raw SPI-NAND access through /dev/mem).
# If the kernel's writes do not verify twice, snand also writes the bank. snand
# and the kernel share one NAND controller, so /persist is read-only meanwhile.
#
# The bootloader reads the bank as one contiguous run, so a bank with a bad
# or remapped block is refused before anything is erased.
#
# Bank 1 (stock firmware) and the bootloader are never touched. Settings and
# packages live on the "persist" partition (see /etc/init.d/jrdu-persist), so
# "keep settings" needs no backup; without it, persist is wiped at the next
# boot. The root is an initramfs, so stage2 does not switch to a ramdisk and
# /persist stays mounted where it is. Each step is also logged to
# /persist/.upgrade.log, which survives the reboot. If the write cannot be
# verified after three tries, stage2 exits and the board reboots; when that
# happens after the erase, bank 2 is empty and the board is recovered over the
# serial console.

JRDU_BANK=0x3000000
JRDU_BANK_SIZE=0x600000
JRDU_LOG=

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
	echo "$(date '+%F %T') $*" 2>/dev/null >> "${JRDU_LOG:-$(jrdu_persist)/.upgrade.log}"
}

# Keep the kernel off the NAND controller while snand uses it. The log goes
# to RAM meanwhile.
jrdu_freeze() {
	sync
	mount -o remount,ro "$1" 2>/dev/null ||
		jrdu_log "Could not make $1 read-only, writing anyway."
	JRDU_LOG=/tmp/jrdu-upgrade.log
	# Let UBI's background thread finish the erases the sync queued.
	sleep 2
}

jrdu_thaw() {
	mount -o remount,rw "$1" 2>/dev/null
	JRDU_LOG=
	cat /tmp/jrdu-upgrade.log 2>/dev/null >> "$1/.upgrade.log"
}

# Print the /dev/mtdN name of an MTD partition.
jrdu_mtd() {
	sed -n "s/^\(mtd[0-9]*\):.*\"$1\"\$/\1/p" /proc/mtd
}

# Print one 2 KiB page of the whole-chip partition, $2 bytes per line. The
# kernel's view of a little-endian table word is its value in plain hex.
jrdu_page() {
	dd if="/dev/$(jrdu_mtd nand-all)ro" bs=2048 skip=$(($1 / 2048)) count=1 2>/dev/null |
		hexdump -v -e "$2/1 \"%02x\" \"\n\""
}

# True if the stock bad-block tables move any block of bank 2 (blocks
# 384-431). The stock firmware keeps one 32-bit physical block number per
# block at 0x100000 and 8-byte replacement records at 0x160000, each with the
# bad block in its first two hex-printed bytes, up to an fffe/ffff record.
# If 0x100000 does not look like such a table, there is nothing to go by.
jrdu_bank_remapped() {
	local map want b=384

	map=$(jrdu_page 0x100000 4 | sed -n '385,432p')
	[ "$(echo "$map" | grep '^00000[0-3]..$' | sort -u | wc -l)" -eq 48 ] || {
		jrdu_log "No stock bad-block table recognised; not checked for moved blocks."
		return 1
	}
	want=$(while [ $b -lt 432 ]; do printf '%08x\n' $b; b=$((b + 1)); done)
	[ "$map" = "$want" ] || return 0
	jrdu_page 0x160000 8 | sed -n '1,51p' | sed '/^fff[ef]/,$d' | grep -q '^01[89a]'
}

# Print how many bad blocks the kernel sees in bank 2.
jrdu_bad_blocks() {
	cat "/sys/class/mtd/$(jrdu_mtd bank2)/bad_blocks" 2>/dev/null || echo 0
}

jrdu_write_kernel() {
	snand swab "$1" | mtd -q write - bank2
}

jrdu_write_snand() {
	snand eccon &&
	snand erase $JRDU_BANK $JRDU_BANK_SIZE &&
	snand write $JRDU_BANK "$1"
}

jrdu_check_image() {
	local bad

	[ "$#" -gt 1 ] && return 1
	[ -x /usr/sbin/snand ] || {
		v "snand is missing, cannot write bank 2."
		return 1
	}
	/usr/sbin/snand cvcheck "$1" >/dev/null 2>/tmp/jrdu-cvcheck.err || {
		v "Not a JRDU4311 bank image: $(cat /tmp/jrdu-cvcheck.err)"
		v "Use jrdu4311-bank.img from a release or build, not the initramfs kernel."
		return 1
	}
	bad=$(jrdu_bad_blocks)
	[ "$bad" -eq 0 ] || {
		v "Bank 2 has $bad bad block(s); the bootloader could not load an image from it."
		return 1
	}
	jrdu_bank_remapped && {
		v "The stock bad-block table moves blocks of bank 2, so an image written"
		v "at its normal address would not be the one the bootloader loads."
		return 1
	}
	jrdu_log "Image check passed: $1"
	return 0
}

jrdu_do_upgrade() {
	local img="$1" size want got how p

	p=$(jrdu_persist)
	size=$(wc -c < "$img")
	want=$(md5sum "$img" | cut -d' ' -f1)
	jrdu_log "Upgrade: $img, $size bytes, md5 $want, persist at $p"

	# "sysupgrade -F" skips the image check, but not this.
	[ "$(jrdu_bad_blocks)" -eq 0 ] || {
		jrdu_log "Bank 2 has a bad block; it was not changed."
		sync
		exit 1
	}

	# The upgrade takes about as long as the 30 s watchdog timeout. Stop the
	# hardware watchdog (WDTCNR 0xA5xxxxxx) so it cannot reset the board
	# halfway through the write; the reboot afterwards resets it anyway.
	busybox devmem 0x1800311C 32 0xA5240000 2>/dev/null &&
		jrdu_log "Hardware watchdog stopped for the write."

	jrdu_freeze "$p"
	for how in kernel kernel snand; do
		jrdu_log "Writing bank 2 ($how)..."
		jrdu_write_$how "$img" || {
			jrdu_log "Write failed."
			continue
		}
		# The bootloader reads with ECC on, so check it that way.
		snand eccon
		got=$(snand read $JRDU_BANK "$size" | md5sum | cut -d' ' -f1)
		[ "$got" = "$want" ] && {
			jrdu_log "Bank 2 verified (md5 $want)."
			jrdu_thaw "$p"
			# Wipe settings at the next boot unless they are to be
			# kept. Only now, so a failed upgrade never loses them.
			if [ -z "$UPGRADE_BACKUP" ]; then
				if touch "$p/.reset"; then
					jrdu_log "Settings will be reset at the next boot."
				else
					jrdu_log "Could not mark persist for reset; settings are kept."
				fi
			fi
			sync
			return 0
		}
		jrdu_log "Verify failed: read back $got, expected $want."
	done

	jrdu_log "Bank 2 could not be written; recover over the serial console."
	jrdu_thaw "$p"
	sync
	exit 1
}

jrdu_copy_config() {
	v "Settings stay on the persist partition."
}
