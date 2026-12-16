# Class of '09 for PSP

An unofficial native PSP port of the visual novel **Class of '09**, delivered as a converter. You need your own
copy of the game (GOG or Steam). The converter reads it and builds a ready-to-play PSP version on your computer.
Nothing from the game is in this repository or in the converter download.

## Playing it

1. Download the converter for your computer from **Releases**:
   - Windows: `Class09Converter-windows-x64.zip` (unzip, run `Class09Converter.exe`)
   - Mac with Apple Silicon: `Class09Converter-macos-arm64.zip`; Intel Mac: `Class09Converter-macos-x64.zip`.
     The first time, right-click the app and choose **Open** (it isn't signed with an Apple developer account).
2. Plug in your PSP's memory stick (USB mode), or pick any folder.
3. In the converter, choose where Class of '09 is installed and where to save, then click **Convert**
   (about 5–30 minutes, depending on your computer).
4. If you saved to a folder, copy its `PSP` folder to the root of the memory stick.
5. On the PSP: **Game > Memory Stick > Class of '09**. Needs custom firmware (any PSP model; PSP Go supported).

Command line: `Class09Converter --game "<install folder>" --out "<memory stick or folder>"`.

### Controls
✕ select / skip · ○ back · START pause menu · L backlog · hold R skip lines you've already seen ·
△ on the title screen resumes your last autosave.

## What's here

| Path | What |
|---|---|
| `runtime/` | The PSP player (C, SDL2, mpg123, hardware H.264 via sceMpeg). Also builds for desktop, for testing. |
| `tools/` | Conversion steps: `extract.py` (script → timelines), `assets.py` (images, audio, fonts, cutscenes), `pmfmux.py` (PSP movie container). |
| `converter/` | The converter app (Tkinter GUI + CLI), its PyInstaller spec and build scripts. |

### Building
- **PSP player:** [pspdev](https://github.com/pspdev/pspdev) toolchain;
  `cmake -S runtime -B build/psp -DCMAKE_TOOLCHAIN_FILE=$PSPDEV/psp/share/pspdev.cmake && cmake --build build/psp`,
  then `converter/update_payload.sh` to refresh `converter/payload/`.
- **Converter:** pushed commits are built for Windows and macOS by GitHub Actions (`.github/workflows/converter.yml`);
  tags `v*` publish a release. Locally on a Mac: `converter/build_mac.sh`.

## Legal
Fan project, not affiliated with the developers of Class of '09 or with Sony. GPL-3.0 (see `LICENSE`;
third-party components in `converter/LICENSES.txt`). Please support the developers by buying the game.
