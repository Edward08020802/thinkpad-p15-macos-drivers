#!/bin/bash
# Record the backlight (bklt) and display power state through a display sleep/wake, and 1.5 s after the
# display powers back on force a real backlight write (bklt-300, then the pre-sleep value). Every line is
# synced to disk so the log survives a forced power-off. Usage: waketest.sh [seconds]
B=~/Applications/Brightness.app/Contents/MacOS/Brightness
LOG=~/NvidiaTuringDriver/build/waketest/waketest-$(date +%H%M%S).log
dur=${1:-60}; end=$((SECONDS + dur)); prev=; saved=; nudged=0
ps() { ioreg -r -c IODisplayWrangler -d1 -w0 -l | grep -o -E '"CurrentPowerState"=[0-9]+' | head -1 | cut -d= -f2; }
while [ $SECONDS -lt $end ]; do
  p=$(ps); g=$($B --get 2>&1); v=$(echo "$g" | sed -E -n 's/.*bklt ([0-9]+) of.*/\1/p')
  [ -z "$saved" ] && [ "$p" = 4 ] && saved=$v
  echo "$(date +%T.%N | cut -c1-12) power=$p $g" >> "$LOG"
  if [ -n "$prev" ] && [ "$prev" != 4 ] && [ "$p" = 4 ] && [ $nudged = 0 ]; then
    sleep 1.5; $B --set 1 >/dev/null; n=$((saved > 300 ? saved - 300 : saved + 300))
    echo "$(date +%T.%N | cut -c1-12) NUDGE: woke, writing bklt via percent 1 then back to $saved" >> "$LOG"
    $B --set "$(python3 -I -c "import math;print(round(100*math.sqrt(max(0,($saved-327.675)/(65535-327.675))),2))")" >> "$LOG" 2>&1
    nudged=1
  fi
  prev=$p; sync; sleep 0.5
done
echo "log: $LOG"
