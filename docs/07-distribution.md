# 7. Distribution

*Not legal advice. This is the approach used for Class of '09.*

## Principle: ship code, never content
The game's art, audio, video, fonts, scripts and text belong to its developers. A port is distributable if it
contains **none of them**. The player supplies their own legally obtained copy, and a converter running on their
machine builds the PSP version from it.

What ships:
- The compiled PSP player (`DATA.PSP`) and its `PARAM.SFO`. Check that no game text or art got compiled in. Test programs
  count too: use made-up sample text, never lines from the script.
- The converter (Python, frozen with PyInstaller) and its tools.
- Bundled third-party programs (ffmpeg) and libraries, under their licenses.
- Our own app icon. Don't use the game's art or Sony's logos for the converter.

What the converter makes locally: everything else, including the EBOOT's XMB icon and background (made from the
game's own title art by `make_icons()` and assembled by `pbp.py`/`write_pbp`).

Also:
- **Ask the developer.** Many indie developers are happy to bless a fan port, and a yes removes most of the risk.
- Say clearly that it's unofficial, unaffiliated, and requires owning the game.
- Don't use the game's name or logo in a way that implies an official release.

## Converter app (`ports/class09/converter/`)
- `profiles.py`: which game a folder holds and everything that differs between games
  ([architecture](03-architecture.md#one-player-several-games)). A new related game starts with an entry here.
- `pipeline.py`:
  1. Find the game folder: the install folder, `game/` itself, or a macOS `.app`.
  2. Check the files it needs are there. Refuse a game that matches no profile.
  3. Check ffmpeg has `libx264`, `libmp3lame` and `mpeg1video`.
  4. Check the free space against what this game needs (measure it; don't guess: The Re-Up needs 300 MB, not 600).
  5. Copy `script.rpyc`/`screens.rpyc` into a work folder and decompile them there.
  6. Run `extract`, then `assets`, with progress callbacks. Show the extractor's problem list in the log: it used to go to
     a file in the work folder, which is deleted.
  7. Make the icons, `PARAM.SFO` and `game.txt`, write the PBP, and copy the release set into `<out>/PSP/GAME/<ID>/`, keeping existing saves.
- `c09convert.py`: Tkinter window (guesses the GOG/Steam install path, detects mounted memory sticks, progress
  bar, Stop button, log) plus a CLI (`--game --out`).
- `c09convert.spec`: PyInstaller. A Mac `.app` bundle or a one-file Windows `.exe`. ffmpeg/ffprobe come from
  `converter/bin/<platform>/`.
- Gotchas:
  - In a frozen app `__file__` may not exist (the texture freshness check used its mtime). Guard it.
  - A windowed Windows exe has `sys.stdout = None`, so any `print` crashes. Redirect to `os.devnull` at startup.
  - Pass `CREATE_NO_WINDOW` to each subprocess on Windows, or every ffmpeg call flashes a console.
  - Write each output file under a temporary name and rename it when done. A conversion that was stopped or ran out of
    space otherwise leaves a short file, which the next run takes for a finished one.
  - A console code page may lack letters in a folder name: `sys.stdout.reconfigure(errors="replace")`.
  - Call `multiprocessing.freeze_support()` (unrpyc imports multiprocessing).
  - The Mac app is ad-hoc signed only: users right-click → Open the first time (no Apple developer account).
- Conversion time on an M-series Mac: ~3 minutes for Class of '09, ~4 for The Re-Up.

## CI builds (`.github/workflows/converter.yml`)
- A matrix of `windows-latest`, `macos-latest` (arm64) and `macos-15-intel` (x64). The old `macos-13`/`macos-14`
  labels are retired: jobs either queue forever or fail at once with "configuration not supported".
- Downloads static GPL ffmpeg:
  - Windows: BtbN `ffmpeg-master-latest-win64-gpl.zip`.
  - macOS: `ffmpeg.martin-riedl.de` release builds.
  The workflow checks the encoders it needs are present.
- PyInstaller build, then a smoke test (`--version`), then upload. Tags `v*` attach the zips to a GitHub release.
- Typical sizes: Windows 167 MB, macOS arm64 79 MB, macOS x64 93 MB (mostly ffmpeg).

## Before every push to a public repository
```
python3 -I common/tools/check_content.py --repo <port> --game ~/port-work/<game>/scripts <port>/converter/payload/DATA.PSP
```
It compares what you are about to publish, the compiled player included, with the decompiled scripts, and looks for home
folders and e-mail addresses. Titles, file names and everyday phrases match by chance; a line of dialogue does not. Check
test programs as well: two lines of dialogue had slipped into an early spike as sample text.

## Release checklist
1. PSP build in **Release**, then `sh converter/update_payload.sh`. `DATA.PSP` should be about 2 MB.
2. Raise the version in `c09convert.py` **and** `c09convert.spec`.
3. Convert every supported game from a clean copy. Run the audit, `--scenetest` and `--jumptest` on each.
4. Run the [PPSSPP recipes](06-testing.md#recipes-worth-running-on-every-release), and a real PSP pass if one is at hand.
   Say in the release notes what wasn't tested on hardware.
5. Commit, tag `vN`, push the branch and the tag. **GitHub starts no tag workflows when more than three tags are pushed at
   once**, so push one at a time.
6. When CI is done, download one of the zips and start it: check the version it reports.
7. Tell users whether they must convert again or can replace `EBOOT.PBP` only.

Check authorship before pushing (`git log --format='%an <%ae>%n%b'`). GitHub counts co-author trailers as contributors, and
removing one later means rewriting history, moving the tags and force-pushing. Every other clone then needs
`git fetch && git reset --hard origin/main`.

## Licenses
| Component | License | Obligation |
|---|---|---|
| Our code | GPL-3.0 | Publish source with releases |
| ffmpeg (bundled, GPL build with x264) | GPL-3.0 / GPL-2.0+ | Whole converter distributed under GPL; point to ffmpeg source |
| LAME | LGPL | (inside the ffmpeg build) |
| mpg123 (linked into the PSP player) | LGPL-2.1 | Publish player source and build files so users can relink |
| SDL2 | zlib | Attribution |
| unrpyc | MIT | Keep its LICENSE (vendored in `common/unrpyc/LICENSE`) |
| pl_mpeg, stb_image | MIT / public domain | Attribution |
| LZ4 | BSD-2-Clause | Attribution |
| PSPSDK | BSD-style | Attribution |
| Python, Pillow, NumPy, python-lz4 | PSF, HPND, BSD | Attribution |
| PyInstaller bootloader | GPL-2.0 with exception | None for our app |

## Browser converter (planned, not built)
The same pipeline could run client-side in a browser: Python via Pyodide (unrpyc, extract, Pillow, numpy all work),
ffmpeg.wasm built with x264 + LAME, the File System Access API to read the game folder and write to the memory
stick. Nothing would be uploaded. Expect conversion to be several times slower than native.
