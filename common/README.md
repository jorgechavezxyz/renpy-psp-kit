# common/

Game-independent pieces. A new port copies or imports these.

| File | Use |
|---|---|
| `tools/rpy_survey.py` | `python -I rpy_survey.py <install> <work>`: pulls scripts out of archives, decompiles copies, writes `survey.md` (difficulty notes, script features split into story vs. UI files, `$` call names, audio channels, ATL keywords, media sizes and audio hours). |
| `tools/rpa.py` | `list` / `extract` for RPA-2.0/3.0/3.2. The index loader refuses anything but strings and bytes, so a crafted archive can't run code. Refuses paths that escape the output folder. |
| `tools/pbp.py` | `unpack` / `pack` EBOOT.PBP and read PARAM.SFO. Round-trips byte-identical. |
| `tools/pmfmux.py` | Raw H.264 (x264 with `aud=1`) → Sony-layout PMF that real PSP firmware decodes. See `docs/05-psp-video.md` for the encoder flags. |
| `tools/fontbake.py` | TTF/OTF → bitmap atlas PNG + metrics at a given pixel size. |
| `psp/psp_avc.{c,h}` | Hardware H.264 playback with sceMpeg, sleep-safe (`avc_suspend`/`avc_resume`), clean shutdown. |
| `qa/zz_refcap.rpy` | Ren'Py capture mod for a game **copy**: screenshots at exact voice-channel times or of named screens. |
| `qa/compare.py` | Port vs. Ren'Py frame comparison sheet + error numbers (written for the Class of '09 layout; adapt paths). |
| `unrpyc/` | unrpyc (MIT), vendored with its LICENSE. `VERSION` records the upstream commit. Supports Ren'Py 6.18 through 8 (older games need unrpyc's `legacy` branch). |

The canonical copies of `pmfmux.py`, `fontbake.py` and `psp_avc.*` also live in `ports/class09/`. Keep fixes in sync,
or have new ports import from here.
