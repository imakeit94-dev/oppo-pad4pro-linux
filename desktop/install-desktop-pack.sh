#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Install the full OPD2409 desktop integration pack on Ubuntu 26.04 LTS + GNOME 50:
#   - APT pinning (SM8750 Mesa 26.2.6 / GNOME 50 protection + block generic kernels)
#   - Adreno 830 modprobe tuning (enable_preemption=0, retire_poll_ms=1) + module ordering
#   - 6x AW88261 Speakers (-15 dB safe gain) + WCD939x Dual Microphones + HDMI Audio UCM2/PipeWire
#   - Dual Camera libcamera SoftISP tuning (SC1300CS 13MP + SC820CS 8MP) + udev permissions
#   - Full-width Tablet OSK + GNOME 50 Top-Bar Toggle + Chrome/Wayland text-input-v3
#   - Pogo keyboard quirks/hwdb, Wi-Fi/BT MAC services, backlight init, zram, Android UFS hiding
#
# Usage:
#   sudo bash desktop/install-desktop-pack.sh [username]
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
  echo "Please run as root (sudo bash $0 [username])" >&2
  exit 1
fi

USER_NAME="${1:-${SUDO_USER:-opd}}"
USER_HOME="$(getent passwd "$USER_NAME" | cut -d: -f6)"
if [ -z "$USER_HOME" ] || [ ! -d "$USER_HOME" ]; then
  echo "User '$USER_NAME' not found. Pass your Ubuntu username as argument 1." >&2
  exit 1
fi

DIR="$(cd "$(dirname "$0")" && pwd)"

echo "=== 1. APT protection pins ==="
install -d /etc/apt/preferences.d
install -m 0644 "$DIR/apt/90-opd2409-sm8750-oss" /etc/apt/preferences.d/90-opd2409-sm8750-oss
install -m 0644 "$DIR/apt/95-opd2409-no-generic-kernel" /etc/apt/preferences.d/95-opd2409-no-generic-kernel

echo "=== 2. Kernel module options (Adreno 830 low-latency & bring-up order) ==="
install -d /etc/modprobe.d
install -m 0644 "$DIR/modprobe.d/opd-msm.conf" /etc/modprobe.d/opd-msm.conf
install -m 0644 "$DIR/modprobe.d/opd2409-display-order.conf" /etc/modprobe.d/opd2409-display-order.conf

echo "=== 3. udev rules, libinput quirks, hwdb, networking & systemd services ==="
install -d /etc/udev/rules.d /usr/lib/udev/rules.d /usr/lib/udev/hwdb.d \
           /usr/share/libinput /usr/lib/NetworkManager/conf.d \
           /etc/systemd/system /etc/systemd/logind.conf.d /usr/lib/systemd/zram-generator.conf.d \
           /var/lib/opd2409

install -m 0644 "$DIR/udev/70-opd2409-camera.rules" /etc/udev/rules.d/70-opd2409-camera.rules
install -m 0644 "$DIR/udev/90-opd2409-internal-storage.rules" /usr/lib/udev/rules.d/90-opd2409-internal-storage.rules
install -m 0644 "$DIR/udev/81-opd2409-wifi-address.rules" /usr/lib/udev/rules.d/81-opd2409-wifi-address.rules
install -m 0644 "$DIR/udev/99-opd2409-pogo-esc.hwdb" /usr/lib/udev/hwdb.d/99-opd2409-pogo-esc.hwdb
install -m 0644 "$DIR/libinput/31-opd2409-pogo-keyboard.quirks" /usr/share/libinput/31-opd2409-pogo-keyboard.quirks
install -m 0644 "$DIR/network/90-opd2409-wifi-mac.conf" /usr/lib/NetworkManager/conf.d/90-opd2409-wifi-mac.conf

install -m 0755 "$DIR/network/opd-wifi-address" /usr/sbin/opd-wifi-address
install -m 0755 "$DIR/network/opd-bt-address" /usr/sbin/opd-bt-address
install -m 0755 "$DIR/network/opd-usb-gadget-ncm.sh" /usr/sbin/opd-usb-gadget-ncm.sh

install -m 0644 "$DIR/systemd/opd-backlight-init.service" /etc/systemd/system/opd-backlight-init.service
install -m 0644 "$DIR/systemd/opd-bt-address-generate.service" /etc/systemd/system/opd-bt-address-generate.service
install -m 0644 "$DIR/systemd/opd-bt-address.service" /etc/systemd/system/opd-bt-address.service
install -m 0644 "$DIR/systemd/opd-usb-gadget-ncm.service" /etc/systemd/system/opd-usb-gadget-ncm.service
install -m 0644 "$DIR/systemd/50-opd2409-zram.conf" /usr/lib/systemd/zram-generator.conf.d/50-opd2409-zram.conf
install -m 0644 "$DIR/systemd/90-opd2409-power.conf" /etc/systemd/logind.conf.d/90-opd2409-power.conf

systemctl daemon-reload || true
systemctl enable opd-backlight-init.service opd-bt-address-generate.service opd-bt-address.service opd-usb-gadget-ncm.service || true

echo "=== 4. Audio (6x AW88261 Speakers + WCD939x Dual Mics + HDMI Audio) ==="
install -d /usr/share/alsa/ucm2/Qualcomm/sm8750/OPD2409 /usr/share/alsa/ucm2/conf.d/sm8750 \
           /etc/pipewire/pipewire.conf.d /etc/wireplumber/wireplumber.conf.d
cp -a "$DIR/audio/ucm2/Qualcomm/sm8750/OPD2409/." /usr/share/alsa/ucm2/Qualcomm/sm8750/OPD2409/
cp -a "$DIR/audio/ucm2/conf.d/sm8750/." /usr/share/alsa/ucm2/conf.d/sm8750/
install -m 0644 "$DIR/audio/pipewire/50-opd2409-speaker-upmix.conf" /etc/pipewire/pipewire.conf.d/50-opd2409-speaker-upmix.conf
install -m 0644 "$DIR/audio/wireplumber/51-opd2409-speaker.conf" /etc/wireplumber/wireplumber.conf.d/51-opd2409-speaker.conf

echo "=== 5. Dual Cameras (libcamera SoftISP + GNOME Snapshot) ==="
bash "$DIR/camera/enable-camera-userspace.sh" "$USER_NAME"

echo "=== 6. Full-Width Tablet Virtual Keyboard + Top-Bar Toggle + Chrome/Wayland IME ==="
EXT_DIR="$USER_HOME/.local/share/gnome-shell/extensions"
install -d "$EXT_DIR"
cp -a "$DIR/osk/osk-tablet/osk-tablet@tablet-linux" "$EXT_DIR/"
cp -a "$DIR/osk/osk-toggle/osk-toggle@opd2409" "$EXT_DIR/"
chown -R "$USER_NAME:$USER_NAME" "$USER_HOME/.local/share/gnome-shell"
bash "$DIR/osk/configure-tablet-osk.sh" "$USER_NAME"

echo "=== 7. ADSP Sensors, 4-Way Auto-Rotation Daemon & GNOME 50 Toggle ==="
bash "$DIR/sensors/setup-sensors.sh" "$USER_NAME"

systemd-hwdb update || true
udevadm control --reload-rules || true
echo "OPD2409_DESKTOP_PACK_INSTALLED_OK"
