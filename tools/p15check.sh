#!/bin/bash
# P15 post-reboot check: battery (P15Battery.kext: route in, ACPI battery methods work, macOS sees the
# battery) and Bluetooth (Intel AX201 kexts). Run as the normal user: tools/p15check.sh
echo "== kext"
kmutil showloaded 2>/dev/null | grep -E "P15Battery|Lilu|SMCBatteryManager" | awk '{print $6, $7}'
echo "== P15Battery counters (Routed must be Yes, WideReads growing, Errors 0)"
ioreg -rw0 -c P15Battery -d1 | grep -E '"ECWide"|VersionInfo' | sed 's/^ *//'
echo "== macOS battery"
pmset -g batt
ioreg -rw0 -c AppleSmartBattery -d1 | grep -E '"(BatteryInstalled|CurrentCapacity|MaxCapacity|DesignCapacity|AppleRawCurrentCapacity|AppleRawMaxCapacity|Voltage|Amperage|InstantAmperage|CycleCount|IsCharging|ExternalConnected|FullyCharged|TimeRemaining|Temperature|DeviceName|Manufacturer|Serial)"' | sed 's/^ *//'
echo "== kernel log (this boot)"
/usr/bin/log show --last boot --predicate 'eventMessage CONTAINS "p15bat"' --style compact | grep -v 'log run' | tail -6
# dmesg's ring buffer rolls over (Wi-Fi scan spam), so count ACPI EC failures in the unified log.
# Before P15Battery: ~800 per boot (each "ACPI Exception: AE_BAD_PARAMETER" = one failed EC access).
echo "ACPI AE_BAD_PARAMETER this boot: $(/usr/bin/log show --last boot --predicate 'sender == "AppleACPIPlatform" AND eventMessage CONTAINS "AE_BAD_PARAMETER"' --style compact 2>/dev/null | grep -c AE_BAD_PARAMETER)"
if sudo -n true 2>/dev/null; then
  sudo dmesg | grep -E "p15bat|BAT0\.|EC\.GB" | tail -8
fi
echo "== Bluetooth (want: IntelBluetoothFirmware/IntelBTPatcher/BlueToolFixup loaded, a real Address, State On)"
kmutil showloaded 2>/dev/null | grep -E "IntelBluetooth|IntelBTPatcher|BlueToolFixup" | awk '{print $6, $7}'
nvram bluetoothExternalDongleFailed bluetoothInternalControllerInfo 2>&1 | sed 's/^/nvram /'
system_profiler SPBluetoothDataType 2>/dev/null | grep -E "Address|State|Chipset|Firmware Version|Vendor ID|Transport" | head -6
/usr/bin/log show --last boot --predicate 'eventMessage CONTAINS[c] "IntelBluetooth" OR eventMessage CONTAINS "BlueToolFixup" OR eventMessage CONTAINS "IntelBTPatcher"' --style compact 2>/dev/null | grep -v 'log run' | tail -6
