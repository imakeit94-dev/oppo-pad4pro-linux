#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Standalone builder for OPD2409 Linux 7.4 (sm8750) kernel Image, modules, and DTBs.
#
# Requirements on a Linux build host (ARM64 native or x86_64 cross-compile):
#   git, make, gcc (or aarch64-linux-gnu-gcc), bc, bison, flex, libssl-dev,
#   libelf-dev, libncurses-dev, cpio, xz-utils, kmod (depmod), busybox-static
#
# Usage:
#   bash kernel/build-kernel.sh [--linux-src /path/to/linux-sm8750] [--dtb-only]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD_ROOT="${BUILD_ROOT:-$REPO_ROOT/build/kernel}"
LINUX_REPO="https://github.com/yzddmr6/linux-sm8750.git"
LINUX_COMMIT="e87020348141086978e542fcd9661fbf4359e82a"
LINUX_SRC=""
DTB_ONLY=0
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 8)}"

while [ $# -gt 0 ]; do
  case "$1" in
    --linux-src) LINUX_SRC="$2"; shift 2 ;;
    --dtb-only) DTB_ONLY=1; shift ;;
    *) echo "Unknown argument: $1" >&2; exit 2 ;;
  esac
done

ARCH="arm64"
if [ "$(uname -m)" != "aarch64" ] && [ -z "${CROSS_COMPILE:-}" ]; then
  CROSS_COMPILE="aarch64-linux-gnu-"
fi
export ARCH CROSS_COMPILE="${CROSS_COMPILE:-}"

mkdir -p "$BUILD_ROOT"
WORK_SRC="$BUILD_ROOT/linux"
OBJ_DIR="$BUILD_ROOT/obj"
OUT_DIR="$BUILD_ROOT/out"
mkdir -p "$OBJ_DIR" "$OUT_DIR"

if [ ! -d "$WORK_SRC/.git" ]; then
  if [ -n "$LINUX_SRC" ]; then
    echo "=== Copying local linux-sm8750 source from $LINUX_SRC ==="
    rm -rf "$WORK_SRC"
    git clone "$LINUX_SRC" "$WORK_SRC"
  else
    echo "=== Cloning $LINUX_REPO @ $LINUX_COMMIT ==="
    rm -rf "$WORK_SRC"
    git clone --filter=blob:none "$LINUX_REPO" "$WORK_SRC"
  fi
  git -C "$WORK_SRC" checkout "$LINUX_COMMIT"

  echo "=== Applying 19 OPD2409 hardware & kexec patches ==="
  while IFS= read -r p; do
    [ -n "$p" ] || continue
    echo "  Applying $p"
    patch -d "$WORK_SRC" -p1 --forward --batch < "$SCRIPT_DIR/patches/$p"
  done < "$SCRIPT_DIR/patches/series"

  echo "=== Installing optional PMIC SDAM2 early-boot telemetry ==="
  cp "$SCRIPT_DIR/sdam2-trace/opd-sdam2-trace.h" "$WORK_SRC/init/opd-sdam2-trace.h"
  cp "$SCRIPT_DIR/sdam2-trace/opd_sdam2_trace.c" "$WORK_SRC/init/opd_sdam2_trace.c"
  grep -q 'opd_sdam2_trace.o' "$WORK_SRC/init/Makefile" || printf '\nobj-y += opd_sdam2_trace.o\n' >> "$WORK_SRC/init/Makefile"
fi

echo "=== Syncing OPD2409 DTS files ==="
cp "$SCRIPT_DIR/dts/opd2409-d1.dts" "$WORK_SRC/arch/arm64/boot/dts/qcom/sm8750-oppo-opd2409-d1.dts"
cp "$SCRIPT_DIR/dts/opd2409-d1-usbhost.dts" "$WORK_SRC/arch/arm64/boot/dts/qcom/sm8750-oppo-opd2409-d1-usbhost.dts"
cp "$SCRIPT_DIR/dts/opd2409-d1-dock.dts" "$WORK_SRC/arch/arm64/boot/dts/qcom/sm8750-oppo-opd2409-d1-dock.dts"
grep -q 'sm8750-oppo-opd2409-d1-dock.dtb' "$WORK_SRC/arch/arm64/boot/dts/qcom/Makefile" || \
  printf '\ndtb-$(CONFIG_ARCH_QCOM) += sm8750-oppo-opd2409-d1.dtb sm8750-oppo-opd2409-d1-usbhost.dtb sm8750-oppo-opd2409-d1-dock.dtb\n' \
    >> "$WORK_SRC/arch/arm64/boot/dts/qcom/Makefile"

if [ "$DTB_ONLY" = 1 ]; then
  echo "=== Building OPD2409 DTBs only ==="
  [ -f "$OBJ_DIR/.config" ] || make -C "$WORK_SRC" O="$OBJ_DIR" defconfig
  make -C "$WORK_SRC" O="$OBJ_DIR" -j"$JOBS" \
    qcom/sm8750-oppo-opd2409-d1.dtb \
    qcom/sm8750-oppo-opd2409-d1-usbhost.dtb \
    qcom/sm8750-oppo-opd2409-d1-dock.dtb
  cp "$OBJ_DIR/arch/arm64/boot/dts/qcom/sm8750-oppo-opd2409-d1.dtb" "$OUT_DIR/opd2409-d1.dtb"
  cp "$OBJ_DIR/arch/arm64/boot/dts/qcom/sm8750-oppo-opd2409-d1-usbhost.dtb" "$OUT_DIR/opd2409-d1-usbhost.dtb"
  cp "$OBJ_DIR/arch/arm64/boot/dts/qcom/sm8750-oppo-opd2409-d1-dock.dtb" "$OUT_DIR/opd2409-d1-dock.dtb"
  ls -lh "$OUT_DIR"/*.dtb
  exit 0
fi

echo "=== Building minimal BusyBox switch_root initramfs ==="
RD_DIR="$BUILD_ROOT/initrd"
rm -rf "$RD_DIR"
mkdir -p "$RD_DIR"/{bin,sbin,lib,proc,sys,dev,run,newroot,sources,result}
BUSYBOX_BIN="${BUSYBOX_ARM64:-$(command -v busybox || true)}"
if [ -z "$BUSYBOX_BIN" ]; then
  echo "ERROR: Set BUSYBOX_ARM64=/path/to/arm64-static-busybox before building full Image." >&2
  exit 1
fi
cp "$BUSYBOX_BIN" "$RD_DIR/bin/busybox"
chmod 755 "$RD_DIR/bin/busybox"
for cmd in sh ash mount umount mkdir mknod sleep cat grep echo printf sync switch_root reboot poweroff ls rm ln cp chmod setsid seq; do
  ln -sf busybox "$RD_DIR/bin/$cmd"
done
cp "$SCRIPT_DIR/initramfs/init" "$RD_DIR/init"
chmod 755 "$RD_DIR/init"
(cd "$RD_DIR" && find . | LC_ALL=C sort | cpio -o -H newc 2>/dev/null | xz -T0 --check=crc32 --arm64 --lzma2=preset=7e,dict=4MiB > "$BUILD_ROOT/d1-initrd.cpio.xz")

echo "=== Configuring kernel ==="
make -C "$WORK_SRC" O="$OBJ_DIR" defconfig
"$WORK_SRC/scripts/kconfig/merge_config.sh" -m -O "$OBJ_DIR" "$OBJ_DIR/.config" \
  "$WORK_SRC/arch/arm64/configs/sm8750-netfilter.config" \
  "$WORK_SRC/arch/arm64/configs/sm8750-peripherals.config" \
  "$WORK_SRC/arch/arm64/configs/sm8750-desktop.config" \
  "$SCRIPT_DIR/d1-opd2409.config"
printf '\nCONFIG_INITRAMFS_SOURCE="%s"\nCONFIG_INITRAMFS_FORCE=y\nCONFIG_INITRAMFS_COMPRESSION_XZ=y\n' \
  "$BUILD_ROOT/d1-initrd.cpio.xz" >> "$OBJ_DIR/.config"
make -C "$WORK_SRC" O="$OBJ_DIR" olddefconfig

echo "=== Compiling Image, modules, and DTBs (-j$JOBS) ==="
make -C "$WORK_SRC" O="$OBJ_DIR" -j"$JOBS" Image modules \
  qcom/sm8750-oppo-opd2409-d1.dtb \
  qcom/sm8750-oppo-opd2409-d1-usbhost.dtb \
  qcom/sm8750-oppo-opd2409-d1-dock.dtb

MOD_ROOT="$BUILD_ROOT/modroot"
rm -rf "$MOD_ROOT"
make -C "$WORK_SRC" O="$OBJ_DIR" INSTALL_MOD_PATH="$MOD_ROOT" INSTALL_MOD_STRIP=1 modules_install
KVER="$(cat "$OBJ_DIR/include/config/kernel.release")"
depmod -b "$MOD_ROOT" "$KVER"
rm -f "$MOD_ROOT/lib/modules/$KVER/build" "$MOD_ROOT/lib/modules/$KVER/source"
(cd "$MOD_ROOT" && tar -czf "$OUT_DIR/modules.tar.gz" lib)

cp "$OBJ_DIR/arch/arm64/boot/Image" "$OUT_DIR/Image"
cp "$OBJ_DIR/arch/arm64/boot/dts/qcom/sm8750-oppo-opd2409-d1.dtb" "$OUT_DIR/opd2409-d1.dtb"
cp "$OBJ_DIR/arch/arm64/boot/dts/qcom/sm8750-oppo-opd2409-d1-usbhost.dtb" "$OUT_DIR/opd2409-d1-usbhost.dtb"
cp "$OBJ_DIR/arch/arm64/boot/dts/qcom/sm8750-oppo-opd2409-d1-dock.dtb" "$OUT_DIR/opd2409-d1-dock.dtb"
echo "$KVER" > "$OUT_DIR/kernel.release"

echo "=== Build complete: $OUT_DIR ==="
ls -lh "$OUT_DIR"
