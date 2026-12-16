# 2. Porting process

How Class of '09 went from a Ren'Py game to a PSP homebrew app with a converter. Each step says what it is for,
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

Use [candidates](08-candidates.md) to decide which architecture fits (see the table there).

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
Have the tester sleep the console mid-scene and mid-cutscene on every build that touches I/O, audio or video.

## Step 10. Release as a converter
Ship code only: the compiled player (`DATA.PSP` + `PARAM.SFO`) and a converter app that runs the whole pipeline
on the user's copy and builds the EBOOT there. See [distribution](07-distribution.md). Copy
`ports/class09/converter/` as the template.

---

## New port checklist
```
ports/<game>/
  tools/extract.py      game-specific: script → story + timelines (or bytecode)
  tools/assets.py       mostly reusable: image/audio/video/font conversion (adjust GUI lists)
  runtime/src/player.c  start from class09's; keep platform, audio, texture, save, sleep and video code
  converter/            copy class09's; change GAME_ID, REQUIRED files, icons, names
  PORT_LOG.md           measured numbers and decisions, as you go
```
Pick a new PSP game ID folder name (8 chars, e.g. `CLASSOF09`) and a new `PARAM.SFO` title.
