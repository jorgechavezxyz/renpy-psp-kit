"""Class of '09 script converter: decompiled script.rpy -> story graph + per-scene baked timelines.

Everything Ren'Py-specific is resolved here, offline. The runtime only interpolates numbers.

Timing model (from the game's own speak/setWait/seekvoice helpers):
  * setVoiceTrack(x) starts the scene's vo track at t=0; scene clock == vo clock.
  * Statements are instantaneous except: `with Pause(n)` (t += n), `$ renpy.pause(n)` (t += n),
    and each `$ setWait(b, e)` + `$ speak(C, text)` pair, which shows a line from b to e (t = e afterwards;
    the game re-seeks the voice to b if it drifted > 0.5 s, so b is authoritative).
  * Every image's ATL block runs on that clock, starting when it is shown.

Output (build/story/):
  story.json             scenes, menus, endings, characters, images used
  tl/<label>.tl          line-based timeline for the runtime (format documented in write_tl)
  report.txt             validation results and anything unsupported
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "reference" / "decompiled" / "script.rpy"
GAME = Path.home() / "Documents" / "Class of '09" / "game"
OUT = ROOT / "build" / "story"

SCREEN_W, SCREEN_H = 1920, 1080
import os
VO_LATENCY = float(os.environ.get("VO_LATENCY", "0.25"))  # seconds; calibrated against Ren'Py reference frames
PROPS = ("xpos", "xanchor", "ypos", "yanchor", "zoom", "xzoom", "alpha", "rotate")
DEFAULT = {"xpos": 0.5, "xanchor": 0.5, "ypos": 1.0, "yanchor": 1.0, "zoom": 1.0, "xzoom": 1.0, "alpha": 1.0, "rotate": 0.0}

problems = []


def configure(game, script, out):
    """Point the converter at a game folder, a decompiled script.rpy and an output folder (converter app)."""
    global GAME, SCRIPT, OUT
    GAME, SCRIPT, OUT = Path(game), Path(script), Path(out)
    problems.clear()


def warn(msg):
    problems.append(msg)


# ---------------------------------------------------------------- parsing helpers
def indent(line):
    return len(line) - len(line.lstrip(" "))


def block(lines, i, ind):
    """Return (block_lines, next_index) for lines indented deeper than ind starting at i."""
    out = []
    while i < len(lines) and (not lines[i].strip() or indent(lines[i]) > ind):
        if lines[i].strip():
            out.append(lines[i])
        i += 1
    return out, i


def parse_transforms(lines):
    """Named `transform X:` definitions -> list of ATL lines (dedented)."""
    tf = {}
    i = 0
    while i < len(lines):
        m = re.match(r"^transform (\w+):\s*$", lines[i])
        if m:
            body, i = block(lines, i + 1, 0)
            tf[m.group(1)] = [b.strip() for b in body]
            continue
        i += 1
    return tf


def image_table(lines):
    """Ren'Py image name -> asset spec. Auto-images: images/<name>.<ext> becomes 'name'."""
    import hashlib
    imgs, first = {}, {}
    for p in sorted((GAME / "images").rglob("*")):  # sorted: the same file wins on every OS
        if p.suffix.lower() in (".png", ".jpg", ".jpeg", ".webp"):
            rel = p.relative_to(GAME).as_posix()
            rel = first.setdefault(hashlib.md5(p.read_bytes()).hexdigest(), rel)  # identical bytes: reuse the first
            imgs[p.stem.lower()] = {"file": rel, "flip": False}
    for line in lines:
        m = re.match(r'^image (.+?) = im\.Flip\("([^"]+)"', line)
        if m:
            src = Path(m.group(2)).stem.lower()
            if src in imgs:
                imgs[m.group(1).strip()] = {"file": imgs[src]["file"], "flip": True}
            else:
                warn(f"flip source missing: {m.group(2)}")
        m = re.match(r'^image (.+?) = Movie\s*\(play="([^"]+)"', line)
        if m:
            imgs[m.group(1).strip()] = {"movie": m.group(2)}
    imgs["black"] = {"solid": "#000000"}
    return imgs


# ---------------------------------------------------------------- ATL evaluation
class Track:
    """Per-property keyframes for one shown image instance. Keys: (t, value, interp) where interp
    describes how we arrive at this key from the previous one: 'S' step, 'L' linear, 'E' easein."""

    def __init__(self, t0, state):
        self.keys = {p: [(t0, state[p], "S")] for p in PROPS}

    def value_at(self, p, t):
        ks = self.keys[p]
        v = ks[0][1]
        for i, (kt, kv, ki) in enumerate(ks):
            if kt <= t:
                v = kv
            else:
                pt, pv, _ = ks[i - 1]
                if ki == "S":
                    return pv
                f = (t - pt) / (kt - pt) if kt > pt else 1.0
                if ki == "E":
                    f = 1 - (1 - f) ** 3  # Ren'Py easein: cubic ease-out curve
                return pv + (kv - pv) * f
        return v

    def state_at(self, t):
        return {p: self.value_at(p, t) for p in PROPS}

    def add(self, p, t, v, interp):
        ks = self.keys[p]
        # drop keys after t (a new ATL block replaces the old timeline from t on)
        while len(ks) > 1 and ks[-1][0] > t:
            ks.pop()
        if ks[-1][0] == t and interp == "S":
            ks[-1] = (t, v, "S")
        else:
            ks.append((t, v, interp))


def prop_assignments(tokens, transforms):
    """Parse a property clause like ['alpha', '0', 'xalign', '1.2', 'truecenter'] -> dict."""
    out = {}
    i = 0
    while i < len(tokens):
        tok = tokens[i]
        if tok in ("xalign", "yalign"):
            v = float(tokens[i + 1])
            axis = tok[0]
            out[axis + "pos"] = v
            out[axis + "anchor"] = v
            i += 2
        elif tok in ("xpos", "ypos", "xanchor", "yanchor", "zoom", "xzoom", "alpha", "rotate"):
            out[tok] = float(tokens[i + 1])
            i += 2
        elif tok == "truecenter":
            out.update(xpos=0.5, xanchor=0.5, ypos=0.5, yanchor=0.5)
            i += 1
        elif tok in ("subpixel",):
            i += 2
        elif tok == "size":
            i += 2  # only used by the logo transform on the main menu
        elif tok in transforms:
            for line in transforms[tok]:
                out.update(prop_assignments(split(line), transforms))
            i += 1
        else:
            warn(f"unknown ATL token {tok!r} in {' '.join(tokens)}")
            i += 1
    return out


def split(s):
    return re.findall(r"\([^)]*\)|[^\s]+", s)


def run_atl(lines, track, t0, transforms, cur):
    """Evaluate ATL lines starting at t0. `cur` is the property state at t0 (mutated). Returns end time."""
    t = t0
    i = 0
    while i < len(lines):
        s = lines[i].strip()
        toks = split(s)
        head = toks[0].rstrip(":")
        if head == "parallel":
            # gather consecutive parallel blocks; each runs from the same start, group ends at the max
            ends = []
            start_state = dict(cur)
            while i < len(lines) and lines[i].strip().rstrip(":") == "parallel":
                ind = indent(lines[i])
                body, j = block(lines, i + 1, ind)
                sub = dict(start_state)
                ends.append(run_atl(body, track, t, transforms, sub))
                for k, v in sub.items():
                    if v != start_state[k]:
                        cur[k] = v
                i = j
            t = max(ends) if ends else t
            continue
        if head in ("linear", "easein", "ease", "easeout"):
            d = float(toks[1])
            target = prop_assignments(toks[2:], transforms)
            interp = "L" if head == "linear" else "E"
            if head in ("ease", "easeout"):
                warn(f"{head} approximated as easein")
            for p, v in target.items():
                track.add(p, t, cur[p], "S")
                track.add(p, t + d, v, interp)
                cur[p] = v
            t += d
        elif head == "pause":
            t += float(toks[1])
        elif re.fullmatch(r"[0-9.]+", head):
            t += float(head)
        elif head in ("block", "repeat", "choice", "on", "function"):
            warn(f"unsupported ATL statement {head!r}")
        else:
            vals = prop_assignments(toks, transforms)
            for p, v in vals.items():
                track.add(p, t, v, "S")
                cur[p] = v
        i += 1
    return t


# ---------------------------------------------------------------- scene simulation
class Scene:
    def __init__(self, label):
        self.label = label
        self.vo = None
        self.objs = []  # dicts: img, layer, z, t_show, t_hide, track
        self.showing = {}  # (layer, tag) -> obj
        self.subs = []
        self.amb = []
        self.next = None
        self.ending = None
        self.events = []  # misc (screens, movies)
        self.t = 0.0
        self.z = 0
        self.vo_off = 0.0   # vo position = t + vo_off (changes when the game re-seeks the voice)
        self.drift = 0.0    # the game's global `drift`, as last set by seekvoice()
        self.seeks = []     # (t, vo position to seek to)


def image_tag(name):
    return name.split()[0]


def resolve_name(name, imgs):
    """Ren'Py matches image attributes in any order: 'nicole angry tanktop' == 'nicole tanktop angry'."""
    if name in imgs:
        return name
    parts = name.split()
    for cand in imgs:
        cp = cand.split()
        if cp[0] == parts[0] and sorted(cp[1:]) == sorted(parts[1:]):
            return cand
    return name


def do_show(sc, name, layer, atl, transforms, imgs, t):
    name = resolve_name(name, imgs)
    for a in list(atl):
        m = re.match(r'\s*im\.Flip\("([^"]+)",\s*horizontal=True', a)
        if m:
            src = Path(m.group(1)).stem.lower()
            flipped = src + " (flipped)"
            imgs.setdefault(flipped, {"file": imgs[src]["file"], "flip": True})
            name = flipped
            atl.remove(a)
    if name not in imgs:
        warn(f"{sc.label}: unknown image {name!r}")
    tag = image_tag(name)
    old = sc.showing.get((layer, tag))
    if old is not None:
        state = old["track"].state_at(t)
        z = old["z"]
        if old["img"] == name and not atl:
            return  # same image, no new transform: nothing changes
        old["t_hide"] = t
    else:
        state = dict(DEFAULT)
        sc.z += 1
        z = sc.z
    obj = {"img": name, "layer": layer, "z": z, "t_show": t, "t_hide": None, "track": Track(t, state)}
    if atl:
        run_atl(atl, obj["track"], t, transforms, dict(state))
    sc.objs.append(obj)
    sc.showing[(layer, tag)] = obj


def do_hide(sc, name, layer, t):
    obj = sc.showing.pop((layer, image_tag(name)), None)
    if obj:
        obj["t_hide"] = t


def do_scene(sc, layer, t):
    for key in [k for k in sc.showing if k[0] == layer]:
        sc.showing.pop(key)["t_hide"] = t


def parse_with_pause(rest):
    m = re.search(r"with Pause\s*\(\s*([0-9.]+)\s*\)", rest)
    return float(m.group(1)) if m else 0.0


def warn_transition(sc, withc):
    """Transitions other than Pause (fade, dissolve, Fade(...), ...) are not rendered: say so instead of dropping them."""
    w = withc.strip()
    if w.startswith("with "):
        w = w[5:].strip()
    if w and w != "None" and not w.startswith("Pause"):
        warn(f"{sc.label}: transition '{w}' at t={sc.t:.2f} not rendered (hard cut)")


def convert():
    lines = SCRIPT.read_text(encoding="utf-8").split("\n")
    transforms = parse_transforms(lines)
    imgs = image_table(lines)
    chars = {m.group(1): m.group(2) for m in re.finditer(r'define (\w+) = Character\("([^"]*)"', SCRIPT.read_text(encoding="utf-8"))}

    # locate flow region: from `label start` on; ignore init/defs
    scenes, menus, order = {}, {}, []
    sc = None
    pending = None  # (begin, end) from setWait
    i = 0
    start = next(k for k, l in enumerate(lines) if l.startswith("label start"))
    i = start
    while i < len(lines):
        raw = lines[i]
        s = raw.strip()
        if not s or s.startswith("#"):
            i += 1
            continue
        if raw.startswith("label "):
            label = raw.split()[1].rstrip(":")
            if sc and sc.next is None:
                sc.next = ("jump", label)  # fall-through
            sc = Scene(label)
            scenes[label] = sc
            order.append(label)
            i += 1
            continue
        if raw.startswith("transform ") or raw.startswith("screen ") or raw.startswith("init") or raw.startswith("image ") or raw.startswith("define "):
            _, i = block(lines, i + 1, 0)
            sc = None if raw.startswith(("screen", "init")) else sc
            continue
        if sc is None:
            i += 1
            continue
        ind = indent(raw)
        toks = split(s)
        head = toks[0]

        if s.endswith(":") and head in ("show", "scene"):
            atl, j = block(lines, i + 1, ind)
            atl = [a for a in atl]
            base = min((indent(a) for a in atl), default=0)
            atl = [" " * (indent(a) - base) + a.strip() for a in atl]
            s_stmt = s[:-1]
        else:
            atl, j, s_stmt = [], i + 1, s

        if head in ("show", "scene"):
            m = re.match(r"(show|scene)\s*(.*?)(?:\s*\bonlayer\s+(\w+))?(?:\s*\b(with .*))?$", s_stmt)
            kind, name, layer, withc = m.group(1), m.group(2).strip(), m.group(3) or "master", m.group(4) or ""
            if name.startswith("screen "):
                sc.events.append((sc.t, "screen", name.split()[1]))
            else:
                if kind == "scene":
                    do_scene(sc, layer, sc.t)
                if name:
                    do_show(sc, name, layer, atl, transforms, imgs, sc.t)
                    if name in imgs and "movie" in imgs[name]:
                        sc.events.append((sc.t, "movie", imgs[name]["movie"]))
                warn_transition(sc, withc)
                sc.t += parse_with_pause(withc)
            i = j
            continue
        if head == "hide":
            m = re.match(r"hide\s+(.*?)(?:\s+onlayer\s+(\w+))?(?:\s+(with .*))?$", s)
            name, layer = m.group(1).strip(), m.group(2) or "master"
            warn_transition(sc, m.group(3) or "")
            sc.t += parse_with_pause(m.group(3) or "")
            if name.startswith("screen "):
                sc.events.append((sc.t, "hide_screen", name.split()[1]))
            else:
                do_hide(sc, name, layer, sc.t)
            i += 1
            continue
        if head == "play" and toks[1] == "ambient":
            f = toks[2].strip('"')
            fade = float(toks[toks.index("fadein") + 1]) if "fadein" in toks else 0.0
            sc.amb.append((sc.t, "play", f, fade))
            i += 1
            continue
        if head == "stop" and toks[1] in ("ambient", "music"):
            fade = float(toks[toks.index("fadeout") + 1]) if "fadeout" in toks else 0.0
            sc.amb.append((sc.t, "stop", toks[1], fade))
            i += 1
            continue
        if head == "$":
            code = s[1:].strip()
            m = re.match(r'setVoiceTrack\("([^"]+)"\)', code)
            if m:
                sc.vo = m.group(1)
                sc.t = 0.0
                # Ren'Py starts audio slightly after the statement; vo position = t - latency until the first re-seek.
                sc.vo_off = -VO_LATENCY
                if VO_LATENCY > 0:
                    sc.seeks.append((VO_LATENCY, 0.0))  # runtime: start the voice track at t = latency
                i += 1
                continue
            m = re.match(r"setWait\(([0-9.]+),\s*([0-9.]+)\)", code)
            if m:
                pending = (float(m.group(1)), float(m.group(2)))
                i += 1
                continue
            m = re.match(r'speak\((\w+),\s*"(.*)"\)$', code)
            if m:
                if not pending:
                    warn(f"{sc.label}: speak without setWait")
                    pending = (sc.t, sc.t + 3)
                b, e = pending
                # --- exact port of the game's setWait/seekvoice/speak logic ---
                # setWait: waitTime = (e-b) - drift if drift >= 0 else (e-b)   (drift from the PREVIOUS line)
                wait = (e - b) - sc.drift if sc.drift >= 0 else (e - b)
                # seekvoice('begin'): drift = pos - b; if |pos - b| >= 0.5 -> restart vo at b
                pos = sc.t + sc.vo_off
                sc.drift = pos - b
                if abs(pos - b) >= 0.5:
                    sc.seeks.append((sc.t, b))
                    sc.vo_off = b - sc.t
                text = m.group(2).replace('\\"', '"')
                t0 = sc.t
                sc.t += max(wait, 0.0)  # {p=wait}{nw}; a negative pause ends immediately
                sc.subs.append((t0, sc.t, chars.get(m.group(1), m.group(1)), text))
                pending = None
                i += 1
                continue
            m = re.match(r"renpy\.pause\(([0-9.]+)", code)
            if m:
                sc.t += float(m.group(1))
                i += 1
                continue
            if code.startswith(("quick_menu", "_game_menu_screen", "persistent.", "renpy.movie_cutscene", "config.")):
                i += 1
                continue
            warn(f"{sc.label}: unhandled python {code[:60]}")
            i += 1
            continue
        if head == "menu:":
            body, j = block(lines, i + 1, ind)
            opts = []
            k = 0
            while k < len(body):
                b = body[k].strip()
                if b.startswith('"'):
                    text = b[1:b.rindex('"')].replace("\\n", "\n")
                    tgt = re.match(r"\s*jump (\w+)", body[k + 1]).group(1)
                    opts.append({"text": text, "target": tgt})
                    k += 2
                else:
                    k += 1
            mid = f"menu_{sc.label}"
            menus[mid] = {"id": mid, "t": round(sc.t, 3), "options": opts}
            sc.next = ("menu", mid)
            i = j
            continue
        if head == "jump":
            sc.next = ("jump", toks[1])
            i += 1
            continue
        if head == "return":
            sc.next = sc.next or ("return", None)
            i += 1
            continue
        if head in ("if", "window", "pause", "with"):
            if head == "pause":
                if len(toks) > 1:
                    sc.t += float(toks[1])
                else:
                    warn(f"{sc.label}: bare 'pause' (waits for a click in Ren'Py) at t={sc.t:.2f}, ignored")
            elif head == "with":
                warn_transition(sc, s)
                sc.t += parse_with_pause(s)
            i += 1
            continue
        warn(f"{sc.label}: unhandled statement {s[:60]}")
        i += 1
    return scenes, menus, order, imgs, chars, transforms


# ---------------------------------------------------------------- output
def fmt(v):
    return f"{v:.4f}".rstrip("0").rstrip(".") if isinstance(v, float) else str(v)


def write_tl(sc, imgs, path):
    """Timeline text format (one record per line, space separated; TEXT is the rest of the line):
      SCENE <label> <vo file or -> <length>
      IMG <name_id> <asset file|SOLID:#rrggbb|MOVIE:file> <flip 0/1>
      OBJ <oid> <name_id> <layer 0=master 1=screens> <z> <t_show> <t_hide or -1>
      KEY <oid> <prop> <t> <value> <S|L|E>
      SUB <t0> <t1> <who> | <text with \\n for newlines>
      AMB <t> play <file> <fadein>  |  AMB <t> stop - <fadeout>
      EVT <t> <movie|screen|hide_screen> <arg>
      VOSEEK <t> <vo position>   restart the voice track at this position (the game's drift correction)
      NEXT <menu|jump|return> <target>
    """
    used = sorted({o["img"] for o in sc.objs})
    ids = {n: k for k, n in enumerate(used)}
    end = max([s[1] for s in sc.subs] + [sc.t])
    out = [f"SCENE {sc.label} {sc.vo or '-'} {fmt(end)}"]
    for n in used:
        spec = imgs.get(n, {})
        if "solid" in spec:
            a = "SOLID:" + spec["solid"]
        elif "movie" in spec:
            a = "MOVIE:" + spec["movie"]
        else:
            a = spec.get("file", "MISSING")
        out.append(f"IMG {ids[n]} {a.replace(' ', '%20')} {int(spec.get('flip', False))}")
    for oid, o in enumerate(sc.objs):
        out.append(f"OBJ {oid} {ids[o['img']]} {0 if o['layer'] == 'master' else 1} {o['z']} {fmt(o['t_show'])} {fmt(o['t_hide']) if o['t_hide'] is not None else -1}")
        for p, ks in o["track"].keys.items():
            for kt, kv, ki in ks:
                out.append(f"KEY {oid} {p} {fmt(kt)} {fmt(kv)} {ki}")
    for b, e, who, text in sc.subs:
        out.append(f"SUB {fmt(b)} {fmt(e)} {who.replace(' ', '_')} | {text}")
    for t, op, f, fade in sc.amb:
        out.append(f"AMB {fmt(t)} {op} {f.replace(' ', '%20') if op == 'play' else '-'} {fmt(fade)}")
    for t, b in sc.seeks:
        out.append(f"VOSEEK {fmt(t)} {fmt(b)}")
    for t, kind, arg in sc.events:
        out.append(f"EVT {fmt(t)} {kind} {arg}")
    kind, tgt = sc.next or ("return", None)
    out.append(f"NEXT {kind} {tgt or '-'}")
    path.write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")


def main(quiet=False):
    scenes, menus, order, imgs, chars, transforms = convert()
    (OUT / "tl").mkdir(parents=True, exist_ok=True)
    for label in order:
        write_tl(scenes[label], imgs, OUT / "tl" / f"{label}.tl")

    # ---- validation
    labels = set(order)
    for sc in scenes.values():
        if sc.next and sc.next[0] == "jump" and sc.next[1] not in labels:
            warn(f"{sc.label}: jump to missing label {sc.next[1]}")
        if sc.next and sc.next[0] == "menu":
            for o in menus[sc.next[1]]["options"]:
                if o["target"] not in labels:
                    warn(f"{sc.next[1]}: option to missing label {o['target']}")
        if sc.vo and not (GAME / sc.vo).exists():
            warn(f"{sc.label}: missing vo {sc.vo}")
        for b, e, *_ in sc.subs:
            if e < b:
                warn(f"{sc.label}: subtitle ends before it starts ({b},{e})")
    reach, todo = set(), ["start"]
    while todo:
        l = todo.pop()
        if l in reach or l not in scenes:
            continue
        reach.add(l)
        n = scenes[l].next
        if n and n[0] == "jump":
            todo.append(n[1])
        elif n and n[0] == "menu":
            todo += [o["target"] for o in menus[n[1]]["options"]]
    unreachable = sorted(labels - reach - {"splashscreen"})
    endings = sorted(l for l in labels if l.startswith("end_"))
    used_imgs = sorted({o["img"] for sc in scenes.values() for o in sc.objs})

    story = {
        "start": "start",
        "scenes": {l: {"vo": scenes[l].vo, "next": scenes[l].next, "subs": len(scenes[l].subs)} for l in order},
        "menus": menus,
        "endings": endings,
        "characters": chars,
        "images_used": {n: imgs.get(n) for n in used_imgs},
    }
    (OUT / "story.json").write_text(json.dumps(story, indent=1), encoding="utf-8", newline="\n")
    # runtime-friendly menu file: MENU <id> / OPT <target> | <text>
    ml = []
    for mid, m in menus.items():
        ml.append(f"MENU {mid}")
        ml += [f"OPT {o['target']} | {o['text'].replace(chr(10), chr(92) + 'n')}" for o in m["options"]]
    (OUT / "tl" / "menus.txt").write_text("\n".join(ml) + "\n", encoding="utf-8", newline="\n")
    dedup = sorted(set(problems))
    rep = [
        f"labels: {len(order)}  menus: {len(menus)}  endings: {len(endings)}  subtitles: {sum(len(s.subs) for s in scenes.values())}",
        f"objects: {sum(len(s.objs) for s in scenes.values())}  images used: {len(used_imgs)}",
        f"reachable from start: {len(reach)}  unreachable: {unreachable}",
        f"problems ({len(dedup)}):",
    ] + ["  " + p for p in dedup]
    (OUT / "report.txt").write_text("\n".join(rep) + "\n", encoding="utf-8", newline="\n")
    if not quiet:
        print("\n".join(rep[:4]))
        for p in dedup[:40]:
            print("  " + p)
    return rep


if __name__ == "__main__":
    main()
