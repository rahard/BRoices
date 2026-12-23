#!/bin/bash
#
# End-to-end check of the BRoices audio path:
#   app -> shared memory -> HAL driver -> CoreAudio client
#
#   ./scripts/verify-audio.sh
#
# Requires the driver to be installed (sudo ./scripts/install-driver.sh) and
# the BRoices app to be running.
#
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$ROOT/build/verify"
mkdir -p "$OUT"

echo "==> Building probes"
clang -O2 -o "$OUT/shmread" "$ROOT/scripts/verify/shmread.c"
clang -O2 -o "$OUT/devio" "$ROOT/scripts/verify/devio.c" \
  -framework CoreAudio -framework CoreFoundation -lm

echo "==> Shared memory (app producer -> ring)"
"$OUT/shmread" | sed -n '1,4p'

echo "==> CoreAudio client (ring -> HAL driver -> client)"
if ! "$OUT/devio"; then
  echo "    Driver/perangkat BRoices tidak ditemukan." >&2
  exit 1
fi

echo "==> Selesai. 'peak' harus > 0 saat mikrofon menangkap suara."
