#!/bin/bash
# Build build/brightness/Brightness.app: menu-bar brightness for the P15's built-in panel (raw "bklt"
# backlight parameter, see bklt.h). Install: tools/brightness/build.sh --install (copies to ~/Applications and
# starts it; "Open at Login" is a toggle in its menu).
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SRC=$ROOT/tools/brightness
OUT=$ROOT/build/brightness
APP=$OUT/Brightness.app
rm -rf "$APP"; mkdir -p "$APP/Contents/MacOS"
swiftc -O -target x86_64-apple-macos13.0 -import-objc-header "$SRC/bklt.h" "$SRC/Brightness.swift" \
  -framework AppKit -framework IOKit -framework Carbon -framework ServiceManagement -o "$APP/Contents/MacOS/Brightness"
cat > "$APP/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleExecutable</key><string>Brightness</string>
	<key>CFBundleIdentifier</key><string>org.irisxemetal.Brightness</string>
	<key>CFBundleName</key><string>Brightness</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>1.0</string>
	<key>CFBundleVersion</key><string>1</string>
	<key>LSMinimumSystemVersion</key><string>13.0</string>
	<key>LSUIElement</key><true/>
	<key>NSHumanReadableCopyright</key><string>Built-in panel brightness via the raw backlight parameter</string>
</dict>
</plist>
PLIST
plutil -lint "$APP/Contents/Info.plist"
codesign --force --sign - "$APP"
echo "built $APP"
if [ "${1:-}" = "--install" ]; then
  pkill -x Brightness 2>/dev/null || true
  mkdir -p "$HOME/Applications"
  rm -rf "$HOME/Applications/Brightness.app"
  cp -R "$APP" "$HOME/Applications/"
  open "$HOME/Applications/Brightness.app"
  echo "installed and started $HOME/Applications/Brightness.app"
fi
