#!/bin/bash
# Draws the Quest launcher on a PC: tools/launcher-preview/build_and_run.sh <data dir> <empty dir> <out dir>
# <data dir> stands for /sdcard/BrutallyRealRTCW (Main with pak0.pk3, EE, ET, add-on folders...).
set -e
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$HERE/../..
B=$(mktemp -d)
javac -nowarn -d "$B" $(find "$HERE/shim" -name '*.java') \
  "$ROOT/android/app/java/com/brutallyrealrtcw/vr/LauncherScene.java" "$HERE/src/com/brutallyrealrtcw/vr/Preview.java"
java -Djava.awt.headless=true -cp "$B" com.brutallyrealrtcw.vr.Preview "$ROOT/misc/launcher/res" "$1" "$2" "$3"
rm -rf "$B"
