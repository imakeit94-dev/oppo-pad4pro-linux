#!/usr/bin/env bash
# Configure reliable tablet virtual keyboard (OSK) across Chrome, Firefox,
# Electron, Qt, and any XWayland app on OPD2409 Ubuntu 26.04 + GNOME 50.
set -euo pipefail

USER_NAME="${1:-opd}"
USER_HOME="$(getent passwd "$USER_NAME" | cut -d: -f6)"
USER_UID="$(id -u "$USER_NAME")"

if [ -z "$USER_HOME" ] || [ ! -d "$USER_HOME" ]; then
  echo "User $USER_NAME not found" >&2
  exit 1
fi

# 1. User-level Chrome desktop launcher override with Wayland + text-input-v3
CHROME_FLAGS="--ozone-platform=wayland --enable-wayland-ime --wayland-text-input-version=3"
APP_DIR="$USER_HOME/.local/share/applications"
mkdir -p "$APP_DIR" "$USER_HOME/.config/environment.d"

for src in /usr/share/applications/google-chrome.desktop /usr/share/applications/chromium.desktop; do
  if [ -f "$src" ]; then
    base="$(basename "$src")"
    dst="$APP_DIR/$base"
    python3 - "$src" "$dst" "$CHROME_FLAGS" <<'PY'
import sys
src, dst, flags = sys.argv[1], sys.argv[2], sys.argv[3]
out = []
with open(src, "r", encoding="utf-8") as f:
    for line in f:
        if line.startswith("Exec=") and "--enable-wayland-ime" not in line:
            parts = line.rstrip("\n").split(" ", 1)
            if len(parts) == 2:
                line = f"{parts[0]} {flags} {parts[1]}\n"
            else:
                line = f"{parts[0]} {flags}\n"
        out.append(line)
with open(dst, "w", encoding="utf-8") as f:
    f.writelines(out)
PY
    echo "Updated $dst with Wayland text-input-v3 flags"
  fi
done

# 2. Chrome/Chromium flags files (respected by wrapper launchers)
for cfg in "$USER_HOME/.config/chrome-flags.conf" "$USER_HOME/.config/chromium-flags.conf"; do
  cat > "$cfg" <<'EOF'
--ozone-platform=wayland
--enable-wayland-ime
--wayland-text-input-version=3
EOF
done

# 3. Global Wayland session environment for Electron / Qt / Firefox / GTK apps
cat > "$USER_HOME/.config/environment.d/90-opd-tablet-wayland.conf" <<'EOF'
ELECTRON_OZONE_PLATFORM_HINT=wayland
QT_QPA_PLATFORM=wayland
MOZ_ENABLE_WAYLAND=1
EOF

chown -R "$USER_NAME:$USER_NAME" "$USER_HOME/.local/share/applications" "$USER_HOME/.config/environment.d" \
  "$USER_HOME/.config/chrome-flags.conf" "$USER_HOME/.config/chromium-flags.conf"

# 4. Enable GNOME screen keyboard + osk-tablet + osk-toggle in user session if running
if [ -S "/run/user/$USER_UID/bus" ]; then
  sudo -u "$USER_NAME" env \
    XDG_RUNTIME_DIR="/run/user/$USER_UID" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$USER_UID/bus" \
    bash -c '
      gsettings set org.gnome.desktop.a11y.applications screen-keyboard-enabled true
      gnome-extensions enable osk-tablet@tablet-linux 2>/dev/null || true
      gnome-extensions enable osk-toggle@opd2409 2>/dev/null || true
      echo "screen-keyboard-enabled=$(gsettings get org.gnome.desktop.a11y.applications screen-keyboard-enabled)"
      echo "enabled-extensions=$(gsettings get org.gnome.shell enabled-extensions)"
      gnome-extensions info osk-toggle@opd2409 2>/dev/null || true
    '
else
  echo "No live GNOME session for $USER_NAME; config files staged for next login."
fi
echo "CONFIGURE_TABLET_OSK_OK"
