# 3. Architecture

```
user's game folder ──► converter (Python, on PC/Mac) ──► PSP/GAME/<ID>/ ──► player (C, on PSP)
  script.rpyc           unrpyc → extract.py               story.json, tl/*.tl     story state machine
  images, audio,        assets.py (Pillow, ffmpeg,        images/*.c9t            timeline interpolation
  video, fonts          pmfmux, fontbake)                 audio/*.mp3, video/*.pmf audio mixer, text, UI
                        pbp.py (EBOOT with icons)         fonts/*.png, EBOOT.PBP   hardware video, saves
```

**The key decision:** all Ren'Py semantics are resolved offline. The PSP never interprets Ren'Py. For Class of '09 the
extractor evaluates every `scene`/`show`/`hide` and ATL block into explicit keyframe tracks on the scene's voice
clock. The player just interpolates numbers, draws textured quads and plays audio. Bugs show up on the Mac, where
iteration is fast. The player stays small (one ~3,900-line C file plus the video module, for three games).

For a game with real state (variables and conditions), keep the same split but have the extractor compile to a
small bytecode (set var, test, jump, show, say, menu) instead of flat timelines. See [candidates](08-candidates.md).

## Player structure (`ports/class09/runtime/src/player.c`)
- **Platform:** SDL2 (sceGu renderer on the PSP), with input mapped to PSP buttons. The desktop build uses the
  keyboard: arrows, Z/X etc.
- **Audio:** an SDL audio callback mixes two streams (voice + ambience) decoded by mpg123, with fades and 2 volume
  sliders. The scene clock is the audio device clock (`VOSEEK` events replicate the game's drift correction).
- **Textures:** `.c9t` loader (LZ4 → raw pixels → `SDL_UpdateTexture`), a cache trimmed before each scene, and a
  background **preloader thread** that reads and unpacks the next scene's textures (3 MB cap).
- **Text:** baked bitmap fonts, word wrap identical to the original's measured widths, text box, name plate, backlog.
- **UI:** title, options, pause, save/load (6 slots + autosave), endings tracker, credits, phone-style choices.
- **Video:** `psp_avc.c` (hardware H.264). pl_mpeg (software MPEG-1) is the desktop path and fallback.
- **Power:** a callback thread sets flags; the main loop autosaves, parks the video decoder, closes audio files, pauses
  the preloader and closes the log before sleep, then restores them and opens the pause menu
  ([details](04-psp-findings.md#sleep--wake-power-callback)).
- **Persistence:** `persist.txt` (settings, seen-scene bitmap, endings) and `saves/slotN.txt`, written via `.tmp`
  + rename so a power loss can't corrupt them, plus one copy in the PSP's own save data.

## One player, several games
The compiled player holds no game's identity. The converter writes `game.txt` next to the EBOOT, and the player reads it
at startup:
```
profile reup            which title screen, menus and extras to use
id CLASSOF09RU          PSP/SAVEDATA/<id>DATA; at most 12 characters, A-Z 0-9
title Class of '09: The Re-Up
```
`converter/profiles.py` holds everything else that differs: install folder, XMB title, DISC_ID, required files, install
size, icon art. The converter **detects the game from its compiled script** (byte strings found only in that game), never
from the folder name, because users rename folders. **A game that matches no profile is refused.** Give each game its own scratch folder too, or stopping one conversion
and starting the other mixes them. Numbers such as the ending count come from data files, not constants in the player.

## Data formats

### Asset naming
Original path → lowercase, spaces → `_`, images → `.png` (plus `.c9t`). E.g. `images/school front.jpg` →
`images/school_front.png`. Mirrored in the player's `asset_path()`.

### Timeline (`tl/<label>.tl`), text, one record per line
```
SCENE <label> <vo file or -> <length>
IMG <id> <asset file | SOLID:#rrggbb | MOVIE:file | MOVIE1:file> <flip 0/1>    MOVIE loops, MOVIE1 plays once
OBJ <oid> <img id> <layer 0=master 1=screens> <z> <t_show> <t_hide or -1>
KEY <oid> <prop> <t> <value> <S|L|E>        step / linear / Ren'Py's easein (sine)
SUB <t0> <t1> <who> | <text, \n for newlines>
SUBC <t0> <t1> <who> | <text>                 caption without text box or name
AMB <t> play <file> <fadein>  |  AMB <t> stop - <fadeout>
AMBIN <file>                                 ambience still playing from the scene before: started when a save is loaded here
EVT <t> <movie|screen|hide_screen> <arg>
VOSEEK <t> <vo position>                     restart voice at this position; before the first one the voice is silent
END <ending id>                              reaching the end of this scene counts as this ending
NEXT <menu|jump|return> <target>
NEXT alt <A>,<B>[,...]                       takes turns between these scenes on each new game
NEXT screen <name>,<target>                  a screen the player draws itself, then the label it leaves for
```
Properties: `xpos xanchor ypos yanchor zoom xzoom alpha rotate`, plus `yzoom` only where it is used. Names have spaces
written as `%20`. Menus are in `tl/menus.txt`: `MENU <id>`, then one `OPT <target> | <text>` per choice.

Text is easy to diff and debug, and small scenes parse in under 1 ms. The Re-Up's largest scene (52 images, 599 objects,
5,383 keys) is where array growth starts to matter: grow in doubling steps, not by a fixed amount per line, or the heap
fragments.

### `data.pak`
Timelines and textures in one file: `"C9PK"`, u32 count, u32 index bytes, then per file u32 offset, u32 size, name, NUL;
then the data. Names are sorted bytewise so the player can `bsearch`. Written by `common/tools/pack.py`. The player falls
back to loose files, which is what the desktop build uses.

### `.c9t` texture
`"C9T1"`, u32 width, u32 height, u32 format (0 = BGR565 opaque, 1 = RGBA8888), all little-endian, then one LZ4 frame
of pixels. A texture may be smaller than its box in `images/crop.txt` (`name x y w h full_w full_h`): the player stretches
it, which is how soft full-screen images ship at half size. Replaced PNG decoding, which was 95% of scene-load time on the PSP (slowest load 708 → 363 ms, and ~10 ms
with the preloader).

### PMF movie
See [hardware video](05-psp-video.md).

### EBOOT.PBP
See `common/tools/pbp.py`: header + 8 section offsets (PARAM.SFO, ICON0, ICON1, PIC0, PIC1, SND0, DATA.PSP,
DATA.PSAR). The converter ships `DATA.PSP` + `PARAM.SFO` and generates ICON0 (144x80) and PIC1 (480x272) from the
game's own title art on the user's machine.

## Memory budget (PSP-1000, 32 MB)
- `PSP_HEAP_SIZE_KB(-1024)`: the C heap gets all RAM but 1 MB. **So `sceKernelMaxFreeMemSize()` is always small**:
  measure the heap with `mallinfo()` instead.
- Class of '09 texture peak 8.4 MB across all 176 scenes after cropping (padded texture bytes 173 → 66 MB over the
  game) and 16-bit opaque images. Heap after the full scene test: ~5 MB in use, 1.7 MB free in the arena.
- The Re-Up, in PPSSPP's PSP-1000 mode: 19.5 MB of heap free at start, heap peak 8.9 MB, texture peak 8.5 MB, slowest load
  157 ms. About half the memory is left on the smallest model.
- **Ship a Release build.** The payload had been a debug build: 3.68 MB against 2.06 MB, and 0.5 MB more RAM in use.
- Audio is streamed from the memory stick, never loaded whole.
