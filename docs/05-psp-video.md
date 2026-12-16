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
- Loops: `sceMpegFlushAllStream` + rewind (1.4 ms).
- **Sleep:** free the decoder and file on suspend (`avc_suspend`), keep the GOP index, and after wake `avc_resume`
  rebuilds and restarts at the GOP holding the current frame (~0.5 s catch-up).
- **Exit:** `avc_global_finish()` (sceMpegFinish + unload modules) before exiting, or the PSP powers off.

## Sizes
480x272 H.264 at CRF 20 / ≤2.5 Mbps: Class of '09's 18 cutscenes take 88 MB. The whole install is ~233 MB: video 88, audio 116 (3.1 h of voice and
ambience), images 15 (as `.c9t`), GUI 1, fonts 0.15, EBOOT 2.2. Burned-in subtitles stay
readable.
