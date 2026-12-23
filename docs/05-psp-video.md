# 5. Hardware video (sceMpeg / Media Engine)

Ren'Py games ship WebM (VP8/VP9) video. The PSP can't decode that in real time in software. pl_mpeg (MPEG-1)
managed 12–28 fps on a real PSP for a 480x272 cutscene (31–76 ms per frame), even though PPSSPP showed 60 fps.
The PSP's own H.264 decoder does it in **4.8 ms per frame average, 8.4 ms worst**. Getting firmware to accept our
files took six hardware runs. This is the recipe.

## Encoding (ffmpeg + x264)
```
-vf scale=480:270:flags=lanczos,pad=480:272:0:1,fps=30000/1001,format=yuv420p
-c:v libx264 -profile:v main -level:v 2.1 -preset slow -crf 20 -maxrate 2500k -bufsize 2500k
-bf 0 -refs 1 -g 59 -keyint_min 59 -sc_threshold 0
-x264opts aud=1:weightp=0:nal-hrd=vbr:pic-struct=1:8x8dct=0  -an -f h264 out.h264
```
This matches Sony-authored PMFs: Main@2.1, CABAC, 1 reference frame, **no B-frames**, **fixed 59-frame GOPs**,
access-unit delimiters, HRD + picture-timing SEI. Audio is a separate MP3 played by the game's own mixer, so the
video file holds video only.

## Muxing (`common/tools/pmfmux.py`)
ffmpeg's MPEG-PS output plays in PPSSPP but **real firmware finds no access units** in it. `pmfmux.py` writes
Sony's layout:
- 2048-byte **PSMF header**, then 2048-byte MPEG-2 PS packs, video on stream 0xE0 (ffmpeg uses 0xE2 for H.264;
  firmware wants 0xE0).
- Each GOP starts on a fresh pack: system header + **private-stream-2 (0xBF) AU table** (per AU
  `0x00800000 | size`, plus where the first four AUs end) + PES with PTS/DTS + P-STD extension.
- PTS of AU k = 90000 + 3003·k, DTS = PTS − 3003. PTS/DTS stamped about every 16 AUs. Padding before each GOP start.
- Verified against Sony's own PMFs (taken from the user's own PSP game, used only as a local control and never
  committed). Firmware decoded both.

## Decoding (`common/psp/psp_avc.c`), firmware quirks
- Load modules (`sceUtilityLoadAvModule` for AVCODEC + MPEGBASE), `sceMpegInit`, then for each file
  `sceMpegQueryStreamOffset` on the header **before** decoding. PPSSPP's pspautotests show the real call order.
- The ringbuffer struct in pspsdk is **smaller than what firmware writes**: add padding after it.
- The output argument of `sceMpegAvcDecode` is ambiguous in pspsdk (pointer vs pointer-to-pointer). A buffer that
  points to itself works either way.
- Don't call `sceMpegAvcDecodeMode`. Use the default ABGR8888 output and force alpha opaque on copy.
- One hardware stream at a time. A second simultaneous video (Class of '09's "new message" animation) falls back
  to software MPEG-1 (`.m1v` + pl_mpeg).
- Loops: `sceMpegFlushAllStream` + rewind (1.4 ms). See [looping videos](#looping-videos) for the clock.
- **Fill the ring buffer in small steps.** Filling all of it (1 MB) at once cost a dropped frame at every loop of the title
  video. 16 packs of 2 KB per frame, and 64 at the start or after a rewind, keep up without a hitch.
- **Sleep:** free the decoder and file on suspend (`avc_suspend`), keep the GOP index, and after wake `avc_resume`
  rebuilds and restarts at the GOP holding the current frame (~0.5 s catch-up).
- **Exit:** `avc_global_finish()` (sceMpegFinish + unload modules) before exiting, or the PSP powers off.

## Looping videos
H.264 frames depend on each other, so a video that is late can't skip: it decodes every missed frame and shows the last
one. That turns a clock mistake into a freeze.

The Re-Up's title screen plays a 30-second loop. When it looped, the player moved the video's start time (`t_start`)
forward, but the title screen kept passing the time since the menu opened. From the second loop on, the video believed it
was 30 s behind and decoded ~900 frames **per displayed frame**. In PPSSPP the title went from 60 fps to 0.3 fps (3.4 s per
frame) right after the first loop, and a user's real PSP crashed there. The likely chain: the main loop was too slow to
park the decoder within the power callback's 3 s, so the console slept with it set up. We didn't confirm that on hardware.

Rules that came out of it:
- **One clock.** Whoever calls `video_update` passes `now - opened_at - video.t_start`, so moving `t_start` really moves it.
- **A looping background that is more than 2 s behind jumps** instead of catching up. Nobody misses a background's frames.
- **At most ~100 ms of decoding per displayed frame.** A late cutscene catches up over several frames.
- **Stop decoding as soon as sleep is requested.**
- **Test past the loop point.** The bug can't show before the first loop ends. With the fix the title held 60 fps over three
  loops, in PPSSPP.

## Sizes
480x272 H.264 at CRF 20 / ≤2.5 Mbps: Class of '09's 18 cutscenes take 88 MB. The whole install is ~233 MB: video 88, audio 116 (3.1 h of voice and
ambience), images 15 (as `.c9t`), GUI 1, fonts 0.15, EBOOT 2.2. Burned-in subtitles stay
readable.

The Flip Side is 203 MB (3.4 h of audio, 10 minutes of video).

The Re-Up is 265 MB: audio 203 (4.9 h), video 33, `data.pak` 25.5 (timelines and textures), EBOOT 3.9. Audio hours decide
the size of a voiced game, not video.
