#!/bin/sh
# Build "Class of 09 PSP Converter.app" for this Mac's architecture and zip it into converter/dist/.
# Needs: converter/.venv-build (python 3.12 with tkinter, pyinstaller pillow numpy lz4) and
#        converter/bin/macos-<arch>/{ffmpeg,ffprobe} (static GPL build).
set -e
cd "$(dirname "$0")"
ARCH=$(uname -m); [ "$ARCH" = x86_64 ] && ARCH=x64
.venv-build/bin/pyinstaller --noconfirm --clean --distpath dist --workpath build c09convert.spec
APP="dist/Class of 09 PSP Converter.app"
codesign --force --deep --sign - "$APP"   # ad-hoc signature (no Apple developer account): users right-click > Open once
(cd dist && rm -f "Class09Converter-macos-$ARCH.zip" && ditto -c -k --keepParent "Class of 09 PSP Converter.app" "Class09Converter-macos-$ARCH.zip")
ls -la dist
