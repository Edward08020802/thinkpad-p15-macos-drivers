#!/bin/bash
# Put the RPA-resolving IntelBTPatcher.kext (build/bluetooth, branch rpa-resolve) into the TEST OpenCore only
# (EFI/OC-NVTEST/Kexts). The everyday EFI/OC is never written. The replaced kext is kept next to the build as
# a backup, and --undo puts it back.
#
#   install-test.sh            install the build into EFI/OC-NVTEST
#   install-test.sh --undo     restore the backed-up stock kext into EFI/OC-NVTEST
#   install-test.sh --check    compare EFI/OC-NVTEST's kext with the build and the everyday one (read only)
#
# Note: tools/nvtest/nvtest-oc.sh --refresh re-copies all kexts from EFI/OC and so undoes this install.
set -euo pipefail
ESP_UUID=03F63831-530C-4C9A-9631-06B9F0CD0EA2
BUILD=$HOME/IrisXeMetal/build/bluetooth/IntelBluetoothFirmware/build/Release/IntelBTPatcher.kext
BACKUP_DIR=$HOME/IrisXeMetal/build/bluetooth/backup
mode=${1:-install}
case "$mode" in install|--undo|--check) ;; *) echo "usage: $0 [--undo|--check]" >&2; exit 2;; esac

[ "$mode" = install ] && [ ! -f "$BUILD/Contents/MacOS/IntelBTPatcher" ] && { echo "no build at $BUILD" >&2; exit 1; }

mounted_here=0
mp=$(diskutil info "$ESP_UUID" | awk -F': *' '/Mount Point/{print $2}')
if [ -z "$mp" ]; then
  sudo diskutil mount "$ESP_UUID" >/dev/null; mounted_here=1
  mp=$(diskutil info "$ESP_UUID" | awk -F': *' '/Mount Point/{print $2}')
fi
cleanup() {   # never leave the EFI partition mounted (see notes: a hard reset damaged OC-NVTEST once)
  [ $mounted_here = 1 ] || return 0
  sync
  for _ in 1 2 3 4 5 6; do sudo diskutil unmount "$ESP_UUID" >/dev/null 2>&1 && return 0; sleep 2; done
  echo "WARNING: the EFI partition is STILL MOUNTED; unmount it: sudo diskutil unmount $ESP_UUID" >&2
}
trap cleanup EXIT
[ -n "$mp" ] || { echo "could not mount the EFI partition" >&2; exit 1; }

TEST="$mp/EFI/OC-NVTEST/Kexts/IntelBTPatcher.kext"
EVERY="$mp/EFI/OC/Kexts/IntelBTPatcher.kext"
[ -d "$mp/EFI/OC-NVTEST" ] || { echo "no EFI/OC-NVTEST on the EFI partition" >&2; exit 1; }
ver() { /usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$1/Contents/Info.plist" 2>/dev/null || echo missing; }
sum() { shasum -a 256 "$1/Contents/MacOS/IntelBTPatcher" 2>/dev/null | cut -c1-16 || echo missing; }

case "$mode" in
  --check)
    echo "test     : $(ver "$TEST") $(sum "$TEST")"
    echo "everyday : $(ver "$EVERY") $(sum "$EVERY")"
    echo "build    : $(ver "$BUILD") $(sum "$BUILD")"
    ;;
  install)
    mkdir -p "$BACKUP_DIR"
    if [ ! -d "$BACKUP_DIR/IntelBTPatcher.kext" ]; then
      case "$(ver "$TEST")" in 2.5.[4-9]) true;; *) false;; esac && { echo "test kext is already the patched one and no backup exists; refusing" >&2; exit 1; }
      cp -R "$TEST" "$BACKUP_DIR/"
      echo "backed up stock kext $(ver "$TEST") to $BACKUP_DIR"
    fi
    sudo rm -rf "$TEST"
    COPYFILE_DISABLE=1 sudo cp -R "$BUILD" "$TEST"
    echo "installed into EFI/OC-NVTEST: $(ver "$TEST") $(sum "$TEST") (everyday stays $(ver "$EVERY"))"
    ;;
  --undo)
    [ -d "$BACKUP_DIR/IntelBTPatcher.kext" ] || { echo "no backup in $BACKUP_DIR" >&2; exit 1; }
    sudo rm -rf "$TEST"
    COPYFILE_DISABLE=1 sudo cp -R "$BACKUP_DIR/IntelBTPatcher.kext" "$TEST"
    echo "restored stock kext into EFI/OC-NVTEST: $(ver "$TEST")"
    ;;
esac
