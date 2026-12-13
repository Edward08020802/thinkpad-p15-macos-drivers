# VoodooHDA LE Info.plist

Base: CloverHackyColor/VoodooHDA d9e642d033812f2200050d5a67a940e3285bd415. This diff shows the change
`tools/voodoohda/build-le.sh` makes to `tranc/Info-LE.plist` (the script edits the plist itself, so you do not
need to apply it). It drops the IOGraphicsFamily dependency and raises the probe score, then builds the "LE" variant, which links against Apple's IOAudioFamily instead
of carrying its own copy (the BL variant's copy stops Apple's IOAudioFamily, AppleUSBAudio and HDMI/DP audio from
loading).

License: BSD-2-Clause, like VoodooHDA (`LICENSE`).
