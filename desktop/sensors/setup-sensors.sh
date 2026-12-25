#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Configure ADSP sensors (accelerometer, ambient light, gyro, compass) +
# 4-way auto-rotation daemon + GNOME 50 top-bar / Quick Settings toggle on OPD2409.
#
# Notes:
#   - Requires `erhai-sensors` from the SM8750 OSS APT repository.
#   - Imports the sensor registry read-only directly from this device's own
#     `/dev/disk/by-partlabel/persist` partition (no proprietary blobs in git).
#   - ADSP reads its sensor registry on first attach after boot; if this is the
#     first time importing the registry, reboot once for live sensor readings.
#
# Usage:
#   sudo bash desktop/sensors/setup-sensors.sh [username]
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
  echo "Please run as root (sudo bash $0 [username])" >&2
  exit 1
fi

USER_NAME="${1:-${SUDO_USER:-opd}}"
USER_HOME="$(getent passwd "$USER_NAME" | cut -d: -f6)"
USER_UID="$(id -u "$USER_NAME")"
if [ -z "$USER_HOME" ] || [ ! -d "$USER_HOME" ]; then
  echo "User '$USER_NAME' not found. Pass your Ubuntu username as argument 1." >&2
  exit 1
fi

DIR="$(cd "$(dirname "$0")" && pwd)"

echo "=== 1. Ensure fastrpc loads at boot & install verified OPD2409 mount matrix ==="
install -d /etc/modules-load.d /etc/udev/rules.d /etc/systemd/system/erhai-sensors-rpcd.service.d
install -m 0644 "$DIR/opd2409-sensors.conf" /etc/modules-load.d/opd2409-sensors.conf
install -m 0644 "$DIR/82-opd2409-sensors.rules" /etc/udev/rules.d/82-opd2409-sensors.rules
install -m 0644 "$DIR/10-opd2409-boot-retry.conf" /etc/systemd/system/erhai-sensors-rpcd.service.d/10-opd2409-boot-retry.conf

echo "=== 2. Install 4-way auto-rotation daemon + GNOME 50 toggle extension ==="
install -m 0755 "$DIR/opd2409-autorotate" /usr/local/bin/opd2409-autorotate

install -d "$USER_HOME/.config/systemd/user" "$USER_HOME/.config/systemd/user/graphical-session.target.wants"
install -m 0644 "$DIR/opd2409-autorotate.service" "$USER_HOME/.config/systemd/user/opd2409-autorotate.service"
ln -sfn "../opd2409-autorotate.service" \
  "$USER_HOME/.config/systemd/user/graphical-session.target.wants/opd2409-autorotate.service"

EXT_DIR="$USER_HOME/.local/share/gnome-shell/extensions"
install -d "$EXT_DIR"
rm -rf "$EXT_DIR/autorotate-toggle@opd2409"
cp -a "$DIR/autorotate-toggle/autorotate-toggle@opd2409" "$EXT_DIR/"

chown -R "$USER_NAME:$USER_NAME" "$USER_HOME/.config/systemd" "$USER_HOME/.local/share/gnome-shell"

echo "=== 3. Import sensor registry from this device's own persist partition (read-only) ==="
if ! command -v erhai-sensors-import-registry >/dev/null 2>&1; then
  echo "INFO: 'erhai-sensors' package is not installed yet."
  echo "      Install it first (sudo apt update && sudo apt install erhai-sensors), then re-run this script"
  echo "      to import the local sensor registry from PARTLABEL=persist."
elif [ -b /dev/disk/by-partlabel/persist ]; then
  MNT="$(mktemp -d /tmp/opd2409-persist.XXXXXX)"
  SOCINFO="$(mktemp -d /tmp/opd2409-socinfo.XXXXXX)"
  cleanup() {
    umount "$MNT" 2>/dev/null || true
    rmdir "$MNT" 2>/dev/null || true
    rm -rf "$SOCINFO" 2>/dev/null || true
  }
  trap cleanup EXIT

  # Verified OPD2409 SM8750P socinfo attributes (used by ADSP sensor JSON filter rules)
  printf 'MTP\n'     > "$SOCINFO/hw_platform"
  printf 'Unknown\n' > "$SOCINFO/platform_subtype"
  printf '0\n'       > "$SOCINFO/platform_subtype_id"
  printf '65536\n'   > "$SOCINFO/platform_version"
  printf '639\n'     > "$SOCINFO/soc_id"
  printf '2.0\n'     > "$SOCINFO/revision"

  if mount -o ro /dev/disk/by-partlabel/persist "$MNT"; then
    if [ -d "$MNT/sensors/registry/registry" ]; then
      erhai-sensors-import-registry --from "$MNT/sensors/registry/registry" --socinfo "$SOCINFO"
      echo "Sensor registry imported cleanly from PARTLABEL=persist (read-only)."
    else
      echo "WARN: $MNT/sensors/registry/registry not found; skipping registry import." >&2
    fi
  else
    echo "WARN: failed to mount /dev/disk/by-partlabel/persist read-only; skipping registry import." >&2
  fi
else
  echo "WARN: /dev/disk/by-partlabel/persist not present; skipping registry import." >&2
fi

# Enable GNOME Shell extension & user daemon if graphical session bus is active
if [ -S "/run/user/$USER_UID/bus" ]; then
  sudo -u "$USER_NAME" XDG_RUNTIME_DIR="/run/user/$USER_UID" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$USER_UID/bus" \
    python3 -c '
from gi.repository import Gio
s = Gio.Settings.new("org.gnome.shell")
exts = list(s.get_strv("enabled-extensions"))
if "autorotate-toggle@opd2409" not in exts:
    exts.append("autorotate-toggle@opd2409")
    s.set_strv("enabled-extensions", exts)
' || true
  sudo -u "$USER_NAME" XDG_RUNTIME_DIR="/run/user/$USER_UID" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$USER_UID/bus" \
    systemctl --user daemon-reload || true
  sudo -u "$USER_NAME" XDG_RUNTIME_DIR="/run/user/$USER_UID" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$USER_UID/bus" \
    systemctl --user enable --now opd2409-autorotate.service || true
fi

systemctl daemon-reload || true
udevadm control --reload-rules || true
echo "OPD2409_SENSORS_SETUP_OK"
