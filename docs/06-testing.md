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
Current results (scenes loaded / jumps): Class of '09 176/176, The Re-Up 162/161, The Flip Side 106/105. `--jumptest --part 1/3` runs
a third of the jumps, so three can run side by side.

Run ASan/UBSan builds of scenetest, jumptest and random button presses after big changes. Also run clang's analyzer and
strict warnings. On a Mac with Homebrew:
```
cc -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -std=gnu99 -I/opt/homebrew/opt/mpg123/include \
  -Iruntime/third_party -I/opt/homebrew/include -I/opt/homebrew/include/SDL2 runtime/src/player.c -o player_asan \
  -Wl,-rpath,/opt/homebrew/lib /opt/homebrew/lib/libSDL2main.a /opt/homebrew/lib/libSDL2-2.0.0.dylib \
  /opt/homebrew/opt/mpg123/lib/libmpg123.dylib /opt/homebrew/lib/liblz4.dylib -lm
ASAN_OPTIONS=detect_leaks=0 python3 -I common/qa/input_fuzz.py ./player_asan <PSP/GAME/ID> --start <label>:<seconds>
```
Without the `-rpath`, SDL2 aborts before `main` with no message, which looks like a crash of the game.

Add `-DFDMAX=8 -include common/qa/file_limit.h` and run with `FDABORT=1` to test with a real PSP's limit on open files.

**Check that the new build is the one you test.** A copied build folder still pointed at the old source: "Built target", all
tests passed, on the old player. Look for a line in the log that only the new version writes.

**A test that covered nothing also reports no errors.** Our first random-press runs were cut off before they wrote a log:
"0 errors" from 0 presses. `input_fuzz.py` counts presses and the menus reached, and treats a run without any as failed.

## 2. Asset audit (is everything there, at the right size?)
```
python -I common/tools/audit_install.py <out>/PSP/GAME/<ID>
```
Checks the converted folder against its own timelines: every voice track, ambience, image, movie, jump and menu target;
textures against the largest size they are drawn at; formats and card space. Exit code 1 on any problem, about 3 s per
game. Also read its list of files no timeline uses, and the number of **pictures hidden before they are shown**. A few are
normal; dozens mean the extractor's clock is wrong. All three games pass with 0 problems and 6, 3 and 0 such pictures.

## 3. Reference frames (does it look like the original?)
- Install `common/qa/zz_refcap.rpy` into a **copy** of the game. It uses its own save directory, so real saves are
  untouched.
- Run it with the matching Ren'Py SDK:
  `C09_LABEL=scene_0002 C09_TIMES=0.15,1.5,5 C09_OUT=/tmp/ref renpy.sh <copy>`.
  It jumps to the label and screenshots whenever the voice channel passes each time, then quits.
  `C09_SCREEN=main|tracker|pause` captures menu screens.
- **Capture the opening too.** By default times count along the voice, and before it starts there is nothing to count: that
  is why nobody saw that the openings were missing. `C09_CLOCK=scene` counts from the start of the label.
- `compare.py <label> [ref_dir] --player FILE --assets <PSP/GAME/ID>` renders the port at the same times and writes a sheet of rows
  [Ren'Py | port | diff ×4], plus mean absolute error. Class of '09 reached 0.9–5.5 / 255.
- Pictures can hide timing mistakes, and "the reference lagged" is a tempting excuse: 41 frozen movements were first put
  down to it. Comparing object positions (Ren'Py's own, dumped every 0.2 s) against the timelines found them.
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

PPSSPP stays open after the game exits: watch `player.log` for the end instead of waiting for the process. `avc: finish` as
the log's last line means the player shut down cleanly. If PPSSPP is killed while a video starts, `hwvideo.txt` stays behind;
delete it if it says `trying` or `off`.

**`common/qa/ppsspp_test.py` does all of this:** it copies each game to a temporary id with its own saves, runs `scenetest`
and your script side by side, reads the logs, closes PPSSPP and removes the copies. Three games take about a minute.
```
python3 -I common/qa/ppsspp_test.py <PSP/GAME/ID> [more games] --script session.txt
```
Scripted input enters after the pad is read, so it tests menus but not the pad code (latch, stick, swapped buttons).

### Recipes worth running on every release
| Test | How | Expect |
|---|---|---|
| Idle title | `wait 100` on the title, past several loops of any video, logging as you go | frame rate steady to the end |
| Sleep mid-scene | `sleep` during a voiced line | autosave, both sounds back at their position, pause menu open, resumes |
| Sleep in a cutscene | `sleep` while an ending movie plays | "resumed at frame N", movie runs to its end |
| Sleep on the title | `sleep` with a title video or music playing | no stall, video and music back |
| Damaged saves | Overwrite `persist.txt` and `saves/slot0.txt` with junk, start again | both restored from the system save data |
| Save data on the title | Change an option, go back to a title with video | the system copy finishes before the video opens |
| Buttons | Random presses with a sanitizer build | no crash, every menu reached |
| Title navigation | Every direction from every button, and holding a direction | matches the layout; stops at the ends when held |
| Interrupted video | Kill PPSSPP on the title screen after skipping the logo, start again | videos still play |
| Full or locked card | Make the saves folder read-only | a notice; old saves stay whole |
| All games installed | Play one, then the other | separate saves, titles and icons |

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
