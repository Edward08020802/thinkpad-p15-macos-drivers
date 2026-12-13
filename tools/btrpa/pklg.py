#!/usr/bin/env python3
"""Minimal PacketLogger (.pklg) decoder focused on LE privacy / connection setup."""
import struct, sys, datetime, collections

CMDS = {
    0x0c03: "Reset", 0x0c01: "SetEventMask", 0x1001: "ReadLocalVersion", 0x1003: "ReadLocalFeatures",
    0x2001: "LE_SetEventMask", 0x2003: "LE_ReadLocalFeatures", 0x2005: "LE_SetRandomAddress",
    0x2006: "LE_SetAdvParams", 0x2008: "LE_SetAdvData", 0x200a: "LE_SetAdvEnable",
    0x200b: "LE_SetScanParams", 0x200c: "LE_SetScanEnable", 0x200d: "LE_CreateConn",
    0x200e: "LE_CreateConnCancel", 0x200f: "LE_ReadFALSize", 0x2010: "LE_ClearFAL",
    0x2011: "LE_AddToFAL", 0x2012: "LE_RemoveFromFAL", 0x2013: "LE_ConnUpdate",
    0x2016: "LE_ReadRemoteFeatures", 0x2027: "LE_AddToResolvingList",
    0x2028: "LE_RemoveFromResolvingList", 0x2029: "LE_ClearResolvingList",
    0x202a: "LE_ReadResolvingListSize", 0x202b: "LE_ReadPeerRPA", 0x202c: "LE_ReadLocalRPA",
    0x202d: "LE_SetAddrResolutionEnable", 0x202e: "LE_SetRPATimeout", 0x202f: "LE_ReadMaxDataLen",
    0x2035: "LE_SetAdvSetRandomAddr", 0x2036: "LE_SetExtAdvParams", 0x2037: "LE_SetExtAdvData",
    0x2039: "LE_SetExtAdvEnable", 0x203b: "LE_ReadNumAdvSets", 0x2041: "LE_SetExtScanParams",
    0x2042: "LE_SetExtScanEnable", 0x2043: "LE_ExtCreateConn", 0x204e: "LE_SetPrivacyMode",
}
LE_SUB = {0x01: "LE_ConnComplete", 0x02: "LE_AdvReport", 0x03: "LE_ConnUpdateComplete",
          0x04: "LE_ReadRemoteFeatComplete", 0x0a: "LE_EnhConnComplete", 0x0b: "LE_DirectedAdvReport",
          0x0d: "LE_ExtAdvReport", 0x12: "LE_AdvSetTerminated", 0x14: "LE_ChanSelAlgo"}
ATYPE = {0: "pub", 1: "rnd", 2: "pubID", 3: "rndID", 0xff: "anon"}

def addr(b):
    return ":".join("%02X" % x for x in reversed(b))

def kind(a):
    top = a[5] >> 6
    return {0: "NRPA", 1: "RPA", 3: "static"}.get(top, "?")

def records(data):
    off = 0
    while off + 4 <= len(data):
        (ln,) = struct.unpack_from(">I", data, off)
        if ln < 9 or off + 4 + ln > len(data):
            break
        secs, usec = struct.unpack_from(">II", data, off + 4)
        typ = data[off + 12]
        payload = data[off + 13: off + 4 + ln]
        yield secs + usec / 1e6, typ, payload
        off += 4 + ln

def ts(t):
    return datetime.datetime.fromtimestamp(t).strftime("%H:%M:%S.%f")[:-3]

def decode_cmd(op, p):
    name = CMDS.get(op, "OGF%02x_OCF%03x" % (op >> 10, op & 0x3ff))
    s = name
    if op == 0x200d and len(p) >= 25:
        si, sw, fp, pat = struct.unpack_from("<HHBB", p, 0)
        pa = p[6:12]; own = p[12]
        s += " filt=%d peer=%s %s own=%s" % (fp, ATYPE.get(pat), addr(pa), ATYPE.get(own))
    elif op == 0x2043 and len(p) >= 10:
        fp, own, pat = p[0], p[1], p[2]
        s += " filt=%d peer=%s %s own=%s phys=%02x" % (fp, ATYPE.get(pat), addr(p[3:9]), ATYPE.get(own), p[9])
    elif op in (0x2011, 0x2012) and len(p) >= 7:
        s += " %s %s" % (ATYPE.get(p[0], p[0]), addr(p[1:7]))
    elif op == 0x2027 and len(p) >= 39:
        s += " %s %s peerIRK=%s localIRK=%s" % (ATYPE.get(p[0]), addr(p[1:7]), p[7:23][::-1].hex(), p[23:39][::-1].hex())
    elif op == 0x2028 and len(p) >= 7:
        s += " %s %s" % (ATYPE.get(p[0]), addr(p[1:7]))
    elif op == 0x204e and len(p) >= 8:
        s += " %s %s mode=%d" % (ATYPE.get(p[0]), addr(p[1:7]), p[7])
    elif op in (0x202d, 0x200c, 0x200a):
        s += " " + p.hex()
    elif op == 0x200b and len(p) >= 7:
        typ, iv, win, own, fp = struct.unpack_from("<BHHBB", p, 0)
        s += " type=%d int=%d win=%d own=%s filt=%d" % (typ, iv, win, ATYPE.get(own), fp)
    elif op == 0x2041 and len(p) >= 3:
        s += " own=%s filt=%d phys=%02x %s" % (ATYPE.get(p[0]), p[1], p[2], p[3:].hex())
    elif op == 0x2042:
        s += " " + p.hex()
    elif op == 0x2005:
        s += " " + addr(p[0:6]) + " (" + kind(p[0:6]) + ")"
    elif op == 0x202e and len(p) >= 2:
        s += " %ds" % struct.unpack_from("<H", p)[0]
    elif op >> 10 == 0x3f:
        s += " " + p[:24].hex()
    return s

def main():
    path = sys.argv[1]
    mode = sys.argv[2] if len(sys.argv) > 2 else "cmds"
    watch = set(a.upper() for a in sys.argv[3:])
    data = open(path, "rb").read()
    adv = collections.Counter()
    pending = {}
    for t, typ, p in records(data):
        if typ == 0x00 and len(p) >= 3:
            op, plen = struct.unpack_from("<HB", p)
            pending[op] = t
            print(ts(t), ">", decode_cmd(op, p[3:]))
        elif typ == 0x01 and len(p) >= 2:
            ev, plen = p[0], p[1]
            b = p[2:]
            if ev == 0x0e and len(b) >= 4:
                op = struct.unpack_from("<H", b, 1)[0]
                st = b[3]
                if st != 0 or op in (0x200d, 0x2043, 0x2011, 0x2027, 0x202d, 0x204e, 0x2003, 0x202a, 0x200f):
                    extra = b[4:].hex() if op in (0x2003, 0x202a, 0x200f) else ""
                    print(ts(t), "<", "CmdComplete", CMDS.get(op, "%04x" % op), "status=0x%02x" % st, extra)
            elif ev == 0x0f and len(b) >= 4:
                op = struct.unpack_from("<H", b, 2)[0]
                print(ts(t), "<", "CmdStatus", CMDS.get(op, "%04x" % op), "status=0x%02x" % b[0])
            elif ev == 0x05:
                print(ts(t), "<", "DisconnComplete", b.hex())
            elif ev == 0x3e and b:
                sub = b[0]
                if sub in (0x01, 0x0a):
                    st, h, role, pat = b[1], struct.unpack_from("<H", b, 2)[0], b[4], b[5]
                    s = "%s status=0x%02x handle=%d role=%d peer=%s %s" % (LE_SUB[sub], st, h, role, ATYPE.get(pat), addr(b[6:12]))
                    if sub == 0x0a:
                        s += " localRPA=%s peerRPA=%s" % (addr(b[12:18]), addr(b[18:24]))
                    print(ts(t), "<", s)
                elif sub == 0x02:
                    n = b[1]; o = 2
                    for _ in range(n):
                        et, at = b[o], b[o + 1]; a = addr(b[o + 2:o + 8]); dl = b[o + 8]
                        ad = b[o + 9:o + 9 + dl]
                        adv[("legacy", et, at, a, kind(b[o + 2:o + 8]) if at == 1 else "", ad[:8].hex())] += 1
                        if a in watch:
                            print(ts(t), "<", "AdvReport et=%d %s %s" % (et, ATYPE.get(at), a))
                        o += 9 + dl + 1
                elif sub == 0x0d:
                    n = b[1]; o = 2
                    for _ in range(n):
                        et = struct.unpack_from("<H", b, o)[0]; at = b[o + 2]; a = addr(b[o + 3:o + 9])
                        dl = b[o + 23]; ad = b[o + 24:o + 24 + dl]
                        adv[("ext", et, at, a, kind(b[o + 3:o + 9]) if at in (1, 3) else "", ad[:8].hex())] += 1
                        if a in watch:
                            print(ts(t), "<", "ExtAdvReport et=0x%x %s %s" % (et, ATYPE.get(at), a))
                        o += 24 + dl
                elif sub == 0x0b:
                    print(ts(t), "<", "DirectedAdvReport", b.hex())
                elif sub not in (0x03, 0x04, 0x14):
                    print(ts(t), "<", LE_SUB.get(sub, "LE_sub%02x" % sub), b[:20].hex())
            elif ev not in (0x13,):
                if ev in (0xff,):
                    print(ts(t), "<", "VendorEvent", b[:16].hex())
        elif typ == 0xfc:
            if mode == "all":
                print(ts(t), "#", p.decode("utf-8", "replace").strip("\x00"))
    if mode in ("adv", "all"):
        print("\n=== advertising (type, evtype, addrtype, addr, kind, data8) : count ===")
        for k, v in adv.most_common(60):
            print(v, k)

if __name__ == "__main__":
    main()
