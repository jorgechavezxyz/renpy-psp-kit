# 8. Candidate games

## Which architecture fits?

| Survey says | Architecture | Effort vs. Class of '09 |
|---|---|---|
| Simple story logic, timed or voiced scenes, few screens | **Flattened timelines** (Class of '09): the extractor bakes every scene; the player just plays it | Reuse most of it: ~⅓–½ of the original effort |
| Moderate logic (tens to a few hundred conditions on flags) | **Bytecode VM**: the extractor compiles statements and `if` expressions to a small instruction set; the player runs it. ATL is still baked per `show` | New VM + save format (state, not just scene + time). ~1–1.5× the original |
| Heavy logic, lots of Python, custom screens, minigames | **Partial interpreter** + hand-ported screens/functions. Weigh carefully | 2×+; maybe not worth it on PSP |
| Live2D, shaders, heavy blur/matrixcolor | Bake effects into images or video offline; may blow the size budget | Depends on volume |

Also check:
- **Size.** The memory stick install should stay well under ~1 GB, so audio hours matter most (≈ 43 MB/hour at 96 kbps).
- **Text volume vs. screen.** At 480x272, 3 lines of ~15 px text fit in a box. NVL-heavy games need paging.
- **Input.** Mouse-only interactions (point-and-click, drag) need a cursor or a d-pad redesign.
- **Ren'Py 8 (Python 3) games** decompile with the same vendored unrpyc. Archives (`.rpa`) open with `rpa.py`.
  Custom-obfuscated archives need the game's own loader read first.

## Class of '09: The Re-Up (same developer)
*Expectation only, not surveyed yet.*
Likely built the same way as the first game (scene voice tracks, timed lines, menu→jump), which would make it
the cheapest next port: adapt `extract.py` to any new helper functions, add any new screens, re-run the pipeline
and size checks. First step: run `rpy_survey.py` on a copy, then diff its `$` call names and screen list against
the first game's.

## Slay the Princess
*Expectation only, not surveyed yet.*
Probably needs the **bytecode VM** route or more:
- The story tracks a lot of state across chapters and routes (which Princess, what you did, earlier loops).
- Extensive voice acting (narrator and Princess voices on most lines) means many audio files and long total
  audio. Check the hours, then pick a bitrate.
- Hand-drawn layered art and effects (check `layeredimage`, ATL and shader counts).
- Possibly obfuscated or large `.rpa` archives.
Run the survey, then decide. Of the two it's the more interesting and the much larger project.

## Survey log
Add one row per game surveyed:

| Game | Ren'Py | Story conditions / saved vars | Screens (story) | Audio h | Media GB | Verdict |
|---|---|---|---|---|---|---|
| Class of '09 | 7.5.0 | 0 / 0 (15 on persistent endings) | 0 (+3 in screens.rpy) | 3.1 | 0.74 | Simple: flattened timelines. **Ported.** |
