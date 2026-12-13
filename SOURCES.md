# Upstream sources

None of these are included. Fetch them next to this repository (or anywhere) and point the build scripts at them.

| what | url | commit | used by |
|---|---|---|---|
| Lilu 1.7.2 | https://github.com/acidanthera/Lilu.git | 0515f40b7f2a096adc85e832a4c6104fbd07f936 | p15battery, p15mewake, p15sleepguard (`LILU=<checkout>/Lilu`) |
| MacKernelSDK | https://github.com/acidanthera/MacKernelSDK.git | bfbfbe4cf35979f33ded6c7a8761eb1df091fb39 | the Lilu plugins (`KSDK=<checkout>`), VoodooHDA |
| Linux (iosm) | https://github.com/torvalds/linux.git | 602042bf29f6efde39cfb5fdd9289bf4854bc0c5 (sparse: drivers/net/wwan) | reference for tools/xmmboot, tools/xmmprobe |
| itlwm (Tahoe fork) | https://github.com/GeekAudio/itlwm.git | 0b292eb0f304079eb11f10d8659489f8ded3762d | patches/AirportItlwm |
| IntelBluetoothFirmware | https://github.com/OpenIntelWireless/IntelBluetoothFirmware.git | a414375505fa3b014be32f8fca31b5bbfdf9f10f | patches/IntelBTPatcher |
| VoodooHDA 3.7.1 | https://github.com/CloverHackyColor/VoodooHDA.git | d9e642d033812f2200050d5a67a940e3285bd415 | tools/voodoohda (`UP=` = folder holding `src/` and `MacKernelSDK/`) |
