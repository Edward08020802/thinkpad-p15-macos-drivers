#!/bin/bash
# Build build/cputemp/CPUTemp.app (menu-bar CPU temperature from the SMC) and build/cputemp/smcdump (CLI).
# Install: tools/cputemp/build.sh --install  (copies to ~/Applications and starts it)
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SRC=$ROOT/tools/cputemp
OUT=$ROOT/build/cputemp
APP=$OUT/CPUTemp.app
mkdir -p "$OUT"
clang -O2 -Wall -Wextra -o "$OUT/smcdump" "$SRC/smcdump.c" -framework IOKit
rm -rf "$APP"; mkdir -p "$APP/Contents/MacOS"
swiftc -O -target x86_64-apple-macos13.0 -import-objc-header "$SRC/smc.h" "$SRC/CPUTemp.swift" \
  -framework AppKit -framework IOKit -framework ServiceManagement -o "$APP/Contents/MacOS/CPUTemp"
cat > "$APP/Contents/Info.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleExecutable</key><string>CPUTemp</string>
	<key>CFBundleIdentifier</key><string>org.irisxemetal.CPUTemp</string>
	<key>CFBundleName</key><string>CPUTemp</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>1.0</string>
	<key>CFBundleVersion</key><string>1</string>
	<key>LSMinimumSystemVersion</key><string>13.0</string>
	<key>LSUIElement</key><true/>
	<key>NSHumanReadableCopyright</key><string>CPU temperature in the menu bar (SMC keys from VirtualSMC SMCProcessor)</string>
</dict>
</plist>
EOF
plutil -lint "$APP/Contents/Info.plist"
codesign --force --sign - "$APP"
echo "built $APP"
if [ "${1:-}" = "--install" ]; then
  pkill -x CPUTemp 2>/dev/null || true
  mkdir -p "$HOME/Applications"
  rm -rf "$HOME/Applications/CPUTemp.app"
  cp -R "$APP" "$HOME/Applications/"
  open "$HOME/Applications/CPUTemp.app"
  echo "installed and started $HOME/Applications/CPUTemp.app"
fi
