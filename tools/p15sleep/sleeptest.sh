#!/bin/bash
# Isolate the S3 resume failure (2026-11-09 10:36 idle sleep: "Failure during sleep: 0x...1F : EFI/Bootrom Failure
# after last point of entry to sleep" = macOS reached S3, the firmware never resumed it). Sleep+wake last worked
# 2026-11-08 16:20, while -wegnoegpu still hid the dGPU and before NVBoot (nvboot=1 runs FWSEC/FRTS on the dGPU at
# boot) and XMMBoot existed. This toggles only boot-args on the INTERNAL EFI/OC:
#   sleeptest.sh --on    drop nvboot=1, add xmmboot=0  (dGPU left alone at boot, modem kext passive)
#   sleeptest.sh --off   back to nvboot=1, no xmmboot=0 (the NVIDIA work needs nvboot=1 for nvgsp)
# Backup on first use: EFI/OC/config.p15-before-sleeptest.plist (+ IrisXeMetal/build/config_backups).
set -eu
ESP_UUID=03F63831-530C-4C9A-9631-06B9F0CD0EA2
BACKUP=config.p15-before-sleeptest.plist
mode=${1:-}
case "$mode" in --on|--off) ;; *) echo "usage: $0 --on | --off"; exit 2 ;; esac

mounted_here=0
mp=$(diskutil info "$ESP_UUID" | awk -F': *' '/Mount Point/{print $2}')
if [ -z "$mp" ]; then
  sudo diskutil mount "$ESP_UUID" >/dev/null; mounted_here=1
  mp=$(diskutil info "$ESP_UUID" | awk -F': *' '/Mount Point/{print $2}')
fi
cleanup() { if [ $mounted_here = 1 ]; then sync; sudo diskutil unmount "$ESP_UUID" >/dev/null || true; fi; }
trap cleanup EXIT
OC="$mp/EFI/OC"; C="$OC/config.plist"
[ -f "$C" ] || { echo "no $C"; exit 1; }
if [ ! -f "$OC/$BACKUP" ]; then
  sudo cp "$C" "$OC/$BACKUP"
  mkdir -p $HOME/IrisXeMetal/build/config_backups
  cp "$C" $HOME/IrisXeMetal/build/config_backups/$BACKUP
  echo "backup: $OC/$BACKUP"
fi
TMP=$(mktemp)
python3 -I - "$C" "$TMP" "$mode" <<'EOF'
import plistlib, sys
src, dst, mode = sys.argv[1:4]
c = plistlib.load(open(src, 'rb'))
nv = c['NVRAM']['Add']['7C436110-AB2A-4BBB-A880-FE41995C9F82']
args = [a for a in nv['boot-args'].split() if a not in ('nvboot=1', 'nvboot=0', 'xmmboot=0')]
args += ['xmmboot=0'] if mode == '--on' else ['nvboot=1']
nv['boot-args'] = ' '.join(args)
print('boot-args:', nv['boot-args'])
plistlib.dump(c, open(dst, 'wb'), sort_keys=False)
EOF
plutil -lint "$TMP" >/dev/null
sudo cp "$TMP" "$C"; rm -f "$TMP"
echo "done ($mode); reboot to apply"
