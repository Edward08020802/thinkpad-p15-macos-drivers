#!/usr/bin/env python3
# Assemble SSDT-P15FAN.aml by hand (no iasl on this Mac). Equivalent ASL:
#
# DefinitionBlock ("", "SSDT", 2, "IRISXE", "P15FAN", 0x00001000)
# {
#     Scope (\_SB.PCI0.LPCB.EC)
#     {
#         OperationRegion (PFNR, EmbeddedControl, Zero, 0x0100)
#         Field (PFNR, ByteAcc, NoLock, Preserve)
#         {
#             Offset (0x2F), PFHL, 8,     // = DSDT HFSP: fan level 0-7, 0x80 auto (firmware MHAT writes 7 / 0x80)
#             Offset (0x31), PFSL, 1,     // fan select bit 0 (Linux thinkpad_acpi TPACPI_FAN_2CTL, P15 gen 1)
#             Offset (0x78), PFT0, 8, PFT1, 8, PFT2, 8, PFT3, 8, PFT4, 8, PFT5, 8, PFT6, 8, PFT7, 8,  // TMP0-5
#             Offset (0x84), PFRL, 8, PFRH, 8   // = DSDT HSPD: fan RPM of the selected fan
#         }
#         Method (PFAN, 2, Serialized)
#         {
#             If (Arg0 == Zero) {           // read fan Arg1 (0/1) -> level | rpm << 8
#                 PFSL = Arg1
#                 Local0 = PFHL | (PFRL << 8) | (PFRH << 16)
#                 PFSL = Zero
#                 Return (Local0)
#             }
#             If (Arg0 == One) {            // set both fans to level Arg1
#                 PFSL = One
#                 PFHL = Arg1
#                 PFSL = Zero
#                 PFHL = Arg1
#                 Return (Zero)
#             }
#             If (Arg0 == 2) {              // EC bytes 0x78-0x7F, little-endian
#                 Return (PFT0 | (PFT1 << 8) | ... | (PFT7 << 56))
#             }
#             Return (Ones)
#         }
#     }
# }
#
# Every access is one byte (Apple's EC handler accepts only 8-bit accesses). PFAN is Serialized, so a
# select + access pair is never interleaved with another PFAN call. Names checked for collisions against
# every table in p15/acpi.
import struct, sys


def pkglen(n_content):
    """PkgLength for a package whose body is n_content bytes (the length counts its own bytes)."""
    for extra in range(4):
        total = n_content + 1 + extra
        if extra == 0 and total <= 0x3f:
            return bytes([total])
        if extra > 0 and total < (1 << (4 + 8 * extra)):
            out = [(extra << 6) | (total & 0x0f)]
            v = total >> 4
            for _ in range(extra):
                out.append(v & 0xff); v >>= 8
            return bytes(out)
    raise ValueError('package too large')


def fieldlen(bits):
    """PkgLength-encoded bit count inside a FieldList (not self-inclusive)."""
    if bits <= 0x3f:
        return bytes([bits])
    for extra in range(1, 4):
        if bits < (1 << (4 + 8 * extra)):
            out = [(extra << 6) | (bits & 0x0f)]
            v = bits >> 4
            for _ in range(extra):
                out.append(v & 0xff); v >>= 8
            return bytes(out)
    raise ValueError('field too wide')


def seg(name):
    b = name.encode('ascii')
    assert len(b) == 4
    return b


def pkg(op, body):
    return op + pkglen(len(body)) + body


ZERO, ONE, ONES = b'\x00', b'\x01', b'\xff'
ARG0, ARG1, LOCAL0 = b'\x68', b'\x69', b'\x60'


def byteconst(v):
    return b'\x0a' + bytes([v])


def store(src, dst):
    return b'\x70' + src + dst


def lor(a, b):
    return b'\x7d' + a + b + ZERO           # Or (a, b, NullName)


def shl(a, n):
    return b'\x79' + a + byteconst(n) + ZERO  # ShiftLeft (a, n, NullName)


def lequal(a, b):
    return b'\x93' + a + b


def ret(v):
    return b'\xa4' + v


def if_(pred, body):
    return pkg(b'\xa0', pred + body)


# FieldList
fields = b''
bit = 0


def at(off):
    global fields, bit
    if off * 8 > bit:
        fields += b'\x00' + fieldlen(off * 8 - bit)
        bit = off * 8


def fld(name, width):
    global fields, bit
    fields += seg(name) + fieldlen(width)
    bit += width


at(0x2f); fld('PFHL', 8)
at(0x31); fld('PFSL', 1)
at(0x78)
for i in range(8):
    fld('PFT%d' % i, 8)
at(0x84); fld('PFRL', 8); fld('PFRH', 8)

opregion = b'\x5b\x80' + seg('PFNR') + b'\x03' + ZERO + b'\x0b' + struct.pack('<H', 0x100)
field = pkg(b'\x5b\x81', seg('PFNR') + b'\x01' + fields)   # flags: ByteAcc, NoLock, Preserve

temps = seg('PFT0')
for i in range(1, 8):
    temps = lor(temps, shl(seg('PFT%d' % i), 8 * i))

method_body = (
    if_(lequal(ARG0, ZERO),
        store(ARG1, seg('PFSL')) +
        store(lor(lor(seg('PFHL'), shl(seg('PFRL'), 8)), shl(seg('PFRH'), 16)), LOCAL0) +
        store(ZERO, seg('PFSL')) +
        ret(LOCAL0)) +
    if_(lequal(ARG0, ONE),
        store(ONE, seg('PFSL')) +
        store(ARG1, seg('PFHL')) +
        store(ZERO, seg('PFSL')) +
        store(ARG1, seg('PFHL')) +
        ret(ZERO)) +
    if_(lequal(ARG0, byteconst(2)),
        ret(temps)) +
    ret(ONES))
method = pkg(b'\x14', seg('PFAN') + bytes([0x02 | 0x08]) + method_body)   # 2 args, Serialized

ec_path = b'\x5c\x2f\x04' + seg('_SB_') + seg('PCI0') + seg('LPCB') + seg('EC__')
scope = pkg(b'\x10', ec_path + opregion + field + method)

body = scope
hdr = bytearray(b'SSDT' + struct.pack('<I', 36 + len(body)) + bytes([2, 0]) + b'IRISXE' + b'P15FAN  ' +
                struct.pack('<I', 0x1000) + b'P15F' + struct.pack('<I', 1))
table = bytearray(hdr + body)
table[9] = (-sum(table)) & 0xff
assert sum(table) & 0xff == 0
open(sys.argv[1], 'wb').write(table)
print('wrote %s (%d bytes)' % (sys.argv[1], len(table)))
