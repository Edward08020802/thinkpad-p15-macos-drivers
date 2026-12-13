#!/bin/bash
# Build build/p15battery/P15Battery.kext: a Lilu plugin (x86_64, macOS 11-26) that makes the P15's ACPI
# battery methods work by splitting wide EC accesses (see P15Battery.cpp). Uses the Lilu sources in
# $HOME/IrisXeMetal/ext/lilu (1.7.2, same as the loaded Lilu) and the MacKernelSDK headers, like
# acidanthera's own plugins. Then checks that every imported symbol resolves against this Mac's kernel
# plus the Lilu.kext on the OpenCore stick (kextlibs).
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SRC=$ROOT/tools/p15battery
OUT=$ROOT/build/p15battery
LILU=${LILU:-$HOME/IrisXeMetal/ext/lilu/Lilu}
KSDK=${KSDK:-$HOME/IrisXeMetal/build/audio/MacKernelSDK}
LILU_KEXT=${LILU_KEXT:-/Volumes/OPENCORE/EFI/OC/Kexts/Lilu.kext}
SDK=$(xcrun --show-sdk-path)
CCKEXT=$(dirname "$(xcrun -f clang)")/../lib/clang/$(clang -dumpversion | cut -d. -f1)/lib/darwin/libclang_rt.cc_kext.a
VER=1.0.1
FLAGS=(-arch x86_64 -mmacosx-version-min=11.0 -isysroot "$SDK" -nostdinc -I"$LILU" -I"$KSDK/Headers"
       -mkernel -mno-implicit-float -fno-builtin -fno-common -fvisibility=hidden -fno-asynchronous-unwind-tables
       -DKERNEL -DKERNEL_PRIVATE=0 -DDRIVER_PRIVATE -DAPPLE -DNeXT -DAPPLE_KEXT_ASSERTIONS=1
       -DPRODUCT_NAME=P15Battery -DMODULE_VERSION=$VER -DLILU_CUSTOM_IOKIT_INIT=1
       -O2 -g -Wall -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override
       -Wno-unknown-warning-option -Wno-ossharedptr-misuse -Wno-vla -Wno-c++11-narrowing -Wno-macro-redefined)
CXX=(-std=c++17 -fapple-kext -fno-rtti -fno-exceptions)
rm -rf "$OUT"; mkdir -p "$OUT/obj" "$OUT/P15Battery.kext/Contents/MacOS"
clang -x c "${FLAGS[@]}" -std=c11 -c "$SRC/kmod_info.c" -o "$OUT/obj/kmod_info.o"
clang++ "${FLAGS[@]}" "${CXX[@]}" -c "$LILU/Library/plugin_start.cpp" -o "$OUT/obj/plugin_start.o"
clang++ "${FLAGS[@]}" "${CXX[@]}" -c "$SRC/P15Battery.cpp" -o "$OUT/obj/P15Battery.o"
clang++ -arch x86_64 -mmacosx-version-min=11.0 -isysroot "$SDK" -nostdlib -Xlinker -kext -static \
  "$OUT/obj/kmod_info.o" "$OUT/obj/plugin_start.o" "$OUT/obj/P15Battery.o" \
  -L"$KSDK/Library/x86_64" -lkmod -L"$SDK/usr/lib" -lkmodc++ "$CCKEXT" \
  -o "$OUT/P15Battery.kext/Contents/MacOS/P15Battery"
cp "$SRC/Info.plist" "$OUT/P15Battery.kext/Contents/Info.plist"
plutil -lint "$OUT/P15Battery.kext/Contents/Info.plist"
if [ -d "$LILU_KEXT" ]; then
  REPO=$(mktemp -d); cp -R "$LILU_KEXT" "$REPO/"
  echo "kextlibs (undefined symbols should be none):"
  kextlibs -xml -undef-symbols -r "$REPO" "$OUT/P15Battery.kext" || true
  rm -rf "$REPO"
fi
echo "built $OUT/P15Battery.kext"
