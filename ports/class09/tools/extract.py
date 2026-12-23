"""Class of '09 script converter: decompiled script.rpy -> story graph + per-scene baked timelines.

Everything Ren'Py-specific is resolved here, offline. The runtime only interpolates numbers.

Timing model (from the game's own speak/setWait/seekvoice helpers):
  * The scene clock starts at the label; setVoiceTrack(x) starts the scene's vo track wherever the clock is by then.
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
import math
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
PROPS = ("xpos", "xanchor", "ypos", "yanchor", "zoom", "xzoom", "alpha", "rotate", "yzoom")
DEFAULT = {"xpos": 0.5, "xanchor": 0.5, "ypos": 1.0, "yanchor": 1.0, "zoom": 1.0, "xzoom": 1.0, "alpha": 1.0, "rotate": 0.0,
           "yzoom": 1.0}
SPARSE = ("yzoom",)  # written only when used: timelines of images that never set it stay as they were

problems = []


def configure(game, script, out):
    """Point the converter at a game folder, a decompiled script.rpy and an output folder (converter app)."""
    global GAME, SCRIPT, OUT
    GAME, SCRIPT, OUT = Path(game), Path(script), Path(out)
    problems.clear()


def warn(msg):
    problems.append(msg)


def webm_duration(path):
    """Seconds, from the WebM header (Segment Info: TimecodeScale 2AD7B1, Duration 4489 as a float); None if absent."""
    import struct
    try:
        with open(path, "rb") as f:
            b = f.read(1 << 16)
    except OSError:
        return None
    scale = 1_000_000
    k = b.find(b"\x2a\xd7\xb1")
    if k >= 0 and b[k + 3] & 0x80:
        n = b[k + 3] & 0x7F
        scale = int.from_bytes(b[k + 4:k + 4 + n], "big")
    k = b.find(b"\x44\x89")
    while k >= 0:
        if b[k + 2] in (0x84, 0x88):
            n = b[k + 2] & 0x7F
            return struct.unpack(">f" if n == 4 else ">d", b[k + 3:k + 3 + n])[0] * scale / 1e9
        k = b.find(b"\x44\x89", k + 1)
    return None


def screen_jump(name):
    """The label a `call screen` leaves for: the Jump("...") in that screen (screens.rpy decompiled beside script.rpy)."""
    p = SCRIPT.parent / "screens.rpy"
    if not p.exists():
        return None
    m = re.search(r"^(?:init -?\d+ )?screen " + re.escape(name) + r"\(.*?(?=^\S)", p.read_text(encoding="utf-8") + "\nEND", re.M | re.S)
    tg = re.findall(r'Jump\(\s*"(\w+)"\s*\)', m.group(0)) if m else []
    return tg[0] if len(set(tg)) == 1 else None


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
    # flipbooks: `image smoke:` + a block of only "file.png" / pause N / repeat (the Re-Up's smokeloop, 120 frames)
    for k, line in enumerate(lines):
        m = re.match(r"^image (\S[^=:]*?):\s*$", line)
        if not m:
            continue
        frames, rep = [], False
        for l2 in lines[k + 1:]:
            if not l2.strip():
                continue
            if not l2.startswith(" "):
                break
            s2 = l2.strip()
            mf, mp = re.match(r'"([^"]+)"$', s2), re.match(r"pause\s+([0-9.]+)$", s2)
            if mf:
                frames.append([mf.group(1), 0.0])
            elif mp and frames:
                frames[-1][1] += float(mp.group(1))
            elif s2 == "repeat":
                rep = True
            else:
                frames = None
                break
        if not frames or not all(d > 0 for _, d in frames[:-1]):
            continue
        # PSP memory: a 0.08 s flipbook keeps every 3rd frame (40 of 120 smoke frames, ~1.3 MB of textures) and
        # cross-fades from one to the next so it still moves smoothly
        step = max(1, min(3, round(0.24 / max(frames[0][1], 1e-3))))
        kept = [[frames[i][0], sum(d for _, d in frames[i:i + step])] for i in range(0, len(frames), step)]
        imgs[m.group(1).strip()] = {"flipbook": kept, "repeat": rep}
        for f, _ in kept:
            imgs.setdefault(f, {"file": f, "flip": False})
    imgs["black"] = {"solid": "#000000"}
    return imgs


class _Keys:
    def __init__(self, keys):
        self.keys = keys


def alpha_at(ks, t):
    """the runtime's prop_at for one key list"""
    v = ks[0][1]
    for k, (kt, kv, ki) in enumerate(ks):
        if kt <= t:
            v = kv
            continue
        if k == 0:
            return ks[0][1]
        if ki == "S":
            return ks[k - 1][1]
        f = (t - ks[k - 1][0]) / (kt - ks[k - 1][0])
        if ki == "E":
            f = 1 - (1 - f) ** 3
        return ks[k - 1][1] + (kv - ks[k - 1][1]) * f
    return v


def apply_fades(sc):
    for o in sc.objs:
        if "fade_out" in o:
            t, d = o["fade_out"]
            ks = o["track"].keys
            v = alpha_at(ks["alpha"], t)
            after = [k for k in ks["alpha"] if k[0] > t]
            ks["alpha"] = [k for k in ks["alpha"] if k[0] <= t] + [(t, v, after[0][2] if after else "S"), (t + d, 0.0, "L")]


def cut_keys(ks, t0, t1):
    """The keys that decide the values between t0 and t1."""
    i = max([k for k, key in enumerate(ks) if key[0] <= t0], default=0)
    j = next((k for k, key in enumerate(ks) if key[0] >= t1), len(ks) - 1)
    return ks[i:max(i, j) + 1]


def expand_flipbooks(sc, imgs, end):
    """A shown flipbook becomes one object per frame shown: each appears over the one before (fading in for its
    duration when the flipbook is cross-faded) and goes once the next one is fully in. The one before fades out
    meanwhile, along the curve that keeps the two together as dense as one alone: left at full strength under the new
    frame, see-through smoke thickened over each step and dropped back at its end, a flicker four times a second."""
    out = []
    for o in sc.objs:
        fb = imgs.get(o["img"], {})
        if "flipbook" not in fb:
            out.append(o)
            continue
        frames, keys = fb["flipbook"], o["track"].keys
        alphas = {v for _, v, _ in keys["alpha"]}
        fade = len(alphas) == 1  # an animated alpha on the flipbook itself: plain frame steps
        a = keys["alpha"][0][1]
        t1 = o["t_hide"] if o["t_hide"] is not None else end
        stop = o["fade_out"][0] if "fade_out" in o else t1  # fading out: the frame showing then stays and fades
        t, j = o["t_show"], 0
        while t < stop - 1e-6:
            f, d = frames[j % len(frames)]
            nd = frames[(j + 1) % len(frames)][1]
            # the last frame: the flipbook's own end, or the next frame could not finish fading in before `stop`
            last = (not fb["repeat"] and j == len(frames) - 1) or t + d + (nd if fade else 0) > stop + 1e-6
            hide = t1 if last else min(t + d + (nd if fade else 0), stop)
            # a smoke scene has 400-600 of these: only the keys each needs (the player's defaults cover the rest)
            ks = {p: v if len(v) == 1 else cut_keys(v, t, hide) for p, v in keys.items()
                  if p not in ("zoom", "xzoom", "yzoom", "rotate") or any(kv != DEFAULT[p] for _, kv, _ in v)}
            if fade:
                ks["alpha"] = [(t, 0.0, "S"), (min(t + d, hide), a, "L")] if j > 0 else [(t, a, "S"), (min(t + d, hide), a, "S")]
                if not last:
                    dens = 0.75 * a  # how opaque the frames are where there is smoke
                    ks["alpha"] += [(t + d + nd * f, a * (1 - f) / (1 - dens * f), "L") for f in (0.5, 0.8, 1.0)]
            fo = {"img": f, "layer": o["layer"], "z": o["z"], "t_show": t, "t_hide": hide if hide < t1 or o["t_hide"] is not None else None,
                  "track": _Keys(ks)}
            if "fade_out" in o and last:
                fo["fade_out"] = o["fade_out"]
            out.append(fo)
            if last:
                break
            t += d
            j += 1
    sc.objs = out


# ---------------------------------------------------------------- ATL evaluation
class Px(float):
    """A position given as an integer: Ren'Py takes those as pixels, and floats as a fraction of the screen."""


def position(tok):
    return Px(tok) if re.fullmatch(r"[+-]?\d+", tok) else float(tok)


def as_fraction(p, v):
    """What the timeline stores: positions as a fraction of the screen."""
    return v / (SCREEN_W if p[0] == "x" else SCREEN_H) if isinstance(v, Px) else v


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
                    f = math.cos((1 - f) * math.pi / 2)  # Ren'Py easein
                return type(kv)(pv + (kv - pv) * f)
        return v

    def state_at(self, t):
        return {p: self.value_at(p, t) for p in PROPS}

    def add(self, p, t, v, interp):
        ks = self.keys[p]
        # drop keys after t (a new ATL block replaces the old timeline from t on)
        while len(ks) > 1 and ks[-1][0] > t:
            ks.pop()
        if ks[-1][0] == t and interp == "S":
            if ks[-1][2] == "S":
                ks[-1] = (t, v, "S")
            elif ks[-1][1] != v or type(ks[-1][1]) is not type(v):
                ks.append((t, v, "S"))  # a movement ends here and the next one starts elsewhere
            # else: it starts where the last one ended. Replacing that key made the last one a jump: of two `linear`
            # in a row the first stood still for its whole time and then skipped to its end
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
        elif tok in ("xpos", "ypos"):
            out[tok] = position(tokens[i + 1])
            i += 2
        elif tok in ("xanchor", "yanchor", "zoom", "xzoom", "yzoom", "alpha", "rotate"):
            out[tok] = float(tokens[i + 1])
            if tok.endswith("anchor") and out[tok] and isinstance(position(tokens[i + 1]), Px):
                warn(f"anchor in pixels not supported: {' '.join(tokens)}")
            i += 2
        elif tok in ("xcenter", "ycenter"):  # position of the image's centre: pos v with anchor 0.5
            axis = tok[0]
            out[axis + "pos"] = position(tokens[i + 1])
            out[axis + "anchor"] = 0.5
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
                track.add(p, t, type(v)(cur[p]), "S")  # Ren'Py reads both ends as the target's kind (pixels or fraction)
                track.add(p, t + d, v, interp)
                cur[p] = v
            t += d
        elif head == "pause":
            t += float(toks[1])
            for p, v in prop_assignments(toks[2:], transforms).items():  # `pause 0.3 alpha 0`: waits, then jumps there
                track.add(p, t, v, "S")
                cur[p] = v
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
        self.sub_cs = []  # per line: the Re-Up's `csbox` (True: bare yellow caption, no text box); None = as on entry
        self.cs = None    # csbox as this label leaves it (None: never set here)
        self.amb = []
        self.amb_in = None  # what the scenes before leave playing (resolve_ambience)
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


SCREENS_SUPPORTED = ("search_engine_screen",)  # `call screen`s the player draws itself (runtime draw_laptop)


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


def do_show(sc, name, layer, atl, transforms, imgs, t, behind=None):
    """behind: tag of an image this one is drawn under (show X behind Y), if that image is showing."""
    name = resolve_name(name, imgs)
    for a in list(atl):
        m = re.match(r'\s*im\.Flip\("([^"]+)",\s*horizontal=True', a)
        if m:
            src = Path(m.group(1)).stem.lower()
            flipped = src + " (flipped)"
            imgs.setdefault(flipped, {"file": imgs[src]["file"], "flip": True})
            name = flipped
            atl.remove(a)
    if name not in imgs and " " not in name and (layer, name) in sc.showing:
        name = sc.showing[(layer, name)]["img"]  # `show lynn:` with no attributes: the Lynn showing, new transform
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
    under = sc.showing.get((layer, behind)) if behind else None
    if under is not None and z > under["z"]:
        # Ren'Py inserts the image just below `behind`: everything on this layer from that z up moves up one
        # (relative order of all other objects, past ones included, stays the same)
        zb = under["z"]
        for o in sc.objs:
            if o["layer"] == layer and o["z"] >= zb:
                o["z"] += 1
        sc.z += 1
        z = zb
    obj = {"img": name, "layer": layer, "z": z, "t_show": t, "t_hide": None, "track": Track(t, state)}
    if atl:
        run_atl(atl, obj["track"], t, transforms, dict(state))
    elif old is not None:  # `show nicole angry` mid-walk: the new image takes over the running animation
        for p, ks in old["track"].keys.items():
            obj["track"].keys[p] += [k for k in ks if k[0] > t]
    sc.objs.append(obj)
    sc.showing[(layer, tag)] = obj


def keep_background(sc, body, scenes, menus):
    """A jump clears nothing: a label that shows its characters without any `scene` statement plays in the picture the
    label before left (scene_0013 of the first game, in the school hall; it had them on black). Labels that open with a
    fade to black cover that picture and bring their own."""
    first = next((l.strip() for l in body if l.strip().startswith(("show ", "scene")) and "show screen" not in l), "")
    if any(re.match(r"\s*scene\b", l) for l in body) or not first or "onlayer" in first or first.startswith("show black"):
        return
    before = next((p for p in scenes.values() if sc.label in successors(p, menus)), None)
    for o in sorted(before.showing.values() if before else [], key=lambda o: o["z"]):
        if o["layer"] == "master":
            sc.z += 1
            kept = {"img": o["img"], "layer": "master", "z": sc.z, "t_show": 0.0, "t_hide": None,
                    "track": Track(0.0, o["track"].state_at(1e9))}
            sc.objs.append(kept)
            sc.showing[("master", image_tag(o["img"]))] = kept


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
            nxt = next((k for k in range(i + 1, len(lines)) if lines[k].startswith("label ")), len(lines))
            keep_background(sc, lines[i + 1:nxt], scenes, menus)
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
                behind = None
                mb = re.match(r"(.*?)\s+behind\s+(\w+)$", name)
                if mb:
                    name, behind = mb.group(1).strip(), mb.group(2)
                if kind == "scene":
                    do_scene(sc, layer, sc.t)
                if name:
                    do_show(sc, name, layer, atl, transforms, imgs, sc.t, behind)
                    if name in imgs and "movie" in imgs[name]:
                        sc.events.append((sc.t, "movie", imgs[name]["movie"]))
                warn_transition(sc, withc)
                sc.t += parse_with_pause(withc)
            i = j
            continue
        if head == "hide":
            m = re.match(r"hide\s+(.*?)(?:\s+onlayer\s+(\w+))?(?:\s+(with .*))?$", s)
            name, layer = m.group(1).strip(), m.group(2) or "master"
            md = re.match(r"with\s+(?:Dissolve\s*\(\s*([0-9.]+)\s*\)|dissolve)$", (m.group(3) or "").strip())
            obj = sc.showing.get((layer, image_tag(name))) if md and not name.startswith("screen ") else None
            if obj is not None:
                # `hide X with Dissolve(d)`: X fades out over d while the script waits (Ren'Py's transition is the
                # whole layer cross-fading, which for a hide is exactly this)
                d = float(md.group(1) or 0.5)
                obj["fade_out"] = (sc.t, d)
                do_hide(sc, name, layer, sc.t + d)
                sc.t += d
                i += 1
                continue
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
                # Not the start of the scene: most labels first fade to black, and many show a place or a date for a few
                # seconds (`show ... with Pause(2.9)`), before their voice starts. Setting the clock back to 0 here dropped
                # those pictures and laid the fades over the scene itself.
                # Ren'Py starts audio slightly after the statement; vo position = t - start until the first re-seek.
                vo_start = sc.t + VO_LATENCY
                sc.vo_off = -vo_start
                if vo_start > 0:
                    sc.seeks.append((vo_start, 0.0))  # runtime: start the voice track then
                i += 1
                continue
            m = re.match(r"setWait\(([0-9.]+),\s*([0-9.]+)\)", code)
            if m:
                pending = (float(m.group(1)), float(m.group(2)))
                i += 1
                continue
            m = re.match(r'speak\(\s*(\w+)\s*,\s*"(.*)"\s*\)$', code)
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
                    while sc.seeks and sc.seeks[-1][0] >= sc.t:  # the start planned above has not come yet: this replaces it
                        sc.seeks.pop()
                    sc.seeks.append((sc.t, b))
                    sc.vo_off = b - sc.t
                text = re.sub(r"""\\(["'])""", r"\1", m.group(2))  # \" and \' (\n stays as written: the player reads it)
                t0 = sc.t
                sc.t += max(wait, 0.0)  # {p=wait}{nw}; a negative pause ends immediately
                sc.subs.append((t0, sc.t, chars.get(m.group(1), m.group(1)), text))
                sc.sub_cs.append(sc.cs)
                pending = None
                i += 1
                continue
            # the opening rotates through several first scenes, one per new game (persistent.start_label_jump): the
            # Re-Up's two, passed as ("A", "B"), The Flip Side's five, as (["A", ...]). Written as NEXT alt A,B,...: the
            # player keeps the turn in its own persistent data (the Re-Up starts with the second, The Flip Side with the
            # first: `persistent.start_label_jump`'s first value).
            m = re.match(r'renpy\.jump\(jump_start_label\(\s*\[?((?:\s*"\w+"\s*,?)+)\]?\s*\)\)$', code)
            if m:
                sc.next = ("alt", ",".join(re.findall(r'"(\w+)"', m.group(1))))
                i += 1
                continue
            # the Re-Up's endings: `$ renpy.movie_cutscene("cs0074.webm")` plays a movie full screen and waits for it
            # (the splash screen's are the player's own splash)
            m = re.match(r"""renpy\.movie_cutscene\(\s*["']([^"']+)["']\s*\)$""", code)
            if m and sc.label != "splashscreen":
                mv = m.group(1)
                dur = webm_duration(GAME / mv)
                if dur is None:
                    warn(f"{sc.label}: movie {mv} missing or without a duration")
                else:
                    name = f"cutscene {mv}"
                    imgs.setdefault(name, {"movie": mv, "once": True})
                    do_show(sc, name, "screens", [], transforms, imgs, sc.t)  # over everything, as Ren'Py plays it
                    sc.events.append((sc.t, "movie", mv))
                    sc.t += dur
                    do_hide(sc, name, "screens", sc.t)
                i += 1
                continue
            m = re.match(r"csbox\s*=\s*(True|False)$", code)
            if m:
                sc.cs = m.group(1) == "True"
                i += 1
                continue
            m = re.match(r"renpy\.pause\(([0-9.]+)", code)
            if m:
                sc.t += float(m.group(1))
                i += 1
                continue
            # The Flip Side's secret videos pause the menu music around a movie; the player has stopped it by then
            if re.match(r"renpy\.music\.set_pause\((True|False)\)$", code):
                i += 1
                continue
            # an ending reached in a label not named after it (The Flip Side's scene_S0098, "end_0098")
            m = re.match(r'persistent\.endings\.append\(\s*"end_(\w+)"\s*\)$', code)
            if m:
                sc.ending = m.group(1)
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
        if head == "call" and len(toks) >= 3 and toks[1] == "screen" and toks[2] in SCREENS_SUPPORTED:
            # the Re-Up's laptop: waits for the player to click the one search result, which jumps on
            tg = screen_jump(toks[2])
            if tg:
                sc.next = ("screen", f"{toks[2]},{tg}")
            else:
                warn(f"{sc.label}: screen {toks[2]} has no single Jump target")
            i += 1
            continue
        if head == "jump":
            if not (sc.next and sc.next[0] == "screen"):  # after `call screen`: only reached if the screen returns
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
                    sc.t += float(toks[1].strip("()"))  # also `pause (2.3)`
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
      AMBIN <file>               the ambience still playing from the scene before, for a game loaded in this one
      VOSEEK <t> <vo position>   restart the voice track at this position (the game's drift correction)
      END <id>                   this scene is ending <id> (only when its label isn't end_<id>)
      NEXT <menu|jump|return> <target>
    """
    end = max([s[1] for s in sc.subs] + [sc.t])
    expand_flipbooks(sc, imgs, end)
    apply_fades(sc)
    used = sorted({o["img"] for o in sc.objs})
    ids = {n: k for k, n in enumerate(used)}
    out = [f"SCENE {sc.label} {sc.vo or '-'} {fmt(end)}"]
    for n in used:
        spec = imgs.get(n, {})
        if "solid" in spec:
            a = "SOLID:" + spec["solid"]
        elif "movie" in spec:
            a = ("MOVIE1:" if spec.get("once") else "MOVIE:") + spec["movie"]  # MOVIE1: plays once, MOVIE: loops
        else:
            a = spec.get("file", "MISSING")
        out.append(f"IMG {ids[n]} {a.replace(' ', '%20')} {int(spec.get('flip', False))}")
    for oid, o in enumerate(sc.objs):
        out.append(f"OBJ {oid} {ids[o['img']]} {0 if o['layer'] == 'master' else 1} {o['z']} {fmt(o['t_show'])} {fmt(o['t_hide']) if o['t_hide'] is not None else -1}")
        for p, ks in o["track"].keys.items():
            if p in SPARSE and all(kv == DEFAULT[p] for _, kv, _ in ks):
                continue
            for kt, kv, ki in ks:
                out.append(f"KEY {oid} {p} {fmt(kt)} {fmt(as_fraction(p, kv))} {ki}")
    for (b, e, who, text), cs in zip(sc.subs, sc.sub_cs):
        out.append(f"{'SUBC' if cs else 'SUB'} {fmt(b)} {fmt(e)} {who.replace(' ', '_')} | {text}")
    for t, op, f, fade in sc.amb:
        out.append(f"AMB {fmt(t)} {op} {f.replace(' ', '%20') if op == 'play' else '-'} {fmt(fade)}")
    if sc.amb_in:
        out.append(f"AMBIN {sc.amb_in.replace(' ', '%20')}")
    for t, b in sc.seeks:
        out.append(f"VOSEEK {fmt(t)} {fmt(b)}")
    for t, kind, arg in sc.events:
        out.append(f"EVT {fmt(t)} {kind} {arg}")
    if sc.ending and sc.label != f"end_{sc.ending}":
        out.append(f"END {sc.ending}")
    kind, tgt = sc.next or ("return", None)
    out.append(f"NEXT {kind} {tgt or '-'}")
    path.write_bytes(("\n".join(out) + "\n").encode("utf-8"))


def successors(sc, menus):
    n = sc.next
    if n and n[0] == "jump":
        return [n[1]]
    if n and n[0] == "menu":
        return [o["target"] for o in menus[n[1]]["options"]]
    if n and n[0] == "alt":
        return n[1].split(",")
    if n and n[0] == "screen":
        return [n[1].split(",")[1]]
    return []


SECRET = re.compile(r"scene_0999|scene_S099[789]")  # started from the endings phone, not from the story


def resolve_csbox(scenes, menus):
    """`csbox` is a global that outlives its label (scene_0024 sets it, scene_0025 clears it a few lines in): a label's
    lines before its own first `csbox =` take the value its predecessor left. `default csbox = False`."""
    entry, todo = {"start": False}, ["start"]
    entry.update({l: False for l in scenes if l.startswith("end_") or SECRET.fullmatch(l)})  # reached from the tracker too
    todo += [l for l in entry if l != "start"]
    while todo:
        l = todo.pop()
        sc = scenes.get(l)
        if not sc:
            continue
        out = sc.cs if sc.cs is not None else entry[l]
        for nx in successors(sc, menus):
            if nx not in entry:
                entry[nx] = out
                todo.append(nx)
            elif entry[nx] != out and any(v is None for v in getattr(scenes.get(nx), "sub_cs", [])):
                warn(f"{nx}: csbox differs by the path taken to it")
    for l, sc in scenes.items():
        sc.sub_cs = [entry.get(l, False) if v is None else v for v in sc.sub_cs]


def resolve_ambience(scenes, menus):
    """`play ambient` goes on over the following labels until one stops or replaces it, and Ren'Py's saves restore it. A
    scene that starts none of its own (77 in the first game) was silent when a save in it was loaded: note what it is
    entered with. Paths that disagree (one label in the first game: silence or the office) take whatever plays."""
    todo, seen = [("start", None)], set()
    while todo:
        l, amb = todo.pop()
        if (l, amb) in seen or l not in scenes:
            continue
        seen.add((l, amb))
        sc = scenes[l]
        sc.amb_in = sc.amb_in or amb
        if sc.amb:
            amb = sc.amb[-1][2] if sc.amb[-1][1] == "play" else None
        todo += [(nx, amb) for nx in successors(sc, menus)]


def main(quiet=False):
    scenes, menus, order, imgs, chars, transforms = convert()
    resolve_csbox(scenes, menus)
    resolve_ambience(scenes, menus)
    (OUT / "tl").mkdir(parents=True, exist_ok=True)
    for label in order:
        write_tl(scenes[label], imgs, OUT / "tl" / f"{label}.tl")

    # ---- validation
    labels = set(order)
    for sc in scenes.values():
        if sc.next and sc.next[0] in ("jump", "alt", "screen"):
            for tg in successors(sc, menus):
                if tg not in labels:
                    warn(f"{sc.label}: jump to missing label {tg}")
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
        todo += successors(scenes[l], menus)
    unreachable = sorted(labels - reach - {"splashscreen"})
    endings = sorted(l for l in labels if l.startswith("end_") or scenes[l].ending)
    used_imgs = sorted({o["img"] for sc in scenes.values() for o in sc.objs})

    story = {
        "start": "start",
        "scenes": {l: {"vo": scenes[l].vo, "next": scenes[l].next, "subs": len(scenes[l].subs)} for l in order},
        "menus": menus,
        "endings": endings,
        "characters": chars,
        "images_used": {n: imgs.get(n) for n in used_imgs},
    }
    (OUT / "story.json").write_bytes((json.dumps(story, indent=1)).encode("utf-8"))
    # runtime-friendly menu file: MENU <id> / OPT <target> | <text>
    ml = []
    for mid, m in menus.items():
        ml.append(f"MENU {mid}")
        ml += [f"OPT {o['target']} | {o['text'].replace(chr(10), chr(92) + 'n')}" for o in m["options"]]
    (OUT / "tl" / "menus.txt").write_bytes(("\n".join(ml) + "\n").encode("utf-8"))
    dedup = sorted(set(problems))
    rep = [
        f"labels: {len(order)}  menus: {len(menus)}  endings: {len(endings)}  subtitles: {sum(len(s.subs) for s in scenes.values())}",
        f"objects: {sum(len(s.objs) for s in scenes.values())}  images used: {len(used_imgs)}",
        f"reachable from start: {len(reach)}  unreachable: {unreachable}",
        f"problems ({len(dedup)}):",
    ] + ["  " + p for p in dedup]
    (OUT / "report.txt").write_bytes(("\n".join(rep) + "\n").encode("utf-8"))
    if not quiet:
        print("\n".join(rep[:4]))
        for p in dedup[:40]:
            print("  " + p)
    return rep


if __name__ == "__main__":
    main()
