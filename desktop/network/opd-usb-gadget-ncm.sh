#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Bring up USB-C composite CDC-NCM (172.16.42.1/24) + CDC-ACM gadget on OPD2409
# ONLY when booted with USB peripheral DTB (opd2409-d1.dtb, /sys/class/udc/a600000.usb exists).
set -eu

UDC=a600000.usb
[ -e "/sys/class/udc/$UDC" ] || exit 0
grep -q "opd2409" /proc/device-tree/compatible 2>/dev/null || exit 0

mkdir -p /sys/kernel/config
mountpoint -q /sys/kernel/config 2>/dev/null || mount -t configfs configfs /sys/kernel/config

G=/sys/kernel/config/usb_gadget/opd2409
[ -d "$G" ] && [ -s "$G/UDC" ] && exit 0

mkdir -p "$G/strings/0x409" "$G/configs/c.1/strings/0x409" "$G/functions/ncm.usb0" "$G/functions/acm.GS0"
echo 0x1d6b > "$G/idVendor"
echo 0x0105 > "$G/idProduct"
echo 0x0200 > "$G/bcdDevice"
echo 0x0200 > "$G/bcdUSB"
echo 0xEF > "$G/bDeviceClass"
echo 0x02 > "$G/bDeviceSubClass"
echo 0x01 > "$G/bDeviceProtocol"
echo "opd2409-ubuntu" > "$G/strings/0x409/serialnumber"
echo "OPD2409 Mainline" > "$G/strings/0x409/manufacturer"
echo "OPD2409 Ubuntu Desktop USB" > "$G/strings/0x409/product"
echo "NCM+ACM" > "$G/configs/c.1/strings/0x409/configuration"
echo 500 > "$G/configs/c.1/MaxPower"
echo "02:4f:50:44:34:01" > "$G/functions/ncm.usb0/dev_addr"
echo "02:4f:50:44:34:02" > "$G/functions/ncm.usb0/host_addr"
ln -sf "$G/functions/ncm.usb0" "$G/configs/c.1/ncm.usb0"
ln -sf "$G/functions/acm.GS0" "$G/configs/c.1/acm.GS0"
echo "$UDC" > "$G/UDC"

for i in 1 2 3 4 5 6 7 8 9 10; do
    if [ -d /sys/class/net/usb0 ]; then
        ip link set usb0 up 2>/dev/null || true
        ip addr replace 172.16.42.1/24 dev usb0 2>/dev/null || true
        ip addr add 169.254.42.1/16 dev usb0 2>/dev/null || true
        break
    fi
    sleep 0.2
done
exit 0
