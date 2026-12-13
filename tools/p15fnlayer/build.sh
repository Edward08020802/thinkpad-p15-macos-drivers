#!/bin/bash
# Build build/p15fnlayer/: P15Keys.kext (x86_64, Command Line Tools SDK, like P15Fan), P15FnLayer.app (the
# Fn layer, an LSUIElement app so Accessibility can be granted to it by name) and p15muteled (F1/F4 mute lights).
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SRC=$ROOT/tools/p15fnlayer
OUT=$ROOT/build/p15fnlayer
SDK=$(xcrun --show-sdk-path)
KH=$SDK/System/Library/Frameworks/Kernel.framework/Headers
CCKEXT=$(dirname "$(xcrun -f clang)")/../lib/clang/$(clang -dumpversion | cut -d. -f1)/lib/darwin/libclang_rt.cc_kext.a
FLAGS=(-arch x86_64 -mmacosx-version-min=26.0 -isysroot "$SDK" -nostdinc -I"$KH" -I"$KH/../PrivateHeaders"
       -mkernel -mno-implicit-float -DKERNEL -DKERNEL_PRIVATE=0 -DDRIVER_PRIVATE -DAPPLE -DNeXT -O2 -g
       -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -fno-common)
rm -rf "$OUT"; mkdir -p "$OUT/obj" "$OUT/P15Keys.kext/Contents/MacOS"
clang -x c "${FLAGS[@]}" -std=c11 -c "$SRC/kmod_info.c" -o "$OUT/obj/kmod_info.o"
clang++ "${FLAGS[@]}" -std=c++17 -fapple-kext -fno-rtti -fno-exceptions -c "$SRC/P15Keys.cpp" -o "$OUT/obj/P15Keys.o"
clang++ -arch x86_64 -mmacosx-version-min=26.0 -isysroot "$SDK" -nostdlib -Xlinker -kext \
  "$OUT/obj/kmod_info.o" "$OUT/obj/P15Keys.o" -L"$SDK/usr/lib" -lkmodc++ -lkmod "$CCKEXT" \
  -o "$OUT/P15Keys.kext/Contents/MacOS/P15Keys"
cp "$SRC/Info.plist" "$OUT/P15Keys.kext/Contents/Info.plist"
plutil -lint "$OUT/P15Keys.kext/Contents/Info.plist"

APP=$OUT/P15FnLayer.app
mkdir -p "$APP/Contents/MacOS"
clang -O2 -Wall -Wextra -Wno-unused-parameter -fobjc-arc -arch x86_64 "$SRC/p15fnlayer.m" \
  -framework AppKit -framework ApplicationServices -framework CoreAudio -framework IOKit \
  -o "$APP/Contents/MacOS/p15fnlayer"
cat > "$APP/Contents/Info.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key><string>p15fnlayer</string>
  <key>CFBundleIdentifier</key><string>org.irisxemetal.p15fnlayer</string>
  <key>CFBundleName</key><string>P15FnLayer</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>1.0</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>LSUIElement</key><true/>
</dict>
</plist>
EOF
codesign -s - -f --identifier org.irisxemetal.p15fnlayer "$APP" >/dev/null
clang -O2 -Wall -Wextra -Wno-unused-parameter -fobjc-arc -arch x86_64 "$SRC/p15muteled.m" \
  -framework AppKit -framework CoreAudio -framework IOKit -o "$OUT/p15muteled"
codesign -s - -f --identifier org.irisxemetal.p15muteled "$OUT/p15muteled" >/dev/null
echo "built $OUT/{P15Keys.kext,P15FnLayer.app,p15muteled}"
