#!/bin/bash
# Put the VoodooHDA LE build (build-le.sh) into /Library/Extensions + the auxiliary kernel collection, or take it out.
#   install-le.sh            install. TEST STARTER ONLY (kern.bootargs nvtest=1). Takes effect at the next restart.
#                            Pair it with the TEST config changes (otherwise the OpenCore-injected BL still wins):
#                              tools/nvtest/nvtest-oc.sh --kext VoodooHDA.kext off
#                            Optional: nvtest-oc.sh --arg +nmxaudio=2 (NMXAudio only on NVIDIA HDMI/DP). Without it
#                            NMXAudio (probe score 5000) also matches the Intel HDA, but LE (99000) is probed first,
#                            so NMXAudio only takes the laptop codec if LE does not load: a fallback, not a conflict.
#   install-le.sh --undo     remove /Library/Extensions/VoodooHDA_LE.kext and rebuild the collection. Works from any
#                            boot. Put the TEST config back too: --kext VoodooHDA.kext on (and --arg -nmxaudio=2 if it was set).
#   install-le.sh --status   on disk / in the collection / loaded
# /Library/Extensions is shared by BOTH boots. On the everyday boot OpenCore still injects VoodooHDA_BL (same bundle id
# org.voodoo.driver.VoodooHDA) before the aux collection loads, so the LE copy is not used there.
# Touches only /Library/Extensions/VoodooHDA_LE.kext and /Library/KernelCollections/AuxiliaryKernelExtensions.kc
# (rebuilt from ALL of /Library/Extensions, the same way tools/nvdpmst/install32.sh does; NVRMFB.kext is not touched).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
NEW=${NEW:-$ROOT/build/voodoohda-le/dd/Build/Products/Release/VoodooHDA_LE.kext}
EXT=/Library/Extensions
DEST=$EXT/VoodooHDA_LE.kext
ID=org.voodoo.driver.VoodooHDA
KC=/Library/KernelCollections/AuxiliaryKernelExtensions.kc
K=/System/Library/Kernels/kernel
KB=/System/Library/KernelCollections/BootKernelExtensions.kc
KS=/System/Library/KernelCollections/SystemKernelExtensions.kc
BKROOT=$ROOT/build/voodoohda-le/backups
fail() { echo "STOP: $*"; exit 1; }
ids() { kmutil inspect -a x86_64 -A "$1" 2>/dev/null | grep -oE '^[A-Za-z0-9_.-]+\.[A-Za-z0-9_.-]+' | sort -u; }
sha() { shasum -a 256 "$1/Contents/MacOS/VoodooHDA_LE" 2>/dev/null | cut -c1-16 || echo none; }

status() {
  echo "on disk:    $([ -d "$DEST" ] && echo "$DEST ($(sha "$DEST"))" || echo "no $DEST")"
  echo "collection: $(stat -f '%Sm %z B' "$KC" 2>/dev/null || echo missing); $ID $(ids "$KC" | grep -Fxq "$ID" && echo IN it || echo not in it)"
  local l; l=$(kextstat 2>/dev/null | grep -F " $ID " | awk '{print $2" "$3}' || true)
  if [ -z "$l" ]; then echo "loaded:     $ID not loaded"
  else case "$l" in *0xffffff8*) echo "loaded:     $ID from the boot collection = OpenCore's VoodooHDA_BL";;
                    *) echo "loaded:     $ID at $l (aux collection = LE)";; esac; fi
  echo "IOAudioFamily: $(kextstat 2>/dev/null | grep -c com.apple.iokit.IOAudioFamily) loaded line(s); AppleUSBAudio: $(kextstat 2>/dev/null | grep -c com.apple.driver.AppleUSBAudio); NMXAudio: $(kextstat 2>/dev/null | grep -c com.nullmoth.NMXAudio)"
}

busy() {   # another install (install32.sh / nullmoth install.sh / kmutil) running now?
  pgrep -fl 'kmutil create|install32\.sh|nullmoth.*install\.sh|kextcache' 2>/dev/null | grep -v pgrep || true
}

rebuild_kc() {   # <must contain id or "-"> <must lack id or "-">: build beside the live one, check, then swap
  local want=$1 lack=$2 new="$KC.p15-new" log; log=$(mktemp -t p15kc)
  local karg=(--allow-missing-kdk); [ -f "$K" ] && karg+=(--kernel "$K")
  local before; before=$(ids "$KC" | grep -Fxv "$ID" || true)
  sudo rm -f "$new"
  sudo kmutil create -n aux --volume-root / "${karg[@]}" -B "$KB" -S "$KS" --repository "$EXT" -A "$new" -z >"$log" 2>&1 \
    || { tail -20 "$log"; sudo rm -f "$new"; return 1; }
  sudo test -s "$new" || { echo "kmutil produced no collection"; return 1; }
  local after; after=$(ids "$new")
  local missing; missing=$(comm -23 <(echo "$before") <(echo "$after") || true)
  if [ -n "$missing" ]; then echo "the new collection lacks: $missing"; tail -20 "$log"; sudo rm -f "$new"; return 1; fi
  if [ "$want" != - ] && ! echo "$after" | grep -Fxq "$want"; then echo "$want is not in the new collection"; tail -20 "$log"; sudo rm -f "$new"; return 1; fi
  if [ "$lack" != - ] && echo "$after" | grep -Fxq "$lack"; then echo "$lack is still in the new collection"; sudo rm -f "$new"; return 1; fi
  sudo mv -f "$new" "$KC"
  echo "ok: collection rebuilt ($(echo "$after" | wc -l | tr -d ' ') kexts; all previous ones kept)"
}

case "${1:-}" in
--status) status ;;
--undo)
  b=$(busy); [ -z "$b" ] || fail "another install is running: $b"
  [ -d "$DEST" ] || echo "note: $DEST is not there; rebuilding the collection anyway"
  sudo rm -rf "$DEST"
  rebuild_kc - "$ID" || fail "collection rebuild failed; saved collections: $BKROOT/*/AuxiliaryKernelExtensions.kc (sudo cp -p one to $KC)"
  status; echo "Restart to drop VoodooHDA LE. Put the TEST config back: nvtest-oc.sh --kext VoodooHDA.kext on" ;;
"")
  case " $(sysctl -n kern.bootargs) " in *" nvtest=1 "*) ;; *) fail "this is the EVERYDAY boot; install only from the test starter (macOS NVIDIA TEST)";; esac
  [ -f "$NEW/Contents/MacOS/VoodooHDA_LE" ] || fail "no build at $NEW (run tools/voodoohda/build-le.sh)"
  plutil -lint "$NEW/Contents/Info.plist" >/dev/null || fail "bad Info.plist in $NEW"
  [ "$(plutil -extract CFBundleIdentifier raw "$NEW/Contents/Info.plist")" = "$ID" ] || fail "bundle id is not $ID"
  plutil -extract OSBundleLibraries.com\\.apple\\.iokit\\.IOAudioFamily raw "$NEW/Contents/Info.plist" >/dev/null \
    || fail "$NEW does not link Apple's IOAudioFamily (is it the BL build?)"
  for x in "$EXT"/*.kext; do
    [ "$x" = "$DEST" ] && continue
    [ "$(plutil -extract CFBundleIdentifier raw "$x/Contents/Info.plist" 2>/dev/null)" != "$ID" ] || fail "$x has the same bundle id"
  done
  b=$(busy); [ -z "$b" ] || fail "another install is running: $b"
  bk=$BKROOT/$(date +%Y%m%d-%H%M%S); mkdir -p "$bk"
  sudo cp -p "$KC" "$bk/AuxiliaryKernelExtensions.kc"; sudo chown "$(id -u)" "$bk/AuxiliaryKernelExtensions.kc"
  ids "$KC" > "$bk/collection-ids.txt"
  echo "backup: $bk (collection $(stat -f %z "$bk/AuxiliaryKernelExtensions.kc") B, $(wc -l < "$bk/collection-ids.txt" | tr -d ' ') kexts)"
  sudo rm -rf "$DEST.p15-tmp"; sudo ditto "$NEW" "$DEST.p15-tmp"
  sudo chown -R root:wheel "$DEST.p15-tmp"; sudo chmod -R 755 "$DEST.p15-tmp"   # kmutil skips kexts not owned by root
  sudo rm -rf "$DEST"; sudo mv "$DEST.p15-tmp" "$DEST"
  if ! rebuild_kc "$ID" -; then
    echo "collection rebuild failed: removing $DEST again (the live collection was not replaced)"
    sudo rm -rf "$DEST"; exit 1
  fi
  status
  echo "NEXT: nvtest-oc.sh --kext VoodooHDA.kext off; restart through \"macOS NVIDIA TEST (OpenCore)\""
  ;;
*) fail "usage: install-le.sh [--undo|--status]" ;;
esac
