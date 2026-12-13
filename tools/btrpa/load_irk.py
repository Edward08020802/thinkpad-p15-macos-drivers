#!/usr/bin/env python3
"""Load LE peer IRKs from the System keychain into the patched IntelBTPatcher (sysctl debug.ibtp_rpa_peers).

Run as root:  sudo python3 -I load_irk.py [--off | --status]

peers.conf (next to this file) lists keychain accounts of "BluetoothLE" items, one per line, e.g.
    Public 12:34:56:78:9A:BC
The IRK goes keychain -> this process -> sysctl; it is never printed or put on a command line.
"""
import ctypes
import os
import plistlib
import re
import subprocess
import sys

OID_PEERS = b"debug.ibtp_rpa_peers"
OID_STATUS = b"debug.ibtp_rpa_status"
libc = ctypes.CDLL("/usr/lib/libSystem.dylib", use_errno=True)


def sysctl_read(name):
    size = ctypes.c_size_t(0)
    if libc.sysctlbyname(name, None, ctypes.byref(size), None, 0) != 0:
        return None
    buf = ctypes.create_string_buffer(size.value + 1)
    if libc.sysctlbyname(name, buf, ctypes.byref(size), None, 0) != 0:
        return None
    return buf.value.decode(errors="replace")


def sysctl_write(name, value):
    data = ctypes.create_string_buffer(value, len(value))
    if libc.sysctlbyname(name, None, None, data, len(value)) != 0:
        err = ctypes.get_errno()
        ctypes.memset(data, 0, len(value))
        raise OSError(err, os.strerror(err))
    ctypes.memset(data, 0, len(value))


def loaded_version():
    out = subprocess.run(["/usr/sbin/kextstat", "-l", "-b", "com.zxystd.IntelBTPatcher"], capture_output=True, text=True)
    m = re.search(r"\(([\d.]+)\)", out.stdout)
    return m.group(1) if m else None


def main():
    if sysctl_read(OID_STATUS) is None:
        sys.exit("patched IntelBTPatcher is not loaded (boot the test starter)")
    arg = sys.argv[1] if len(sys.argv) > 1 else ""
    if arg == "--status":
        print(f"IntelBTPatcher {loaded_version()}: {sysctl_read(OID_STATUS)}")
        return
    if arg != "--off" and loaded_version() == "2.5.4":
        # 2.5.4 read the HCI event buffer without wiring it: kernel panic "IOGMD: not wired" (2026-11-24 07:42)
        sys.exit("IntelBTPatcher 2.5.4 is loaded: it panics once a key is loaded. Restart with 2.5.5+ first.")
    if os.geteuid() != 0:
        sys.exit("run with sudo")
    if arg == "--off":
        sysctl_write(OID_PEERS, b"")
        print("cleared;", sysctl_read(OID_STATUS))
        return
    conf = os.path.join(os.path.dirname(os.path.abspath(__file__)), "peers.conf")
    entries = []
    for line in open(conf):
        acct = line.strip()
        if not acct or acct.startswith("#"):
            continue
        kind, _, addr = acct.partition(" ")
        if kind not in ("Public", "Random") or len(addr.split(":")) != 6:
            sys.exit(f"bad peers.conf line: {acct!r}")
        out = subprocess.run(["/usr/bin/security", "find-generic-password", "-s", "BluetoothLE", "-a", acct,
                              "-w", "/Library/Keychains/System.keychain"], capture_output=True, text=True)
        if out.returncode != 0:
            print(f"{acct}: no BluetoothLE keychain item, skipped")
            continue
        item = plistlib.loads(bytes.fromhex(out.stdout.strip()))
        irk = item.get("Remote IRK")
        if not isinstance(irk, bytes) or len(irk) != 16:
            print(f"{acct}: keychain item has no Remote IRK, skipped")
            continue
        entries.append(f"{addr},{0 if kind == 'Public' else 1},{irk.hex()}")
        print(f"{acct}: IRK loaded")
    if not entries:
        sys.exit("nothing to load")
    sysctl_write(OID_PEERS, ";".join(entries).encode())
    entries.clear()
    print(sysctl_read(OID_STATUS))


if __name__ == "__main__":
    main()
