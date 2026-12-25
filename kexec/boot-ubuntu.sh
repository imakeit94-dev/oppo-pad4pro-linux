#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# OPD2409 ColorOS -> Native Ubuntu 26.04 + GNOME Desktop zero-flash-write kexec launcher.
# Runs under KernelSU root inside ColorOS A; NEVER modifies Android boot partitions.
# Rebooting from Ubuntu returns cleanly to ColorOS A.
#
# Usage (under su -c):
#   sh /data/adb/opd-ubuntu/boot-ubuntu.sh                     # Default (USB peripheral NCM+ACM + GNOME)
#   sh /data/adb/opd-ubuntu/boot-ubuntu.sh --dock              # Full Type-C Dock (USB3/OTG + HDMI + 6x Speakers)
#   sh /data/adb/opd-ubuntu/boot-ubuntu.sh --dock-session-600  # Bounded 600s Dock+HDMI+Speakers first-boot guard
#   sh /data/adb/opd-ubuntu/boot-ubuntu.sh --dock-nolow-session-600  # Dock + 600s guard, without the 0x885c40000 RAM bank
#   sh /data/adb/opd-ubuntu/boot-ubuntu.sh --usb-host          # USB 2.0 Host mode (legacy)
#   sh /data/adb/opd-ubuntu/boot-ubuntu.sh --session-600       # Bounded 600s peripheral first-boot guard
#   sh /data/adb/opd-ubuntu/boot-ubuntu.sh --rescue            # USB CDC-ACM initramfs rescue shell
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
KO="$DIR/opd_kexec_gki66.ko"
LOADER="$DIR/opd_kexec_load"
IMG="$DIR/Image"
DTB="$DIR/opd2409-d1.dtb"
DEST_IMG="0xc0000000"
DEST_DTB="0xc8000000"
AUTO_ALLOC=1
HARVEST_RAM=1
REQUIRE_ROOTFS=1

while [ $# -gt 0 ]; do
    case "$1" in
        --dock) DTB="$DIR/opd2409-d1-dock.dtb" ;;
        --dock-session-600) DTB="$DIR/opd2409-d1-dock-session600.dtb" ;;
        --dock-nolow-session-600) DTB="$DIR/opd2409-d1-dock-nolow-session600.dtb" ;;
        --usb-host) DTB="$DIR/opd2409-d1-usbhost.dtb" ;;
        --session-600) DTB="$DIR/opd2409-d1-session600.dtb" ;;
        --session-600-safe1g) DTB="$DIR/opd2409-d1-session600-safe1g.dtb" ;;
        --rescue) DTB="$DIR/opd2409-d1-rescue.dtb"; REQUIRE_ROOTFS=0 ;;
        --fixed-dest) AUTO_ALLOC=0; HARVEST_RAM=0 ;;
        --no-harvest) HARVEST_RAM=0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done

for f in "$KO" "$LOADER" "$IMG" "$DTB"; do
    [ -f "$f" ] || { echo "Missing required file: $f" >&2; exit 3; }
done

if [ "$REQUIRE_ROOTFS" = 1 ]; then
    if ! grep -qx "PARTNAME=linux_rootfs" /sys/class/block/*/uevent 2>/dev/null; then
        echo "ERROR: PARTLABEL=linux_rootfs not found in /sys/class/block/*/uevent!" >&2
        echo "Refusing to kexec. Create/verify sda16 linux_rootfs first, or pass --rescue." >&2
        exit 4
    fi
fi

if lsmod | grep -q '^opd_kexec_gki66 '; then
    "$LOADER" --unarm >/dev/null 2>&1 || true
    rmmod opd_kexec_gki66 2>/dev/null || true
fi
if ! lsmod | grep -q '^opd_kexec_gki66 '; then
    insmod "$KO"
fi

# CRITICAL OPD2409 FIX: Disarm OPLUS PMIC S2 hardware watchdog (wd=0x80 -> 0) before kexec!
# Without this, oplus_bsp_dfr_pmic_watchdog leaves a ~128-254s hardware reset timer armed.
if [ -w /proc/pmicwd_config ]; then
    printf '0 254 7\n' > /proc/pmicwd_config
    grep -q 'enable = 0' /proc/pmicwd_config || { echo "ERROR: failed to disarm /proc/pmicwd_config" >&2; exit 5; }
fi

# opd_kexec_load queries OPD_KEXEC_IOC_GET_GICR_LPI (64-bit) and injects all 9
# GICR PROPBASER/PENDBASER /memreserve/ ranges into DTB for Wi-Fi 7 automatically.
# With --harvest-ram, opd_kexec_gki66.ko harvests & physically EL1-reads free HLOS
# 4 MiB blocks (excluding 100% of ColorOS qcom_dma_heaps secure pools / hyp_assign
# / Gunyah Stage-2 holes!), rewrites DTB /memory/reg, and stages Image & DTB < 4 GiB.
sync
if [ "$HARVEST_RAM" = 1 ]; then
    # Gracefully release idle ColorOS background apps before harvesting RAM (zero flash writes)
    am kill-all >/dev/null 2>&1 || true
    sleep 0.3
    echo 3 > /proc/sys/vm/drop_caches 2>/dev/null || true
    echo 1 > /proc/sys/vm/compact_memory 2>/dev/null || true
    exec "$LOADER" --img "$IMG" --dtb "$DTB" --auto-alloc --harvest-ram --arm --reboot-shell
elif [ "$AUTO_ALLOC" = 1 ]; then
    exec "$LOADER" --img "$IMG" --dtb "$DTB" --auto-alloc --arm --reboot-shell
else
    exec "$LOADER" --img "$IMG" --dtb "$DTB" --dest-img "$DEST_IMG" --dest-dtb "$DEST_DTB" --arm --reboot-shell
fi
