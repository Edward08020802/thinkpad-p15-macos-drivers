#!/bin/bash
# Sleep / display-wake fixes for the P15 (Hackintosh), staged on the INTERNAL EFI/OC (the USB stick stays the
# rescue copy). Findings 2026-11-09 (kernel log, IGFB + PMRD lines):
#  1. Black screen after display sleep / lock: the eDP wakes (link training OK, modeset OK, flips) but
#     PWM_STATUS=0 - the backlight PWM is never set up again. The IGPU uses WhateverGreen's
#     enable-backlight-registers-fix, which does not catch the inlined backlight register writes of macOS 13.4+;
#     WEG 1.7.1's enable-backlight-registers-alternative-fix (BLT, KBL/CFL, macOS 13.4+) does. Use BLT instead.
#  2. Lid does nothing: PMRD logs "clamshell closed 1, disabled 1/0" from boot on, i.e. IOGraphics never enables
#     clamshell sleep (it keeps it off while it thinks an external display is online). igfxonln=1 forces every
#     framebuffer online, so drop it (the eDP does not need it).
#  1b. (2026-11-09 10:20, the real cause of 1; BLT alone did not help.) Disassembly of the CFL framebuffer
#     (SystemKernelExtensions.kc): after powering the eDP on, hwSetPanelPower polls PP_STATUS & 0xB0000000 ==
#     0x80000000 (ours: 0x80000008, passes) - UNLESS a TCON object exists (platform 0x3EA50005 has Camellia,
#     -> CamelliaTcon2/BanksiaTcon); then it polls Apple-TCON registers over AUX 30x20 ms, which this CMN panel
#     does not have -> "Timeout powering ON the panel!!" and the backlight enable is skipped (PWM_STATUS=0).
#     Apple's own boot-arg -nocam sets the Camellia type to 0 (no TCON object).
#  3. hibernatemode 3 + standby 1: after hours asleep macOS writes a hibernate image and powers off; resuming
#     that through OpenCore is not set up. Use plain sleep: hibernatemode 0, standby 0.
# Undo: tools/p15sleep/apply.sh --undo  (restores the config backup and the pmset values)
set -eu
ESP_UUID=03F63831-530C-4C9A-9631-06B9F0CD0EA2
BACKUP=config.p15-before-sleepfix.plist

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

if [ "${1:-}" = "--undo" ]; then
  [ -f "$OC/$BACKUP" ] || { echo "no backup $OC/$BACKUP"; exit 1; }
  sudo cp "$OC/$BACKUP" "$C"
  sudo pmset -a hibernatemode 3 standby 1
  echo "restored $BACKUP and pmset hibernatemode 3 / standby 1; reboot"
  exit 0
fi

if [ ! -f "$OC/$BACKUP" ]; then
  sudo cp "$C" "$OC/$BACKUP"
  mkdir -p $HOME/IrisXeMetal/build/config_backups
  cp "$C" $HOME/IrisXeMetal/build/config_backups/$BACKUP
  echo "backup: $OC/$BACKUP (+ IrisXeMetal/build/config_backups)"
fi

TMP=$(mktemp)
python3 -I - "$C" "$TMP" <<'EOF'
import plistlib, sys
src, dst = sys.argv[1], sys.argv[2]
c = plistlib.load(open(src, 'rb'))
igpu = c['DeviceProperties']['Add']['PciRoot(0x0)/Pci(0x2,0x0)']
if igpu.pop('enable-backlight-registers-fix', None) is not None:
    print('IGPU: removed enable-backlight-registers-fix')
igpu['enable-backlight-registers-alternative-fix'] = bytes([1, 0, 0, 0])
print('IGPU: enable-backlight-registers-alternative-fix = 01000000')
nv = c['NVRAM']['Add']['7C436110-AB2A-4BBB-A880-FE41995C9F82']
args = nv['boot-args'].split()
if 'igfxonln=1' in args:
    args.remove('igfxonln=1')
    print('boot-args: removed igfxonln=1')
if '-nocam' not in args:
    args.append('-nocam')
    print('boot-args: added -nocam')
nv['boot-args'] = ' '.join(args)
print('boot-args:', nv['boot-args'])
plistlib.dump(c, open(dst, 'wb'), sort_keys=False)
EOF
plutil -lint "$TMP"
sudo cp "$TMP" "$C"; rm -f "$TMP"
echo "config.plist differences vs backup:"
diff <(plutil -convert xml1 -o - "$OC/$BACKUP") <(plutil -convert xml1 -o - "$C") || true

sudo pmset -a hibernatemode 0 standby 0
pmset -g | grep -E 'hibernatemode|standby '
echo "done; reboot to apply the OpenCore changes"
