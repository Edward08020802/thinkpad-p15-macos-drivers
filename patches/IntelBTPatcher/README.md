# IntelBTPatcher: resolvable private addresses (Instant Hotspot)

Base: OpenIntelWireless/IntelBluetoothFirmware a414375505fa3b014be32f8fca31b5bbfdf9f10f.

macOS's bluetoothd treats the Intel chip as a third-party dongle and never loads peer IRKs into it. It connects to
an iCloud-paired iPhone by putting the phone's identity address in the Filter Accept List, but the phone only
advertises from resolvable private addresses, so the connection times out and Instant Hotspot fails. The patch
resolves the phone's RPAs from its adverts with its IRK and rewrites the Filter Accept List commands. IRKs are
loaded at run time by `tools/btrpa/load_irk.py` (System keychain -> sysctl `debug.ibtp_rpa_peers`); the patch is
inert until a key is loaded.

```bash
git -C IntelBluetoothFirmware checkout a414375505fa3b014be32f8fca31b5bbfdf9f10f
git -C IntelBluetoothFirmware apply ../patches/IntelBTPatcher/rpa-resolve.patch
cp patches/IntelBTPatcher/RpaResolve.h IntelBluetoothFirmware/IntelBTPatcher/
```

Status: experimental. Version 2.5.4 panicked when a key was loaded; 2.5.5 fixes that and has not been fully tested yet.

License: GPL-3.0, like IntelBluetoothFirmware (`LICENSE`).
