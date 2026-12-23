"""Size up a Ren'Py game for a PSP port. Read-only on the game folder.

    python3 -I rpy_survey.py "<game install folder>" <work_dir> [--report survey.md] [--baseline other/survey.json]

1. Finds the game/ folder, lists .rpa archives and pulls the scripts (*.rpyc) out of them into work_dir.
2. Decompiles every .rpyc with the vendored unrpyc (copies only, inside work_dir).
3. Counts what the scripts use (story structure, state, Python, screens, ATL, audio channels, video)
   and inventories the media (counts, sizes, image resolutions, audio length if ffprobe is on PATH).
4. Writes a markdown report with the things that decide how hard the port is.
5. With --baseline (the survey.json of a game that is already ported), lists what this game uses and that one didn't:
   the work an existing extractor and player still need. Best first look at a sequel or a game by the same developer.

Don't commit the work dir: it holds the game's decompiled scripts.
"""
import argparse
import collections
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / "unrpyc")]
import rpa  # noqa: E402

IMG = {".png", ".jpg", ".jpeg", ".webp", ".avif"}
AUD = {".mp3", ".ogg", ".opus", ".wav", ".flac", ".m4a"}
VID = {".webm", ".mp4", ".mkv", ".ogv", ".avi", ".mpg"}
FNT = {".ttf", ".otf", ".ttc"}



def find_game(path):
    p = Path(path).expanduser()
    # the game's own folder is named game/ (next to renpy/, the engine); never count the engine's scripts
    cands = [p / "game", p] + [Path(r) for r, d, f in os.walk(p) if Path(r).name == "game" and "renpy" not in Path(r).parts]
    for c in cands:
        if c.is_dir() and c.name != "renpy" and (any(c.glob("*.rpyc")) or any(c.glob("*.rpa")) or any(c.glob("*.rpy"))):
            return c
    sys.exit(f"No Ren'Py game/ folder found under {p}")


def renpy_version(root):
    for f in root.parent.glob("renpy/__init__.py"):
        t = f.read_text(errors="ignore")
        m = re.search(r"version_tuple\s*=\s*\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)", t) or \
            re.search(r"version\s*=\s*['\"]Ren'Py ([\d.]+)", t)
        if m:
            return ".".join(m.groups())
    return "unknown"


def collect_scripts(game, work):
    """Copy loose .rpyc/.rpy and pull scripts out of archives into work/scripts. Returns archive inventory."""
    dst = work / "scripts"
    dst.mkdir(parents=True, exist_ok=True)
    archives = {}
    for a in sorted(game.rglob("*.rpa")):
        try:
            idx = rpa.read_index(a)
        except Exception as e:  # obfuscated or custom archive formats exist
            archives[a.name] = {"error": str(e)}
            continue
        exts = collections.Counter(Path(n).suffix.lower() for n in idx)
        size = collections.Counter()
        for n, parts in idx.items():
            size[Path(n).suffix.lower()] += sum(p[1] for p in parts)
        archives[a.name] = {"files": len(idx), "bytes": a.stat().st_size, "by_ext": dict(exts),
                            "bytes_by_ext": dict(size)}
        rpa.extract(a, dst, ["*.rpyc", "*.rpy"])
    for f in game.rglob("*"):
        if f.suffix in (".rpyc", ".rpy") and "cache" not in f.parts and "saves" not in f.parts:
            t = dst / f.relative_to(game)
            t.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(f, t)
    return archives


def decompile_all(work):
    import unrpyc
    ok = bad = 0
    for f in sorted((work / "scripts").rglob("*.rpyc")):
        if f.with_suffix(".rpy").exists():
            ok += 1  # the game ships its source, or an earlier run decompiled it
            continue
        ctx = unrpyc.Context()
        try:
            unrpyc.decompile_rpyc(f, ctx, overwrite=True)
        except Exception as e:
            ctx.state = f"error {e}"
        if ctx.state == "ok":
            ok += 1
        else:
            bad += 1
            print(f"  could not decompile {f.name}: {ctx.state}")
    return ok, bad


ATL_WORDS = ["linear", "ease", "easein", "easeout", "pause", "repeat", "parallel", "block", "choice", "on ",
             "function", "alpha", "zoom", "xzoom", "yzoom", "rotate", "xalign", "yalign", "xpos", "ypos", "xoffset",
             "yoffset", "xcenter", "ycenter", "xysize", "crop", "matrixcolor", "blur", "shader", "mesh", "around", "alignaround", "spline"]
PATTERNS = {
    "labels": r"^\s*label\s+[\w.]+",
    "menus": r"^\s*menu\b",
    "jumps": r"^\s*jump\s+\w",
    "calls": r"^\s*call\s+\w",
    "if/elif": r"^\s*(if|elif)\s+.+:\s*$",
    "while": r"^\s*while\s+.+:\s*$",
    "dialogue lines": r'^\s*(\w+\s+)?"(?:[^"\\]|\\.)*"\s*(\(.*\))?\s*$',
    "$ python lines": r"^\s*\$\s",
    "python blocks": r"^\s*(init\s+(-?\d+\s+)?)?python\b.*:\s*$",
    "define": r"^\s*define\s",
    "default (saved state)": r"^\s*default\s",
    "persistent.* uses": r"persistent\.\w+",
    "screens": r"^\s*screen\s+\w+",
    "call screen": r"^\s*call\s+screen\b",
    "show screen": r"^\s*show\s+screen\b",
    "transforms": r"^\s*transform\s+\w+",
    "layeredimage": r"^\s*layeredimage\s",
    "image statements": r"^\s*image\s+[\w ]+=",
    "image blocks (animated)": r"^\s*image\s+[^=\n]+:\s*$",
    "scene": r"^\s*scene\s",
    "show": r"^\s*show\s+(?!screen)",
    "hide": r"^\s*hide\s",
    "show ... behind": r"^\s*show\s+[^\n]*\sbehind\s+\w+",
    "hide ... with": r"^\s*hide\s+[^\n]*\swith\s+\w+",
    "with (transitions)": r"\bwith\s+\w+",
    "with Pause(n)": r"\bwith\s+Pause\(",
    "positions in pixels": r"\b[xy](?:pos|center)\s+[+-]?\d+(?![\d.])",
    "voice statements": r"^\s*voice\s",
    "play music": r"^\s*play\s+music\b",
    "play sound": r"^\s*play\s+sound\b",
    "play other channels": r"^\s*play\s+(?!music\b|sound\b)\w+",
    "queue": r"^\s*queue\s",
    "Movie()/movie_cutscene": r"Movie\(|movie_cutscene",
    "nvl": r"kind\s*=\s*nvl\b|^\s*nvl\s+(clear|show|hide)\b|\bnvl_narrator\b",
    "renpy.input": r"renpy\.input\(",
    "renpy.pause": r"renpy\.pause\(",
    "Live2D": r"Live2D\(",
    "custom shaders / GL": r"register_shader|Model\(\)|\bshader\b",
    "renpy.* API calls": r"renpy\.\w+\(",
    "Python imports": r"^\s*(import|from)\s+\w+",
}


TEMPLATE = {"screens.rpy", "gui.rpy", "options.rpy"}  # Ren'Py's standard UI files: menus, not story
_BLOCK = re.compile(r"^(\s*)((init\s+(-?\d+\s+)?)?python\b[^:]*|screen\s+\w+.*):\s*$")


def story_only(src):
    """Drop python blocks and screen definitions: their ifs/loops are helper code, not story branching."""
    out, skip = [], None
    for line in src.split("\n"):
        if skip is not None:
            if not line.strip() or len(line) - len(line.lstrip()) > skip:
                continue
            skip = None
        m = _BLOCK.match(line)
        if m:
            skip = len(m.group(1))
            continue
        out.append(line)
    return "\n".join(out)


def scan_scripts(work):
    story = collections.Counter()  # counts outside the standard UI files
    dcalls = collections.Counter()  # $ func(...) names: one dominant name is usually the game's dialogue function
    counts = collections.Counter()
    per_file = {}
    api = collections.Counter()
    imports = collections.Counter()
    channels = collections.Counter()
    assigns = collections.Counter()  # $ name = value in story files
    called = collections.Counter()   # call screen NAME in story files
    bare = []                        # story labels that show pictures but have no scene statement
    atl = collections.Counter()
    vars_default = []
    rx = {k: re.compile(v, re.M) for k, v in PATTERNS.items()}
    for f in sorted((work / "scripts").rglob("*.rpy")):
        if f.name.startswith("zz_refcap"):
            continue  # this kit's own capture mod, if it is installed in the copy
        src = f.read_text(encoding="utf-8", errors="ignore")
        c = {k: len(r.findall(src)) for k, r in rx.items()}
        counts.update(c)
        if f.name not in TEMPLATE:
            ssrc = story_only(src)
            story.update({k: len(r.findall(ssrc)) for k, r in rx.items()})
            story["python blocks"] += c["python blocks"]
            story["screens"] += c["screens"]
            story["if on persistent.* only"] += len(re.findall(r"^\s*(?:if|elif)\s+[^\n]*persistent\.[^\n]*:\s*$", ssrc, re.M))
            dcalls.update(re.findall(r"^\s*\$\s*([A-Za-z_][\w.]*)\s*\(", src, re.M))
            assigns.update(re.findall(r"^\s*\$\s*([A-Za-z_][\w.]*)\s*[-+]?=(?!=)", src, re.M))
            parts = re.split(r"^\s*label\s+([\w.]+)[^\n]*:[^\n]*$", ssrc, flags=re.M)
            bare += [n for n, body in zip(parts[1::2], parts[2::2])
                     if re.search(r"^\s*show\s+(?!screen)", body, re.M) and not re.search(r"^\s*scene\b", body, re.M)]
            called.update(re.findall(r"^\s*call\s+screen\s+(\w+)", src, re.M))
        per_file[str(f.relative_to(work / "scripts"))] = {"lines": src.count("\n"), **{k: v for k, v in c.items() if v}}
        api.update(re.findall(r"renpy\.(\w+(?:\.\w+)?)\(", src))
        imports.update(m.group(2) for m in re.finditer(r"^\s*(import|from)\s+([\w.]+)", src, re.M))
        channels.update(re.findall(r"^\s*(?:play|queue|stop)\s+(\w+)", src, re.M))
        vars_default += re.findall(r"^\s*default\s+([\w.]+)", src, re.M)
        for blk in re.findall(r"(?:^\s*transform\s.*:\s*$|^\s*(?:show|scene)\s.*:\s*$)((?:\n\s{8,}.*)+)", src, re.M):
            for w in ATL_WORDS:
                atl[w.strip()] += len(re.findall(r"\b" + re.escape(w.strip()) + r"\b", blk))
    counts.story, counts.dcalls, counts.assigns, counts.called, counts.bare = story, dcalls, assigns, called, bare
    return counts, per_file, api, imports, channels, atl, vars_default


def media_inventory(game, ffprobe):
    inv = collections.defaultdict(lambda: {"count": 0, "bytes": 0})
    res = collections.Counter()
    audio_s = 0.0
    big_images = []
    for f in game.rglob("*"):
        if not f.is_file() or "cache" in f.parts or "saves" in f.parts:
            continue
        e = f.suffix.lower()
        kind = "image" if e in IMG else "audio" if e in AUD else "video" if e in VID else "font" if e in FNT else None
        if not kind:
            continue
        inv[kind]["count"] += 1
        inv[kind]["bytes"] += f.stat().st_size
        if kind == "image" and inv[kind]["count"] <= 4000:
            try:
                from PIL import Image
                with Image.open(f) as im:
                    res[f"{im.width}x{im.height}"] += 1
                    if im.width * im.height > 2560 * 1440:
                        big_images.append(f"{f.relative_to(game)} {im.width}x{im.height}")
            except Exception:
                pass
        if kind in ("audio", "video") and ffprobe:
            r = subprocess.run([ffprobe, "-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0", str(f)],
                               capture_output=True, text=True)
            try:
                d = float(r.stdout.strip())
                if kind == "audio":
                    audio_s += d
                inv[kind]["seconds"] = inv[kind].get("seconds", 0) + d
            except ValueError:
                pass
    return dict(inv), res, audio_s, big_images


def verdict(c, inv, archives, imports, atl):
    """Rough difficulty notes, from what made Class of '09 easy or would have made it hard."""
    notes = []
    sc, dc = c.story, c.dcalls
    cond = sc["if/elif"] - sc["if on persistent.* only"]
    state = cond + sc["default (saved state)"]
    if state < 10:
        notes.append(f"**Story logic: simple** ({cond} story conditions, {sc['default (saved state)']} saved variables, "
                     f"{sc['if on persistent.* only']} conditions on persistent data). A menu→jump tree that can be "
                     "flattened offline into timelines like Class of '09 (reuse `extract.py`'s approach).")
    elif state < 300:
        notes.append(f"**Story logic: moderate** ({cond} story conditions, {sc['default (saved state)']} saved "
                     "variables). Needs a small variable/condition VM on the PSP (compile `if` expressions to bytecode "
                     "offline; most are `flag == value` or comparisons).")
    else:
        notes.append(f"**Story logic: heavy** ({cond} story conditions, {sc['default (saved state)']} saved "
                     "variables). Plan for a real script interpreter on the PSP (compiled offline from the Ren'Py AST), "
                     "not flattened timelines.")
    if sc["with Pause(n)"]:
        notes.append(f"**`with Pause(n)`: {sc['with Pause(n)']}.** Each one takes its time before the next statement. Those before a "
                     "scene's voice starts are its opening (a fade, an exterior shot): the voice starts later, the scene clock "
                     "does not go back to 0. Getting this wrong cost all three Class of '09 games their openings.")
    if sc["positions in pixels"]:
        notes.append(f"**Positions in pixels: {sc['positions in pixels']}.** Ren'Py reads `xpos 960` as pixels and `xpos 0.5` as a "
                     "fraction of the screen: the extractor has to keep the two apart.")
    if c.bare:
        notes.append(f"**Labels without a `scene` statement: {len(c.bare)}** ({', '.join(f'`{x}`' for x in c.bare[:8])}). They keep "
                     "the picture of the label before; an extractor that starts every label empty shows black there.")
    top = dc.most_common(6)
    ncalls = sum(dc.values())
    if top and ncalls > 200 and sum(v for k, v in top[:2]) > 0.7 * ncalls:
        notes.append(f"**Dialogue runs through custom functions:** `$` calls are mostly "
                     f"{', '.join(f'`{k}` ({v})' for k, v in top[:3])}. Like Class of '09's `speak`/`setWait`: "
                     "read those functions once and convert their calls offline; this is not general Python.")
    elif sc["$ python lines"] + sc["python blocks"] > 400 or sc["renpy.* API calls"] > 400:
        notes.append(f"**Python use is high** ({sc['$ python lines']} `$` lines, {sc['python blocks']} python blocks, "
                     f"{sc['renpy.* API calls']} renpy.* calls in story files; most common: "
                     f"{', '.join(f'`{k}` ({v})' for k, v in top)}). Each custom function must be ported to C or "
                     "evaluated offline.")
    if sc["screens"] > 15 or c["screens"] > 40 or c["call screen"] > 20:
        notes.append(f"**Custom screens: {c['screens']}** ({c['call screen']} `call screen`). Each interactive one is "
                     "hand-rebuilt UI work on the PSP; stock menus (save/load/preferences) are cheap.")
    if c.assigns:
        notes.append(f"**Variables set inline in the story:** {', '.join(f'`{k}` ({v})' for k, v in c.assigns.most_common(8))}. "
                     "Check each one: it is either story state or a switch that changes how lines look (The Re-Up's `csbox` "
                     "hides the text box). Neither shows up in the condition count above.")
    if c.called:
        notes.append(f"**Screens the story waits on:** {', '.join(f'`{k}`' for k in c.called)}. Each is drawn by hand in "
                     "the player, and the label it leaves for has to come from the screen's own `Jump(...)`.")
    if sc["image blocks (animated)"]:
        notes.append(f"**Animated images (`image x:` blocks): {sc['image blocks (animated)']}.** Frame-by-frame ones cost one "
                     "texture per frame: drop frames, cross-fade and store them at half size.")
    if c["layeredimage"]:
        notes.append(f"**Layered images: {c['layeredimage']}.** Composite offline per used combination if the number "
                     "of combinations is small; otherwise draw layers at runtime (more textures in memory).")
    heavy_atl = {k: v for k, v in atl.items() if k in ("matrixcolor", "blur", "shader", "mesh", "rotate", "spline",
                                                       "function", "around", "alignaround") and v}
    if heavy_atl:
        notes.append(f"**Heavy ATL/effects:** {heavy_atl}. Rotation is cheap on the GU; blur/matrixcolor/shaders "
                     "need baking into images or video offline.")
    if c["Live2D"] or c["custom shaders / GL"]:
        notes.append("**Live2D or custom shaders found:** bake to video/frames offline; no runtime path on the PSP.")
    if sc["nvl"]:
        notes.append("**NVL mode used:** full-screen text pages need their own layout at 480x272.")
    if c["renpy.input"]:
        notes.append("**Text input (renpy.input):** use the PSP's on-screen keyboard (sceUtilityOsk).")
    total = sum(v["bytes"] for v in inv.values())
    notes.append(f"**Media on disk: {total / 1e9:.2f} GB** (before conversion). Rough PSP size after conversion: "
                 "images shrink ~10-20x (1080p→272p), audio ~2x (re-encoded MP3), video ~3-12x (480x272 H.264). "
                 "Measured: Class of '09 0.74 GB → 233 MB, The Re-Up 1.14 GB → 265 MB, The Flip Side 1.06 GB → 203 MB.")
    if inv.get("audio", {}).get("seconds"):
        notes.append(f"Audio runtime: {inv['audio']['seconds'] / 3600:.1f} h; at 96 kbps that's "
                     f"{inv['audio']['seconds'] * 12000 / 1e6:.0f} MB on the stick.")
    if any("error" in a for a in archives.values()):
        notes.append("**Some .rpa archives could not be read** (custom/obfuscated format): look at the game's "
                     "archive loader in its scripts or renpy/ folder.")
    odd = [m for m in imports if m.split(".")[0] not in ("renpy", "store", "os", "re", "math", "random", "time",
                                                          "datetime", "collections", "functools", "itertools",
                                                          "json", "copy", "string", "pygame_sdl2", "_renpy")]
    if odd:
        notes.append(f"Unusual Python imports to check: {', '.join(sorted(set(odd))[:20])}.")
    return notes


def flat_counts(c, atl, api):
    """What --baseline compares: {group: {name: count}}."""
    return {"Script features": {k: c.story[k] for k in PATTERNS}, "`$` calls": dict(c.dcalls),
            "Variables set in the story": dict(c.assigns), "Screens called": dict(c.called), "ATL keywords": dict(atl),
            "renpy.* calls": dict(api)}


def new_since(cur, base):
    out = []
    for group, vals in cur.items():
        old = base.get(group, {})
        if group == "Script features" and (added := [k for k in vals if k not in old]):
            out.append(f"- The baseline's survey.json is from an older version of this tool and doesn't know: {', '.join(added)}. "
                       "Run the survey on that game again.")
            vals = {k: v for k, v in vals.items() if k in old}
        new = [f"{k} ({v})" for k, v in sorted(vals.items(), key=lambda x: -x[1]) if v and not old.get(k)]
        if new:
            out.append(f"- **{group}:** {', '.join(new)}")
    return out


def main():
    ap = argparse.ArgumentParser(description="Survey a Ren'Py game for a PSP port")
    ap.add_argument("game")
    ap.add_argument("work", help="work folder (gets the decompiled scripts; keep it private)")
    ap.add_argument("--report", default=None, help="markdown report path (default work/survey.md)")
    ap.add_argument("--baseline", default=None, help="survey.json of an already ported game: list what is new here")
    a = ap.parse_args()
    base = json.loads(Path(a.baseline).read_text(encoding="utf-8")).get("compare") if a.baseline else None
    if a.baseline and base is None:
        sys.exit("That survey.json was made by an older version of this tool: run the survey on that game again.")
    game, work = find_game(a.game), Path(a.work).expanduser()
    if str(work.resolve()).startswith(str(game.parent.resolve())):
        sys.exit("Put the work folder outside the game's install folder.")
    work.mkdir(parents=True, exist_ok=True)
    ffprobe = shutil.which("ffprobe")
    print(f"game: {game}")
    archives = collect_scripts(game, work)
    ok, bad = decompile_all(work)
    print(f"decompiled {ok} scripts ({bad} failed)")
    c, per_file, api, imports, channels, atl, defaults = scan_scripts(work)
    inv, res, audio_s, big = media_inventory(game, ffprobe)
    if archives:  # media still packed in archives
        for name, info in archives.items():
            for e, b in info.get("bytes_by_ext", {}).items():
                kind = "image" if e in IMG else "audio" if e in AUD else "video" if e in VID else None
                if kind:
                    inv.setdefault(kind, {"count": 0, "bytes": 0})
                    inv[kind]["count"] += info["by_ext"][e]
                    inv[kind]["bytes"] += b

    L = [f"# Ren'Py PSP survey: {game.parent.name}", "",
         f"Ren'Py version: {renpy_version(game)} · scripts decompiled: {ok} (failed {bad})", "",
         "## Difficulty notes", ""] + [f"- {n}" for n in verdict(c, inv, archives, imports, atl)]
    flat = flat_counts(c, atl, api)
    if base is not None:
        L += ["", f"## Not used by the baseline game ({Path(a.baseline).parent.name})", "",
              "Each entry needs a check that the existing extractor and player handle it.", ""]
        L += new_since(flat, base) or ["Nothing: every feature counted here is also in the baseline."]
    L += ["", "## Script features", "", "| Feature | Count |", "|---|---|"]
    L[L.index("| Feature | Count |")] = "| Feature | All | Story files (not screens/gui/options.rpy) |"
    L[-1] = "|---|---|---|"
    L += [f"| {k} | {c[k]} | {c.story[k]} |" for k in PATTERNS]
    L += ["", "Most common `$` calls in story files: " + ", ".join(f"{k} ({v})" for k, v in c.dcalls.most_common(12))]
    L += ["", "## Audio channels used", "", ", ".join(f"{k} ({v})" for k, v in channels.most_common()) or "none"]
    L += ["", "## ATL keywords (in transform / show blocks)", "",
          ", ".join(f"{k} ({v})" for k, v in atl.most_common() if v) or "none"]
    L += ["", "## renpy.* API calls (top 40)", "", ", ".join(f"{k} ({v})" for k, v in api.most_common(40)) or "none"]
    L += ["", f"## Saved variables (`default`): {len(defaults)}", "", ", ".join(defaults[:80]) or "none"]
    L += ["", "## Media", "", "| Kind | Files | Size | Length |", "|---|---|---|---|"]
    for k, v in sorted(inv.items()):
        L.append(f"| {k} | {v['count']} | {v['bytes'] / 1e6:.0f} MB | "
                 f"{v['seconds'] / 60:.0f} min |" if v.get("seconds") else f"| {k} | {v['count']} | {v['bytes'] / 1e6:.0f} MB | |")
    L += ["", "Image sizes (top 10): " + ", ".join(f"{k} ×{v}" for k, v in res.most_common(10))]
    if big:
        L += [f"Images over 2560x1440: {len(big)} (first: {big[0]})"]
    if archives:
        L += ["", "## Archives", ""] + [f"- {n}: {json.dumps(i)[:300]}" for n, i in archives.items()]
    L += ["", "## Largest script files", "", "| File | Lines | Labels | Menus | if/elif | Screens |", "|---|---|---|---|---|---|"]
    for f, v in sorted(per_file.items(), key=lambda x: -x[1]["lines"])[:25]:
        L.append(f"| {f} | {v['lines']} | {v.get('labels', 0)} | {v.get('menus', 0)} | {v.get('if/elif', 0)} | {v.get('screens', 0)} |")
    out = Path(a.report) if a.report else work / "survey.md"
    out.write_text("\n".join(L) + "\n", encoding="utf-8")
    (work / "survey.json").write_text(json.dumps({"compare": flat, "counts": c, "media": inv, "channels": channels, "atl": atl,
                                                   "api": api, "archives": archives}, indent=1, default=str), encoding="utf-8")
    print(f"report: {out}")


if __name__ == "__main__":
    main()
