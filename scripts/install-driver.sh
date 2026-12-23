#!/bin/bash
#
# Installs the BRoices HAL driver so macOS (coreaudiod) publishes the
# "BRoices" virtual audio input device, then restarts coreaudiod.
#
#   sudo ./scripts/install-driver.sh
#
# The driver is copied from build/BRoices.app (or /Applications/BRoices.app)
# into /Library/Audio/Plug-Ins/HAL/BRoices.driver.
#
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

if [ "$(id -u)" -ne 0 ]; then
  echo "Installer harus dijalankan sebagai root (gunakan sudo)." >&2
  exec sudo "$0" "$@"
fi

SOURCE=""
for candidate in \
  "$ROOT/build/BRoices.app/Contents/Resources/BRoices.driver" \
  "/Applications/BRoices.app/Contents/Resources/BRoices.driver"; do
  if [ -x "$candidate/Contents/MacOS/BRoicesDriver" ]; then
    SOURCE="$candidate"
    break
  fi
done
if [ -z "$SOURCE" ]; then
  echo "BRoices.driver tidak ditemukan. Jalankan ./scripts/build-app.sh terlebih dahulu." >&2
  exit 1
fi

DEST_DIR="/Library/Audio/Plug-Ins/HAL"
DEST="$DEST_DIR/BRoices.driver"

echo "==> Memasang driver:"
echo "    $SOURCE"
echo " -> $DEST"
mkdir -p "$DEST_DIR"
chmod 755 "$DEST_DIR"
rm -rf "$DEST"
cp -R "$SOURCE" "$DEST"
chown -R root:wheel "$DEST"
find "$DEST" -type d -exec chmod 755 {} +
find "$DEST" -type f -exec chmod 644 {} +
chmod 755 "$DEST/Contents/MacOS/BRoicesDriver"

echo "==> Memulai ulang coreaudiod"
launchctl kickstart -k system/com.apple.audio.coreaudiod 2>/dev/null || killall coreaudiod || true
sleep 1

if system_profiler SPAudioDataType 2>/dev/null | grep -q "BRoices"; then
  echo "==> Selesai: perangkat input \"BRoices\" sekarang terdaftar."
else
  echo "==> Driver terpasang. Jika perangkat belum muncul, coba: sudo killall coreaudiod"
fi
echo "    Buka aplikasi BRoices, lalu pilih input \"BRoices\" di Zoom, Google Meet, OBS, atau aplikasi rekaman."
