#!/bin/bash
# Install the Fn layer (run build.sh first): ~/Applications/P15FnLayer.app, started at login by
# ~/Library/LaunchAgents/org.irisxemetal.p15fnlayer.plist (restarted if it quits). Log: ~/Library/Logs/p15fnlayer.log
# It needs Accessibility: System Settings > Privacy & Security > Accessibility > P15FnLayer (once; again whenever the
# app's code changes; an unchanged app is left in place so the permission stays).
# Also the mute-light helper: ~/Library/Application Support/P15FnLayer/p15muteled, agent org.irisxemetal.p15muteled,
# log ~/Library/Logs/p15muteled.log (needs no permission).
# Page Up -> fn itself comes from tools/p15keymap (hidutil), which must stay installed.
#   install-agent.sh              install / update and (re)start
#   install-agent.sh --uninstall  stop and remove the app and the agent
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
APP_SRC=$ROOT/build/p15fnlayer/P15FnLayer.app
APP=$HOME/Applications/P15FnLayer.app
LABEL=org.irisxemetal.p15fnlayer
AGENT=$HOME/Library/LaunchAgents/$LABEL.plist
LOG=$HOME/Library/Logs/p15fnlayer.log
LED_SRC=$ROOT/build/p15fnlayer/p15muteled
LED="$HOME/Library/Application Support/P15FnLayer/p15muteled"
LED_LABEL=org.irisxemetal.p15muteled
LED_AGENT=$HOME/Library/LaunchAgents/$LED_LABEL.plist
LED_LOG=$HOME/Library/Logs/p15muteled.log
DOMAIN=gui/$(id -u)

launchctl bootout "$DOMAIN/$LABEL" 2>/dev/null || true
launchctl bootout "$DOMAIN/$LED_LABEL" 2>/dev/null || true
if [ "${1:-}" = "--uninstall" ]; then
  rm -f "$AGENT" "$LED_AGENT"; rm -rf "$APP" "$(dirname "$LED")"; echo "removed"; exit 0
fi
[ -d "$APP_SRC" ] && [ -f "$LED_SRC" ] || { echo "missing $APP_SRC or $LED_SRC (run build.sh)"; exit 1; }

# the hidutil fn table tried on 2026-12-06 is not used; clear it so it can't translate keys twice
/usr/bin/hidutil property --matching '{"VendorID":0x5ac,"ProductID":0xffff,"Transport":"PS2","PrimaryUsagePage":1,"PrimaryUsage":6}' \
  --set '{"FnKeyboardUsageMap":""}' >/dev/null || true

mkdir -p "$HOME/Applications" "$HOME/Library/LaunchAgents" "$HOME/Library/Logs"
if cmp -s "$APP_SRC/Contents/MacOS/p15fnlayer" "$APP/Contents/MacOS/p15fnlayer"; then
  echo "P15FnLayer.app unchanged, kept (Accessibility permission stays)"
else
  rm -rf "$APP"; cp -R "$APP_SRC" "$APP"
  echo "P15FnLayer.app CHANGED: switch P15FnLayer off and on again in Accessibility"
fi
mkdir -p "$(dirname "$LED")"; cp "$LED_SRC" "$LED"
cat > "$LED_AGENT" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key><string>$LED_LABEL</string>
  <key>ProgramArguments</key><array><string>$LED</string></array>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>StandardErrorPath</key><string>$LED_LOG</string>
  <key>StandardOutPath</key><string>$LED_LOG</string>
</dict>
</plist>
PLIST
plutil -lint "$LED_AGENT"
cat > "$AGENT" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key><string>$LABEL</string>
  <key>ProgramArguments</key><array><string>$APP/Contents/MacOS/p15fnlayer</string></array>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>ProcessType</key><string>Interactive</string>
  <key>StandardErrorPath</key><string>$LOG</string>
  <key>StandardOutPath</key><string>$LOG</string>
</dict>
</plist>
EOF
plutil -lint "$AGENT"
launchctl bootstrap "$DOMAIN" "$AGENT"
launchctl bootstrap "$DOMAIN" "$LED_AGENT"
echo "started; logs: $LOG, $LED_LOG"
