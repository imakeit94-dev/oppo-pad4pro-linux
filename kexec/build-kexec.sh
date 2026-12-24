#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Build the OPD2409 zero-flash kexec userspace loader (opd_kexec_load) and
# optionally the GKI 6.6 kernel module (opd_kexec_gki66.ko).
#
# Usage:
#   # 1. Build static ARM64 opd_kexec_load:
#   bash kexec/build-kexec.sh
#
#   # 2. Also build opd_kexec_gki66.ko against a prepared Android 16 GKI 6.6 KDIR:
#   KDIR=/path/to/android16-6.6-out LLVM=1 bash kexec/build-kexec.sh
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
OUT_DIR="${OUT_DIR:-$DIR/../build/kexec}"
mkdir -p "$OUT_DIR"

CC_BIN="${CC:-aarch64-linux-gnu-gcc}"
if [ "$(uname -m)" = "aarch64" ] && command -v gcc >/dev/null 2>&1; then
  CC_BIN="${CC:-gcc}"
fi

echo "=== Building static ARM64 opd_kexec_load with $CC_BIN ==="
"$CC_BIN" -static -O2 -Wall -Wextra -Werror \
  "$DIR/opd_kexec_load.c" -o "$OUT_DIR/opd_kexec_load"
ls -lh "$OUT_DIR/opd_kexec_load"

if [ -n "${KDIR:-}" ]; then
  echo "=== Building opd_kexec_gki66.ko against KDIR=$KDIR ==="
  make -C "$KDIR" M="$DIR" ARCH=arm64 LLVM="${LLVM:-1}" modules
  cp "$DIR/opd_kexec_gki66.ko" "$OUT_DIR/opd_kexec_gki66.ko"
  ls -lh "$OUT_DIR/opd_kexec_gki66.ko"
else
  echo "NOTE: KDIR not set; skipped opd_kexec_gki66.ko."
  echo "To build the GKI 6.6 LKM matching your tablet's ColorOS kernel version:"
  echo "  KDIR=/path/to/gki-6.6-build-dir LLVM=1 bash kexec/build-kexec.sh"
fi
