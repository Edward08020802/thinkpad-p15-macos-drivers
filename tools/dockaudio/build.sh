#!/bin/bash
# Builds build/dockaudio/usbreset (see usbreset.m).
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$ROOT/build/dockaudio"
clang -fobjc-arc -O2 -framework Foundation -framework IOKit -framework IOUSBHost \
  "$ROOT/tools/dockaudio/usbreset.m" -o "$ROOT/build/dockaudio/usbreset"
echo "built $ROOT/build/dockaudio/usbreset"
