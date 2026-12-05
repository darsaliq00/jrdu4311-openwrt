# Building the JRDU4311 image

The port is built from three pinned sources (see `build/versions.sh`):

1. OpenWrt at commit `82e2e4f`.
2. The rtl819x target (RTL8197F, Linux 6.18) from
   [rastral-null/openwrt-ts7022](https://github.com/rastral-null/openwrt-ts7022)
   at commit `c4036b7`: its `openwrt/` overlay and `openwrt-upstream.patch`.
3. This repository:
   - `build/jrdu4311-target.patch`: the JRDU4311 changes to that target. It
     adds the device tree, the image definition, board network defaults,
     sysupgrade support, the SPI-NAND driver changes and the Ethernet fixes.
   - `rtl8370b/`: the switch driver package.
   - `build/jrdu4311.diffconfig`: the kernel and package selection.
   - `build/files/` plus the scripts and tools listed in `build/build.sh`:
     files baked into the image.
   - `build/luci-initramfs-banner.patch`: hides LuCI's "recovery mode" banner
     when the persist partition is in use.

## Requirements

- Linux, or WSL2 on Windows, with about 25 GB of free disk.
- About 12 GB of RAM for `-j8`. With less, use fewer jobs. On WSL, raise
  `memory=` and `swap=` in `%UserProfile%\.wslconfig`: the default of half
  the host RAM ran out with 28 jobs and restarted the WSL VM.
- The OpenWrt build prerequisites. `build/docker/Dockerfile` (Ubuntu 24.04)
  has them all and is the tested setup.

## Build

With Docker:

```sh
cd build
docker build -t jrdu4311-build docker
docker run --rm -it -v "$PWD/..:/port" -w /port/build jrdu4311-build \
    sh -c 'JOBS=8 ./build.sh'
```

Without Docker (a normal user, not root):

```sh
cd build
JOBS=8 ./build.sh
```

The first build compiles the toolchain and takes 30-60 minutes. Later runs
reuse `build/openwrt/build_dir` and `staging_dir`.

## Output

In `build/openwrt/bin/`:

| File | Use |
|------|-----|
| `targets/rtl819x/rtl8197f/openwrt-rtl819x-rtl8197f-comtrend_jrdu4311-initramfs-kernel.bin` | Raw kernel. RAM boot over the bootloader's TFTP (`J 80a00000`) only. |
| `jrdu4311-bank.img` | `cr6c` bank image for `sysupgrade` / LuCI. Never send it to the bootloader. |

## Changing the port

- Change the target files in `build/openwrt/target/linux/rtl819x/`, then
  regenerate the patch against a clean OpenWrt + openwrt-ts7022 tree:

  ```sh
  diff -ruN base/target/linux/rtl819x new/target/linux/rtl819x \
      > build/jrdu4311-target.patch
  ```

- The switch driver is copied from `rtl8370b/` on every apply; edit it there.
- `build.sh` re-applies everything when the patch, `build/files/`, `rtl8370b/`
  or the openwrt-ts7022 pin changes. It runs `git reset --hard` and
  `git clean -fd` in the OpenWrt tree first, so keep no local edits there.
