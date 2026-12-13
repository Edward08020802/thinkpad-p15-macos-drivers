# AirportItlwm: Wi-Fi scans after sleep

Base: GeekAudio/itlwm 0b292eb0f304079eb11f10d8659489f8ded3762d (Tahoe "Test059" build, AirportItlwm 2.4.0).

Symptom: after a wake the Wi-Fi list stays empty (every scan returns kIOReturnBusy) until Wi-Fi is turned off and
on. Cause: at sleep the radio stop was tried once and sleep was acknowledged even when the stop was refused; wake
did nothing, so the radio stayed "running" with no firmware state. The patch retries the stop for 3 s at sleep,
restarts the radio at wake if the stop was refused, and adds a 20 s scan-stall watchdog that does the same
stop/start as Off/On. ioreg marker: `NativeP15ScanRecovery`.

```bash
git -C itlwm checkout 0b292eb0f304079eb11f10d8659489f8ded3762d
git -C itlwm apply ../patches/AirportItlwm/p15-sleep-scan-recovery.patch
cd itlwm && python3 scripts/build_tahoe.py --output AirportItlwm-Tahoe-P15.zip --configuration Release
```

License: GPL-2.0, like itlwm (`LICENSE`).
