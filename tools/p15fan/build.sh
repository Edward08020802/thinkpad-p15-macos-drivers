#!/bin/bash
# Build build/p15fan/: P15Fan.kext (x86_64, Command Line Tools SDK, like NVBoot), SSDT-P15FAN.aml (mkssdt.py,
# hand-assembled AML) and the p15fand daemon. (kextlibs cannot resolve anything on this Mac, not even for the
# loading NVBoot.kext, so it is not run.)
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SRC=$ROOT/tools/p15fan
OUT=$ROOT/build/p15fan
SDK=$(xcrun --show-sdk-path)
KH=$SDK/System/Library/Frameworks/Kernel.framework/Headers
CCKEXT=$(dirname "$(xcrun -f clang)")/../lib/clang/$(clang -dumpversion | cut -d. -f1)/lib/darwin/libclang_rt.cc_kext.a
FLAGS=(-arch x86_64 -mmacosx-version-min=26.0 -isysroot "$SDK" -nostdinc -I"$KH" -I"$KH/../PrivateHeaders"
       -mkernel -mno-implicit-float -DKERNEL -DKERNEL_PRIVATE=0 -DDRIVER_PRIVATE -DAPPLE -DNeXT -O2 -g
       -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -fno-common)
rm -rf "$OUT"; mkdir -p "$OUT/obj" "$OUT/P15Fan.kext/Contents/MacOS"
clang -x c "${FLAGS[@]}" -std=c11 -c "$SRC/kmod_info.c" -o "$OUT/obj/kmod_info.o"
clang++ "${FLAGS[@]}" -std=c++17 -fapple-kext -fno-rtti -fno-exceptions -c "$SRC/P15Fan.cpp" -o "$OUT/obj/P15Fan.o"
clang++ -arch x86_64 -mmacosx-version-min=26.0 -isysroot "$SDK" -nostdlib -Xlinker -kext \
  "$OUT/obj/kmod_info.o" "$OUT/obj/P15Fan.o" -L"$SDK/usr/lib" -lkmodc++ -lkmod "$CCKEXT" \
  -o "$OUT/P15Fan.kext/Contents/MacOS/P15Fan"
cp "$SRC/Info.plist" "$OUT/P15Fan.kext/Contents/Info.plist"
plutil -lint "$OUT/P15Fan.kext/Contents/Info.plist"
python3 -I "$SRC/mkssdt.py" "$OUT/SSDT-P15FAN.aml"
clang -O2 -Wall -Wextra -arch x86_64 -I"$ROOT/tools/cputemp" -framework IOKit -framework CoreFoundation \
  "$SRC/p15fand.c" -o "$OUT/p15fand"
echo "built $OUT/{P15Fan.kext,SSDT-P15FAN.aml,p15fand}"
