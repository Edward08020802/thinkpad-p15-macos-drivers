#!/bin/bash
# VoodooHDA 3.7.1 "LE" build: the same driver as the OpenCore-injected VoodooHDA_BL, but LINKED against Apple's
# IOAudioFamily (system kernel collection) instead of carrying its own copy of the IOAudio classes. The BL copy is why
# Apple's IOAudioFamily cannot start, which blocks AppleUSBAudio (dock jack) and NMXAudio (NVIDIA DP audio).
# Source: CloverHackyColor/VoodooHDA d9e642d + joevt/MacKernelSDK, as fetched on 2026-11-07 to
# ~/IrisXeMetal/build/audio (src/, MacKernelSDK/). Changes, in the copy only:
#   - headers: the bundled IOAudioFamily 740.1 headers come first (overlay/IOKit/audio), so the vtables match the
#     740.1 binary macOS 26.7.1 ships (the SDK's older headers leave IOAudioEngine slots 15/16 unused).
#   - no LINK_IOGRAPHICSFAMILY and no IOGraphicsFamily dependency (as in BL: no framebuffer notifier).
#   - VoodooHDA personality IOProbeScore 99000 (NMXAudio matches every HDA controller at 5000).
# Output: build/voodoohda-le/dd/Build/Products/Release/VoodooHDA_LE.kext. Install with install-le.sh.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
UP=${UP:-$HOME/IrisXeMetal/build/audio}
B=$ROOT/build/voodoohda-le
mkdir -p "$B"
[ -d "$B/src" ] || cp -R "$UP/src" "$B/src"
[ -d "$B/MacKernelSDK" ] || cp -R "$UP/MacKernelSDK" "$B/MacKernelSDK"
mkdir -p "$B/overlay/IOKit"; ln -sfn ../../src/tranc/IOAudioFamily "$B/overlay/IOKit/audio"
P=$B/src/tranc/Info-LE.plist
[ -f "$P.orig" ] || cp "$P" "$P.orig"
python3 -I - "$P.orig" "$P" <<'EOF'
import plistlib, sys
c = plistlib.load(open(sys.argv[1], 'rb'))
c['OSBundleLibraries'].pop('com.apple.iokit.IOGraphicsFamily', None)
c['IOKitPersonalities']['VoodooHDA']['IOProbeScore'] = 99000
plistlib.dump(c, open(sys.argv[2], 'wb'), sort_keys=False)
EOF
cd "$B/src"
xcodebuild -project tranc/VoodooHDA_LE.xcodeproj -scheme VoodooHDA -configuration Release -derivedDataPath "$B/dd" \
  ARCHS=x86_64 CODE_SIGNING_ALLOWED=NO GCC_PREPROCESSOR_DEFINITIONS= \
  "HEADER_SEARCH_PATHS=$B/overlay $B/MacKernelSDK/Headers" build > "$B/build.log" 2>&1 || { tail -30 "$B/build.log"; exit 1; }
K=$B/dd/Build/Products/Release/VoodooHDA_LE.kext
E=$K/Contents/MacOS/VoodooHDA_LE
# must NOT define the IOAudio classes itself, must need Apple's family
if nm "$E" | grep -qE ' [SDT] __ZN13IOAudioEngine10gMetaClassE'; then echo "STOP: the build carries its own IOAudioEngine"; exit 1; fi
plutil -extract OSBundleLibraries.com\\.apple\\.iokit\\.IOAudioFamily raw "$K/Contents/Info.plist" >/dev/null
echo "built $K: sha256 $(shasum -a 256 "$E" | cut -c1-16), $(stat -f %z "$E") B, $(grep -c 'warning:' "$B/build.log") warnings"
