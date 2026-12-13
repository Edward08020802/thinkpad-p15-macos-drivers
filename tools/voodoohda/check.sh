#!/bin/bash
# After a restart: is the audio stack right? (read-only; sudo only for the log)
#   which starter, which VoodooHDA is loaded, did Apple's IOAudioFamily start, who drives each HD Audio controller,
#   are AppleUSBAudio / NMXAudio loaded, which CoreAudio devices exist, kext approval lines.
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
"$ROOT/tools/nvtest/nvtest-oc.sh" --where
"$(dirname "$0")/install-le.sh" --status
echo "== drivers on the HD Audio controllers"
ioreg -w0 -p IOService | grep -A1 -E '\+-o (HDAS@1F,3|PEGA@0,1) ' | sed 's/ *<class.*//'
echo "== kexts"
kextstat 2>/dev/null | grep -E 'IOAudioFamily|AppleUSBAudio|NMXAudio|AudioAUUC|VoodooHDA' | awk '{print $6, $7, $3}'
echo "== kernel log (this boot)"
sudo -n log show --last boot --style compact --predicate \
  'eventMessage CONTAINS "IOAudioFamily" OR eventMessage CONTAINS "NMXAudio" OR eventMessage CONTAINS[c] "VoodooHDA" OR eventMessage CONTAINS "AppleUSBAudio"' \
  2>/dev/null | grep -v -E 'Sandbox|syspolicyd|IOPCIFamily|HALS_DefaultDevice' | cut -c1-220 | head -40
echo "== dock USB sound card (usbaudiod)"
sudo -n log show --last boot --style compact --predicate 'process == "usbaudiod" AND (eventMessage CONTAINS "enumeration-failure" OR eventMessage CONTAINS "AUAAudioDevice_init [")' \
  2>/dev/null | grep -v '^Timestamp' | cut -c1-150 | tail -4
echo "   (enumeration-failure = the dock's audio chip answered garbage at setup; fix: sudo build/dockaudio/usbreset)"
echo "== CoreAudio devices"
system_profiler SPAudioDataType 2>/dev/null | grep -E '^        [^ ].*:$|Default (Output|Input) Device|Transport' | head -40
