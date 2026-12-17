#!/bin/sh
# Assemble the memory-stick folder: build/psp_release/PSP/GAME/CLASSOF09 (personal use only; never distribute).
# Images ship as .c9t inside data.pak with the timelines (PNG kept only for font atlases). Cutscenes ship as .pmf (hardware H.264); newmessage also
# keeps its .m1v so it can still play in software if a scene video holds the hardware decoder.
# KEEP_M1V=1 also ships every MPEG-1 video as a software fallback (hardware-test builds).
set -e
cd "$(dirname "$0")/.."
A=build/assets
R=build/psp_release/PSP/GAME/CLASSOF09
mkdir -p "$R"
COPYFILE_DISABLE=1 rsync -a --delete --delete-excluded -f 'P persist.txt' -f 'P saves/' -f 'P *.log' -f 'P data.pak' \
  --exclude persist.txt --exclude 'saves/' --exclude '*.log' \
  --include 'fonts/*.png' --exclude '*.png' \
  --include 'video/newmessage.m1v' $( [ "$KEEP_M1V" = 1 ] || echo "--exclude *.m1v" ) \
  --exclude '_*' --exclude '*.c9t' --exclude 'tl/*.tl' \
  "$A/" "$R/"
# timelines + textures go in one file (tools/pack.py): no 32 KB cluster slack per file, one open per scene
python3 tools/pack.py "$A" "$R/data.pak"
cp build/psp/EBOOT.PBP "$R/"
du -sh "$R"
