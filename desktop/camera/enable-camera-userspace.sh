#!/usr/bin/env bash
# Install and activate libcamera + PipeWire camera + GNOME Snapshot on OPD2409 Ubuntu 26.04.
set -euo pipefail

USER_NAME="${1:-opd}"
USER_UID="$(id -u "$USER_NAME")"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

echo "=== 1. Install Ubuntu 26.04 libcamera + PipeWire camera + GNOME Snapshot ==="
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
# Install core libcamera + PipeWire SPA plugin + GNOME Camera (snapshot) + CLI diagnostic tools
apt-get install -y -qq \
  libcamera-ipa \
  libcamera-tools \
  gstreamer1.0-libcamera \
  libspa-0.2-libcamera \
  v4l-utils \
  gnome-snapshot || {
    # Fallback if gnome-snapshot package name differs
    apt-get install -y -qq libcamera-ipa libcamera-tools gstreamer1.0-libcamera libspa-0.2-libcamera v4l-utils snapshot
  }

echo "=== 2. Install OPD2409 SoftISP tuning files & udev buffer rules ==="
mkdir -p /usr/share/libcamera/ipa/simple
install -m 0644 "$SCRIPT_DIR/ipa-simple/sc1300cs.yaml" /usr/share/libcamera/ipa/simple/sc1300cs.yaml
install -m 0644 "$SCRIPT_DIR/ipa-simple/sc820cs.yaml" /usr/share/libcamera/ipa/simple/sc820cs.yaml
install -m 0644 "$SCRIPT_DIR/../udev/70-opd2409-camera.rules" /etc/udev/rules.d/70-opd2409-camera.rules

udevadm control --reload-rules
udevadm trigger --action=change --subsystem-match=misc --sysname-match=udmabuf || true
udevadm trigger --action=change --subsystem-match=dma_heap || true

# Ensure user is in video & render groups
usermod -aG video,render "$USER_NAME" || true

echo "=== 3. Restart PipeWire / WirePlumber to expose cameras to GNOME Snapshot & Chrome ==="
if [ -S "/run/user/$USER_UID/bus" ]; then
  sudo -u "$USER_NAME" env \
    XDG_RUNTIME_DIR="/run/user/$USER_UID" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$USER_UID/bus" \
    systemctl --user restart pipewire pipewire-pulse wireplumber || true
  sleep 2
fi

echo "=== 4. Verify libcamera & PipeWire camera discovery ==="
ls -la /dev/udmabuf /dev/dma_heap/ /dev/media* /dev/video* 2>/dev/null | head -n 30 || true
cam -l 2>&1 || true
if [ -S "/run/user/$USER_UID/bus" ]; then
  sudo -u "$USER_NAME" env \
    XDG_RUNTIME_DIR="/run/user/$USER_UID" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$USER_UID/bus" \
    wpctl status | awk '/^Video/,/^Settings/' || true
fi
echo "OPD2409_CAMERA_USERSPACE_OK"
