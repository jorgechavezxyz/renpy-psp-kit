# Class of '09 for PSP

An unofficial native PSP port of the visual novels **Class of '09** and **Class of '09: The Re-Up**, delivered as
a converter. You need your own copy of the game (GOG or Steam). The converter reads it and builds a ready-to-play
PSP version on your computer. Nothing from the games is in this repository or in the converter download.

The converter recognises which game it was given. Each installs to its own folder with its own saves
(`PSP/GAME/CLASSOF09` and `PSP/GAME/CLASSOF09RU`), so both can be on one memory stick, and converting one never
touches the other.

## Playing it

1. Download the converter for your computer from **Releases**:
   - Windows: `Class09Converter-windows-x64.zip` (unzip, run `Class09Converter.exe`)
   - Mac with Apple Silicon: `Class09Converter-macos-arm64.zip`; Intel Mac: `Class09Converter-macos-x64.zip`.
     The first time, right-click the app and choose **Open** (it isn't signed with an Apple developer account).
2. Plug in your PSP's memory stick (USB mode), or pick any folder.
3. In the converter, choose where the game is installed and where to save, then click **Convert**
   (about 5–30 minutes, depending on your computer). For both games, convert each one in turn.
4. If you saved to a folder, copy its `PSP` folder to the root of the memory stick.
5. On the PSP: **Game > Memory Stick > Class of '09** (or **Class of '09: The Re-Up**). Needs custom firmware
   (any PSP model; PSP Go supported).

Command line: `Class09Converter --game "<install folder>" --out "<memory stick or folder>"`.

### Controls
✕ select / skip · ○ back · START pause menu · L backlog · hold R skip lines you've already seen ·
△ on the title screen resumes your last autosave.

The pause menu can save and load. Saving over a used slot asks first. In Options, **Seen Choices** dims
options that lead to scenes you've already played (set it to Off for the original look). The screen stays on
while a scene plays, like UMD video, and dims as usual on menus and choices.

In The Re-Up, the search screen on Nicole's laptop is clicked with ✕.

Progress is autosaved when you pause, every 30 seconds, at each new scene, before the PSP sleeps and when you
quit with HOME. Starting a new game asks first if there is a game to resume. Saves are also copied to the PSP's
own Saved Data Utility, and a damaged save file is restored from that copy at the next start.

## What's here

| Path | What |
|---|---|
| `runtime/` | The PSP player (C, SDL2, mpg123, hardware H.264 via sceMpeg). Also builds for desktop, for testing. |
| `tools/` | Conversion steps: `extract.py` (script → timelines), `assets.py` (images, audio, fonts, cutscenes), `pmfmux.py` (PSP movie container). |
| `converter/` | The converter app (Tkinter GUI + CLI), its PyInstaller spec and build scripts. `profiles.py` tells the two games apart and holds what differs (install folder, title, save data name). |

One player serves both games: it reads `game.txt` in its install folder (written by the converter) for the save
data name, titles and which game's title screen and extras to use; without it, it is the first game.

### Building
- **PSP player:** [pspdev](https://github.com/pspdev/pspdev) toolchain;
  `cmake -S runtime -B build/psp -DCMAKE_TOOLCHAIN_FILE=$PSPDEV/psp/share/pspdev.cmake && cmake --build build/psp`,
  then `converter/update_payload.sh` to refresh `converter/payload/`.
- **Converter:** pushed commits are built for Windows and macOS by GitHub Actions (`.github/workflows/converter.yml`);
  tags `v*` publish a release. Locally on a Mac: `converter/build_mac.sh`.

## Legal
Fan project, not affiliated with the developers of Class of '09 and Class of '09: The Re-Up or with Sony. GPL-3.0 (see `LICENSE`;
third-party components in `converter/LICENSES.txt`). Please support the developers by buying the game.
