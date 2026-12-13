#!/bin/bash
# Install P15MEWake.kext (run tools/p15mewake/build.sh first) on the INTERNAL EFI/OC (what boots; the USB
# stick stays the rescue copy): Kexts/P15MEWake.kext + a Kernel>Add entry in config.plist.
# Backup first: EFI/OC/config.p15-before-p15mewake.plist and IrisXeMetal/build/config_backups/.
# Undo: tools/p15mewake/install.sh --uninstall (restores the backup config, removes the kext), or boot once
# with the boot-arg -p15meoff.
# After the reboot: ioreg -rc P15MEWake | grep -E 'Patched|FramebufferSeen'   (both should be Yes)
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/build/p15mewake
ESP_UUID=03F63831-530C-4C9A-9631-06B9F0CD0EA2
BACKUP=config.p15-before-p15mewake.plist

mounted_here=0
mp=$(diskutil info "$ESP_UUID" | awk -F': *' '/Mount Point/{print $2}')
if [ -z "$mp" ]; then
  sudo diskutil mount "$ESP_UUID" >/dev/null; mounted_here=1
  mp=$(diskutil info "$ESP_UUID" | awk -F': *' '/Mount Point/{print $2}')
fi
cleanup() { if [ $mounted_here = 1 ]; then sync; sudo diskutil unmount "$ESP_UUID" >/dev/null || true; fi; }
trap cleanup EXIT
OC="$mp/EFI/OC"; C="$OC/config.plist"; PB=/usr/libexec/PlistBuddy
[ -f "$C" ] || { echo "no $C"; exit 1; }

if [ "${1:-}" = "--uninstall" ]; then
  if [ -f "$OC/$BACKUP" ]; then sudo cp "$OC/$BACKUP" "$C"; echo "restored $BACKUP"; fi
  sudo rm -rf "$OC/Kexts/P15MEWake.kext"
  echo "uninstalled; reboot to unload the kext"
  exit 0
fi

[ -e "$OUT/P15MEWake.kext" ] || { echo "missing $OUT/P15MEWake.kext (run build.sh)"; exit 1; }

if [ ! -f "$OC/$BACKUP" ]; then
  sudo cp "$C" "$OC/$BACKUP"
  mkdir -p $HOME/IrisXeMetal/build/config_backups
  cp "$C" $HOME/IrisXeMetal/build/config_backups/$BACKUP
  echo "backup: $OC/$BACKUP (+ IrisXeMetal/build/config_backups)"
fi
sudo rm -rf "$OC/Kexts/P15MEWake.kext"; sudo cp -R "$OUT/P15MEWake.kext" "$OC/Kexts/"
if ! $PB -c "Print :Kernel:Add" "$C" | grep -q 'P15MEWake.kext'; then
  # A Lilu plugin has to come after Lilu.kext; appending at the end guarantees that.
  n=$($PB -c "Print :Kernel:Add" "$C" | grep -c 'BundlePath = ')
  sudo $PB -c "Add :Kernel:Add:$n dict" \
    -c "Add :Kernel:Add:$n:Arch string x86_64" \
    -c "Add :Kernel:Add:$n:BundlePath string P15MEWake.kext" \
    -c "Add :Kernel:Add:$n:Comment string 'Wake hang fix: Intel ME client must not wait for the framebuffer (tools/p15mewake)'" \
    -c "Add :Kernel:Add:$n:Enabled bool true" \
    -c "Add :Kernel:Add:$n:ExecutablePath string Contents/MacOS/P15MEWake" \
    -c "Add :Kernel:Add:$n:MaxKernel string" \
    -c "Add :Kernel:Add:$n:MinKernel string" \
    -c "Add :Kernel:Add:$n:PlistPath string Contents/Info.plist" "$C"
fi
plutil -lint "$C"
echo "config.plist differences vs backup:"
diff <(plutil -convert xml1 -o - "$OC/$BACKUP") <(plutil -convert xml1 -o - "$C") || true
echo "installed; reboot, then: ioreg -rc P15MEWake | grep -E 'Patched|FramebufferSeen'"
