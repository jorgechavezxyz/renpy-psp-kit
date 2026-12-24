# 4. PSP findings

What we learned porting the Class of '09 games, most costly first. Numbers come from PPSSPP and a real PSP.

**What is proven where:** the first game's v1.0 was tested on a real PSP, including video and sleep. The later work (system
save data, `data.pak`, and all v1.4 changes marked *(v1.4)* below) is tested in PPSSPP and on the desktop only. So is
everything marked *(after v1.4)*. A log from a real PSP, first game, v1.1-era build: ~60 fps, and a good wake after about
seven hours asleep.

## Hardware vs emulator
- **PPSSPP is more forgiving than real firmware.** It accepted MPEG-PS files the real sceMpeg rejected
  (`sceMpegGetAvcAu` → `0x80618001`, "no AU found"). It doesn't simulate sleep killing file handles, and it
  runs software video far faster than a 333 MHz PSP. Test on hardware early, for anything touching video, I/O or power.
- **Crashes lose the log** unless each line is flushed and `sceIoSync("ms0:", 0)` runs after it. The player closes
  and syncs its log per line. Slow, but the only way to see the last line before a power-off.
- **Lock the logger** *(v1.4)*. Closing and reopening the log on every line means two threads logging at once (audio,
  preloader, main) can use a freed `FILE`. The same happens when a thread logs while sleep has the log closed.
- **Real CPU times were 1.6 to 3 times PPSSPP's** in our other native PSP port (Hotline Miami, a CPU-heavy action game, on
  a PSP-3000). PPSSPP doesn't time the graphics chip at all. A visual novel has far more headroom, but don't read "60 fps
  in PPSSPP" as proof.
- **Floating-point traps.** PSP programs start with FPU exceptions for invalid operations, divide by zero and overflow
  switched on; PPSSPP and the desktop ignore them. Comparing NaNs was the most likely cause of that port powering the
  console off at start, and the crash was gone after the fix. Turn the traps off at the start of `main`, or never let a NaN reach a comparison.
- **Data cache and the Media Engine:** the PSP ignores cache invalidates that aren't whole 64-byte lines. Align any buffer
  shared with the Media Engine or DMA to 64 bytes and round its size up. PPSSPP never shows the stale data.
- **Crash guard pattern:** before trying risky hardware code, write `hwvideo.txt = "trying"`, and set it to `"ok"`
  after it works. If a run finds `"trying"` at startup, the previous run crashed: disable the feature and log why.
  **One failed run is not proof** *(after v1.4)*. Skipping the logo and then losing power anywhere before a video had played
  3 s left `"trying"` behind, and videos were off for good. Now the file is removed when an unproven video is closed in
  order, and it takes two interrupted tries (`trying`, `trying2`, `off`).

## Rendering (SDL2 on sceGu)
- **Use BGR565, not RGB565.** SDL's PSP renderer supports BGR565. With RGB565 it silently converts every upload in
  software (cost: 30 ms per video frame). Pick formats from `SDL_RendererInfo.texture_formats`.
- **Texture limit 512x512.** 4K backgrounds are capped at 512 px wide (they scroll or zoom, so the extra resolution
  isn't visible at 480x272).
- **Crop sprites to their visible box.** Ren'Py sprites are mostly transparent. Cropping with stored offsets cut
  padded texture memory from 173 MB to 66 MB across the game.
- **Opaque images as 16-bit with a 4x4 ordered dither:** half the memory of RGBA, and no visible banding in skies.
- **Scale factor 0.25** (1920x1080 → 480x270, padded to 272). Lanczos downscale. ATL positions are computed in
  1080p space and scaled at draw time, so the original transforms carry over unchanged.
- 60 fps gameplay. Scenes with ending movies ran at ~57 fps in PPSSPP.
- **Outlined text is cheap enough.** The Re-Up's captions are drawn 9 times (8 offsets in black, then the text): still
  60 fps in PPSSPP, 3–7 ms of work per frame.
- **Animated images cost one texture per frame.** 120 full-screen smoke frames became 40 at half size with cross-fading
  (~1.3 MB) and still look smooth. Soft images tolerate half size well.

## Loading
- **PNG decoding was 95% of scene-load time** on the PSP. Shipping pre-decoded `.c9t` (raw pixels + LZ4)
  halved the worst load (708 → 363 ms). A low-priority **preloader thread** fetching the next scene's textures made
  typical loads ~10 ms (scene 3: 119 → 9 ms).
- Trigger the preloader on the jump target in a scene's last 10 s, and on all choice targets as soon as a menu opens.
  Cap it (3 MB) and **drop** results that finish after the scene changed.
- **Pack small files into one.** Memory sticks allocate in 32 KB clusters, so ~500 timelines and textures (16.6 MB
  of data) took 25.8 MB of card. One `data.pak` (bytes unchanged, sorted index, `bsearch`) takes 16.6 MB and needs
  one open instead of one per image. Keep one handle behind a mutex (the preloader reads too), close it before sleep,
  reopen on the next read. Leave MP3s and videos loose: their slack is small next to their size.

## Memory
- `PSP_HEAP_SIZE_KB(-1024)` gives the heap all RAM but 1 MB, so **`sceKernelMaxFreeMemSize()` is always small**.
  An early "is there memory to preload?" check using it never passed. Use `mallinfo()` on the heap.
- **Grow arrays by doubling** *(v1.4)*. Growing timeline arrays by a fixed step on scenes with 5,000+ keyframes fragments
  the heap. Check every allocation, and fail with a clear message.
- **Ship Release builds:** the debug payload used 4.54 MB at start against 4.05 MB.
- Trim the texture cache before each scene load. Class of '09's texture peak was 8.4 MB.

## Audio
- Two MP3 streams (voice + ambience) through mpg123 with a custom SDL mixer: ~8% CPU in PPSSPP. No hardware MP3
  needed.
- **Zero the callback buffer** (`memset`) before mixing: a stalled stream otherwise replays stale samples.
- Check `mpg123_getformat` results: a bad file gave rate 0 and a division by zero.
- A stream read can return 0 forever on a dead file handle (after sleep). Stop after a few consecutive empty
  reads instead of spinning.
- **Stereo to mono changes the loudness** *(after v1.4)*. How much depends on how alike the two sides are: room sounds came
  out 2 dB softer to 2.6 dB louder than on the PC. Measure each file before and after (ffmpeg `volumedetect`) and make up the
  difference, limited by the peak. Don't use a limiter: it adds a delay at the loop point.
- A voice stream whose file did not open must not count as playing: zero channels is a division by zero, which ends the
  program on a PSP *(after v1.4)*.
- After wake, **reopen** audio files and seek to the same sample. Old file handles may be dead.

## Sleep / wake (power callback)
- Register a callback with `scePowerRegisterCallback` on its own thread. It only sets flags; the **main loop** does
  the work at a safe point.
- Before sleep, in this order: autosave; park the hardware video decoder (`avc_suspend` + `avc_global_finish`); finish the
  system save data copy; pause the preloader and wait for its read; close `data.pak`; close the audio device; close every
  audio file, remembering its sample; `sceGeDrawSync`; close the log and sync the card. Then acknowledge.
- After resume: wait until the card really reads (retry an `fopen` for up to 3 s) before touching any file; reopen the log,
  then the audio files at the same sample with retries, then the audio device; continue the cutscene from its GOP (fixed
  59-frame GOPs make that a lookup).
- **File handles don't survive sleep.** Close them before and reopen them after. The first version reopened a stream only
  after a read failed, and a reopen tried before the card was back silenced that sound for the rest of the scene.
- **Park quickly** (see the volatile memory lock below: the callback itself does not make the console wait). Sleeping with the hardware decoder still set up crashes the
  console, so nothing on the main thread may block for seconds: cap video decoding per frame, and check the sleep
  request inside every decode loop *(v1.4)*.
- Handle `PSP_POWER_CB_STANDBY` like `PSP_POWER_CB_SUSPENDING` *(v1.4)*: holding the power switch turns the console off, and
  progress is lost unless you autosave there too.
- **Wake into the pause menu** when a scene was playing *(v1.4)*. Otherwise a timed voice line carries on while the player is
  still picking the console up.
- Don't hold `scePowerLock` around saves. It can delay the suspend until after wake, before the decoder has been parked,
  which is the crash you were trying to avoid. (Rejected by design, not tried.)
- The first two hardware sleep tests failed (black screen, then a frozen game). Both were I/O and decoder state used
  across sleep. Test with sleep during a normal scene, during a cutscene, during a scene load, and **on the title screen**.

- **A running power callback does not hold sleep back** *(after v1.4)*. v1.4 and earlier assumed it does. In uofw's
  reversed `power.prx`, the console waits for busy drivers, power locks, the **volatile memory lock** and callbacks that have
  not *started* yet. Once yours runs, the console can freeze about 10 ms later with files and decoder still open. So take
  `sceKernelVolatileMemTryLock` at the start and hold it; when sleep is announced, park everything, then unlock. Let go of
  it while the save data utility runs, which needs that memory, and at exit. Set a limit (ours is 10 s) so a stuck game can
  still sleep. This comes from reading code and recorded hardware tests; PPSSPP can't show it either way.
- **Read again before giving up** *(after v1.4)*. A card that is slow after wake made the next scene "missing" and dropped
  the player to the title screen. A timeline that can't be read is now tried again for 3 s, and the menus' texts are read
  once at the start, so a choice never needs the card.

## Input and menus
*(after v1.4)*
- **Taps get lost on slow frames** if you only look at the pad once per frame. `sceCtrlReadLatch` reports what was pressed
  since the last call. Ignore it after a long gap (we use 0.4 s), or a press made during a load fires afterwards.
- **The analog stick needs hysteresis.** With one threshold it flickers at the edge, and diagonals press two directions.
  Start a direction above 88 (of 128), keep it above 56, one axis at a time, and change axis only when the other is clearly
  larger (24).
- **Know which presses are auto-repeat.** Menus wrap around on a new press and stop at the end when the button is held.
- **Lay out d-pad moves by what is on the screen**, not by the order in the code. For a scattered title screen write a table
  (button x direction) and test each entry. Every item must be reachable, including the ones that appear later.
- **A selected item has to look selected on a 4.3-inch screen.** The original's hover effect was too faint for the phone
  icon: it is now larger, on a dark plate with a bright border.
- **Preselect what comes next:** Continue when there is a save, the phone after a new ending, this game's own slot in the
  Save list.
- **Button prompts need their own background.** An outline was not enough over bright scenes; a dark strip is. Show only
  what works at that moment (no "Choose" with one option, no "Scroll" on a page that fits).
- **Confirm button:** ask the console (`sceUtilityGetSystemParamInt`, id 9: 0 = circle, 1 = cross) and swap both the
  buttons and the prompts.

## Clock
- **Daylight saving is wrong in the SDK's C library** *(after v1.4)*. It hands the console's setting to newlib as a rule
  with US dates, so `localtime` is an hour off elsewhere and in winter. Compute local time from the console's own time zone
  and daylight saving settings, and follow its 12/24-hour setting.

## Open files
*(fixed in v1.5.1; the failures are from a real PSP's log, the cause was reproduced on the desktop)*
- **A real PSP allows few open files at once.** Another developer's notes say about 8. PPSSPP doesn't enforce it. Our log showed
  `mpg123_open` failing for files that were there, always at a choice. The player held 9 or 10: log, `data.pak`, three sounds
  that had ended but were never closed, and the next scenes' sounds opened ahead. A save can fail the same way.
- Close a sound's file when it ends. Don't hold the log open. Play short menu sounds from memory. Cap what is opened ahead.
  Ours peaks at 5 now. Test with [`file_limit.h`](../common/qa/file_limit.h).
- Log the error number and how many files are open when an open fails, and keep the previous run's log
  (`player.old.log`): the next start used to wipe the evidence of a crash.

## Stalls a real PSP showed and PPSSPP hid
*(fixed in v1.5.1; tested in PPSSPP and on the desktop, not yet timed on a real PSP)*
- **Seeking far into an mp3 reads everything before it** (2 MB for a line three minutes in). `MPG123_FUZZY` is quick but landed
  more than 70 ms off in most files. With a constant bitrate a frame's place can be worked out to the byte: check its header
  there, then `mpg123_set_index`. Sample-exact in 2,015 tests, 96 KB read at most.
- Don't reread save files when their list opens, or big pictures at every pause (a dark layer is one rectangle).
- With 30 fps video, read ahead on the frames that have no new picture.

## Exit
- Exiting with sceMpeg modules still loaded **crashed** the PSP (power-off). Call `sceMpegFinish` and unload the
  modules before `sceKernelExitGame`.

## Text
- The original's 50 px text at 1080p becomes ~13 px at 272p: readable but small. Players asked for bigger text.
  Class of '09 offers Small/Medium/Large (13/15/16 px dialogue), with wider boxes for Medium and Large. A check
  that every line fits within 3 lines at each size runs over all 2,524 lines.
- Bake fonts per size from the game's own TTFs (`fontbake.py`). Measure wrap widths against reference frames;
  word-for-word identical wrapping was achievable.

## Saves
- Write via `slot.tmp` then rename. On startup, recover a leftover `.tmp`. Mark a slot unusable if it fails to
  load, rather than overwriting the autosave with a broken state.
- Autosave at safe points only (start of a line, not inside an ending, not while a video holds the decoder).
- The XMB's Saved Data Utility only lists saves made through `sceUtilitySavedata`. Keep fast local files as the
  working copy and copy them to one system entry in the background (AUTOSAVE mode draws nothing, so the main loop
  just calls `sceUtilitySavedataUpdate` each frame). At startup take each file from whichever copy is newer.
- With the full 1536-byte param struct (`_PSP_FW_VERSION >= 200`), set `secureVersion = 1` when there is no key:
  0, 2 and 3 need a key, and the save fails with `0x80110388` (SAVE_PARAM). Found in PPSSPP. Don't retry a failed
  copy every frame: back off and wait for the next real save.
- Build the system save data copy from memory, not by reopening the save files: reading 8 small files back (two
  failed opens per missing slot) stalled the main loop ~140 ms on every copy, i.e. after every autosave.
- Crash-safe save writes on the PSP need two `sceIoSync` calls: one after writing `<file>.tmp` (before removing the
  old file) and one after the rename. With only the second, a power cut between remove and rename can leave a
  half-written .tmp that recovery then promotes. Also treat an empty file as missing on load, and check a file is
  complete (its last line is there) before letting its timestamp beat the system save data copy.
- Autosave "where you left off" before sleep (first thing in the sleep handler) and at exit: HOME > Quit and a
  battery that runs out during sleep otherwise lose everything since the last periodic autosave.
- PSP-1000 (32 MB): `MEMSIZE` in PARAM.SFO is ignored there, so the heap is ~19 MB instead of ~47 MB. Measured in
  PPSSPP's PSP-1000 mode: every scene loads with heap use peaking at ~8.7 MB (in-scene video included). Keep
  `PSP_HEAP_SIZE_KB(-1024)`: the 1 MB left outside the heap (system modules, thread stacks, the save utility) is the
  same on every model.
- PPSSPP runs a game far slower when its window is not focused (Windows throttling), and a test screenshot written by
  the game itself stalls a frame ~1.6 s: neither is the game's fault when reading perf logs.
- **The Saved Data Utility and the hardware decoder can't run at the same time.** A copy that is due waits until the video
  closes, and a title screen with a looping video never closes it. Let the pending copy finish before opening that video
  *(v1.4)*.
- **Time stamps must never go back** *(after v1.4)*. After a flat battery the PSP's clock starts years earlier. New saves then
  look older than the system save data copy, which replaces them at the next start. Stamp with `max(now, last + 1)`.
- **Say when saving fails** *(after v1.4)*. A full or locked card made automatic saves fail without a word.
- Check what you read back: ids that this game doesn't have, damaged lines and scenes that no longer exist must not count
  as progress *(after v1.4)*.
- Lists of saves are read while the background thread may be writing one: wait for it *(after v1.4)*.
- Bound every buffer a save is built in, and append with a checked length: the list of endings and flags grows with each
  game *(v1.4)*.
- Sync the device the game runs from (`getcwd()`): a PSP Go's internal storage is `ef0:`, not `ms0:`.

## Converter on Windows
- Python writes text with CRLF and in the system code page on Windows. The PSP's C library does no text-mode
  translation, so a stray `\r` broke menu lookups (every first choice went back to the title screen). Write
  every runtime file with `encoding="utf-8", newline="\n"`, use `as_posix()` for paths, and strip `\r\n` when
  reading.

## Ren'Py specifics
- **A variable can be presentation, not story.** The Re-Up sets `csbox = True` around lines that should appear without a
  text box. It stays set across a `jump`, so its value at the start of a label depends on where you came from: follow it
  through the scene graph, and warn if two routes disagree.
- `show X` without attributes keeps the image that is showing. `show X behind Y` changes the z order of images already on
  screen. `xcenter` means position with anchor 0.5.
- `renpy.movie_cutscene()` blocks until the movie ends, so the scene clock has to advance by its length. The WebM header
  has it (Segment Info: TimecodeScale and Duration); no need to run ffprobe.
- `call screen X` leaves through the `Jump("label")` inside the screen's definition in `screens.rpy`, so decompile that too.
- Script calls vary in spacing (`speak( C, "...")`). Match them loosely, and compare the number of converted lines with the
  number of `$ speak` calls in the script.
- A sequel can ship the previous game's art. The Re-Up includes the first game's `main_menu.png`, which gave it the wrong
  XMB background at first. Check each menu image by eye.
- The game may ship audio the script never plays (7 ambience tracks in The Re-Up). Convert only what the timelines name.
- `unrpyc.decompile_rpyc()` writes its output **next to its input**: always copy the `.rpyc` to a work folder first.
- Measure Ren'Py's own timing quirks. Class of '09 needed a 0.25 s audio-start latency constant to match the
  original's first-line re-seek.
- Dead code is common. Class of '09's "Desktop easter egg" (`ending_reached()`) is never called; check call sites
  before porting a feature.
- `persistent.*` conditions are usually bookkeeping (endings seen), not story branching.
