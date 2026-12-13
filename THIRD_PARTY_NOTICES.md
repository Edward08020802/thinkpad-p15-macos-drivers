# Third-party notices

This project's own code is under the MIT license (`LICENSE`). The parts below come from, or change, other
projects and keep those projects' licenses. Full license texts are in `LICENSES/` and next to the files.

## Linux iosm: GPL-2.0-only

Files: everything in `tools/xmmprobe/` and `tools/xmmboot/` (each folder has its own `LICENSE`).

`xmmd` ports the bring-up parts of Linux's `drivers/net/wwan/iosm` (Intel XMM7360/7560 PCIe modems:
`iosm_ipc_protocol.c`, `iosm_ipc_protocol_ops.c`, `iosm_ipc_imem.c`, `iosm_ipc_chnl_cfg.c`), and the kexts and
`xmmctl` use its register layout (`iosm_ipc_mmio.c`). Linux commit 602042bf29f6. Copyright (C) 2020-2021 Intel
Corporation. These folders are distributed under the GNU General Public License, version 2 only.

The FCC unlock challenge/response in `xmmd` follows diamondburned/wwan-unlock (https://github.com/diamondburned/wwan-unlock,
MIT, xmm7360 `fcc_unlock`).

## itlwm / AirportItlwm: GPL-2.0

Files: `patches/AirportItlwm/`. A change to https://github.com/GeekAudio/itlwm (fork of
https://github.com/OpenIntelWireless/itlwm), GPL-2.0 (`patches/AirportItlwm/LICENSE`).

## IntelBluetoothFirmware / IntelBTPatcher: GPL-3.0

Files: `patches/IntelBTPatcher/`. A change to https://github.com/OpenIntelWireless/IntelBluetoothFirmware, GPL-3.0
(`patches/IntelBTPatcher/LICENSE`). `tools/btrpa/` (key loader, log decoder) is this project's own code (MIT).

## VoodooHDA: BSD-2-Clause

Files: `patches/VoodooHDA/`. A change to https://github.com/CloverHackyColor/VoodooHDA, Copyright (c) 2022
CloverHackyColor, BSD-2-Clause (`patches/VoodooHDA/LICENSE`).

## Lilu: BSD-3-Clause

https://github.com/acidanthera/Lilu, Copyright (c) 2016-2018 vit9696. P15Battery, P15MEWake and P15SleepGuard are
Lilu plugins and build against Lilu's SDK (not included). License: `LICENSES/Lilu-LICENSE.txt`.

## Not included

No Apple code or binaries, ACPI table dumps, OpenCore configurations or firmware are included.
