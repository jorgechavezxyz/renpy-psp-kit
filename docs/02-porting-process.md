# 2. Porting process

How the Class of '09 games went from a Ren'Py game to a PSP homebrew app with a converter. Each step says what it is for,
what to produce, and the exit test. Steps 2–4 are cheap, and they are where you find out whether a game is portable.

**Ground rules (every step)**
- Work on a **copy** of the game (APFS clone). Never write to the original install.
- Decompiled scripts and converted assets stay in ignored folders (`reference/`, `build/`) or outside the repo.
- Prefer resolving Ren'Py semantics **offline in Python**: it's fast to iterate and easy to test. The PSP should
  only do what it must do live (draw, mix audio, read input).

---

## Step 1. Survey (half an hour)
```bash
.venv/bin/python -I common/tools/rpy_survey.py "<install>" ~/port-work/<game>
```
Read `survey.md`, then read the biggest story script yourself for half an hour. Answer:
- **How does dialogue work?** Plain `"..."` say statements, or the game's own `$ function()` calls (Class of '09:
  `speak()` + `setWait()` timed against one voice track per scene)?
- **How much state is there?** Story conditions and saved `default` variables. Class of '09 had none: a pure
  menu→jump tree, which allowed flattening each scene into a fixed timeline.
- **What does the screen do?** Sprite count and size, ATL keywords, layered images, effects (blur, matrixcolor,
  shaders), custom screens, minigames, text input.
- **Audio:** channels and how many play at once. Voice per line or per scene? Music separate from voice?
- **Media size:** the PSP memory stick holds the result, and RAM holds one scene's textures (budget ≈ 8–16 MB).

Use [candidates](08-candidates.md) to decide which architecture fits (see the table there). If the game is related to
one that is already ported, go to [Porting a related game](#porting-a-related-game) below.

## Step 2. Platform spike (1 session): `spike0a.c`
Build a tiny EBOOT that draws a background and 4 moving or fading sprites, plays **two MP3 streams at once**, and
draws baked-font text. Measure fps, CPU and per-image load time in PPSSPP, then on hardware.
Exit: 60 fps (or a steady 30) with the audio streams running.
*Class of '09 result:* SDL2 (sceGu renderer) + stb_image + mpg123 + our own 2-stream mixer. raylib was rejected
because its PSP build has no audio module and draws through a GL emulation layer.

## Step 3. Pipeline spike (1–2 sessions): one scene end to end
- Converter for **one** scene (`extract.py` style): script → timeline file.
- Asset conversion for that scene (`assets.py` style): images scaled 0.25 (1080p → 270p), audio to MP3.
- The desktop player renders it, and `common/qa/zz_refcap.rpy` captures Ren'Py frames at the same times.
  `compare.py` writes a diff sheet.
Exit: frames match within a small error (Class of '09: mean error 0.9–5.5 / 255). Text wraps word-for-word like the original.

## Step 4. Cutscene spike (allowed to fail)
Get the game's longest video playing on **real hardware**. Software MPEG-1 (pl_mpeg) works in PPSSPP but ran
the opening at 12–28 fps on a real PSP. Hardware H.264 via sceMpeg works, but only with Sony-style PMF muxing.
See [hardware video](05-psp-video.md). Reuse `common/tools/pmfmux.py` and `common/psp/psp_avc.c` directly.

**Go/no-go after step 4.**

## Step 5. Full converter
- Extend the extractor to the whole script. **Fail loudly** on anything unsupported: unknown statements, ATL
  keywords, or missing images.
- Validate: every jump target exists, every image exists, subtitles fit inside their audio, and what's reachable
  from `start` (report unreachable labels).
- Class of '09: 177 labels, 50 menus, 15 endings, 2524 lines, 1828 sprite instances, 0 unsupported features.
  The Re-Up: 162 labels, 30 menus, 7 endings, 5543 lines, 485 images, 0 problems.

## Step 6. Full assets
- Images: Lanczos downscale; crop to the visible box (`crop.txt` keeps offsets). Cap at 512 px per side (the PSP
  texture limit). Pre-decode to `.c9t` (raw texture pixels + LZ4) so scene loads don't decode PNGs. Opaque images
  become BGR565 with a 4x4 ordered dither.
- Fonts: bake each font at each size used (`fontbake.py`), never TTF on the PSP.
- Audio: MP3 (voice ~96 kbps stereo, ambience mono ~64 kbps).
- Video: PMF (H.264) via `pmfmux.py`.
- UI art: rebuild the game's menus from its own `gui/` images at 480x272. Small tweaks (Class of '09 widened the
  phone screen used for choices) are fine.

## Step 7. Player, full features
In order: story state machine and scene loading → audio and timing sync → text, menus and choices → saves (several
slots + autosave, written via `.tmp` + rename) → title, options and pause menus → endings and extras → cutscenes →
quality touches (backlog, skip seen text, text size, text box opacity, resume prompt, clock and battery in the
pause menu).

## Step 8. QA loop
- Desktop: `--scenetest` (load every scene and track the memory peak), `--jumptest` (each scene ends where it should),
  `--script` UI tours with screenshots, ASan/UBSan builds, clang analyzer.
- PPSSPP: the same via `scenetest` / `inputscript.txt` files next to the EBOOT.
- `common/tools/audit_install.py` on the converter's output: missing files, broken targets, oversized textures.
- **Leave it running.** Let the title screen, a menu and a pause screen each sit for several minutes and check the frame
  rate in the log. The Re-Up's worst bug (a crash) only showed up after its title video had looped once.
- Audit rounds: after each feature batch, read the code for bugs. Three rounds on Class of '09 each found real
  issues (division by zero on a bad MP3, a stuck stream read, autosave inside endings, preloader racing sleep).

## Step 9. Real hardware
Things PPSSPP did **not** catch, in the order they bit us:
1. Software video too slow → hardware H.264.
2. The firmware rejected ffmpeg's MPEG-PS → Sony-layout PMF muxing.
3. A crash at exit with the decoder loaded → shut down sceMpeg before exiting.
4. Sleep/wake: black screen, then frozen → a power callback thread that parks the decoder and audio, and reopens
   file handles after resume.
5. A free-memory check always failing (the heap owns all RAM) → check the heap's own mallinfo instead.
6. A crash after sitting on the title screen for a while → a looping video whose clock never restarted. See
   [looping videos](05-psp-video.md#looping-videos).
Have the tester sleep the console mid-scene and mid-cutscene on every build that touches I/O, audio or video.

## Step 10. Release as a converter
Ship code only: the compiled player (`DATA.PSP` + `PARAM.SFO`) and a converter app that runs the whole pipeline
on the user's copy and builds the EBOOT there. See [distribution](07-distribution.md). Copy
`ports/class09/converter/` as the template.

---

## Porting a related game
The Re-Up reused the first game's extractor, asset pipeline, player and converter. The order that worked:

1. **Survey both games** and compare: `rpy_survey.py <new> <work> --baseline <old work>/survey.json`. For The Re-Up the
   list is `csbox`, `show ... behind`, `xcenter`, `yzoom`, one animated image, one `call screen`, one `hide ... with` and
   one `$ renpy.jump(...)`. Every one of them needed new code.
   It can't see a feature both games have but use differently: `renpy.movie_cutscene` plays the splash in both games,
   and also the endings in The Re-Up.
2. **Run the old extractor on the new script** and read its warnings. It must fail loudly on anything it doesn't know.
3. **Add features without changing the old game.** New timeline records and properties are written only when used, so the
   first game's timelines stay byte-identical. Diff them after every change: it is the cheapest regression test there is.
4. **Add a profile, not a fork.** One player and one converter serve both games
   ([architecture](03-architecture.md#one-player-several-games)). Fixes then reach every game.
5. **Rebuild the menus.** Title screens differ most: art, layout, a video background, button names.
6. **Re-run every check on both games**, not only the new one.

| What The Re-Up needed | How it was done |
|---|---|
| `csbox = True` around some lines | `SUBC` records: yellow outlined caption, no text box or name. The flag carries across jumps, so the extractor follows it through the scene graph |
| `show X behind Y` | Resolved offline: X takes Y's z and everything above moves up one |
| `xcenter`/`ycenter`, `yzoom` | Position with anchor 0.5; `yzoom` is a new sparse property |
| Animated smoke (120 full-screen frames) | Every 3rd frame, cross-faded, stored at half size: 40 textures |
| `$ renpy.movie_cutscene("x.webm")` in the story | `MOVIE1:` image shown over everything for the length in the WebM header, then hidden |
| Opening alternates between two scenes | `NEXT alt A,B`; the player keeps the turn in `persist.txt` |
| `call screen search_engine_screen` | `NEXT screen name,target`; the laptop is drawn by hand in the player |
| `hide X with Dissolve(d)` | An alpha track from the current value to 0 |
| Title screen with a looping movie background | Hardware video behind the menu. See the loop warning in [hardware video](05-psp-video.md#looping-videos) |
| 5500x3000 logo with wide margins | Converted at the size it is shown, not cropped like the first game's |

---

## New port checklist
```
ports/<game>/
  tools/extract.py      game-specific: script → story + timelines (or bytecode)
  tools/assets.py       mostly reusable: image/audio/video/font conversion (adjust GUI lists)
  runtime/src/player.c  start from class09's; keep platform, audio, texture, save, sleep and video code
  converter/            copy class09's; replace the entries in profiles.py (folder id, title, DISC_ID, required files, icon art)
  PORT_LOG.md           measured numbers and decisions, as you go
```
Pick a new PSP game folder name (at most 12 characters, A-Z and 0-9: it is also the system save data name), a
`PARAM.SFO` title and a **unique DISC_ID**. Emulators key save states and per-game settings on the DISC_ID, so two games
that share one overwrite each other's.
