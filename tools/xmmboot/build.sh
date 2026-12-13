#!/bin/bash
# Build build/xmmboot/XMMBoot.kext (thin kernel side of the 4G modem port) and build/xmmboot/xmmctl (root tool).
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SRC=$ROOT/tools/xmmboot
OUT=$ROOT/build/xmmboot
SDK=$(xcrun --show-sdk-path)
KH=$SDK/System/Library/Frameworks/Kernel.framework/Headers
CCKEXT=$(dirname "$(xcrun -f clang)")/../lib/clang/$(clang -dumpversion | cut -d. -f1)/lib/darwin/libclang_rt.cc_kext.a
FLAGS=(-arch x86_64 -mmacosx-version-min=26.0 -isysroot "$SDK" -nostdinc -I"$KH" -I"$KH/../PrivateHeaders"
       -mkernel -mno-implicit-float -DKERNEL -DKERNEL_PRIVATE=0 -DDRIVER_PRIVATE -DAPPLE -DNeXT -O2 -g
       -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -fno-common)
rm -rf "$OUT"; mkdir -p "$OUT/obj" "$OUT/XMMBoot.kext/Contents/MacOS"
clang -x c "${FLAGS[@]}" -std=c11 -c "$SRC/kmod_info.c" -o "$OUT/obj/kmod_info.o"
clang++ "${FLAGS[@]}" -std=c++17 -fapple-kext -fno-rtti -fno-exceptions -c "$SRC/XMMBoot.cpp" -o "$OUT/obj/XMMBoot.o"
clang++ -arch x86_64 -mmacosx-version-min=26.0 -isysroot "$SDK" -nostdlib -Xlinker -kext \
  "$OUT/obj/kmod_info.o" "$OUT/obj/XMMBoot.o" -L"$SDK/usr/lib" -lkmodc++ -lkmod "$CCKEXT" \
  -o "$OUT/XMMBoot.kext/Contents/MacOS/XMMBoot" 2>&1 | grep -v "was built for newer 'macOS' version" || true
cp "$SRC/Info.plist" "$OUT/XMMBoot.kext/Contents/Info.plist"
plutil -lint "$OUT/XMMBoot.kext/Contents/Info.plist"
clang -O2 -Wall -Wextra -o "$OUT/xmmctl" "$SRC/xmmctl.c" -framework IOKit
echo "built $OUT/XMMBoot.kext and $OUT/xmmctl"
clang -O2 -Wall -Wextra -Wno-unused-result -o "$OUT/xmmd" "$SRC/xmmd.c" -framework IOKit
