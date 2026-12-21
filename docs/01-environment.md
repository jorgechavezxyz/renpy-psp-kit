# 1. Environment setup

Everything was done on an Apple Silicon Mac. Linux works the same way. On Windows, use WSL for the toolchain.

## PSP toolchain: pspdev
- Prebuilt release from <https://github.com/pspdev/pspdev/releases> (an arm64 macOS build exists), unpacked to `~/pspdev`.
- Shell setup for every build: `export PSPDEV=~/pspdev PATH=$PATH:~/pspdev/bin`.
- Libraries come from `psp-pacman` (bundled). Used: `sdl2`, `libmpg123`, `lz4`. The PSPSDK provides
  `pspmpeg`, `pspmpegbase`, `pspav_stub`, `psputility`, `pspdmac`, `pspge` and `psppower`.
- Configure a PSP build:
  `cmake -S runtime -B build/psp -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=$PSPDEV/psp/share/pspdev.cmake`.
  Without the build type you ship a larger, slower player without noticing (3.68 MB against 2.06 MB).
  The build makes `EBOOT.PBP` via `create_pbp_file()` (see `ports/class09/runtime/CMakeLists.txt`).

## Desktop build (the same player, for fast iteration)
- Homebrew: `brew install sdl2 mpg123 lz4 cmake ffmpeg`.
- `cmake -S runtime -B build/desktop && cmake --build build/desktop`.
- Homebrew's ffmpeg is fine for development. It's dynamically linked, so the converter apps bundle static builds
  instead (see [distribution](07-distribution.md)).

## Python
- Python 3.9+ venv with `pillow numpy lz4`. macOS's own Python is 3.9, so avoid newer library features:
  `Path.write_text(newline=...)` needs 3.10 and crashed the converter there. Use `write_bytes(text.encode("utf-8"))`,
  which also gives the same bytes on Windows. Run tools that read game data with `python -I` (isolated mode).
- To build the converter app: Python **3.12 with Tkinter** (Homebrew: `brew install python@3.12 python-tk@3.12`)
  and `pip install pyinstaller pillow numpy lz4`.

## Emulator: PPSSPP
- `PPSSPPSDL.app` (the SDL build) can be started from the command line:
  `/Applications/PPSSPPSDL.app/Contents/MacOS/PPSSPPSDL path/to/EBOOT.PBP`.
- Its memory stick is `~/.config/ppsspp/PSP/` (on macOS SDL builds). Copy a test build to
  `~/.config/ppsspp/PSP/GAME/<ID>/`.
- PPSSPP is accurate enough for most work, but it is **more forgiving than real firmware** in sceMpeg, sleep and
  file-handle behaviour. See [findings](04-psp-findings.md).
- It won't boot an EBOOT from a path with spaces: install to `~/.config/ppsspp/PSP/GAME/<ID>/`.
- Its PSP-1000 mode is the way to check memory on the smallest model.

## Ren'Py SDK (reference oracle only)
- The SDK version matching the game (Class of '09: 7.5.0) runs a **copy** of the game with the capture mod from
  `common/qa/` to produce reference screenshots. It never ships with anything.
- Make the copy with an APFS clone (`cp -c -R`) so it costs no disk space. Never modify the original install.

## Real hardware
- A PSP with custom firmware (the port was tested on real hardware, including sleep/wake).
- USB mode mounts the memory stick (`/Volumes/<name>` on macOS). Copy with
  `COPYFILE_DISABLE=1 rsync` and delete `._*` files (macOS metadata confuses some PSP file listings).
  Eject with retries (Finder or `loginwindow` sometimes holds the volume briefly).
- The player writes `player.log` next to the EBOOT, closed and synced after every line (`sceIoSync`), so it
  survives crashes. Back it up before each new run.
