# Class of '09 → PSP: Native Port Plan

Personal-use port built from the owner's GOG copy (`~/Documents/Class of '09`, Ren'Py 7.5).
**Never commit or distribute game assets or decompiled scripts.** Only engine code and tools go in
version control (`.gitignore` covers `reference/`, `build/assets/`, media files).

(Superseded: the hybrid video route. Native was chosen because, after inspecting the game, it costs only about one more
week, is about half the size, keeps sprites pixel-clean, and limits the riskiest part (PSP video decode) to 18 cutscenes.)

## Why this game ports well

Measured from the decompiled scripts in `reference/decompiled/`:
- **No story variables.** A pure menu→jump tree: 178 labels, 50 menus, 16 endings (one `persistent.endings` list).
- **Dialogue = `$ speak(CHAR, text)` + `$ setWait(t0, t1)`** timed against **one pre-mixed MP3 per scene**
  (173 tracks, ~170 min). Lines auto-advance; the player only acts at menus.
- **Only two audio channels:** `vo` (the scene MP3) and `ambient` (looped). `sfx` is used only by the choice click.
- **Sprites are flat PNGs** (598×1080), with no layered images. Mirrored poses are an `im.Flip` or `xzoom -1`.
- **Animation uses only:** `linear`, `alpha`, `xzoom`, `xalign`/`yalign`, `zoom`, `parallel`, `pause`, `truecenter`,
  plus 16 named position transforms (e.g. `leftstage` = `xalign 0.0`).
- **Choice screen** = `gui/choice_window.png` + text buttons + `PhoneSelect.mp3`.
- **18 WebM cutscenes:** opening, logo splash, 15 endings, plus `percpop`.

## Architecture

```
 GOG game folder ──► tools/ (Python, runs on Mac) ──► build/assets/ ──► runtime (C)
                     ├ extract.py   story graph, subtitles, ambience cues       ├ desktop build (macOS, for dev + reference tests)
                     ├ bake_atl.py  ATL → per-sprite keyframe tracks            └ PSP EBOOT (same code, platform layer swapped)
                     ├ assets.py    images, fonts, audio, cutscenes
                     └ refcap/      Ren'Py reference-frame capture (QA oracle)
```

**Key shortcut: all Ren'Py semantics are resolved offline in Python.** The PSP never interprets Ren'Py.
`bake_atl.py` evaluates every `show`/`hide`/`scene` and ATL block into explicit tracks
(`sprite, image, t, x, y, zoom, alpha, flipx`, with linear segments). The runtime just interpolates numbers and
draws textured quads. All the tricky logic is in Python on the Mac, where it's fast to iterate and easy to test.

### Runtime modules (C)
`platform` (gfx/audio/input/file per target) · `story` (scene → menu → scene state machine, save/load, seen-flags) ·
`timeline` (track interpolation, clock slaved to `vo` playback position) · `audio` (vo stream + ambience loop with fades,
2 volume sliders) · `text` (bitmap-atlas fonts, word wrap, text box, name plate, backlog) ·
`ui` (main menu, phone-style choice screen, pause, save/load grid, settings, endings tracker) · `cutscene` (video).

### Data contract (`build/assets/`, copied to `ms0:/PSP/GAME/CLASSOF09/`)
- `story.bin` (compiled from `story.json`): scenes `{id, vo, next}`, menus `{id, options[{text, target}]}`, endings `{id, cutscene}`
- `scenes/<id>.tl`: sprite tracks + subtitle lines `{t0, t1, who, text}` + ambience cues `{t, op, file, fade}`, all on the `vo` clock
- `img/`: textures pre-converted to a GU-friendly format (default: **8-bit palettized with alpha (T8 + CLUT)**: small,
  no banding on the flat-colour art, one memcpy to load; RGBA4444/5551 as fallback). Downscaled from 1080p to 272p
  with Lanczos. BGs are 480×272; sprites are about 150×272.
- `font/`: bitmap atlases baked on the Mac from the game's own TTFs (`HELVETICA_*`, `texting2007.ttf`,
  `handwriting*.ttf`, …) at the exact pixel sizes used. No TTF rendering on the PSP.
- `audio/`: vo MP3s 44.1 kHz ~96 kbps, ambience mono ~64 kbps (format confirmed in Phase 0)
- `video/`: cutscenes as raw MPEG-1 video (`.m1v`, 480×272, 29.97 fps, ≤1.5 Mbps) plus MP3 audio; 87 MB for all 18

Size estimate: **~150–200 MB**.

## Reused tools and libraries (found in research, to avoid writing from scratch)

| Need | Use | Notes |
|---|---|---|
| Toolchain | **pspdev** prebuilt macOS release (v20261203), `psp-pacman` | Check for an arm64 build; fall back to `pspdev/pspdev` Docker image |
| Cross-platform 2D + audio | **raylib 5.6dev** (PSP package) *or* **SDL2 2.32** + sdl2-mixer | Phase 0a picks one. raylib: same API on Mac and PSP, several MP3 music streams at once (needed: vo + ambience). SDL2: most mature PSP renderer (sceGu), but SDL_mixer has only one music stream, so ambience needs another path |
| Direct GU fallback | **ya2d**, libpspvram, libpspmath | If the wrapper is too slow on a PSP-1000 |
| MP3 | mpg123 / libmad (CPU), or the PSP's hardware MP3 decoder (**libpspav**) | Hardware decode if two CPU streams cost too much |
| Cutscenes | **pl_mpeg** (single-header MIT MPEG-1 decoder, `runtime/third_party/pl_mpeg.h`) + mpg123 for audio | Chosen in 0c: ffmpeg encodes it, the same code runs on Mac and PSP, and it fits the frame budget. libpspav/PMF (hardware) stays the fallback if real hardware is too slow; it needs Sony's Windows-only PMF muxing tools |
| Data parsing | **cjson** (PSP package) | Or a custom binary format; JSON only on desktop |
| Fonts | Pre-baked atlases (Python + Pillow); **libintrafont** for debug text only | |
| Automated PSP tests | **PPSSPPHeadless** + `ppsspp_emu_api.h` screenshot hook | Build PPSSPPHeadless from source if needed; `PPSSPPSDL.app` is already installed for manual runs |
| Reference behaviour | **Ren'Py 7.5.0 SDK** running a *copy* of the game with a capture mod | The QA oracle for visual comparison |
| Prior art to read | **Ikezawa** (Katawa Shoujo → RenPSP), **sg0-renpsp** | How others mapped Ren'Py games onto the PSP: controls, text layout, memory |

## Status (2026-12-14)

**Phase 0a: passed in PPSSPP; real-PSP test pending.**
- Toolchain: pspdev v20261203 arm64 at `~/pspdev`.
- **raylib was rejected:** its PSP build has the audio module disabled and draws through a GL emulation layer.
  **Chosen: SDL2 (PSP renderer on sceGu) + stb_image + mpg123, with our own 2-stream mixer.**
- `spike0a`: 60 fps (vsync), mixer about 8% CPU in the emulator, PNG load about 25 ms per sprite (emulated).

**Phase 0b: converter and player done; Ren'Py reference comparison pending.**
- `tools/extract.py` converts the **whole** script with 0 unsupported features: 177 labels, 50 menus, 15 endings,
  2,524 lines, 1,828 sprite instances. Unreachable: `end` (empty stub) and `scene_0999` (nothing jumps to it).
- `runtime/src/player.c` plays timelines: the voice-clock sync, ambience fades, text and menus all work → next scene.
  Desktop `--shots` renders exact timestamps. PSP build in PPSSPP: scene_0002 at 60 fps, 0.4 s scene load.
- **Reference oracle working.** The Ren'Py 7.5.0 SDK is at `~/renpy-7.5.0-sdk`; an APFS clone of the game is at `~/c09ref`, with
  `tools/refcap/zz_refcap.rpy` (separate save dir, so the user's saves are untouched).
  `tools/refcap/compare.py <label> [ref_dir]` renders the port at the same voice times and writes a diff sheet.
- **Timing model calibrated.** The converter ports the game's `setWait`/`seekvoice` drift logic exactly, plus a
  0.25 s Ren'Py audio-start latency (`VO_LATENCY`), which reproduces the original's re-seek on the first line.
  The runtime clock is audio-device time, with `VOSEEK` events.
- **Text layout matched** to the reference (name 90,189; dialogue 80,214, width 286, 15 px pitch; 13 px handwriting font).
  The line wrapping matches the original word for word.
- scene_0002 error vs Ren'Py (MAE, 0–255): static and mid-scene frames 0.9–5.5. Residual ≤ 0.3 s jitter on walking
  extras and the first fade comes from Ren'Py's own image-load timing, which varies between runs of the original too.

**Phase 0c (cutscenes): passes in PPSSPP.** `runtime/src/spike0c.c` plays MPEG-1 (pl_mpeg, software) synced to the
MP3 audio clock, with a lookup-table YCbCr→565 converter.
- Real-time `opening` in PPSSPP: **899/900 frames shown at 30 fps** (1 dropped). Per frame: decode 9.5 ms avg
  (13.7 ms in busy stretches), convert 9.6 ms, upload 1 ms, out of a 33.4 ms budget.
- Flat-out stress pass over all 18 cutscenes: average 18–20 ms per frame (decode+convert); the worst one-second stretch is
  30.1 ms (`logosplash`). Single I-frames reach 60 ms, which at worst drops one frame.
- Colors match ffmpeg's decode (MAE 1.5, which is 16-bit rounding). The burned-in subtitles are readable at 480×272.
- **Gotcha that cost 30 ms per frame:** SDL's PSP renderer supports **BGR565**, not RGB565. With RGB565, SDL silently converts every upload
  in software. Always pick a texture format from `SDL_RendererInfo.texture_formats`. This matters for the player's sprites too.
- Margin if real hardware is slower than PPSSPP: lower the bitrate (decode scales with it) → 24 fps encode → PMF via the Media Engine.

**Found while porting:** `ending_reached()` copies a hidden text file to the player's **Desktop** for each new ending
(an ARG-style easter egg). PSP equivalent: write the same files to `ms0:/CLASS_OF_09/` (to do in Phase 3).

## Phases

### Phase 0: Go/no-go spikes
- **0a. Platform spike.** Install pspdev; build a hello EBOOT with raylib (then SDL2 if raylib fails) that draws one
  BG and 4 sprites with moving and fading tracks, plays **two MP3 streams at once** (a vo track and an ambience loop),
  and draws text from a baked atlas. **Exit:** 30 fps steady on a **real PSP-1000** (32 MB) and in PPSSPP; record CPU %,
  memory and per-image load time (target ≤ 30 ms).
- **0b. Pipeline spike.** `extract.py` + `bake_atl.py` + `assets.py` for **scene_0002 only**; the desktop runtime plays it;
  `refcap` captures Ren'Py frames for the same scene. **Exit:** the desktop render at 5 subtitle timestamps matches
  Ren'Py (downscaled) within a set image-difference threshold.
- **0c. Cutscene spike (allowed to fail).** Get `opening.webm` playing on real hardware, trying the options in the order
  listed above. A failure only downgrades the cutscenes.

### Phase 1: Converter, full game (Workstream A)
- Extract all 178 labels, 50 menus and 16 endings; subtitles; ambience cues (with fades); the ATL bake for every scene.
- Validation: every jump target exists, no unreachable scenes, every subtitle fits inside its MP3, every image
  referenced exists, every ATL keyword is supported (fail loudly on anything unknown).
- Emit `qa/routes.md`, the minimum set of playthroughs that covers every scene and ending.

### Phase 2: Asset pipeline, full game (Workstream B)
- All 491 images → textures; all fonts → atlases; all audio re-encoded; cutscenes per the 0c result.
- One command regenerates `build/assets/` from the game folder (`tools/build_assets.sh <game dir>`).

### Phase 3: Runtime, full features (Workstream C)
- Story and save system (scene + vo time, several slots, persistent endings and seen-scenes), pause menu, backlog,
  skip-to-next-choice for seen scenes, settings (2 volume sliders, text box opacity), endings tracker.
- Memory budget ≤ 20 MB; textures loaded per scene with a small LRU cache; vo streamed from the memory stick.

### Phase 4: UI (Workstream D; runs alongside late Phase 3)
- Main menu, phone-style choice screen, save/load grid, settings, endings tracker, rebuilt from the original
  `gui/` art at 480×272; EBOOT `ICON0.PNG`/`PIC1.PNG`/`PARAM.SFO`.

### Phase 5: QA (Workstream E, plus you on hardware)
- **Automated, desktop:** render every scene at every subtitle start and compare with Ren'Py reference frames
  (`refcap` run unattended over all scenes, ~3 h of machine time). Any scene over the threshold is flagged with a
  side-by-side image.
- **Automated, PSP:** PPSSPPHeadless smoke run along each route in `qa/routes.md` with screenshots.
- **Manual, real PSP:** play every route; check sync, menus, endings, save/load, and 30 minutes of battery and heat.

### Phase 6: Packaging
- `make release` → `build/CLASSOF09/` + README (install, controls). Assets are always generated from the user's own copy.

## Workstreams and who does what

The main session is the orchestrator (Opus). On Pro, **run at most 2 workstreams at once**.

| Workstream | Owner | Model / effort | Depends on | Est. sessions |
|---|---|---|---|---|
| **Orchestrator:** owns this plan and the data contract, reviews handoffs, runs the Phase 0 gate | Main session | Opus, medium | — | light, ongoing |
| **A: Converter** (`extract.py`, `bake_atl.py`, validation, routes) | Separate session | Opus, medium (ATL baking needs care) | — | 3–5 |
| **B: Asset pipeline** (images, font atlases, audio, cutscenes) | Subagent or session | Sonnet, medium | 0a picks texture/audio formats | 2–3 |
| **C: Runtime** (platform layer, timeline, audio, text, story, save) | Separate session | Opus, medium; high for hardware bugs | 0a, A's format | 6–10 |
| **D: UI screens** | Separate session after C's skeleton | Sonnet, medium | C | 2–4 |
| **E: QA and reference** (Ren'Py capture mod, frame diff, PPSSPP headless, route checks) | Subagent or session | Sonnet, medium (Haiku for running checks) | Ren'Py SDK; A | 2–4 |
| **You** | — | — | — | Approve installs, test on a real PSP, judge looks and feel |

**Order:** 0a ‖ 0b (+0c) → **GO/NO-GO** → A ‖ C → B ‖ D → E throughout → Phase 5 on hardware → Phase 6.
**Estimate:** ~16–26 sessions, about **2–3.5 weeks** of regular daily use on Pro.

Handoff rule: each workstream finishes by writing its outputs in the data-contract formats and a short
`NOTES-<ws>.md` (what's done, known issues). The orchestrator checks them before dependants start.

## Tools to install (each with your approval)
- `ffmpeg` (Homebrew): audio re-encode, cutscenes, reference frames
- Python 3 packages: Pillow (and numpy for frame diffs)
- pspdev toolchain (prebuilt macOS) + raylib/SDL2 packages via `psp-pacman`
- Ren'Py 7.5.0 SDK for macOS (the reference oracle only; it never ships)
- PPSSPP (already installed); PPSSPPHeadless (build from source, Phase 5)

## Risks
1. **Two simultaneous MP3 streams on a 333 MHz CPU** (0a). Mitigations: hardware MP3 for vo, or ambience pre-decoded to short PCM loops.
2. **raylib's PSP port maturity** (0a). SDL2 or ya2d are the fallbacks; the platform layer keeps the switch cheap.
3. **ATL edge cases** (0b / Phase 1). The bake fails loudly on unknown keywords; reference-frame diffs catch subtle mismatches.
4. **Text readability at 272p** (original 50 px at 1080p ≈ 12–13 px). Bake fonts at 13–15 px and check on hardware early.
5. **Cutscenes** (0c). Isolated; the worst case is a still frame with audio.

## Status 2026-12-15 (overnight): full game runs in PPSSPP
- `tools/assets.py` converts everything: 294 images (cropped to visible box + `images/crop.txt`; 4K backgrounds capped at
  512 px, the PSP texture limit), 158 voice + 27 ambience tracks, 18 cutscenes, GUI overlays (`gui/gui.txt`), menu SFX/music,
  ending-tracker texts (`endings.txt`) and credits (`about.txt`). 218 MB on the memory stick (`build/psp_release/PSP/GAME/CLASSOF09`).
- `runtime/src/player.c` is the whole game: logo splash → main menu (New Game, Continue = load slots, Options = scene/UI
  volume, About = credits tabs, Go Outside), endings phone (list, message view, secret video message at 15/15 → scene_0999),
  pause (Resume/Options/Save/Main Menu), 6 save slots + autosave, opening Skip, cutscenes inside scenes.
- PSP memory: images cropped (padded texture bytes 173 → 66 MB over the game), opaque images as 16-bit, texture cache
  trimmed before each scene load. All 176 reachable scenes load in PPSSPP (`scenetest` file → test mode): texture peak 8 MB,
  slowest load 0.7 s (scene_0061). Gameplay 59.9 fps; ending movie scenes ~57 fps.
- Testing hooks: `inputscript.txt` (wait/press/shot/quit) on PSP, `--script` on desktop; `autostart.txt` jumps to a label.
  PPSSPP keeps the framebuffer on the GPU, so on-device shots are black: grab the PPSSPP window instead.
- Done: "new message" animation (pre-composited video). Not done yet: Ren'Py's Desktop easter egg is
  dead code in the original (`ending_reached()` is never called), scene-load hitches (preload next scene), real-PSP test.
- Scene loads: PNG decode was 95% of load time on PSP. Images now ship as `.c9t` (pixels already in texture format,
  LZ4-compressed; `conv_c9t`), PNGs left out of the release. Slowest load 708 → 363 ms, total 24.5 → 12.1 s in PPSSPP.
- Sleep/wake: audio streams reopen their file at the same sample after a read error (file handles can die across
  PSP sleep). Untestable in PPSSPP; a movie interrupted this way just ends early.
- 16-bit (opaque) images get a 4x4 ordered dither in conv_c9t: smoother skies/gradients, no runtime cost.
- Fixed: scene-to-scene jumps lost the next label (S.next cleared by scene_load) -> title screen. start_scene_at
  now copies its label. `--jumptest` plays the end of all 177 scenes through game_frame and checks where each lands.
- Button prompts: PlayStation-style icons drawn by conv_buttons (cross/circle/triangle/square, START/SELECT, d-pad),
  shown bottom-right on every screen via PROMPTS().
- Audit (strict warnings, clang analyzer, ASan/UBSan runs of scenetest/jumptest/menu tour): saves now written via
  .tmp + swap (power-loss safe, recovered on start); empty-menu guard; hint bubble no longer moves the list behind it;
  scrolling stops when the end of the text is visible (phone messages, About, Actors); die() noreturn; dead code removed.

## Hardware video decoding (2026-12-15)
- Real PSP log: software MPEG-1 decode ran the opening at 12–28 fps (31–76 ms/frame). Switched cutscenes to the
  PSP's own H.264 decoder (sceMpeg on the Media Engine): `runtime/src/psp_avc.c`, benchmark `spike0d.c`.
- Files: `video/NAME.pmf` = H.264 Main@2.1 480x272 29.97 fps, no B-frames, AUD NALs, MPEG-2 PS with 2048-byte packs;
  `tools/psfix.py` rewrites ffmpeg's H.264 stream id 0xE2 to 0xE0 (sceMpeg video stream 0). No PSMF header needed.
- Player: tries .pmf first (one hardware stream at a time), falls back to .m1v. Loops use sceMpegFlushAllStream (1.4 ms).
- PPSSPP: decoded frame matches the source exactly; game work 3 ms/frame during the opening (was 20–50); scenetest 176/176.
- `tools/package.sh` builds the release (225 MB); `KEEP_M1V=1` keeps the MPEG-1 fallbacks for hardware testing.
- Not yet verified on real hardware.
- Real PSP crashed (power-off) on the first hardware-decoded video. Fixes from PPSSPP's pspautotests (real-firmware
  call order): 2048-byte PSMF header on every .pmf + sceMpegQueryStreamOffset before decoding; ambiguous
  sceMpegAvcDecode output argument handled with a self-pointing buffer (safe either way); no sceMpegAvcDecodeMode
  (default ABGR8888 output, alpha forced opaque on copy); padding after the ringbuffer struct (firmware writes past
  pspsdk's declaration). Logs now close + sceIoSync per line, since a crash loses unsynced card writes. Crash guard:
  hwvideo.txt "trying" at startup disables hardware video. Awaiting real-hardware run 4.
- Run 4/5 on hardware: setup OK, no crash, but sceMpegGetAvcAu always 0x80618001 (no AU found). Compared with
  Sony-authored PMFs from the user's own game images: firmware needs Sony's layout. `tools/pmfmux.py` now writes it
  (GOP = 59 frames, each GOP on a fresh pack: system header + private-stream-2 AU table [sizes | 0x800000, end packs of
  AUs 0..3] + PES with PTS/DTS + P-STD ext; timestamps every ~16 AUs; padding before GOP starts). Encoder matches
  Sony: Main@2.1, CABAC, 1 ref, no B, nal-hrd + pic-struct SEI, AUD. psfix.py removed. Benchmark carries a Sony
  control file (sonyref.pmf, from the user's own copy, card only). Awaiting hardware run 6.
- Hardware run 6: SUCCESS. Real PSP decodes the Sony control and all our pmfmux files. Opening 4.8 ms/frame avg,
  8.4 ms worst (software MPEG-1 was 31–76). Crash only at program exit: now sceMpegFinish + unload modules first
  (avc_global_finish), game closes its hardware stream before exit. Sony control file removed from the card.
  Next: confirm the game on hardware, then drop KEEP_M1V and the per-step trace.
- Hardware run 7: game plays the splash via hardware and quits cleanly (decoder shut down first). Final build:
  trace off, no MPEG-1 fallbacks except newmessage.m1v, 223 MB (235 MB on the card). Benchmark removed from the card.
- Hardware run 8: sleep then wake crashed (log ended in scene_0004, no cutscene active, decoder modules loaded).
  Added a power callback thread: on suspend the main loop parks the decoder (avc_suspend + avc_global_finish), on
  resume it reloads and continues the cutscene from its GOP (index built while reading; fixed 59-frame GOPs).
  Script command `sleep` exercises park/resume in PPSSPP (works: resume at GOP start, ~0.5 s catch-up hitch).
  Awaiting a real sleep test.
- Phone choice: screen widened in tools/assets.py (widen_lcd: stretches the LCD over the bezel, x 110..348), options
  centered on it, wrap width 216, each wrapped line centered.
- Audit fixes: stream_read can't spin on a dead file; bad mp3 format no longer divides by zero; audio_cb zeroes its
  buffer; audio reopen retried after wake; sleep-timeout logged; dead software video loops end; failed avc_resume
  cleans up; ending ids 16 chars; scenetest label bound; autotest nopts check.
- Hardware: sleep/wake confirmed working (run 12).
- Text Size option (Options menu, Small/Medium/Large, default Medium, persist "tsize"): dialogue 13/15/16 px
  (Medium/Large at 350 px width, measured <= 3 lines for every line in the game), choice 15/16/17 px.
- Quality touches: triangle on the title screen = Resume from the autosave; autosave also at line starts every
  30 s (HOME exits immediately); pause menu shows clock + battery; hold R skips line by line in scenes already
  played to the end (persist "seen" bitmap; disabled while a scene video plays). Script commands hold/release.
- Backlog (L in game, last 40 lines across scenes), Options > Text Box opacity (Solid/75%/50%), X skips an ending
  already seen before. Voice/music volume split not possible: music is mixed into each scene's vo track.
- Background preload: low-priority thread reads+unpacks the next scene's .c9t (jump target in the last 10 s,
  all options when the phone opens), 3 MB cap, pf_clear after each load. PPSSPP: scene_0003 load 119 -> 9 ms.
- Audit 2 fixes: failed loads no longer overwrite the autosave; bad slots marked unused; menu music restarts;
  autosave never inside endings; slot_write no longer rereads all slots; hold-R stops at video starts; seek
  applies ambience once; localtime NULL guards; audio reopen retried.
- Audit 3 fixes: preloader paused (and waited for) around PSP sleep; reads finishing after pf_clear are dropped;
  backlog/autosave line tracking reset per scene; volumes clamped on load; backlog always shows one entry.
  On the card.

## The Re-Up, profiles and v1.2 to v1.4 (2026-12)
- v1.2: system save data copy, power-loss-safe writes, damaged saves restored, `data.pak`, autosave before sleep and at exit.
- v1.3: **The Re-Up**. `converter/profiles.py` + `game.txt`: one player and one converter for both games, separate folders,
  saves, titles and DISC_IDs. The first game's timelines stayed byte-identical. New: SUBC captions, MOVIE1, NEXT alt, NEXT
  screen, yzoom, behind, flipbooks, hide with dissolve, a title screen with a looping video.
- Re-Up numbers: 162 labels, 30 menus (70 choices), 7 endings, 5,543 lines (92 of them captions), 485 images; 265 MB.
- User report: The Re-Up crashed when left on the title screen. Cause: looping video clock (docs/05, "Looping videos").
  PPSSPP: 60 → 0.3 fps after the first 30 s loop before, steady 60 over three loops after.
- v1.4: that fix; decoding capped per frame and stopped for sleep; audio files closed and reopened around sleep; card-ready
  wait; wake into the pause menu; autosave at power-off; thread-safe log; bounded progress file; doubling arrays; clear error
  for a missing text box; Python 3.9; `--jumptest` reads `data.pak`; Release payload (3.68 → 2.06 MB).
- Asset audit of both games: 0 missing files, all scene textures at the size they are drawn, every PMF 480x272 Main@2.1.
- Tested for v1.4: desktop scenetest and jumptest on both games; PPSSPP idle title, sleep mid-scene, on the title and in an
  ending movie, damaged saves. **Not tested on a real PSP:** v1.4 as a whole, and The Re-Up's title fix in particular.

## The Flip Side and two audit rounds (v1.5, 2026-12)
- **The Flip Side**: third profile. 106 labels, 9 menus, 5 endings, 3,475 lines, 203 MB. Rotating openings, free-standing title
  buttons with sparkles, widened flip phones, three secret videos and a closing message. An unknown game is now refused.
- **Scene openings were missing in all three games**, v1.4 included: the extractor set the scene clock to 0 where
  the voice starts. First lines move by 1 to 7.4 s in 89 of 106, 127 of 162 and 55 of 177 scenes. Needs a new conversion.
- Also in the extractor: chained movements (41 in 32 scenes), ambience for loaded saves, a scene without `scene`, positions
  in pixels, the easein curve, cross-faded smoke without flicker.
- Checked against Ren'Py 7.5: object positions, ambience and voice position in every scene of all three games; pictures for The
  Flip Side every 3 s. All cutscenes match in length and picture.
- Player: volatile memory lock for sleep, two tries before videos are turned off, 3 s of retries for a slow card, time stamps
  that never go back, a notice when saving fails, console clock and confirm button, fade out of the old scene.
- Title screens and menus: see docs/04, "Input and menus". Backlog from a choice, pages in lists, own save slot preselected.
- Assets: mono room sounds level-matched (81 files, -0.4/-0.5 dB against the PC like the voices), files written under a
  temporary name first.
- Speed: the heaviest scene draws about 4 screens per frame and holds ~60 fps in PPSSPP; memory peak 9.4 of 19 MB.
- Tests on the final build: scenes 176/162/106 on desktop and PPSSPP, jumps 176/161/105, audit 0 problems, several thousand
  random presses with sanitizers without a report, sleep/wake and saving in PPSSPP. **Not tested on a real PSP.**

## First log from a real PSP (v1.5.1, 2026-12)
- **Sounds missing at choices:** four failed opens in the log of the first game. The player held 9 or 10 files there and a PSP
  allows about 8. Ended sounds are now closed every frame, the log is open only while it is written, menu sounds play from
  memory and at most three sounds are opened ahead: 5 files at the peak.
- Pauses in that log (pause menu ~100 ms, Save/Load ~300 ms, phone ~300 ms, ending videos 55-59 fps): fewer reads in the
  menus, phone pictures loaded on the title screen, exact mp3 seeks without reading the file up to that point, video read-ahead.
- System save data is copied every 3 minutes instead of after each automatic save, and before a hardware video starts.
- The Flip Side left an empty log on that PSP. Not reproduced, cause unknown. The previous log is now kept (`player.old.log`).
- Tests: scenes 176/162/106 on desktop and PPSSPP, jumps 177/162/106 and random presses with sanitizers and a limit of 8 open
  files, sleep on the title, in a cutscene and in a scene in PPSSPP. **v1.5.1 has not run on a real PSP yet.**
