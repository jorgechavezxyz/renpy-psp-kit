"""Audit a converted game folder (PSP/GAME/<ID>) before it goes on a memory stick. Read-only.

    python3 -I audit_install.py <PSP/GAME/ID folder>

Reads the runtime formats in docs/03-architecture.md (data.pak or loose tl/*.tl and *.c9t, images/crop.txt, gui/gui.txt)
and reports:
  problems (exit code 1)
    - a voice track, ambience track, image, movie or jump/menu target that a timeline names but the folder lacks
    - textures over 512 px (the PSP's limit), truncated or unreadable textures
    - images stored clearly larger than they are ever drawn (wasted RAM and card space)
    - formats the player can't use or that shouldn't ship: loose PNGs, WebM, OGG, WAV, TTF; MP3s at odd sample rates
    - PMF movies that aren't 480x272 H.264 (needs ffprobe)
    - an ending that endings.txt doesn't list; keyframes or voice positions that go back in time
    - leftovers: macOS ._* files, .DS_Store, half-written _part_* files
  notes
    - pictures that are hidden before they are shown. A few are normal (the script replaces them at once); dozens mean the
      extractor's scene clock is wrong. In the Class of '09 games it restarted where the voice starts: 73 and 70 such
      pictures in two of the games, 3 and 0 after the fix
    - files no timeline uses (menu art and splash movies are normal here; long lists mean wasted card space)
    - size by folder, texture and audio totals, card space with 32 KB clusters

It checks the converter's output against itself. It can't tell whether the script was converted correctly: for that,
extract must report 0 problems, and the player's --scenetest and --jumptest must pass.
"""
import collections
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

SCALE = 272 / 270          # images are stored at 0.25 scale (1080 -> 270) and drawn on 272 lines
CLUSTER = 32 * 1024        # memory stick allocation unit
OVERSIZE = 1.15            # stored this much larger than the largest drawn size, in both directions = wasted
SKIP = ("saves/", "persist.txt", "hwvideo.txt")


class Install:
    def __init__(self, root):
        self.root = Path(root)
        self.pak, self.packed = {}, b""
        p = self.root / "data.pak"
        if p.exists():
            self.packed = b = p.read_bytes()
            if b[:4] != b"C9PK":
                sys.exit(f"{p} is not a data.pak")
            n, _ = struct.unpack_from("<II", b, 4)
            q = 12
            for _ in range(n):
                off, size = struct.unpack_from("<II", b, q)
                z = b.index(b"\0", q + 8)
                self.pak[b[q + 8:z].decode("utf-8")] = (off, size)
                q = z + 1
        self.loose = {f.relative_to(self.root).as_posix(): f.stat().st_size for f in self.root.rglob("*") if f.is_file()}
        self.names = set(self.pak) | set(self.loose)

    def read(self, rel):
        if rel in self.pak:
            off, size = self.pak[rel]
            return self.packed[off:off + size]
        return (self.root / rel).read_bytes()

    def text(self, rel):
        return self.read(rel).decode("utf-8") if rel in self.names else ""


def asset_rel(spec):
    """Original path -> converted path; mirrors asset_rel() in player.c."""
    s = spec.replace("%20", "_").replace(" ", "_").lower()
    root, ext = os.path.splitext(s)
    return root + ".png" if ext in (".jpg", ".jpeg", ".webp") else s


def read_timelines(inst, bad, used, never):
    """Check every reference; return {texture: largest scale it is drawn at}."""
    tls = sorted(n for n in inst.names if n.startswith("tl/") and n.endswith(".tl"))
    labels = {n[3:-3] for n in tls}
    scale = collections.defaultdict(float)

    def need(rel, kind, where):
        used.add(rel)
        if rel not in inst.names:
            bad[f"missing {kind}"].append(f"{where}: {rel}")
            return False
        return True

    def target(t, where):
        if t and t not in labels:
            bad["missing jump target"].append(f"{where}: {t}")

    menus = {}
    cur = None
    for line in inst.text("tl/menus.txt").splitlines():
        if line.startswith("MENU "):
            cur = menus.setdefault(line[5:].strip(), [])
        elif line.startswith("OPT ") and cur is not None:
            cur.append(line[4:].split(" | ", 1)[0].strip())
    for m, opts in menus.items():
        if not opts:
            bad["menu without options"].append(m)
        for t in opts:
            target(t, m)

    endings = {l[2:].split("\t", 1)[0].strip() for l in inst.text("endings.txt").splitlines() if l.startswith("E ")}
    for n in tls:
        where = n[3:-3]
        last_seek, last_key = -1.0, {}
        imgs, objs, keys = {}, {}, collections.defaultdict(lambda: collections.defaultdict(list))
        for line in inst.text(n).splitlines():
            f = line.split(" ")
            if f[0] == "IMG":
                imgs[f[1]] = f[2]
            elif f[0] == "OBJ":
                objs[f[1]] = f[2]
                if 0 <= float(f[6]) <= float(f[5]):
                    never.append(f"{where}: {imgs.get(f[2], '?')} shown at {f[5]}, hidden at {f[6]}")
            elif f[0] == "KEY":
                if float(f[3]) < last_key.get((f[1], f[2]), -1.0):
                    bad["keyframes that go back in time"].append(f"{where}: object {f[1]} {f[2]} at {f[3]}")
                last_key[f[1], f[2]] = float(f[3])
                keys[f[1]][f[2]].append(abs(float(f[4])))
            elif f[0] == "SCENE" and f[2] != "-":
                need(asset_rel(f[2]), "voice track", where)
            elif f[0] == "AMB" and f[2] == "play":
                need(asset_rel(f[3]), "ambience", where)
            elif f[0] == "AMBIN":                # the ambience already playing when the scene starts (for loaded saves)
                need(asset_rel(f[1]), "ambience", where)
            elif f[0] == "EVT" and f[2] == "movie":
                base = os.path.splitext(asset_rel(f[3]))[0]
                need(f"video/{base}.pmf", "movie", where)
                used.update({f"video/{base}.mp3", f"video/{base}.m1v"})
            elif f[0] == "END" and endings and f[1] not in endings:
                bad["ending not in endings.txt"].append(f"{where}: {f[1]}")
            elif f[0] == "VOSEEK":
                if float(f[1]) < last_seek:
                    bad["voice positions out of order"].append(f"{where}: {f[1]} after {last_seek}")
                last_seek = float(f[1])
            elif f[0] == "NEXT":
                a = f[2] if len(f) > 2 else ""
                if f[1] == "menu" and a not in menus:
                    bad["missing menu"].append(f"{where}: {a}")
                elif f[1] == "jump":
                    target(a, where)
                elif f[1] == "alt":          # A,B: alternates on each new game
                    for t in a.split(","):
                        target(t, where)
                elif f[1] == "screen":       # screen,label it leaves for
                    target(a.split(",")[-1], where)
        for oid, iid in objs.items():
            spec = imgs.get(iid, "")
            if not spec or spec.startswith("SOLID:"):
                continue
            if spec.startswith("MOVIE"):     # MOVIE:file (loops) / MOVIE1:file (plays once)
                base = os.path.splitext(asset_rel(spec.split(":", 1)[1]))[0]
                need(f"video/{base}.pmf", "movie", where)
                used.update({f"video/{base}.mp3", f"video/{base}.m1v"})
                continue
            tex = os.path.splitext(asset_rel(spec))[0] + ".c9t"
            if need(tex, "image", where):
                k = keys[oid]
                z = max(k["zoom"] or [1.0])
                scale[tex] = max(scale[tex], z * max(k["xzoom"] or [1.0]), z * max(k["yzoom"] or [1.0]))
    return tls, menus, scale


def check_textures(inst, scale, bad):
    crops = {}
    for line in inst.text("images/crop.txt").splitlines():  # name x y w h full_w full_h (names have no spaces)
        f = line.split()
        if len(f) >= 7:
            crops[f[0]] = tuple(map(float, f[1:7]))
    total, count, matched, over = 0, 0, 0, []
    for name in sorted(n for n in inst.names if n.endswith(".c9t")):
        h = inst.read(name)[:16]
        if len(h) < 16 or h[:4] != b"C9T1":
            bad["unreadable texture"].append(name)
            continue
        w, hh, fmt = struct.unpack_from("<III", h, 4)
        bpp = 4 if fmt else 2
        total += w * hh * bpp
        count += 1
        if w > 512 or hh > 512:
            bad["texture over 512 px"].append(f"{name} {w}x{hh}")
        crop = crops.get(name[:-4] + ".png")
        if crop and name in scale:
            matched += 1
            dw, dh = crop[2] * scale[name] * SCALE, crop[3] * scale[name] * SCALE
            if w > dw * OVERSIZE + 2 and hh > dh * OVERSIZE + 2:
                over.append(((w * hh - dw * dh) * bpp, f"{name} {w}x{hh}, drawn at most {dw:.0f}x{dh:.0f}"))
    for waste, what in sorted(over, reverse=True):
        bad["texture larger than ever drawn"].append(f"{what}: {waste / 1024:.0f} KB wasted")
    return total, count, matched


def probe(path, entries):
    r = subprocess.run(["ffprobe", "-v", "error", "-show_entries", entries, "-of", "json", str(path)],
                       capture_output=True, text=True)
    return json.loads(r.stdout or "{}")


def check_media(inst, bad):
    kinds, seconds = collections.Counter(), 0.0
    rels = sorted(r for r in inst.loose if r.lower().endswith((".mp3", ".pmf")))
    with ThreadPoolExecutor(4) as ex:  # ffprobe runs as its own process; a few at once
        infos = ex.map(lambda r: probe(inst.root / r, "stream=codec_name,width,height,sample_rate,channels:"
                                                      "format=duration,bit_rate"), rels)
    for rel, j in zip(rels, infos):
        s, fm = (j.get("streams") or [{}])[0], j.get("format", {})
        ext = os.path.splitext(rel)[1].lower()
        if ext == ".mp3":
            rate = s.get("sample_rate")
            kinds[f"{rate} Hz, {s.get('channels')} ch, ~{round(int(fm.get('bit_rate', 0)) / 8000) * 8} kbps"] += 1
            seconds += float(fm.get("duration", 0))
            if rate not in ("44100", "22050"):
                bad["MP3 sample rate the player can't mix"].append(f"{rel}: {rate} Hz")
        elif ext == ".pmf":
            if inst.read(rel)[:4] != b"PSMF":
                bad["movie without a PSMF header"].append(rel)
                continue
            if (s.get("codec_name"), s.get("width"), s.get("height")) != ("h264", 480, 272):
                bad["movie is not 480x272 H.264"].append(f"{rel}: {s}")
    return kinds, seconds


def main():
    if len(sys.argv) != 2 or not Path(sys.argv[1]).is_dir():
        sys.exit(__doc__)
    inst = Install(sys.argv[1])
    bad, used, never = collections.defaultdict(list), set(), []
    tls, menus, scale = read_timelines(inst, bad, used, never)
    if not tls:
        sys.exit("No timelines (data.pak or tl/*.tl) in this folder: is it a converted game?")
    tex_bytes, tex_count, matched = check_textures(inst, scale, bad)
    for rel in sorted(inst.loose):
        ext = os.path.splitext(rel)[1].lower()
        if ext in (".webm", ".ogg", ".opus", ".wav", ".ttf", ".otf", ".jpg", ".webp") or \
           (ext == ".png" and not rel.startswith("fonts/")):   # font atlases stay PNG
            bad["file that shouldn't ship"].append(rel)
        elif rel.rsplit("/", 1)[-1].startswith(("._", "_part_", ".DS_Store")):
            bad["leftover file"].append(rel)
    kinds, seconds = check_media(inst, bad) if shutil.which("ffprobe") else ({}, 0)

    by = collections.Counter()
    files = {r: s for r, s in inst.loose.items() if not r.startswith(SKIP)}
    for rel, size in files.items():
        by[rel.split("/")[0]] += size
    print(f"{inst.root.name}: {len(tls)} timelines, {len(menus)} menus, {sum(map(len, menus.values()))} choices")
    print("size (MB): " + ", ".join(f"{k} {v / 1e6:.1f}" for k, v in by.most_common()))
    card = sum((s + CLUSTER - 1) // CLUSTER * CLUSTER for s in files.values())
    print(f"total {sum(files.values()) / 1e6:.1f} MB in {len(files)} files, {card / 1e6:.1f} MB on a card with 32 KB clusters")
    print(f"textures: {tex_count}, {tex_bytes / 1e6:.1f} MB if all were in memory; {len(scale)} used by scenes, {matched} checked against drawn size")
    if kinds:
        print(f"audio: {seconds / 3600:.1f} h; " + "; ".join(f"{k} x{v}" for k, v in kinds.most_common(6)))
    else:
        print("audio and video formats not checked (no ffprobe on PATH)")
    media = {n for n in inst.names if re.search(r"\.(c9t|mp3|pmf|m1v)$", n)}
    unused = sorted(media - used)
    gui = [n for n in unused if n.startswith("gui/")]  # the player loads these by name
    unused = [n for n in unused if not n.startswith("gui/")]
    print(f"\nnot named by any timeline: {len(gui)} gui/ textures (loaded by name) and {len(unused)} other files "
          "(menu sounds, splash and menu movies belong here)")
    for n in unused[:40]:
        print(f"  {n}")
    if len(unused) > 40:
        print(f"  ... {len(unused) - 40} more")
    print(f"\npictures hidden before they are shown: {len(never)}" + (" (dozens: check the extractor's scene clock)" if len(never) > 20 else ""))
    for x in never[:10]:
        print(f"  {x}")
    print()
    for k, v in sorted(bad.items()):
        print(f"PROBLEM {k}: {len(v)}")
        for x in v[:25]:
            print(f"  {x}")
    print("no problems found" if not bad else f"{sum(map(len, bad.values()))} problems")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
