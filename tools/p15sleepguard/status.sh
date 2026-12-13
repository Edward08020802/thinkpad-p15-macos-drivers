#!/bin/bash
# Report what P15SleepGuard saw. No sudo, changes nothing.
#   status.sh           counters + decoded snapshots of the last S3 entry that needed help
#   status.sh --test N  one self-waking sleep test: RTC wake in N seconds (default 120), then `pmset sleepnow`
#                       (needs sudo; falling asleep takes 30-90 s here, so keep N >= 120)
set -eu
if [ "${1:-}" = --test ]; then
  n=${2:-120}
  sudo pmset relative wake "$n"
  echo "sleeping now, RTC wake in $n s; afterwards run: $0"
  sudo pmset sleepnow
  exit 0
fi
out=$(ioreg -rc P15SleepGuard -w0)
[ -n "$out" ] || { echo "P15SleepGuard is not loaded (everyday boot, -p15sgoff, or not installed)"; exit 1; }
echo "$out" | grep -E '"(VersionInfo|Routed|PortsOK|PM1aEventPort|GPE0Port|RetryAfterMs1|RetryAfterMs2|GiveUpAfterMs|PTSDelayMs|S3Entries|StuckEntries|ExtraSleepEnableWrites|SleptAfterRetry|ReturnedToWake|WakeEventWhileStuck|LastEntryStage|LastSnapshotCount)"' | sed 's/^ *//'
hex=$(echo "$out" | sed -n 's/.*"LastSnapshots" = <\([0-9a-f]*\)>.*/\1/p')
[ -n "$hex" ] || { echo "no snapshots (no S3 entry has needed help since boot)"; exit 0; }
python3 -I - "$hex" <<'EOF'
import struct, sys
raw = bytes.fromhex(sys.argv[1])
PM1 = {0: 'TMROF', 4: 'BM', 5: 'GBL', 8: 'PWRBTN', 10: 'RTC', 11: 'PWRBTNOR', 14: 'PCIEXP_WAKE', 15: 'WAK'}
# Bit names as in the Intel 300/400-series PCH datasheet (ACPI I/O block); the raw hex is what counts.
SMIEN = {0: 'GBL_SMI', 1: 'EOS', 2: 'BIOS', 3: 'LEGACY_USB', 4: 'SLP_SMI', 5: 'APMC', 6: 'SWSMI_TMR', 7: 'BIOS_RLS',
         11: 'MCSMI', 13: 'TCO', 14: 'PERIODIC', 17: 'LEGACY_USB2', 18: 'INTEL_USB2', 27: 'GPIO_UNLOCK', 28: 'eSPI', 31: 'xHCI'}
SMIST = {2: 'BIOS', 3: 'LEGACY_USB', 4: 'SLP_SMI', 5: 'APM', 6: 'SWSMI_TMR', 8: 'PM1_STS_REG', 9: 'GPE0', 10: 'GPI',
         11: 'MCSMI', 12: 'DEVMON', 13: 'TCO', 14: 'PERIODIC', 15: 'SERIRQ', 16: 'SMBUS', 17: 'LEGACY_USB2', 18: 'INTEL_USB2',
         20: 'PCI_EXP', 21: 'MONITOR', 26: 'SPI', 27: 'GPIO_UNLOCK', 28: 'eSPI', 31: 'xHCI'}
def bits(v, names): return ' '.join(names.get(i, 'b%d' % i) for i in range(32) if v >> i & 1) or '-'
for i in range(len(raw) // 52):
    ms, sts, en, cnt, smien, smists = struct.unpack_from('<IHHIII', raw, i * 52)
    gs = struct.unpack_from('<4I', raw, i * 52 + 20); ge = struct.unpack_from('<4I', raw, i * 52 + 36)
    print(f'snapshot {i}: +{ms} ms after the first poll')
    print(f'  PM1_STS {sts:04x} [{bits(sts, PM1)}]   PM1_EN {en:04x} [{bits(en, PM1)}]')
    print(f'  PM1_CNT {cnt:08x}  SLP_TYP={cnt >> 10 & 7} SCI_EN={cnt & 1}')
    print(f'  SMI_EN  {smien:08x} [{bits(smien, SMIEN)}]')
    print(f'  SMI_STS {smists:08x} [{bits(smists, SMIST)}]')
    print('  GPE0_STS ' + ' '.join(f'{v:08x}' for v in gs) + '   GPE0_EN ' + ' '.join(f'{v:08x}' for v in ge))
    pend = [f'GPE{j * 32 + b:02x}' for j in range(4) for b in range(32) if (gs[j] & ge[j]) >> b & 1]
    if pend: print('  enabled+pending GPEs: ' + ' '.join(pend))
EOF
