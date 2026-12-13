#!/bin/bash
# After a reboot with XMMProbe.kext in OpenCore: what the probe read from the 4G modem (Intel XMM7560).
# Want: result ok, exec_stage_name RUN, ipc_status_name UNINIT (nothing has started IPC yet), chip_info_size 60.
echo "== kext"
kmutil showloaded 2>/dev/null | grep -E "XMMProbe" | awk '{print $6, $7}'
echo "== XMMProbe registry entry"
ioreg -rw0 -c XMMProbe -l -d1 | grep '"XMMProbe"' | sed 's/^ *//' | tr ',' '\n' | sed 's/^"XMMProbe" = {//; s/}$//'
echo "== kernel log"
if sudo -n true 2>/dev/null; then sudo dmesg | grep "XMMProbe:" | tail -30
else /usr/bin/log show --last boot --predicate 'eventMessage CONTAINS "XMMProbe:"' --style compact | tail -30; fi
