# Ren'Py → PSP porting kit

Tools, docs and a complete worked example for porting Ren'Py visual novels to the Sony PSP as **native homebrew**:
a small C player that runs on real hardware (and PPSSPP), fed by assets converted offline from the user's own copy
of the game.

Three games are ported this way: **Class of '09**, **Class of '09: The Re-Up** and **Class of '09: The Flip Side** (all
Ren'Py 7.5). They run at 60 fps with hardware-decoded cutscenes and sleep/wake support, from one player program and one
converter app for Windows and macOS. The full source (after v1.4) is in [`ports/class09/`](ports/class09/).

> **Never commit game files.** No images, audio, video, fonts, `.rpy`/`.rpyc`/`.rpa` files, decompiled scripts or
> converted assets. Ports ship as code plus a converter that runs on the player's own copy. `.gitignore` blocks
> the common file types; still check `git status` before every commit.

## What's here

| Path | What |
|---|---|
| [`docs/`](docs/) | How to port a game, start to finish. Read in order the first time. |
| [`common/tools/rpy_survey.py`](common/tools/rpy_survey.py) | **Start here for a new game.** Decompiles a copy and reports how hard a port will be. `--baseline` lists what it needs that an already ported game didn't. |
| [`common/tools/audit_install.py`](common/tools/audit_install.py) | Checks a converted game folder: missing assets, broken jumps, oversized textures, wrong formats, card space. |
| [`common/tools/check_content.py`](common/tools/check_content.py) | Searches what you are about to push for the game's own text and for private details. Run it before every push to a public repo. |
| [`common/tools/pack.py`](common/tools/pack.py) | Packs timelines and textures into one `data.pak` (saves card space and file opens). |
| [`common/tools/rpa.py`](common/tools/rpa.py) | Lists and extracts Ren'Py `.rpa` archives (safe index loader). |
| [`common/tools/pbp.py`](common/tools/pbp.py) | Packs and unpacks EBOOT.PBP files and writes PARAM.SFO (for building the EBOOT on the user's machine). |
| [`common/tools/pmfmux.py`](common/tools/pmfmux.py) | Muxes H.264 into PSP-firmware-compatible PMF movies (hardware video decoding). |
| [`common/tools/fontbake.py`](common/tools/fontbake.py) | Bakes TTF/OTF fonts into bitmap atlases at exact pixel sizes. |
| [`common/psp/psp_avc.c`](common/psp/psp_avc.c) | Hardware H.264 player (sceMpeg / Media Engine), with sleep/resume. |
| [`common/qa/zz_refcap.rpy`](common/qa/zz_refcap.rpy), [`compare.py`](common/qa/compare.py) | Ren'Py reference-frame capture mod and the frame-diff comparer. |
| [`common/qa/ppsspp_test.py`](common/qa/ppsspp_test.py) | Runs converted games in PPSSPP on temporary copies: every scene, plus a scripted session. |
| [`common/qa/input_fuzz.py`](common/qa/input_fuzz.py) | Random button presses on the desktop player, several runs at once. |
| [`common/unrpyc/`](common/unrpyc/) | Vendored unrpyc decompiler (MIT). |
| [`ports/class09/`](ports/class09/) | The complete port of all three games: player, converter, asset pipeline, converter app, CI. [Port log](ports/class09/PORT_LOG.md). |
| [`.github/workflows/`](.github/workflows/) | Builds the Class of '09 converter app for Windows and macOS. Copy it for new ports. |

## Docs

1. [Environment setup](docs/01-environment.md): toolchain, Python, PPSSPP, Ren'Py SDK.
2. [Porting process](docs/02-porting-process.md): survey → spikes → converter → player → QA → hardware → release.
3. [Architecture](docs/03-architecture.md): the offline-converter / small-player design and its data formats.
4. [PSP findings](docs/04-psp-findings.md): hard-won lessons, measured numbers, gotchas.
5. [Hardware video](docs/05-psp-video.md): getting real PSP firmware to decode H.264 cutscenes.
6. [Testing](docs/06-testing.md): desktop build, PPSSPP automation, reference frames, real hardware.
7. [Distribution](docs/07-distribution.md): legal approach, converter app, licenses, CI builds.
8. [Candidate games](docs/08-candidates.md): how to judge the next game; notes on likely candidates.
9. [Related projects](docs/09-related-projects.md): Ren'Py on other handhelds, PSP references, and what may be reused.

## Quick start: is game X portable?

```bash
python3 -m venv .venv && .venv/bin/pip install pillow numpy lz4
.venv/bin/python -I common/tools/rpy_survey.py "/path/to/Game Install" ~/port-work/gamex
open ~/port-work/gamex/survey.md
```

For a sequel or another game by the same developer, survey the ported game too and add
`--baseline ~/port-work/oldgame/survey.json`. The report then lists the features the existing port has never seen.

The survey only reads the game folder. Its work folder holds decompiled scripts, so keep it private and outside
this repo. Then read [the porting process](docs/02-porting-process.md), step 1.

## License

GPL-3.0 (see `LICENSE`). Vendored and bundled components keep their own licenses; see
[`ports/class09/converter/LICENSES.txt`](ports/class09/converter/LICENSES.txt) and
[distribution](docs/07-distribution.md). Fan projects, not affiliated with any game's developers or with Sony.
