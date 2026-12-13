#!/usr/bin/env python3
"""ThinkPad P15 Gen 1 driver installer.

  ./install.sh                         interactive: pick an OpenCore folder and the drivers
  ./install.sh list                    the components
  ./install.sh status [--oc DIR]       what is installed, per OpenCore folder, and what is loaded now
  ./install.sh install COMP... [opts]  build, then install into one OpenCore folder
  ./install.sh uninstall COMP...|all [opts]

Options:
  --oc DIR       the OpenCore folder to change: the folder that holds config.plist and OpenCore.efi, for example
                 /Volumes/EFI/EFI/OC. Default: ask, listing every OpenCore folder on this Mac's EFI partitions.
  --esp DISK     look only on this EFI partition (for example disk0s1 or disk2s1)
  --no-build     use what is already in build/ (default: build every selected component first)
  --dry-run      print every change, write nothing
  --yes          do not ask before changing anything
  --efi-only     change only the OpenCore folder (no daemons, apps, login agents or pmset)
  --only-target  do not copy kext folders into the other OpenCore folders of the same EFI partition
  --fetch-deps   clone Lilu and MacKernelSDK (pinned commits) into ext/ if they are missing
  --force        run on a machine that does not look like a ThinkPad P15 Gen 1

Every change to a config.plist is preceded by a dated backup next to it (and a copy in build/esp_backups/).
What the installer did is recorded in <OpenCore folder>/p15-drivers.json, which uninstall uses.
EFI partitions it mounted are unmounted again before it exits.
"""
import datetime
import difflib
import json
import os
import plistlib
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
TAG = "[p15-drivers]"
MANIFEST = "p15-drivers.json"
NVRAM_GUID = "7C436110-AB2A-4BBB-A880-FE41995C9F82"   # Apple's global NVRAM GUID (boot-args)
IGPU_PATH = "PciRoot(0x0)/Pci(0x2,0x0)"
LILU_DEPS = {"LILU": ("https://github.com/acidanthera/Lilu.git", "0515f40b7f2a096adc85e832a4c6104fbd07f936", "ext/Lilu", "Lilu"),
             "KSDK": ("https://github.com/acidanthera/MacKernelSDK.git", "bfbfbe4cf35979f33ded6c7a8761eb1df091fb39", "ext/MacKernelSDK", "")}


def K(name, out, comment):
    return {"name": name, "out": out, "comment": comment}


# kexts: (bundle name, build output relative to ROOT, OpenCore comment). acpi: same for SSDTs.
COMPONENTS = {
    "battery": dict(desc="P15Battery.kext: battery status (Lilu plugin; needs VirtualSMC + SMCBatteryManager)",
                    build=["tools/p15battery/build.sh"], lilu=True, needs=["VirtualSMC.kext", "SMCBatteryManager.kext"],
                    kexts=[K("P15Battery.kext", "build/p15battery/P15Battery.kext",
                             "P15 battery: split wide EC reads so ACPI _BIF/_BIX/_BST work")]),
    "mewake": dict(desc="P15MEWake.kext: no 180 s hang + panic on every second wake (Lilu plugin)",
                   build=["tools/p15mewake/build.sh"], lilu=True,
                   kexts=[K("P15MEWake.kext", "build/p15mewake/P15MEWake.kext",
                            "Wake hang fix: Intel ME client must not wait for the framebuffer")]),
    "sleepguard": dict(desc="P15SleepGuard.kext: bounded wait + SLP_EN retry when S3 entry hangs (Lilu plugin)",
                       build=["tools/p15sleepguard/build.sh"], lilu=True,
                       kexts=[K("P15SleepGuard.kext", "build/p15sleepguard/P15SleepGuard.kext",
                                "S3 entry guard: bounded wait + SLP_EN retry + diagnostics")]),
    "fan": dict(desc="P15Fan.kext + SSDT-P15FAN + p15fand daemon: calmer fan curve, with failsafes",
                build=["tools/p15fan/build.sh"],
                kexts=[K("P15Fan.kext", "build/p15fan/P15Fan.kext",
                         "Fan level via EC (SSDT-P15FAN), root user client for p15fand")],
                acpi=[K("SSDT-P15FAN.aml", "build/p15fan/SSDT-P15FAN.aml", "P15 fan access for P15Fan.kext: EC.PFAN")],
                system="fan"),
    "keys": dict(desc="P15Keys.kext + Fn layer app + mute lights + key remap (Ctrl<->Cmd, Page Up = fn)",
                 build=["tools/p15fnlayer/build.sh"],
                 kexts=[K("P15Keys.kext", "build/p15fnlayer/P15Keys.kext",
                          "Page Up fn layer: FnLock bit HKEY.SMKS + keyboard light HKEY.MLCS")],
                 system="keys"),
    "modem": dict(desc="XMMBoot.kext + xmmctl/xmmd: Intel XMM7560 4G modem bring-up (GPL-2.0; experimental)",
                  build=["tools/xmmboot/build.sh"],
                  kexts=[K("XMMBoot.kext", "build/xmmboot/XMMBoot.kext",
                           "4G modem port: thin kext (BAR/DMA/MSI user client, root only)")],
                  system="modem"),
    "modemprobe": dict(desc="XMMProbe.kext: read-only 4G modem probe (diagnostics only)",
                       build=["tools/xmmprobe/build.sh"],
                       kexts=[K("XMMProbe.kext", "build/xmmprobe/XMMProbe.kext",
                                "Read-only probe, Intel XMM7560 4G modem 8086:7560")]),
    "sleepfix": dict(desc="OpenCore + pmset sleep fixes: -nocam, no igfxonln=1, WEG backlight alternative fix, "
                          "hibernatemode 0 / standby 0 (needs WhateverGreen)",
                     needs=["WhateverGreen.kext"], config="sleepfix", system="pmset"),
    "cputemp": dict(desc="CPUTemp.app: CPU temperature in the menu bar (~/Applications)",
                    build=["tools/cputemp/build.sh"], system="app:cputemp/CPUTemp"),
    "brightness": dict(desc="Brightness.app: panel brightness slider and hotkeys (~/Applications)",
                       build=["tools/brightness/build.sh"], system="app:brightness/Brightness"),
}
ORDER = list(COMPONENTS)

DRY = False
MOUNTED = []          # EFI partitions this run mounted (unmounted at exit)


# ---------------------------------------------------------------- helpers

def say(msg=""):
    print(msg, flush=True)


def die(msg, code=1):
    say("STOP: " + msg)
    raise SystemExit(code)


def run(cmd, check=True, capture=False, env=None, cwd=None):
    r = subprocess.run(cmd, check=False, capture_output=capture, text=True, env=env, cwd=cwd)
    if check and r.returncode != 0:
        detail = (r.stderr or r.stdout or "").strip() if capture else ""
        die("%s failed (exit %d)%s" % (" ".join(shlex.quote(c) for c in cmd), r.returncode,
                                       (": " + detail[-800:]) if detail else ""))
    return r


def sudo_prefix(path):
    """[] when this user can write path (e.g. a test copy), else ['sudo'] (a mounted EFI partition)."""
    p = path
    while not os.path.exists(p):
        p = os.path.dirname(p)
    return [] if os.access(p, os.W_OK) else ["sudo"]


def do(cmd, path_for_sudo=None, why=None):
    """Run a command that changes something; in --dry-run only print it."""
    full = (sudo_prefix(path_for_sudo) if path_for_sudo else []) + cmd
    if DRY:
        say("  would run: " + " ".join(shlex.quote(c) for c in full))
        return
    run(full)


def ask(prompt, default=""):
    try:
        a = input(prompt).strip()
    except EOFError:
        a = ""
    return a or default


def confirm(prompt, assume_yes):
    if assume_yes or DRY:
        return True
    return ask(prompt + " Type yes to go on: ").lower() == "yes"


def now_tag():
    return datetime.datetime.now().strftime("%Y%m%d-%H%M%S")


# ---------------------------------------------------------------- machine, EFI partitions, OpenCore folders

def le32(v):
    return int.from_bytes(v[:4], "little") if isinstance(v, bytes) and len(v) >= 2 else None


def looks_like_p15():
    out = run(["ioreg", "-a", "-r", "-c", "IOPCIDevice", "-d", "1"], capture=True, check=False).stdout
    try:
        devs = plistlib.loads(out.encode()) if out else []
    except Exception:
        return False
    for d in devs if isinstance(devs, list) else [devs]:
        if le32(d.get("subsystem-vendor-id")) == 0x17AA and le32(d.get("subsystem-id")) == 0x22B8:
            return True
    return False


def diskutil_plist(verb, *rest):
    r = run(["diskutil", verb, "-plist"] + list(rest), capture=True, check=False)
    try:
        return plistlib.loads(r.stdout.encode())
    except Exception:
        return {}


ONLY_ESP = None


def efi_partitions():
    if ONLY_ESP:
        if diskutil_plist("info", ONLY_ESP).get("Content") != "EFI":
            die("%s is not an EFI partition" % ONLY_ESP)
        yield ONLY_ESP
        return
    info = diskutil_plist("list")
    for disk in info.get("AllDisksAndPartitions", []):
        for p in disk.get("Partitions", []):
            if p.get("Content") == "EFI":
                yield p["DeviceIdentifier"]


def mount_point(part):
    return diskutil_plist("info", part).get("MountPoint") or ""


def writable_mount(part):
    return bool(diskutil_plist("info", part).get("WritableVolume"))


def mount(part, write):
    mp = mount_point(part)
    if mp and (not write or writable_mount(part)):
        return mp
    if mp and part in MOUNTED:      # ours, read-only: remount writable
        run(["sudo", "diskutil", "unmount", part], capture=True)
    elif mp:
        die("%s is mounted read-only by someone else; unmount it first" % part)
    run(["sudo", "diskutil", "mount"] + ([] if write else ["readOnly"]) + [part], capture=True)
    if part not in MOUNTED:
        MOUNTED.append(part)
    return mount_point(part)


def unmount_ours():
    for part in reversed(MOUNTED):
        subprocess.run(["sync"])
        r = subprocess.run(["sudo", "diskutil", "unmount", part], capture_output=True, text=True)
        say("unmounted %s" % part if r.returncode == 0 else "WARNING: could not unmount %s: %s" % (part, r.stderr.strip()))
    MOUNTED.clear()


def oc_folders_in(efi_dir):
    """OpenCore folders directly under an EFI/ directory."""
    found = []
    if os.path.isdir(efi_dir):
        for n in sorted(os.listdir(efi_dir)):
            d = os.path.join(efi_dir, n)
            if os.path.isfile(os.path.join(d, "config.plist")) and os.path.isfile(os.path.join(d, "OpenCore.efi")):
                found.append(d)
    return found


def find_oc_folders():
    """[(partition, OpenCore folder)] on every EFI partition (mounted read-only unless already mounted)."""
    res = []
    for part in efi_partitions():
        mp = mount(part, False)
        if mp:
            for d in oc_folders_in(os.path.join(mp, "EFI")):
                res.append((part, d))
    return res


def choose_oc(args, write):
    if args.oc:
        oc = os.path.abspath(os.path.expanduser(args.oc))
        if not os.path.isfile(os.path.join(oc, "config.plist")):
            die("no config.plist in %s" % oc)
        return oc
    found = find_oc_folders()
    if not found:
        die("no OpenCore folder (EFI/<name>/config.plist + OpenCore.efi) on any EFI partition; use --oc DIR")
    if len(found) == 1 and args.yes:
        part, d = found[0]
    else:
        say("OpenCore folders on this Mac:")
        for i, (p, d) in enumerate(found, 1):
            say("  %d) %s   (%s)" % (i, d, p))
        a = ask("Which one should be changed? [1]: ", "1")
        try:
            part, d = found[int(a) - 1]
        except (ValueError, IndexError):
            die("no such choice: %s" % a)
    if write:                         # only the chosen partition is made writable
        rel = os.path.relpath(d, mount_point(part))
        d = os.path.join(mount(part, True), rel)
    return d


def siblings_of(oc):
    return [d for d in oc_folders_in(os.path.dirname(oc)) if os.path.realpath(d) != os.path.realpath(oc)]


# ---------------------------------------------------------------- config.plist editing (in memory)

def load_config(oc):
    with open(os.path.join(oc, "config.plist"), "rb") as f:
        return plistlib.load(f)


def kernel_add(cfg):
    return cfg.setdefault("Kernel", {}).setdefault("Add", [])


def acpi_add(cfg):
    return cfg.setdefault("ACPI", {}).setdefault("Add", [])


def find_entry(lst, key, value):
    for i, e in enumerate(lst):
        if e.get(key) == value:
            return i
    return None


def enabled_kext(cfg, name):
    i = find_entry(kernel_add(cfg), "BundlePath", name)
    return i is not None and kernel_add(cfg)[i].get("Enabled", False)


def exec_path(kext_dir):
    with open(os.path.join(kext_dir, "Contents", "Info.plist"), "rb") as f:
        ex = plistlib.load(f).get("CFBundleExecutable")
    return "Contents/MacOS/%s" % ex if ex else ""


def add_kext_entry(cfg, k, kext_dir, notes):
    lst = kernel_add(cfg)
    i = find_entry(lst, "BundlePath", k["name"])
    if i is not None:
        if not lst[i].get("Enabled", False):
            lst[i]["Enabled"] = True
            notes.append("config: %s was disabled, enabled it (#%d)" % (k["name"], i))
        else:
            notes.append("config: %s already listed and enabled (#%d), kept" % (k["name"], i))
        return False
    lst.append({"Arch": "x86_64", "BundlePath": k["name"], "Comment": "%s %s" % (k["comment"], TAG),
                "Enabled": True, "ExecutablePath": exec_path(kext_dir), "MaxKernel": "", "MinKernel": "",
                "PlistPath": "Contents/Info.plist"})
    notes.append("config: added Kernel>Add #%d %s" % (len(lst) - 1, k["name"]))
    return True


def add_acpi_entry(cfg, a, notes):
    lst = acpi_add(cfg)
    i = find_entry(lst, "Path", a["name"])
    if i is not None:
        if not lst[i].get("Enabled", False):
            lst[i]["Enabled"] = True
            notes.append("config: %s was disabled, enabled it" % a["name"])
        else:
            notes.append("config: %s already listed and enabled, kept" % a["name"])
        return False
    lst.append({"Comment": "%s %s" % (a["comment"], TAG), "Enabled": True, "Path": a["name"]})
    notes.append("config: added ACPI>Add %s" % a["name"])
    return True


def remove_entry(lst, key, value, notes, what):
    i = find_entry(lst, key, value)
    if i is not None:
        del lst[i]
        notes.append("config: removed %s %s" % (what, value))


def boot_args(cfg):
    return cfg.setdefault("NVRAM", {}).setdefault("Add", {}).setdefault(NVRAM_GUID, {}).get("boot-args", "")


def set_boot_args(cfg, s):
    cfg["NVRAM"]["Add"][NVRAM_GUID]["boot-args"] = s


def apply_sleepfix(cfg, notes):
    igpu = cfg.get("DeviceProperties", {}).get("Add", {}).get(IGPU_PATH)
    if igpu is None:
        die("sleepfix: no DeviceProperties for the iGPU (%s) in this config; set up the iGPU first" % IGPU_PATH)
    prev = {"boot-args": boot_args(cfg),
            "enable-backlight-registers-fix": igpu.get("enable-backlight-registers-fix"),
            "enable-backlight-registers-alternative-fix": igpu.get("enable-backlight-registers-alternative-fix")}
    if igpu.pop("enable-backlight-registers-fix", None) is not None:
        notes.append("config: iGPU: removed enable-backlight-registers-fix")
    if igpu.get("enable-backlight-registers-alternative-fix") != bytes([1, 0, 0, 0]):
        igpu["enable-backlight-registers-alternative-fix"] = bytes([1, 0, 0, 0])
        notes.append("config: iGPU: enable-backlight-registers-alternative-fix = 01000000")
    args = prev["boot-args"].split()
    if "igfxonln=1" in args:
        args.remove("igfxonln=1")
        notes.append("config: boot-args: removed igfxonln=1")
    if "-nocam" not in args:
        args.append("-nocam")
        notes.append("config: boot-args: added -nocam")
    set_boot_args(cfg, " ".join(args))
    if not notes:
        notes.append("config: sleep fixes already in place")
    return {k: (v.hex() if isinstance(v, bytes) else v) for k, v in prev.items()}


def undo_sleepfix(cfg, prev, notes):
    igpu = cfg.get("DeviceProperties", {}).get("Add", {}).get(IGPU_PATH, {})
    for key in ("enable-backlight-registers-fix", "enable-backlight-registers-alternative-fix"):
        v = prev.get(key)
        if v is None:
            igpu.pop(key, None)
        else:
            igpu[key] = bytes.fromhex(v)
    set_boot_args(cfg, prev.get("boot-args", boot_args(cfg)))
    notes.append("config: iGPU backlight properties and boot-args put back as they were before the sleep fixes")


def plist_xml(cfg):
    return plistlib.dumps(cfg, fmt=plistlib.FMT_XML, sort_keys=False).decode("utf-8", "replace").splitlines()


def write_config(oc, old, new):
    c = os.path.join(oc, "config.plist")
    diff = list(difflib.unified_diff(plist_xml(old), plist_xml(new), "config.plist (now)", "config.plist (new)",
                                     n=2, lineterm=""))
    if not diff:
        say("  config.plist: no change")
        return False
    if DRY:
        say("  config.plist changes:")
        for line in diff[2:]:
            say("    " + line)
        return True
    say("  config.plist: %d lines change (./install.sh ... --dry-run shows them)" % sum(
        1 for l in diff[2:] if l[:1] in "+-"))
    backup = "config.before-p15-installer-%s.plist" % now_tag()
    do(["cp", "-X", c, os.path.join(oc, backup)], oc)
    os.makedirs(os.path.join(ROOT, "build", "esp_backups"), exist_ok=True)
    shutil.copyfile(c, os.path.join(ROOT, "build", "esp_backups", "%s-%s" % (os.path.basename(oc), backup)))
    say("  backup: %s (+ build/esp_backups/)" % os.path.join(oc, backup))
    fd, tmp = tempfile.mkstemp(suffix=".plist")
    with os.fdopen(fd, "wb") as f:
        plistlib.dump(new, f, sort_keys=False)
    run(["plutil", "-lint", "-s", tmp])
    do(["cp", "-X", tmp, c], oc)
    os.unlink(tmp)
    run(["plutil", "-lint", "-s", c])
    return True


# ---------------------------------------------------------------- manifest

def load_manifest(oc):
    p = os.path.join(oc, MANIFEST)
    if os.path.isfile(p):
        with open(p) as f:
            return json.load(f)
    return {"version": 1, "components": {}}


def save_manifest(oc, m):
    if DRY:
        return
    fd, tmp = tempfile.mkstemp(suffix=".json")
    with os.fdopen(fd, "w") as f:
        json.dump(m, f, indent=1, sort_keys=True)
    do(["cp", "-X", tmp, os.path.join(oc, MANIFEST)], oc)
    os.unlink(tmp)


# ---------------------------------------------------------------- files in the OpenCore folder

def copy_into(src, dst_dir, oc_for_sudo):
    dst = os.path.join(dst_dir, os.path.basename(src))
    if DRY:
        return
    if os.path.isdir(src):
        do(["rm", "-rf", dst], oc_for_sudo)
        do(["cp", "-R", "-X", src, dst], oc_for_sudo)
    else:
        do(["cp", "-X", src, dst], oc_for_sudo)
    do(["find", dst, "-name", "._*", "-type", "f", "-delete"], oc_for_sudo)
    if os.path.isdir(src):
        ex = exec_path(src)
        if ex:
            run(["cmp", "-s", os.path.join(src, ex), os.path.join(dst, ex)])
    else:
        run(["cmp", "-s", src, dst])


def referenced(cfg, kind, name):
    lst, key = (kernel_add(cfg), "BundlePath") if kind == "Kexts" else (acpi_add(cfg), "Path")
    return find_entry(lst, key, name) is not None


# ---------------------------------------------------------------- system parts (outside the OpenCore folder)

FAN_LABEL = "org.irisxemetal.p15fand"
FAN_PLIST = "/Library/LaunchDaemons/%s.plist" % FAN_LABEL


def system_install(comp, c):
    kind = c.get("system")
    if not kind:
        return
    if kind == "fan":
        say("  p15fand -> /usr/local/sbin, LaunchDaemon %s" % FAN_LABEL)
        do(["sudo", "install", "-d", "/usr/local/sbin"])
        do(["sudo", "install", "-m", "755", os.path.join(ROOT, "build/p15fan/p15fand"), "/usr/local/sbin/p15fand"])
        plist = {"Label": FAN_LABEL, "ProgramArguments": ["/usr/local/sbin/p15fand"], "RunAtLoad": True,
                 "KeepAlive": True, "ThrottleInterval": 10, "StandardOutPath": "/var/log/p15fand.log",
                 "StandardErrorPath": "/var/log/p15fand.log"}
        fd, tmp = tempfile.mkstemp(suffix=".plist")
        with os.fdopen(fd, "wb") as f:
            plistlib.dump(plist, f)
        do(["sudo", "install", "-m", "644", tmp, FAN_PLIST])
        os.unlink(tmp)
        if not DRY:
            subprocess.run(["sudo", "launchctl", "bootout", "system", FAN_PLIST], capture_output=True)
        do(["sudo", "launchctl", "bootstrap", "system", FAN_PLIST])
    elif kind == "keys":
        say("  Fn layer app + mute-light helper (login agents) and the hidutil key remap")
        do([os.path.join(ROOT, "tools/p15fnlayer/install-agent.sh")])
        do(["/bin/sh", os.path.join(ROOT, "tools/p15keymap/p15keymap.sh"), "install"])
        say("  Grant Accessibility to P15FnLayer: System Settings > Privacy & Security > Accessibility")
    elif kind == "modem":
        say("  xmmctl, xmmd -> /usr/local/sbin (run them yourself: sudo xmmd run)")
        do(["sudo", "install", "-d", "/usr/local/sbin"])
        for t in ("xmmctl", "xmmd"):
            do(["sudo", "install", "-m", "755", os.path.join(ROOT, "build/xmmboot", t), "/usr/local/sbin/" + t])
    elif kind == "pmset":
        say("  pmset -a hibernatemode 0 standby 0")
        do(["sudo", "pmset", "-a", "hibernatemode", "0", "standby", "0"])
    elif kind.startswith("app:"):
        sub, name = kind[4:].split("/")
        src = os.path.join(ROOT, "build", sub, name + ".app")
        dst = os.path.expanduser("~/Applications/%s.app" % name)
        say("  %s.app -> ~/Applications (started)" % name)
        if DRY:
            say("  would run: pkill -x %s; cp -R %s %s; open %s" % (name, src, dst, dst))
        else:
            subprocess.run(["pkill", "-x", name], capture_output=True)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.rmtree(dst, ignore_errors=True)
            run(["cp", "-R", "-X", src, dst])
            run(["open", dst])


def system_uninstall(comp, c):
    kind = c.get("system")
    if not kind:
        return
    if kind == "fan":
        if not DRY:
            subprocess.run(["sudo", "launchctl", "bootout", "system", FAN_PLIST], capture_output=True)
        do(["sudo", "rm", "-f", FAN_PLIST, "/usr/local/sbin/p15fand"])
    elif kind == "keys":
        do([os.path.join(ROOT, "tools/p15fnlayer/install-agent.sh"), "--uninstall"])
        do(["/bin/sh", os.path.join(ROOT, "tools/p15keymap/p15keymap.sh"), "uninstall"])
    elif kind == "modem":
        do(["sudo", "rm", "-f", "/usr/local/sbin/xmmctl", "/usr/local/sbin/xmmd"])
    elif kind == "pmset":
        say("  pmset: left as it is (set hibernatemode/standby yourself if you want the old values back)")
    elif kind.startswith("app:"):
        name = kind[4:].split("/")[1]
        if not DRY:
            subprocess.run(["pkill", "-x", name], capture_output=True)
        do(["rm", "-rf", os.path.expanduser("~/Applications/%s.app" % name)])


def system_status(comp, c):
    kind = c.get("system", "")
    if kind == "fan":
        return "daemon %s" % ("installed" if os.path.isfile(FAN_PLIST) else "not installed")
    if kind == "keys":
        a = os.path.isdir(os.path.expanduser("~/Applications/P15FnLayer.app"))
        m = os.path.isfile(os.path.expanduser("~/Library/LaunchAgents/local.p15.keymap.plist"))
        return "Fn app %s, key remap %s" % ("installed" if a else "not installed", "installed" if m else "not installed")
    if kind == "modem":
        return "tools %s" % ("installed" if os.path.isfile("/usr/local/sbin/xmmd") else "not installed")
    if kind == "pmset":
        out = run(["pmset", "-g"], capture=True, check=False).stdout
        vals = {l.split()[0]: l.split()[1] for l in out.splitlines() if len(l.split()) >= 2}
        return "pmset hibernatemode %s, standby %s" % (vals.get("hibernatemode", "?"), vals.get("standby", "?"))
    if kind.startswith("app:"):
        name = kind[4:].split("/")[1]
        return "%s.app %s" % (name, "installed" if os.path.isdir(os.path.expanduser("~/Applications/%s.app" % name))
                              else "not installed")
    return ""


# ---------------------------------------------------------------- build

def build_env(oc):
    env = dict(os.environ)
    for var, (_url, _commit, rel, sub) in LILU_DEPS.items():
        p = os.path.join(ROOT, rel, sub) if sub else os.path.join(ROOT, rel)
        if var not in env and os.path.isdir(p):
            env[var] = p
    if oc and os.path.isdir(os.path.join(oc, "Kexts", "Lilu.kext")) and "LILU_KEXT" not in env:
        env["LILU_KEXT"] = os.path.join(oc, "Kexts", "Lilu.kext")
    return env


def fetch_deps():
    for var, (url, commit, rel, _sub) in LILU_DEPS.items():
        d = os.path.join(ROOT, rel)
        if os.path.isdir(d):
            continue
        say("fetching %s %s -> %s" % (url, commit[:10], rel))
        run(["git", "init", "-q", d])
        run(["git", "-C", d, "remote", "add", "origin", url])
        run(["git", "-C", d, "fetch", "-q", "--depth", "1", "origin", commit])
        run(["git", "-C", d, "checkout", "-q", "FETCH_HEAD"])


def check_lilu_sources(env):
    lilu = env.get("LILU", os.path.expanduser("~/IrisXeMetal/ext/lilu/Lilu"))
    ksdk = env.get("KSDK", os.path.expanduser("~/IrisXeMetal/build/audio/MacKernelSDK"))
    if not os.path.isfile(os.path.join(lilu, "Library", "plugin_start.cpp")) or not os.path.isdir(os.path.join(ksdk, "Headers")):
        die("the Lilu plugins need Lilu and MacKernelSDK sources: run with --fetch-deps, or set LILU=<Lilu checkout>/Lilu "
            "and KSDK=<MacKernelSDK checkout>")


def build(comps, oc):
    env = build_env(oc)
    if any(COMPONENTS[c].get("lilu") for c in comps):
        check_lilu_sources(env)
    if any(COMPONENTS[c].get("build") for c in comps):
        if run(["xcrun", "-f", "clang"], capture=True, check=False).returncode != 0:
            die("building needs Xcode or the Command Line Tools (xcode-select --install)")
    for c in comps:
        for script in COMPONENTS[c].get("build", []):
            say("building %s (%s)" % (c, script))
            log = os.path.join(ROOT, "build", "installer-%s.log" % c)
            os.makedirs(os.path.dirname(log), exist_ok=True)
            with open(log, "w") as f:
                r = subprocess.run(["/bin/bash", os.path.join(ROOT, script)], cwd=ROOT, env=env, stdout=f,
                                   stderr=subprocess.STDOUT)
            if r.returncode != 0:
                with open(log) as f:
                    tail = f.read()[-1500:]
                die("build of %s failed (log: %s):\n%s" % (c, log, tail))


SYSTEM_OUTPUTS = {"fan": ["build/p15fan/p15fand"],
                  "keys": ["build/p15fnlayer/P15FnLayer.app", "build/p15fnlayer/p15muteled"],
                  "modem": ["build/xmmboot/xmmctl", "build/xmmboot/xmmd"]}


def check_outputs(comps, efi_only):
    for c in comps:
        outs = [i["out"] for i in COMPONENTS[c].get("kexts", []) + COMPONENTS[c].get("acpi", [])]
        kind = COMPONENTS[c].get("system", "")
        if not efi_only:
            outs += SYSTEM_OUTPUTS.get(kind, [])
            if kind.startswith("app:"):
                sub, name = kind[4:].split("/")
                outs.append("build/%s/%s.app" % (sub, name))
        for o in outs:
            if not os.path.exists(os.path.join(ROOT, o)):
                die("missing %s (build %s first, or drop --no-build)" % (o, c))


# ---------------------------------------------------------------- commands

def expand(names, allow_all):
    if allow_all and names == ["all"]:
        return list(ORDER)
    bad = [n for n in names if n not in COMPONENTS]
    if bad:
        die("unknown component(s): %s (see ./install.sh list)" % ", ".join(bad))
    return [c for c in ORDER if c in names]


def needs_efi(comps):
    return any(COMPONENTS[c].get("kexts") or COMPONENTS[c].get("acpi") or COMPONENTS[c].get("config") for c in comps)


def cmd_list():
    say("Components (install several at once: ./install.sh install battery mewake sleepguard):")
    for c in ORDER:
        say("  %-11s %s" % (c, COMPONENTS[c]["desc"]))
    say("Not handled here: VoodooHDA LE (tools/voodoohda), AirportItlwm and IntelBTPatcher (patches/).")


def loaded_ids():
    out = run(["kmutil", "showloaded", "--list-only"], capture=True, check=False).stdout
    return out


def cmd_status(args):
    folders = [os.path.abspath(os.path.expanduser(args.oc))] if args.oc else [d for _p, d in find_oc_folders()]
    loaded = loaded_ids()
    for oc in folders:
        cfg = load_config(oc)
        man = load_manifest(oc)
        say("== %s" % oc)
        for c in ORDER:
            parts = []
            for k in COMPONENTS[c].get("kexts", []):
                i = find_entry(kernel_add(cfg), "BundlePath", k["name"])
                st = "not in config" if i is None else ("enabled" if kernel_add(cfg)[i].get("Enabled") else "DISABLED")
                folder = "folder present" if os.path.isdir(os.path.join(oc, "Kexts", k["name"])) else "no folder"
                parts.append("%s %s, %s" % (k["name"], st, folder))
            for a in COMPONENTS[c].get("acpi", []):
                i = find_entry(acpi_add(cfg), "Path", a["name"])
                parts.append("%s %s" % (a["name"], "not in config" if i is None else
                                        ("enabled" if acpi_add(cfg)[i].get("Enabled") else "DISABLED")))
            if COMPONENTS[c].get("config") == "sleepfix":
                ba = boot_args(cfg).split()
                parts.append("-nocam %s, igfxonln=1 %s" % ("set" if "-nocam" in ba else "missing",
                                                           "present" if "igfxonln=1" in ba else "absent"))
            if c in man.get("components", {}):
                parts.append("installer record %s" % man["components"][c].get("installed", "?"))
            say("  %-11s %s" % (c, "; ".join(parts) if parts else "-"))
    say("== this Mac")
    for c in ORDER:
        s = system_status(c, COMPONENTS[c])
        ids = []
        for k in COMPONENTS[c].get("kexts", []):
            bid = "org.irisxemetal." + k["name"][:-5]
            ids.append("%s %s" % (k["name"][:-5], "loaded" if bid in loaded else "not loaded"))
        line = "; ".join(x for x in ids + [s] if x)
        if line:
            say("  %-11s %s" % (c, line))


def cmd_install(args, comps):
    if args.fetch_deps:
        fetch_deps()
    oc = choose_oc(args, write=not DRY) if needs_efi(comps) else None
    if oc:
        cfg = load_config(oc)
        if any(COMPONENTS[c].get("lilu") for c in comps) and not enabled_kext(cfg, "Lilu.kext"):
            die("this config does not load Lilu.kext; battery, mewake and sleepguard are Lilu plugins")
        for c in comps:
            for n in COMPONENTS[c].get("needs", []):
                if not enabled_kext(cfg, n):
                    say("WARNING: %s works only with %s, which this config does not load" % (c, n))
    if not args.no_build:
        build(comps, oc)
    check_outputs(comps, args.efi_only)

    say()
    say("Plan%s:" % (" (dry run, nothing is written)" if DRY else ""))
    if oc:
        sibs = [] if args.only_target else siblings_of(oc)
        say("  OpenCore folder: %s" % oc)
        if sibs:
            say("  kext folders are also copied into %s when missing there (inert without a config entry)"
                % ", ".join(os.path.basename(s) for s in sibs))
    for c in comps:
        say("  %-11s %s" % (c, COMPONENTS[c]["desc"]))
    if not args.efi_only and any(COMPONENTS[c].get("system") for c in comps):
        say("  plus the parts outside OpenCore (daemons, apps, login agents, pmset) listed per component")
    if not confirm("\nInstall these?", args.yes):
        die("nothing changed", 0)

    if oc:
        old = load_config(oc)
        new = load_config(oc)
        man = load_manifest(oc)
        sib_cfgs = {s: load_config(s) for s in sibs}
        for c in comps:
            before = man.get("components", {}).get(c, {})
            notes, rec = [], {"installed": datetime.datetime.now().isoformat(timespec="seconds"),
                              "siblings": list(before.get("siblings", []))}
            for kind, items in (("Kexts", COMPONENTS[c].get("kexts", [])), ("ACPI", COMPONENTS[c].get("acpi", []))):
                for item in items:
                    src = os.path.join(ROOT, item["out"])
                    say("  %s -> %s/%s/" % (item["out"], os.path.basename(oc), kind))
                    copy_into(src, os.path.join(oc, kind), oc)
                    if kind == "Kexts":
                        add_kext_entry(new, item, src, notes)
                    else:
                        add_acpi_entry(new, item, notes)
                    for s in sibs:
                        entry = [os.path.basename(s), kind, item["name"]]   # sibling by name: mount points change
                        if not os.path.exists(os.path.join(s, kind, item["name"])) and entry not in rec["siblings"]:
                            say("  %s -> %s/%s/ (folder only)" % (item["out"], os.path.basename(s), kind))
                            copy_into(src, os.path.join(s, kind), s)
                            rec["siblings"].append(entry)
            if COMPONENTS[c].get("config") == "sleepfix":
                prev = before.get("sleepfix_prev")
                got = apply_sleepfix(new, notes)
                rec["sleepfix_prev"] = prev or got
            for n in notes:
                say("  " + n)
            man.setdefault("components", {})[c] = rec
        write_config(oc, old, new)
        save_manifest(oc, man)
        if not DRY:
            run(["sync"])
    if not args.efi_only:
        for c in comps:
            system_install(c, COMPONENTS[c])
    say()
    say("Done%s. Restart (through the OpenCore entry you changed) to load new kexts; ./install.sh status afterwards."
        % (" (dry run)" if DRY else ""))


def cmd_uninstall(args, comps):
    oc = choose_oc(args, write=not DRY) if needs_efi(comps) else None
    say("Remove: %s%s" % (", ".join(comps), (" from " + oc) if oc else ""))
    if not confirm("\nUninstall these?", args.yes):
        die("nothing changed", 0)
    if oc:
        old = load_config(oc)
        new = load_config(oc)
        man = load_manifest(oc)
        for c in comps:
            notes = []
            rec = man.get("components", {}).get(c, {})
            for k in COMPONENTS[c].get("kexts", []):
                remove_entry(kernel_add(new), "BundlePath", k["name"], notes, "Kernel>Add")
                if os.path.exists(os.path.join(oc, "Kexts", k["name"])):
                    do(["rm", "-rf", os.path.join(oc, "Kexts", k["name"])], oc)
            for a in COMPONENTS[c].get("acpi", []):
                remove_entry(acpi_add(new), "Path", a["name"], notes, "ACPI>Add")
                if os.path.exists(os.path.join(oc, "ACPI", a["name"])):
                    do(["rm", "-f", os.path.join(oc, "ACPI", a["name"])], oc)
            for sname, kind, name in rec.get("siblings", []):
                s = os.path.join(os.path.dirname(oc), os.path.basename(sname))
                p = os.path.join(s, kind, name)
                if os.path.exists(p) and os.path.isfile(os.path.join(s, "config.plist")) and \
                        not referenced(load_config(s), kind, name):
                    do(["rm", "-rf", p], s)
                    notes.append("removed the inert copy %s" % p)
            if COMPONENTS[c].get("config") == "sleepfix":
                if rec.get("sleepfix_prev"):
                    undo_sleepfix(new, rec["sleepfix_prev"], notes)
                else:
                    notes.append("sleepfix: no installer record in this folder, config left as it is")
            for n in notes:
                say("  " + n)
            man.get("components", {}).pop(c, None)
        write_config(oc, old, new)
        save_manifest(oc, man)
        if not DRY:
            run(["sync"])
    if not args.efi_only:
        for c in comps:
            system_uninstall(c, COMPONENTS[c])
    say("Done%s. Restart to unload removed kexts." % (" (dry run)" if DRY else ""))


def interactive(args):
    say("ThinkPad P15 Gen 1 drivers. Components:")
    cmd_list()
    a = ask("\n[i]nstall, [u]ninstall, [s]tatus or [q]uit? [s]: ", "s").lower()
    if a.startswith("s"):
        return cmd_status(args)
    if a.startswith("q"):
        return
    names = ask("Components (space separated%s): " % (", or all" if a.startswith("u") else "")).split()
    if not names:
        die("nothing chosen", 0)
    if a.startswith("i"):
        return cmd_install(args, expand(names, False))
    if a.startswith("u"):
        return cmd_uninstall(args, expand(names, True))
    die("unknown choice: %s" % a)


class Args:
    pass


def parse(argv):
    a = Args()
    a.oc = a.esp = None
    a.no_build = a.dry_run = a.yes = a.efi_only = a.only_target = a.fetch_deps = a.force = False
    pos = []
    it = iter(argv)
    for x in it:
        if x == "--oc":
            a.oc = next(it, None) or die("--oc needs a folder")
        elif x.startswith("--oc="):
            a.oc = x[5:]
        elif x == "--esp":
            a.esp = next(it, None) or die("--esp needs a partition, e.g. disk0s1")
        elif x in ("-h", "--help", "help"):
            say(__doc__)
            raise SystemExit(0)
        elif x.startswith("--"):
            k = x[2:].replace("-", "_")
            if not hasattr(a, k) or k in ("oc", "esp"):
                die("unknown option %s (./install.sh --help)" % x)
            setattr(a, k, True)
        else:
            pos.append(x)
    return a, pos


def on_sigterm(_sig, _frame):
    raise SystemExit(143)


def main(argv):
    global DRY, ONLY_ESP
    args, pos = parse(argv)
    DRY = args.dry_run
    ONLY_ESP = args.esp.replace("/dev/", "") if args.esp else None
    signal.signal(signal.SIGTERM, on_sigterm)
    if sys.platform != "darwin":
        die("this installer runs on macOS")
    if not looks_like_p15() and not args.force:
        die("this does not look like a ThinkPad P15 Gen 1 (no PCI device with subsystem 17aa:22b8); "
            "use --force to go on anyway")
    try:
        if not pos:
            interactive(args)
        elif pos[0] == "list":
            cmd_list()
        elif pos[0] == "status":
            cmd_status(args)
        elif pos[0] == "install":
            cmd_install(args, expand(pos[1:], False) or die("name the components (./install.sh list)"))
        elif pos[0] == "uninstall":
            cmd_uninstall(args, expand(pos[1:], True) or die("name the components, or all"))
        else:
            die("unknown command %s (./install.sh --help)" % pos[0])
    finally:
        unmount_ours()


if __name__ == "__main__":
    main(sys.argv[1:])
