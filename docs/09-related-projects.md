# 9. Related projects

Checked 2026-12-21. "Link only" means we found no license that allows reuse: read it, but don't copy code from it.

## Ren'Py on other handhelds

| Project | What it is | License |
|---|---|---|
| [RenPSP](https://github.com/weetabix-su/renpsp-dev) | An independent Ren'Py-style engine for the PSP. Last pushed 2018. | None in the repo; its readme sets its own redistribution rules. Link only |
| [RenPy-PSP](https://github.com/Leave-Us-Alone/RenPy-PSP) | A Ren'Py-style engine for the PSP in Lua (OneLua). Its readme says it runs simple `.rpy` scripts. Last pushed 2022. | None. Link only |
| [renpy-vita](https://github.com/SonicMastr/renpy-vita) | Ren'Py itself running on the PS Vita. Its readme lists long loads, no video playback, and memory trouble in some games. | MIT |
| [renpy-vita-toolchain](https://github.com/Yi-Lings/renpy-vita-toolchain) | Scripts and porting notes for renpy-vita with Ren'Py 7 games (in Chinese). | MIT |
| [renpy-switch](https://github.com/uyjulian/renpy-switch) | Ren'Py on the Nintendo Switch; renpy-vita is based on it. Archived. | No license file at the top level. Link only |

We haven't run any of these.

**When to use one instead of this kit.** This kit converts a game offline and plays the result, so it suits games with
simple story logic ([which architecture fits](08-candidates.md#which-architecture-fits)). A game built on heavy Python,
many custom screens or a lot of saved state may be better served by a console that can run Ren'Py itself, such as the Vita.

## Scripts and archives

| Project | Use | License |
|---|---|---|
| [unrpyc](https://github.com/CensoredUsername/unrpyc) | The script decompiler. **Already bundled** in `common/unrpyc/`; `VERSION` there records the commit. Look for updates when a game made with a newer Ren'Py won't decompile. | MIT |
| [unrpa](https://github.com/Lattyware/unrpa) | Fallback when `common/tools/rpa.py` can't open an archive. | GPL-3.0 |
| [Ren'Py](https://github.com/renpy/renpy) | The engine's source: the final word on how a statement or transform behaves. | [Several](https://www.renpy.org/doc/html/license.html) |

## PSP reference

| Project | Use | License |
|---|---|---|
| [PSPSDK](https://github.com/pspdev/pspsdk) | Headers, libraries and samples for homebrew. | BSD-style |
| [PPSSPP](https://github.com/hrydgard/ppsspp) | The emulator we test in. Its source shows what a system call is expected to do. | GPL-2.0 or later |
| [pspautotests](https://github.com/hrydgard/pspautotests) | Small tests with results from real PSPs. Showed us the right sceMpeg call order. | Its license file is an unfilled placeholder. Link only |
| [uofw](https://github.com/uofw/uofw) | Reverse-engineered PSP firmware, for when a system call fails and nothing else explains why. | MIT-style |
| [PMF format notes](https://psdevwiki.com/psp/PMF) | The movie container our `pmfmux.py` writes. | Wiki |
| [psp-media-engine-mist](https://github.com/mcidclan/psp-media-engine-mist) | Runs your own code on the PSP's second processor. Visual novels haven't needed it: hardware video already uses that processor through Sony's modules. | MIT |

We found no open-source tool that writes PMF movies real PSP firmware accepts. That is why
[`pmfmux.py`](../common/tools/pmfmux.py) exists; the layout is described in [hardware video](05-psp-video.md).

## Adding to this list
Check the repository's license file, not only the label GitHub shows. No license means no permission to copy. Code that
goes into this kit must be compatible with GPL-3.0, keep its own license file, and be listed in
[distribution](07-distribution.md#licenses).
