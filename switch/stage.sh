#!/bin/bash
# Lays out the SD card folder for the Switch build, from your own extracted
# SNES Classic firmware (reference/rootfs) and the menu scripts decompiled
# from it (reference/decompiled). Copy the result's contents to the SD card
# root, or point an emulator's SD folder at it.
#
#   switch/stage.sh [OUT]      (default: switch/sd)
#
# Needs the desktop build (engine/build/clover-snes) to prepare the ROMs:
# their sound samples are put back once here rather than on the console.
# The output holds Nintendo's files: keep it to yourself.
set -euo pipefail
cd "$(dirname "$0")/.."
OUT=${1:-switch/sd}
APP=$OUT/switch/clover-snes
R=reference/rootfs
mkdir -p "$APP/rootfs/etc/clover" "$APP/rootfs/usr/share" "$APP/data"
cp engine/build-switch/clover-snes.nro "$APP/"
rsync -a --delete $R/etc/clover/ "$APP/rootfs/etc/clover/"
[ -f $R/etc/issue ] && cp -p $R/etc/issue "$APP/rootfs/etc/"
UI=$(cat $R/etc/clover/ui)
for d in "ui/$UI" games backgrounds canoe/rollback-ui; do
  mkdir -p "$APP/rootfs/usr/share/$d"
  rsync -a --delete "$R/usr/share/$d/" "$APP/rootfs/usr/share/$d/"
done
rsync -a --delete reference/decompiled/ "$APP/decompiled/"
engine/build/clover-snes --headless --rootfs "$PWD/$R" --data "$APP/data" --prepare-roms >/dev/null
du -sh "$APP"
