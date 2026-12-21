# 6. Testing

Five layers, fastest first. Every hook below is implemented in `ports/class09/runtime/src/player.c`. Keep them
when starting a new player from it.

## 1. Desktop player (seconds per iteration)
The same C code built for macOS with SDL2. It reads the same `build/assets/` folder.
```
player <assets_dir> [label]                 play, starting at a label
player <assets_dir> <label> --shots 1.5,4   render exact scene times to PNGs (headless)
player <assets_dir> --scenetest             load every scene; report slowest load and texture peak
player <assets_dir> --jumptest              play the end of every scene; check where each one lands
player <assets_dir> [label] --script FILE   scripted input (below); shots saved as shot_<name>.png in cwd
```
Both tests find their scenes in `data.pak` or in loose files. **Check the count they report, not only "0 failed":** after the
timelines moved into `data.pak`, `--jumptest` found no scenes and still reported `0 ok, 0 failed`.
Current results: The Re-Up 162/162 in both; Class of '09 176 scenes loaded, 177/177 jumps.

Run ASan/UBSan builds of scenetest, jumptest and a menu tour after big changes. Also run clang's analyzer and strict
warnings.

## 2. Asset audit (is everything there, at the right size?)
```
python -I common/tools/audit_install.py <out>/PSP/GAME/<ID>
```
Checks the converted folder against its own timelines: every voice track, ambience, image, movie, jump and menu target;
textures against the largest size they are drawn at; formats and card space. Exit code 1 on any problem, about 3 s per
game. Also read its list of files no timeline uses. Both games pass with 0 problems.

## 3. Reference frames (does it look like the original?)
- Install `common/qa/zz_refcap.rpy` into a **copy** of the game. It uses its own save directory, so real saves are
  untouched.
- Run it with the matching Ren'Py SDK:
  `C09_LABEL=scene_0002 C09_TIMES=0.15,1.5,5 C09_OUT=/tmp/ref renpy.sh <copy>`.
  It jumps to the label and screenshots whenever the voice channel passes each time, then quits.
  `C09_SCREEN=main|tracker|pause` captures menu screens.
- `compare.py <label> [ref_dir]` renders the port at the same times and writes a sheet of rows
  [Ren'Py | port | diff ×4], plus mean absolute error. Class of '09 reached 0.9–5.5 / 255.
- Env var names start with `C09_`. Rename them for new ports, or leave them.

## 4. PPSSPP (does it run on PSP code paths?)
Copy a build to `~/.config/ppsspp/PSP/GAME/<ID>/` and start
`/Applications/PPSSPPSDL.app/Contents/MacOS/PPSSPPSDL <that>/EBOOT.PBP`. Files next to the EBOOT control it:

| File | Effect |
|---|---|
| `scenetest` (empty) | Runs the every-scene load and memory test, logs `SCENETEST DONE ...`, then idles |
| `autostart.txt` | First word = label to start at |
| `inputscript.txt` | Scripted input, below |
| `player.log` | Everything the player logs (scene loads with ms and KB, video, power events, errors) |

**`inputscript.txt` commands:** `wait <s>`, `press <BTN>`, `hold <BTN>`, `release <BTN>`, `shot <name>`,
`log <text>` (logs the UI state and selection), `sleep` (simulates PSP suspend + resume: parks and restores video,
audio and preloader), `quit`.
Buttons: `UP DOWN LEFT RIGHT OK BACK START SELECT L R TRI`.

Example: boot, start a new game, sleep during the opening, check the next scene loads:
```
wait 3
press OK
wait 4
press OK
wait 6
sleep
wait 8
log opening
press OK
wait 5
log scene
quit
```
Grep the log for `SCRIPT`, `scene ...: load N ms`, `hardware video ok`, `fail`.

**On-device `shot` can't be trusted in PPSSPP.** The framebuffer stays on the GPU, so a shot is black or shows an *older*
frame. Use the state log (`log <text>`) as proof, and the PPSSPP window or the desktop build for pictures.

PPSSPP stays open after the game exits, so end scripted runs with a timeout. `avc: finish` as the log's last line means the
player shut down cleanly.

### Recipes worth running on every release
| Test | How | Expect |
|---|---|---|
| Idle title | `wait 100` on the title, past several loops of any video, logging as you go | frame rate steady to the end |
| Sleep mid-scene | `sleep` during a voiced line | autosave, both sounds back at their position, pause menu open, resumes |
| Sleep in a cutscene | `sleep` while an ending movie plays | "resumed at frame N", movie runs to its end |
| Sleep on the title | `sleep` with a title video or music playing | no stall, video and music back |
| Damaged saves | Overwrite `persist.txt` and `saves/slot0.txt` with junk, start again | both restored from the system save data |
| Save data on the title | Change an option, go back to a title with video | the system copy finishes before the video opens |
| Both games installed | Play one, then the other | separate saves, titles and icons |

The `sleep` command runs the player's own park and resume code. It doesn't make file handles die or the card slow to come
back, so sleep still needs a real PSP.

## 5. Real PSP (the only test of video, sleep and speed)
- Copy with rsync, keeping `persist.txt`, `saves/` and `hwvideo.txt` on the card:
  ```
  COPYFILE_DISABLE=1 rsync -a --delete -f 'P persist.txt' -f 'P saves/' -f 'P hwvideo.txt' \
    --exclude persist.txt --exclude 'saves/' --exclude hwvideo.txt <release>/ "/Volumes/<card>/PSP/GAME/<ID>/"
  find "/Volumes/<card>/PSP/GAME/<ID>" -name '._*' -delete
  ```
- Back up the card's `player.log` before replacing a build (keep them numbered: `player_run8.log`...).
- A hardware test pass:
  - Cold boot, logo, title.
  - New game through the first cutscene.
  - Leave the title screen alone for five minutes. Sleep and wake there.
  - Sleep mid-scene, wake. Sleep mid-cutscene, wake.
  - Hold the power switch to turn the console off mid-scene, start again, resume.
  - Save, quit to the XMB, relaunch, load.
  - Skip with R held. Backlog. Options.
  - One full route to an ending.
  - Exit from the pause menu (exit crashes show up here).
- Small benchmark EBOOTs (`spike0d.c`: hardware decode timing) are worth keeping for isolating hardware questions.

## Converter end-to-end
Run the converter CLI on a game copy into a scratch folder, then compare its output with the dev build: file
lists, decoded `.c9t` pixels, timelines, audio. Boot the result in PPSSPP and run `scenetest`. Class of '09's
converter output matched the dev build exactly, except for one video's bytes (x264 isn't byte-deterministic between
runs; same frame count and size).
