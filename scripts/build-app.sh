#!/bin/bash
#
# Builds BRoices.app from the Swift package, including the BRoices HAL driver
# bundle that is embedded in Contents/Resources.
#
#   ./scripts/build-app.sh            # release build into ./build/BRoices.app
#   ./scripts/build-app.sh --debug    # debug build
#   ./scripts/build-app.sh --install  # also copy the app to /Applications
#
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
CONFIG="release"
INSTALL=0
for arg in "$@"; do
  case "$arg" in
    --debug) CONFIG="debug" ;;
    --install) INSTALL=1 ;;
    *) echo "Unknown option: $arg" >&2; exit 2 ;;
  esac
done
APP_NAME="BRoices"
BUNDLE_ID="com.brahard.BRoices"
VERSION="1.1"
BUILD_DIR="$ROOT/build"
APP="$BUILD_DIR/$APP_NAME.app"
DRIVER="$APP/Contents/Resources/BRoices.driver"

echo "==> Building Swift package ($CONFIG)"
# The Command Line Tools toolchain needs the native build system.
swift build -c "$CONFIG" --build-system native
BIN_PATH="$(swift build -c "$CONFIG" --build-system native --show-bin-path)"

echo "==> Assembling app bundle"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp "$BIN_PATH/$APP_NAME" "$APP/Contents/MacOS/$APP_NAME"
# Headless scanner helper (crash isolation) + command line tool.
cp "$BIN_PATH/broices-scan" "$APP/Contents/MacOS/broices-scan"
cp "$BIN_PATH/broices-cli" "$APP/Contents/MacOS/broices-cli"
chmod +x "$APP/Contents/MacOS/$APP_NAME" \
         "$APP/Contents/MacOS/broices-scan" \
         "$APP/Contents/MacOS/broices-cli"

cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleInfoDictionaryVersion</key>
  <string>6.0</string>
  <key>CFBundleName</key>
  <string>$APP_NAME</string>
  <key>CFBundleDisplayName</key>
  <string>$APP_NAME</string>
  <key>CFBundleExecutable</key>
  <string>$APP_NAME</string>
  <key>CFBundleIdentifier</key>
  <string>$BUNDLE_ID</string>
  <key>CFBundlePackageType</key>
  <string>APPL</string>
  <key>CFBundleShortVersionString</key>
  <string>$VERSION</string>
  <key>CFBundleVersion</key>
  <string>1</string>
  <key>LSMinimumSystemVersion</key>
  <string>13.0</string>
  <key>LSApplicationCategoryType</key>
  <string>public.app-category.music</string>
  <key>NSPrincipalClass</key>
  <string>NSApplication</string>
  <key>NSHighResolutionCapable</key>
  <true/>
  <key>NSSupportsAutomaticGraphicsSwitching</key>
  <true/>
  <key>NSQuitAlwaysKeepsWindows</key>
  <false/>
  <key>NSMicrophoneUsageDescription</key>
  <string>BRoices memerlukan akses mikrofon untuk memproses suara Anda melalui rantai efek VST3 dan mengirimkannya ke perangkat input virtual BRoices.</string>
  <key>NSHumanReadableCopyright</key>
  <string>Budi Rahardjo (@rahard) · 2026</string>
</dict>
</plist>
PLIST
# Credits panel ("About BRoices"): shows the designer and year.
if [ -f "$ROOT/Resources/Credits.rtf" ]; then
  cp "$ROOT/Resources/Credits.rtf" "$APP/Contents/Resources/Credits.rtf"
fi
printf 'APPL????' > "$APP/Contents/PkgInfo"

echo "==> Building HAL driver bundle"
mkdir -p "$DRIVER/Contents/MacOS"
cp "$ROOT/Driver/Info.plist" "$DRIVER/Contents/Info.plist"
ARCH="$(uname -m)"
clang -bundle -fPIC -O2 \
  -mmacosx-version-min=12.0 -arch "$ARCH" \
  -Wall -Wextra -Wno-unused-parameter \
  -I "$ROOT/Sources/CVST3/include" \
  -o "$DRIVER/Contents/MacOS/BRoicesDriver" \
  "$ROOT/Driver/BRoicesDriver.c" \
  -framework CoreAudio -framework CoreFoundation -framework IOKit
chmod 755 "$DRIVER/Contents/MacOS/BRoicesDriver"
chmod 644 "$DRIVER/Contents/Info.plist"

echo "==> Signing (ad-hoc)"
# Sign the helper binaries and the driver first, then the app bundle itself
# (no hardened runtime or entitlements are needed for local use).
for binary in "$APP/Contents/MacOS/broices-scan" "$APP/Contents/MacOS/broices-cli"; do
  codesign --force --sign - "$binary" >/dev/null 2>&1 || true
done
codesign --force --sign - "$DRIVER" >/dev/null 2>&1 || \
  echo "    warning: ad-hoc signing of the driver failed"
codesign --force --sign - --identifier "$BUNDLE_ID" "$APP" >/dev/null 2>&1 || \
  echo "    warning: ad-hoc signing failed, the app still runs locally"

# Refresh Launch Services so Finder knows about the bundle immediately.
/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "$APP" >/dev/null 2>&1 || true

echo "==> Done: $APP"
echo "    Next: sudo ./scripts/install-driver.sh   (installs the virtual input driver)"
if [ "$INSTALL" -eq 1 ]; then
  echo "==> Installing to /Applications"
  rm -rf "/Applications/$APP_NAME.app"
  cp -R "$APP" "/Applications/$APP_NAME.app"
  echo "    /Applications/$APP_NAME.app"
fi
