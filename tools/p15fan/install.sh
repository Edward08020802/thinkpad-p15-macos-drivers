#!/bin/bash
# Install the P15 fan curve (run tools/p15fan/build.sh first):
#   - INTERNAL EFI/OC (what boots; the USB stick stays the rescue copy): ACPI/SSDT-P15FAN.aml +
#     Kexts/P15Fan.kext, both appended to config.plist (ACPI>Add, Kernel>Add). Backup first:
#     EFI/OC/config.p15-before-p15fan.plist and IrisXeMetal/build/config_backups/.
#   - /usr/local/sbin/p15fand + LaunchDaemon org.irisxemetal.p15fand (it waits for the kext, so it is harmless
#     before the reboot).
# Undo: tools/p15fan/install.sh --uninstall (restores the backup config, removes the files and the daemon).
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/build/p15fan
ESP_UUID=03F63831-530C-4C9A-9631-06B9F0CD0EA2
LABEL=org.irisxemetal.p15fand
PLIST=/Library/LaunchDaemons/$LABEL.plist
BACKUP=config.p15-before-p15fan.plist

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
  sudo launchctl bootout system "$PLIST" 2>/dev/null || true
  sudo rm -f "$PLIST" /usr/local/sbin/p15fand
  if [ -f "$OC/$BACKUP" ]; then sudo cp "$OC/$BACKUP" "$C"; echo "restored $BACKUP"; fi
  sudo rm -rf "$OC/Kexts/P15Fan.kext" "$OC/ACPI/SSDT-P15FAN.aml"
  echo "uninstalled; reboot to unload the kext"
  exit 0
fi

for f in "$OUT/P15Fan.kext" "$OUT/SSDT-P15FAN.aml" "$OUT/p15fand"; do [ -e "$f" ] || { echo "missing $f (run build.sh)"; exit 1; }; done

# OpenCore: backup, copy, register (only once)
if [ ! -f "$OC/$BACKUP" ]; then
  sudo cp "$C" "$OC/$BACKUP"
  mkdir -p $HOME/IrisXeMetal/build/config_backups
  cp "$C" $HOME/IrisXeMetal/build/config_backups/$BACKUP
  echo "backup: $OC/$BACKUP (+ IrisXeMetal/build/config_backups)"
fi
sudo cp "$OUT/SSDT-P15FAN.aml" "$OC/ACPI/"
sudo rm -rf "$OC/Kexts/P15Fan.kext"; sudo cp -R "$OUT/P15Fan.kext" "$OC/Kexts/"
if ! $PB -c "Print :ACPI:Add" "$C" | grep -q 'SSDT-P15FAN.aml'; then
  n=$($PB -c "Print :ACPI:Add" "$C" | grep -c 'Path = ')
  sudo $PB -c "Add :ACPI:Add:$n dict" \
    -c "Add :ACPI:Add:$n:Comment string 'P15 fan access for P15Fan.kext: EC.PFAN (tools/p15fan/mkssdt.py)'" \
    -c "Add :ACPI:Add:$n:Enabled bool true" \
    -c "Add :ACPI:Add:$n:Path string SSDT-P15FAN.aml" "$C"
fi
if ! $PB -c "Print :Kernel:Add" "$C" | grep -q 'P15Fan.kext'; then
  n=$($PB -c "Print :Kernel:Add" "$C" | grep -c 'BundlePath = ')
  sudo $PB -c "Add :Kernel:Add:$n dict" \
    -c "Add :Kernel:Add:$n:Arch string x86_64" \
    -c "Add :Kernel:Add:$n:BundlePath string P15Fan.kext" \
    -c "Add :Kernel:Add:$n:Comment string 'Fan level via EC (SSDT-P15FAN), root user client for p15fand; failsafe -> firmware auto (tools/p15fan)'" \
    -c "Add :Kernel:Add:$n:Enabled bool true" \
    -c "Add :Kernel:Add:$n:ExecutablePath string Contents/MacOS/P15Fan" \
    -c "Add :Kernel:Add:$n:MaxKernel string" \
    -c "Add :Kernel:Add:$n:MinKernel string" \
    -c "Add :Kernel:Add:$n:PlistPath string Contents/Info.plist" "$C"
fi
plutil -lint "$C"
echo "config.plist differences vs backup:"
diff <(plutil -convert xml1 -o - "$OC/$BACKUP") <(plutil -convert xml1 -o - "$C") || true

# daemon
sudo install -d /usr/local/sbin
sudo install -m 755 "$OUT/p15fand" /usr/local/sbin/p15fand
sudo tee "$PLIST" >/dev/null <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Label</key>
	<string>$LABEL</string>
	<key>ProgramArguments</key>
	<array>
		<string>/usr/local/sbin/p15fand</string>
	</array>
	<key>RunAtLoad</key>
	<true/>
	<key>KeepAlive</key>
	<true/>
	<key>ThrottleInterval</key>
	<integer>10</integer>
	<key>StandardOutPath</key>
	<string>/var/log/p15fand.log</string>
	<key>StandardErrorPath</key>
	<string>/var/log/p15fand.log</string>
</dict>
</plist>
EOF
sudo chmod 644 "$PLIST"
sudo launchctl bootout system "$PLIST" 2>/dev/null || true
sudo launchctl bootstrap system "$PLIST"
echo "installed; reboot to load SSDT-P15FAN + P15Fan.kext (p15fand waits for it)"
