#!/bin/bash
# Install P15SleepGuard.kext (run tools/p15sleepguard/build.sh first) on the internal EFI partition.
#
#   install.sh               TEST STARTER only: Kernel>Add entry in EFI/OC-NVTEST/config.plist.
#   install.sh --everyday    additionally add the entry to the everyday EFI/OC/config.plist (only after the
#                            guard has proven itself from the test starter).
#   install.sh --uninstall   remove the entry from both configs and delete the kext folders.
#   install.sh --status      show where it is installed (changes nothing).
#
# The kext FOLDER is copied to both EFI/OC/Kexts and EFI/OC-NVTEST/Kexts: nvtest-oc.sh --refresh mirrors
# EFI/OC into EFI/OC-NVTEST with --delete, and OpenCore halts on an injected kext whose folder is missing.
# A folder without a Kernel>Add entry is inert, so the everyday boot is unchanged unless --everyday is given.
# Backups before the first change: config.before-p15sleepguard.plist next to each config (+ build/esp_backups).
# One boot without it: boot-arg -p15sgoff. After the reboot: tools/p15sleepguard/status.sh
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/build/p15sleepguard
ESP_UUID=03F63831-530C-4C9A-9631-06B9F0CD0EA2
BACKUP=config.before-p15sleepguard.plist
PB=/usr/libexec/PlistBuddy
mode=${1:-}
case "$mode" in ""|--everyday|--uninstall|--status) ;; *) sed -n '2,15p' "$0"; exit 2 ;; esac

mounted_here=0
mp=$(diskutil info "$ESP_UUID" | awk -F': *' '/Mount Point/{print $2}')
if [ -z "$mp" ]; then
  sudo diskutil mount "$ESP_UUID" >/dev/null; mounted_here=1
  mp=$(diskutil info "$ESP_UUID" | awk -F': *' '/Mount Point/{print $2}')
fi
cleanup() { if [ $mounted_here = 1 ]; then sync; sudo diskutil unmount "$ESP_UUID" >/dev/null || true; fi; }
trap cleanup EXIT
EVERY="$mp/EFI/OC"; TEST="$mp/EFI/OC-NVTEST"
[ -f "$EVERY/config.plist" ] || { echo "no $EVERY/config.plist"; exit 1; }
[ -f "$TEST/config.plist" ] || { echo "no $TEST/config.plist (test starter missing: tools/nvtest/nvtest-oc.sh --deploy)"; exit 1; }

entry_index() {   # index of the P15SleepGuard entry in Kernel>Add of config $1, or nothing
  local c=$1 i=0
  while $PB -c "Print :Kernel:Add:$i:BundlePath" "$c" >/dev/null 2>&1; do
    [ "$($PB -c "Print :Kernel:Add:$i:BundlePath" "$c")" = P15SleepGuard.kext ] && { echo $i; return; }
    i=$((i+1))
  done
}
count_entries() { local c=$1 i=0; while $PB -c "Print :Kernel:Add:$i:BundlePath" "$c" >/dev/null 2>&1; do i=$((i+1)); done; echo $i; }

status() {
  for d in "$EVERY" "$TEST"; do
    i=$(entry_index "$d/config.plist")
    echo "$(basename "$d"): folder $([ -d "$d/Kexts/P15SleepGuard.kext" ] && echo present || echo absent), config entry $([ -n "$i" ] && echo "yes (#$i, Enabled=$($PB -c "Print :Kernel:Add:$i:Enabled" "$d/config.plist"))" || echo no)"
  done
}

add_entry() {   # $1 = OC dir
  local d=$1 c=$1/config.plist
  if [ ! -f "$d/$BACKUP" ]; then
    sudo cp "$c" "$d/$BACKUP"
    mkdir -p "$ROOT/build/esp_backups"; cp "$c" "$ROOT/build/esp_backups/$(basename "$d")-$BACKUP"
    echo "backup: $d/$BACKUP (+ build/esp_backups/$(basename "$d")-$BACKUP)"
  fi
  if [ -z "$(entry_index "$c")" ]; then
    n=$(count_entries "$c")     # a Lilu plugin has to come after Lilu.kext; the end guarantees that
    sudo $PB -c "Add :Kernel:Add:$n dict" \
      -c "Add :Kernel:Add:$n:Arch string x86_64" \
      -c "Add :Kernel:Add:$n:BundlePath string P15SleepGuard.kext" \
      -c "Add :Kernel:Add:$n:Comment string 'S3 entry guard: bounded wait + SLP_EN retry + diagnostics (tools/p15sleepguard)'" \
      -c "Add :Kernel:Add:$n:Enabled bool true" \
      -c "Add :Kernel:Add:$n:ExecutablePath string Contents/MacOS/P15SleepGuard" \
      -c "Add :Kernel:Add:$n:MaxKernel string" \
      -c "Add :Kernel:Add:$n:MinKernel string" \
      -c "Add :Kernel:Add:$n:PlistPath string Contents/Info.plist" "$c"
  fi
  plutil -lint "$c"
  sudo find "$d" -maxdepth 1 -name '._*' -type f -delete
}

remove_entry() {
  local c=$1/config.plist i
  i=$(entry_index "$c")
  [ -n "$i" ] && { sudo $PB -c "Delete :Kernel:Add:$i" "$c"; plutil -lint "$c"; echo "removed entry from $c"; }
  return 0
}

case "$mode" in
  --status) status; exit 0 ;;
  --uninstall)
    remove_entry "$TEST"; remove_entry "$EVERY"
    sudo rm -rf "$TEST/Kexts/P15SleepGuard.kext" "$EVERY/Kexts/P15SleepGuard.kext"
    cp "$TEST/config.plist" "$ROOT/boot/nvtest/config.plist" 2>/dev/null || true
    status; echo "uninstalled; reboot to unload the kext"; exit 0 ;;
esac

[ -e "$OUT/P15SleepGuard.kext" ] || { echo "missing $OUT/P15SleepGuard.kext (run build.sh)"; exit 1; }
for d in "$EVERY" "$TEST"; do
  sudo rm -rf "$d/Kexts/P15SleepGuard.kext"
  COPYFILE_DISABLE=1 sudo cp -R "$OUT/P15SleepGuard.kext" "$d/Kexts/"
  sudo find "$d/Kexts/P15SleepGuard.kext" -name '._*' -type f -delete
  cmp "$OUT/P15SleepGuard.kext/Contents/MacOS/P15SleepGuard" "$d/Kexts/P15SleepGuard.kext/Contents/MacOS/P15SleepGuard"
done
add_entry "$TEST"
[ "$mode" = --everyday ] && add_entry "$EVERY"
mkdir -p "$ROOT/boot/nvtest"; cp "$TEST/config.plist" "$ROOT/boot/nvtest/config.plist"
status
echo "installed; reboot through the TEST starter, then: tools/p15sleepguard/status.sh"
