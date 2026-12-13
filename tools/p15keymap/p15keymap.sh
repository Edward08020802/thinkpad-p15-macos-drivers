#!/bin/sh
# P15 built-in keyboard remap for macOS (hidutil, no EFI/kext change).
#
#   Control <-> Command   (left and right)
#   Page Up  -> fn        (same as Gentoo /etc/udev/hwdb.d/90-pageup-to-fn.hwdb:
#                          KEYBOARD_KEY_c9=fn, Page Up itself is gone)
#
# Only the built-in PS/2 keyboard (VoodooPS2: VendorID 0x5ac, ProductID 0xffff,
# Transport PS2) is touched; USB/dock keyboards keep their normal layout.
#
#   p15keymap.sh apply       set the mapping now (lost at reboot)
#   p15keymap.sh status      show what is set
#   p15keymap.sh reset       clear the mapping now
#   p15keymap.sh install     LaunchAgent: apply at every login, and apply now
#   p15keymap.sh uninstall   remove the LaunchAgent and clear the mapping

MATCH='{"VendorID":0x5ac,"ProductID":0xffff,"Transport":"PS2","PrimaryUsagePage":1,"PrimaryUsage":6}'

# HID usages: 0x7000000E0 LCtrl, 0x7000000E3 LCmd(GUI), 0x7000000E4 RCtrl,
# 0x7000000E7 RCmd(GUI), 0x70000004B Page Up, 0xFF00000003 Apple fn.
MAP='{"UserKeyMapping":[
{"HIDKeyboardModifierMappingSrc":0x7000000E0,"HIDKeyboardModifierMappingDst":0x7000000E3},
{"HIDKeyboardModifierMappingSrc":0x7000000E3,"HIDKeyboardModifierMappingDst":0x7000000E0},
{"HIDKeyboardModifierMappingSrc":0x7000000E4,"HIDKeyboardModifierMappingDst":0x7000000E7},
{"HIDKeyboardModifierMappingSrc":0x7000000E7,"HIDKeyboardModifierMappingDst":0x7000000E4},
{"HIDKeyboardModifierMappingSrc":0x70000004B,"HIDKeyboardModifierMappingDst":0xFF00000003}
]}'

LABEL=local.p15.keymap
AGENT="$HOME/Library/LaunchAgents/$LABEL.plist"

apply()  { /usr/bin/hidutil property --matching "$MATCH" --set "$MAP" >/dev/null; }
reset()  { /usr/bin/hidutil property --matching "$MATCH" --set '{"UserKeyMapping":[]}' >/dev/null; }
status() {
    /usr/bin/hidutil property --matching "$MATCH" --get UserKeyMapping
    if [ -f "$AGENT" ]; then echo "LaunchAgent: $AGENT"; else echo "LaunchAgent: not installed"; fi
}

case "$1" in
apply)  apply; status ;;
reset)  reset; status ;;
status) status ;;
install)
    mkdir -p "$HOME/Library/LaunchAgents"
    MAP1=$(printf '%s' "$MAP" | tr -d '\n')
    cat > "$AGENT" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key><string>$LABEL</string>
  <key>ProgramArguments</key>
  <array>
    <string>/usr/bin/hidutil</string>
    <string>property</string>
    <string>--matching</string>
    <string>$MATCH</string>
    <string>--set</string>
    <string>$MAP1</string>
  </array>
  <key>RunAtLoad</key><true/>
</dict>
</plist>
EOF
    plutil -lint "$AGENT" || exit 1
    launchctl bootout "gui/$(id -u)/$LABEL" 2>/dev/null
    launchctl bootstrap "gui/$(id -u)" "$AGENT"
    apply; status ;;
uninstall)
    launchctl bootout "gui/$(id -u)/$LABEL" 2>/dev/null
    rm -f "$AGENT"; reset; status ;;
*)  sed -n '2,16p' "$0"; exit 1 ;;
esac
