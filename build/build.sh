#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Build OpenWrt for the Comtrend JRDU4311 (Jio RMDU).
#
#   ./build.sh [build_dir]      (default: ./openwrt next to this script)
#
# Clones OpenWrt and the openwrt-ts7022 rtl819x target at pinned commits,
# applies the JRDU4311 changes from this repository, pins the feeds, builds
# the image and wraps it as a bank image for the stock bootloader.
#
# Run it on Linux (or inside docker/Dockerfile) as a normal user, not root.
# A first build takes 30-60 minutes with 8 jobs and about 12 GB of RAM.

set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
PORT=$(cd "$HERE/.." && pwd)
. "$HERE/versions.sh"

BUILD=${1:-$HERE/openwrt}
REF=${REF:-$HERE/ts7022}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 2)}

say() { printf '\n=== %s\n' "$*"; }

if [ ! -d "$REF/.git" ]; then
	say "openwrt-ts7022 -> $REF"
	git clone "$TS7022_URL" "$REF"
fi
git -C "$REF" checkout -q "$TS7022_COMMIT"

if [ ! -d "$BUILD/.git" ]; then
	say "OpenWrt -> $BUILD"
	# $BUILD may already hold a restored dl/ cache (CI does this), and git
	# refuses to clone into a folder that is not empty. Clone next to it and
	# move only the repository in.
	rm -rf "$BUILD.clone"
	git clone --no-checkout "$OPENWRT_URL" "$BUILD.clone"
	mkdir -p "$BUILD"
	mv "$BUILD.clone/.git" "$BUILD/.git"
	rmdir "$BUILD.clone"
	git -C "$BUILD" checkout -q -f "$OPENWRT_COMMIT"
fi

cd "$BUILD"
git checkout -q "$OPENWRT_COMMIT"

# Re-apply everything when this repository or the pins change. build_dir,
# staging_dir and dl are git-ignored, so git clean keeps the build cache.
STAMP=$( (cd "$PORT" && find build/build.sh build/jrdu4311-target.patch build/files rtl8370b rtl819x-wdt \
	-type f -print0 | sort -z | xargs -0 sha256sum; echo "$TS7022_COMMIT") \
	| sha256sum | cut -d' ' -f1)

if [ "$(cat .jrdu4311-applied 2>/dev/null)" != "$OPENWRT_COMMIT:$STAMP" ]; then
	say "apply openwrt-ts7022 + JRDU4311 changes"
	git reset --hard -q HEAD
	git clean -fdq
	cp -a "$REF/openwrt/." .
	git apply "$REF/openwrt-upstream.patch"
	# openwrt-ts7022 ships do_stage2 without the exec bit; stage2 runs it
	# directly, so without this sysupgrade stops before writing anything.
	chmod 755 package/base-files/files/lib/upgrade/do_stage2
	# The root is an initramfs (tmpfs), so sysupgrade refuses to save a
	# config backup and LuCI's "Generate archive" downloads an empty file.
	# Settings live on /persist behind an overlay on /etc, so allow backups
	# there.
	sed -i 's|^\t\[ "$(rootfs_type)" = "tmpfs" \] && {|\t[ "$(rootfs_type)" = "tmpfs" ] \&\& [ ! -d /persist/.work-etc ] \&\& {|' \
		package/base-files/files/sbin/sysupgrade
	# Every sysupgrade run uses the same /tmp/sysupgrade.conffiles, so two
	# backups at once (a download manager re-sending LuCI's request) truncate
	# each other's file list and one archive comes out at 171 bytes. Give
	# each run its own list.
	sed -i 's|^export CONFFILES=/tmp/sysupgrade.conffiles$|export CONFFILES=/tmp/sysupgrade.conffiles.$$|' \
		package/base-files/files/sbin/sysupgrade
	grep -q '/persist/.work-etc' package/base-files/files/sbin/sysupgrade &&
	grep -q 'sysupgrade.conffiles.\$\$' package/base-files/files/sbin/sysupgrade || {
		echo "build.sh: could not patch sbin/sysupgrade (backup fixes)" >&2
		exit 1
	}
	patch -p1 -s --no-backup-if-mismatch < "$HERE/jrdu4311-target.patch"
	mkdir -p package/kernel/rtl8370b
	cp -a "$PORT/rtl8370b/." package/kernel/rtl8370b/
	mkdir -p package/kernel/rtl819x-wdt
	cp -a "$PORT/rtl819x-wdt/." package/kernel/rtl819x-wdt/
	echo "$OPENWRT_COMMIT:$STAMP" > .jrdu4311-applied
fi

say "feeds: packages $FEED_PACKAGES_COMMIT, luci $FEED_LUCI_COMMIT"
cat > feeds.conf <<EOF
src-git packages $FEED_PACKAGES_URL^$FEED_PACKAGES_COMMIT
src-git luci $FEED_LUCI_URL^$FEED_LUCI_COMMIT
EOF
./scripts/feeds update -a
git -C feeds/luci checkout -q -- themes/luci-theme-bootstrap
patch -d feeds/luci -p1 -s --no-backup-if-mismatch < "$HERE/luci-initramfs-banner.patch"
./scripts/feeds install -a

say "config"
cp "$HERE/jrdu4311.diffconfig" .config
make defconfig

say "toolchain (needed for the board tools)"
make -j"$JOBS" download
make -j"$JOBS" tools/install toolchain/install

say "board tools and files"
CC=$(ls staging_dir/toolchain-mipsel_*/bin/mipsel-openwrt-linux-musl-gcc | head -n1)
# The cross gcc wants STAGING_DIR; set it only for these calls, because an
# exported STAGING_DIR breaks the main make (host/.prereq-build).
rm -rf files
mkdir -p files/usr/sbin files/etc/init.d files/etc/uci-defaults
cp -a "$HERE/files/." files/
cp -a "$PORT/luci-jrdu-mcu/." files/
cp -a "$PORT/luci-jrdu-switch/." files/
cp "$PORT/files/etc/init.d/rtl8370init" files/etc/init.d/
cp "$PORT/files/etc/uci-defaults/97-jrdu4311-switch-ports" \
	"$PORT/files/etc/uci-defaults/98-jrdu4311-switch" files/etc/uci-defaults/
cp "$PORT/jrdu-persist" files/etc/init.d/jrdu-persist
cp "$PORT/mcu/jrdu-mcu.init" files/etc/init.d/jrdu-mcu
chmod 755 files/etc/init.d/* files/etc/uci-defaults/* files/usr/sbin/*
# Per-build stamp: jrdu-persist uses it to notice a new image and clear the
# package overlays left over from the old one.
printf '%s %s\n' "$(date -u +%Y%m%d%H%M%S)" \
	"$(git -C "$PORT" rev-parse --short HEAD 2>/dev/null || echo unknown)" > files/etc/jrdu4311-build
for t in snand.c rtlsmi.c mcu/jrdu-mcu.c; do
	n=$(basename "$t" .c)
	STAGING_DIR="$BUILD/staging_dir" "$CC" -Os -Wall -s -o "files/usr/sbin/$n" "$PORT/$t"
done
# Userspace fallback switch init: links the Realtek RTL8367C SDK that OpenWrt
# carries in the mediatek target (minus its own SMI, I2C and HAL glue).
SDK=target/linux/mediatek/files/drivers/net/phy/rtk/rtl8367c
STAGING_DIR="$BUILD/staging_dir" "$CC" -Os -w -s -static -I"$SDK/include" -o files/usr/sbin/rtl8370init \
	"$PORT/rtl8370init.c" $(ls "$SDK"/*.c | grep -vE '/(smi|i2c|rtl8367c_asicdrv_i2c|rtk_hal)\.c$')

say "make -j$JOBS"
# Optional packages (=m) and their unselected dependencies such as glib2
# sometimes fail; none of them are in the image,
# so do not let them stop the build.
make -j"$JOBS" IGNORE_ERRORS="n m"

say "bank image"
KERNEL=bin/targets/rtl819x/rtl8197f/openwrt-rtl819x-rtl8197f-comtrend_jrdu4311-initramfs-kernel.bin
python3 "$PORT/mkcvimg.py" "$KERNEL" bin/jrdu4311-bank.img
ls -l "$KERNEL" bin/jrdu4311-bank.img
sha256sum "$KERNEL" bin/jrdu4311-bank.img
