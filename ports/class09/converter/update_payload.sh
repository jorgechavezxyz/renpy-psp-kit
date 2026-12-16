#!/bin/sh
# Refresh the converter's payload from the current PSP build: our compiled player (DATA.PSP) and its PARAM.SFO.
# The game-art icons in the dev EBOOT are dropped; the converter makes them from the user's own copy.
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d)
(cd "$T" && "$HOME/pspdev/bin/unpack-pbp" "$OLDPWD/build/psp/EBOOT.PBP" >/dev/null)
cp "$T/DATA.PSP" "$T/PARAM.SFO" converter/payload/
rm -rf "$T"
ls -la converter/payload
