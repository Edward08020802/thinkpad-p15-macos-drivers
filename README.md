# macOS drivers for the Lenovo ThinkPad P15 Gen 1

Kernel extensions, daemons and patches that make macOS 26 (OpenCore install) work properly on a Lenovo ThinkPad
P15 Gen 1 (i7-10850H, UHD 630, Intel AX201 Wi-Fi/Bluetooth, Realtek ALC285, Intel XMM7560 4G modem). The NVIDIA
GPU work is in a separate repository.

> Unofficial hobby project. Not affiliated with or endorsed by Lenovo, Apple or Intel. These load kernel code and
> change firmware/EC behaviour; test with a second OpenCore entry and a rescue USB stick before using them daily.

## Installing

`install.sh` builds the drivers you pick and installs them into one OpenCore folder on your EFI partition. It
needs Xcode or the Command Line Tools, and an OpenCore setup that already loads Lilu (plus VirtualSMC with
SMCBatteryManager for the battery driver, and WhateverGreen for the sleep fixes).

```bash
./install.sh                                   # interactive: status, install or uninstall
./install.sh list                              # the components
./install.sh install battery mewake sleepguard fan keys --dry-run   # show every change, write nothing
./install.sh install battery mewake sleepguard fan keys
./install.sh status                            # per OpenCore folder, plus what is loaded now
./install.sh uninstall fan                     # or: uninstall all
```

Components: `battery`, `mewake`, `sleepguard`, `fan`, `keys`, `modem`, `modemprobe`, `sleepfix`, `cputemp`,
`brightness` (`./install.sh list` describes each). What the installer does:

- **Checks first.** It refuses to run unless the Mac looks like a P15 Gen 1 (a PCI device with Lenovo subsystem
  `17aa:22b8`; `--force` overrides), and refuses the Lilu plugins if the config does not load Lilu.
- **Asks where.** It mounts the EFI partitions read-only, lists every OpenCore folder it finds, and remounts only
  the one you pick writable. `--oc DIR` or `--esp disk0s1` skip the question. If you have a second OpenCore entry
  for testing, install there first.
- **Backs up.** Before changing `config.plist` it saves a dated copy next to it (`config.before-p15-installer-*.plist`)
  and in `build/esp_backups/`. It adds Kernel>Add and ACPI>Add entries (after Lilu), copies the kexts and SSDTs,
  and records what it did in `<OpenCore folder>/p15-drivers.json`. Entries that are already there are kept.
- **Keeps the other OpenCore folders bootable.** Kext folders are also copied into the other OpenCore folders of
  the same EFI partition when they are missing there. Without a config entry they do nothing, but a mirrored setup
  will not stop at a missing kext. `--only-target` turns this off.
- **Installs the rest.** Daemons, apps, login agents and pmset settings for `fan`, `keys`, `modem`, `sleepfix`,
  `cputemp` and `brightness`; `--efi-only` skips them.
- **Undoes cleanly.** `uninstall` removes exactly that again. For `sleepfix` it restores the boot-args and iGPU
  properties it recorded; pmset values are left as they are.
- **Cleans up.** EFI partitions it mounted are unmounted before it exits.

Not handled by the installer: VoodooHDA LE (`tools/voodoohda/`), and the AirportItlwm and IntelBTPatcher patches
(`patches/`, each with its own build steps). The Lilu plugins need Lilu and MacKernelSDK sources: `--fetch-deps`
clones the pinned commits into `ext/`, or set `LILU=` and `KSDK=` (`SOURCES.md`).

## Drivers and tools

| path | what |
|---|---|
| `tools/p15battery/` | P15Battery.kext (Lilu plugin): makes the ACPI battery work. The DSDT reads the EC with 16/32-bit fields that Apple's EC handler rejects |
| `tools/p15mewake/` | P15MEWake.kext (Lilu plugin): stops every second wake from hanging for 180 s and panicking (Intel ME client waiting for the framebuffer) |
| `tools/p15sleepguard/` | P15SleepGuard.kext (Lilu plugin): bounds macOS's endless wait when the firmware does not enter S3, retries SLP_EN, records the chipset state |
| `tools/p15sleep/` | sleep and display-wake fixes for the OpenCore config, plus test scripts |
| `tools/p15fan/` | P15Fan.kext + `p15fand`: a calmer fan curve through the EC (SSDT built by `mkssdt.py`), with failsafes |
| `tools/p15fnlayer/` | P15Keys.kext + `p15fnlayer` + `p15muteled`: Fn layer on Page Up, real FnLock, keyboard light, F1/F4 mute lights |
| `tools/p15keymap/` | keyboard remap with `hidutil` (Control/Command swap, Page Up as fn) |
| `tools/xmmprobe/`, `tools/xmmboot/` | 4G modem (Intel XMM7560): read-only probe kext; XMMBoot.kext + `xmmctl` + `xmmd` (IOSM IPC, AT port on a pty, FCC unlock). GPL-2.0 |
| `tools/voodoohda/` | build VoodooHDA 3.7.1 "LE" (links Apple's IOAudioFamily, so USB-C dock audio and HDMI/DP audio can load) |
| `tools/dockaudio/` | `usbreset`: re-enumerate only the dock's audio device; USB probes; `plugin/` is an unfinished HAL plugin, not used |
| `tools/btrpa/` | load iPhone IRKs into the patched IntelBTPatcher (Instant Hotspot), HCI log decoder |
| `tools/cputemp/` | CPUTemp.app: CPU temperature in the menu bar; `smcdump` lists SMC keys |
| `tools/brightness/` | Brightness.app: panel brightness through the raw backlight, with hotkeys |
| `tools/p15check.sh` | after a reboot: battery and Bluetooth status in one go |
| `install.sh`, `tools/installer/` | the installer (see Installing) |
| `patches/AirportItlwm/` | itlwm/AirportItlwm: Wi-Fi scans work again after sleep (radio stop retried, restarted at wake, scan watchdog). GPL-2.0 |
| `patches/IntelBTPatcher/` | IntelBTPatcher: resolve iPhone resolvable private addresses so LE connections (Instant Hotspot) can be made. GPL-3.0 |
| `patches/VoodooHDA/` | the `Info-LE.plist` change that `tools/voodoohda/build-le.sh` makes, as a diff for reference. BSD-2-Clause |

Each tool has a `build.sh`. The per-tool `install.sh` scripts are the original ones, written for one machine: they
find the EFI partition by a fixed partition ID and assume two OpenCore folders (`EFI/OC` and `EFI/OC-NVTEST`).
Use `./install.sh` instead unless you have the same setup.

Comments that point to `HANDOFF.md` refer to the author's private work log, which is not published; dates in them
identify the entry.

## Licenses

This project's own code is MIT (`LICENSE`). The 4G modem code (`tools/xmmprobe`, `tools/xmmboot`) is a port of
Linux's iosm driver and is GPL-2.0-only. The patches in `patches/` keep the licenses of the projects they change.
See `THIRD_PARTY_NOTICES.md` and `LICENSES/`.
