# 4. PSP findings

What we learned porting Class of '09, most costly first. Numbers come from PPSSPP and a real PSP.

## Hardware vs emulator
- **PPSSPP is more forgiving than real firmware.** It accepted MPEG-PS files the real sceMpeg rejected
  (`sceMpegGetAvcAu` → `0x80618001`, "no AU found"). It doesn't simulate sleep killing file handles, and it
  runs software video far faster than a 333 MHz PSP. Test on hardware early, for anything touching video, I/O or power.
- **Crashes lose the log** unless each line is flushed and `sceIoSync("ms0:", 0)` runs after it. The player closes
  and syncs its log per line. Slow, but the only way to see the last line before a power-off.
- **Crash guard pattern:** before trying risky hardware code, write `hwvideo.txt = "trying"`, and set it to `"ok"`
  after it works. If a run finds `"trying"` at startup, the previous run crashed: disable the feature and log why.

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

## Loading
- **PNG decoding was 95% of scene-load time** on the PSP. Shipping pre-decoded `.c9t` (raw pixels + LZ4)
  halved the worst load (708 → 363 ms). A low-priority **preloader thread** fetching the next scene's textures made
  typical loads ~10 ms (scene 3: 119 → 9 ms).
- Trigger the preloader on the jump target in a scene's last 10 s, and on all choice targets as soon as a menu opens.
  Cap it (3 MB) and **drop** results that finish after the scene changed.

## Memory
- `PSP_HEAP_SIZE_KB(-1024)` gives the heap all RAM but 1 MB, so **`sceKernelMaxFreeMemSize()` is always small**.
  An early "is there memory to preload?" check using it never passed. Use `mallinfo()` on the heap.
- Trim the texture cache before each scene load. Class of '09's texture peak was 8.4 MB.

## Audio
- Two MP3 streams (voice + ambience) through mpg123 with a custom SDL mixer: ~8% CPU in PPSSPP. No hardware MP3
  needed.
- **Zero the callback buffer** (`memset`) before mixing: a stalled stream otherwise replays stale samples.
- Check `mpg123_getformat` results: a bad file gave rate 0 and a division by zero.
- A stream read can return 0 forever on a dead file handle (after sleep). Stop after a few consecutive empty
  reads instead of spinning.
- After wake, **reopen** audio files and seek to the same sample. Old file handles may be dead.

## Sleep / wake (power callback)
- Register a callback with `scePowerRegisterCallback` on its own thread. It only sets flags; the **main loop** does
  the work at a safe point.
- Before sleep: park the hardware video decoder (`avc_suspend` + `avc_global_finish`), pause and wait for the
  preloader, close audio. After resume: reload video modules and continue the cutscene from its GOP (fixed 59-frame
  GOPs make that a lookup), and reopen audio at the same position.
- The first two hardware sleep tests failed (black screen, then a frozen game). Both were I/O and decoder state used
  across sleep. Test with sleep during a normal scene, during a cutscene, and during a scene load.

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

## Ren'Py specifics
- `unrpyc.decompile_rpyc()` writes its output **next to its input**: always copy the `.rpyc` to a work folder first.
- Measure Ren'Py's own timing quirks. Class of '09 needed a 0.25 s audio-start latency constant to match the
  original's first-line re-seek.
- Dead code is common. Class of '09's "Desktop easter egg" (`ending_reached()`) is never called; check call sites
  before porting a feature.
- `persistent.*` conditions are usually bookkeeping (endings seen), not story branching.
