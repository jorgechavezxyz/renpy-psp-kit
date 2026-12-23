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

## Class of '09: The Re-Up (same developer): ported
The guess was right: same structure as the first game, and by far the cheapest next port. It took the flattened timelines
unchanged, eight new script features, a new title screen and a second converter profile. See
[porting a related game](02-porting-process.md#porting-a-related-game).

What the estimate missed:
- It is a third bigger where it counts: 4.9 h of audio against 3.1 h, 5,543 lines against 2,524.
- The cost was in small things the survey didn't show at the time (inline variables, z order, one custom screen). The
  survey reports them now.
- Its worst bug was in the title screen, not in the story.

## Class of '09: The Flip Side (same developer): ported
The cheapest of the three to extract, and the most work on screens: a scattered title screen, narrow phones, five rotating
openings. See [the third game](02-porting-process.md#the-third-game-the-flip-side). Its port also paid for the others: checking
it closely against Ren'Py found timing mistakes that all three had.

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
| Class of '09: The Re-Up | 7.5.0 | 0 / 1 (7 on persistent endings; `csbox` is presentation) | 1 (laptop search) | 4.8 | 1.14 | Simple, related: `--baseline` lists 8 new features. **Ported.** |
| Class of '09: The Flip Side | 7.5.0 | 0 / 2 (5 on persistent endings; `csbox` is presentation) | 0 | 3.4 | 1.06 | Simple, related: `--baseline` lists 4 small things. **Ported.** |

Measured size on the card:

| Game | Original | PSP | Audio | Video | Timelines + textures | Conversion |
|---|---|---|---|---|---|---|
| Class of '09 | 0.74 GB | 233 MB | 122 MB | 93 MB | 16.5 MB | ~3 min |
| The Re-Up | 1.14 GB | 265 MB | 203 MB | 33 MB | 25.5 MB | ~4 min |
| The Flip Side | 1.06 GB | 203 MB | 134 MB | 37 MB | 28.4 MB | ~4 min |

To estimate a new game: audio hours × 43 MB, plus video minutes × 3–8 MB, plus 20–30 MB for images.
