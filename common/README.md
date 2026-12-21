# common/

Game-independent pieces. A new port copies or imports these.

| File | Use |
|---|---|
| `tools/rpy_survey.py` | `python -I rpy_survey.py <install> <work>`: pulls scripts out of archives, decompiles copies, writes `survey.md` (difficulty notes, script features split into story vs. UI files, `$` call names, audio channels, ATL keywords, media sizes and audio hours). `--baseline <survey.json>` lists what this game uses and an already ported one didn't. |
| `tools/audit_install.py` | `python -I audit_install.py <PSP/GAME/ID>`: checks converter output. Every voice track, ambience, image, movie, jump and menu target must exist; textures ≤ 512 px and no larger than ever drawn; movies 480x272 H.264; nothing unconverted. Exit code 1 on problems. About 3 s per game. |
| `tools/pack.py` | Writes and reads `data.pak` (format in `docs/03-architecture.md`). |
| `tools/rpa.py` | `list` / `extract` for RPA-2.0/3.0/3.2. The index loader refuses anything but strings and bytes, so a crafted archive can't run code. Refuses paths that escape the output folder. |
| `tools/pbp.py` | `unpack` / `pack` EBOOT.PBP; `sfo` writes a PARAM.SFO with the game's title and DISC_ID (identical to pspsdk's mksfoex output). Round-trips byte-identical. |
| `tools/pmfmux.py` | Raw H.264 (x264 with `aud=1`) → Sony-layout PMF that real PSP firmware decodes. See `docs/05-psp-video.md` for the encoder flags. |
| `tools/fontbake.py` | TTF/OTF → bitmap atlas PNG + metrics at a given pixel size. |
| `psp/psp_avc.{c,h}` | Hardware H.264 playback with sceMpeg, sleep-safe (`avc_suspend`/`avc_resume`), clean shutdown. |
| `qa/zz_refcap.rpy` | Ren'Py capture mod for a game **copy**: screenshots at exact voice-channel times or of named screens. |
| `qa/compare.py` | Port vs. Ren'Py frame comparison sheet + error numbers (written for the Class of '09 layout; adapt paths). |
| `unrpyc/` | unrpyc (MIT), vendored with its LICENSE. `VERSION` records the upstream commit. Supports Ren'Py 6.18 through 8 (older games need unrpyc's `legacy` branch). |

`pmfmux.py`, `fontbake.py`, `pack.py` and `psp_avc.*` also live in `ports/class09/`, which is a snapshot of the public
`class09-psp` repository (tracked files only). Fix them there first, then copy here:

```bash
git -C ../class09-psp archive main -- README.md converter runtime tools | tar -x -C ports/class09
cp ports/class09/tools/{pmfmux,fontbake,pack}.py common/tools/
cp ports/class09/runtime/src/psp_avc.{c,h} common/psp/
```

`git archive` takes tracked files only, so converted assets, saves and logs in the working folder can't come along.
`PORT_LOG.md` and `tools/refcap/` exist only in this kit; the commands leave them alone.
