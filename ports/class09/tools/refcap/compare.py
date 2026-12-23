"""Compare Ren'Py reference frames (zz_refcap.rpy) with the port's renders at the same times.

Usage: compare.py <label> [ref_dir] [--player FILE] [--assets DIR] [--out DIR]
  --assets  a converted game (PSP/GAME/<ID>, with data.pak) or a development assets folder (loose tl/*.tl)
Renders the port with `player --shots` at each reference timestamp, then writes:
  <out>/<label>_sheet.png   rows of [Ren'Py | port | abs diff x4]
  and prints per-frame mean absolute error (0-255) for the picture area above the text box and overall.
Frames named ref_<label>_<t>.png carry the voice position; ref_<label>_s<t>.png (C09_CLOCK=scene) the scene's own time.
"""
import argparse
import glob
import re
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve()
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE.parents[1]), str(HERE.parents[1] / "tools")]  # pack.py: a port's tools/ or the kit's common/tools/
import pack  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("label")
ap.add_argument("ref_dir", nargs="?", default="~/c09ref_frames")
ap.add_argument("--player", default=ROOT / "build/desktop/player")
ap.add_argument("--assets", default=ROOT / "build/assets")
ap.add_argument("--out", default=ROOT / "build/compare")
a = ap.parse_args()
label, ref_dir = a.label, Path(a.ref_dir).expanduser()
player, assets, out = (Path(p).expanduser().resolve() for p in (a.player, a.assets, a.out))
out.mkdir(parents=True, exist_ok=True)

refs = sorted(glob.glob(str(ref_dir / f"ref_{label}_*.png")))
if not refs:
    sys.exit(f"no ref_{label}_*.png in {ref_dir}")
marks = [re.search(r"_(s?)(\d+\.\d+)\.png$", r).groups() for r in refs]
# voice positions are converted to the scene's time using the timeline's VOSEEK table
rel = f"tl/{label}.tl"
tl = (assets / rel).read_text(encoding="utf-8") if (assets / rel).exists() else pack.read_pack(assets / "data.pak")[rel].decode("utf-8")
seeks = [tuple(map(float, l.split()[1:3])) for l in tl.splitlines() if l.startswith("VOSEEK")]
if not seeks or (seeks[0][0] > 0 and seeks[0][1] != 0.0):
    seeks.insert(0, (0.0, 0.0))


def vo_to_t(v):
    t_best = None
    for k, (ts, b) in enumerate(seeks):
        t_end = seeks[k + 1][0] if k + 1 < len(seeks) else 1e9
        t = ts + (v - b)
        if ts <= t < t_end:
            t_best = t
    return t_best if t_best is not None else v


shot_t = [f"{float(t) if scene else vo_to_t(float(t)):.3f}" for scene, t in marks]
subprocess.run([str(player), str(assets), label, "--shots", ",".join(shot_t)],
               cwd=out, check=True, stderr=subprocess.DEVNULL)

rows = []
print(f"{'time':>8} {'picture MAE':>12} {'overall MAE':>12}")
for r, (scene, t), st in zip(refs, marks, shot_t):
    ref = Image.open(r).convert("RGB").resize((480, 270), Image.LANCZOS)
    ref_full = Image.new("RGB", (480, 272))
    ref_full.paste(ref, (0, 1))
    port = Image.open(out / f"shot_{label}_{float(st):07.3f}.png").convert("RGB")
    a, b = np.asarray(ref_full, dtype=np.int16), np.asarray(port, dtype=np.int16)
    diff = np.abs(a - b)
    pic = diff[1:1 + 200].mean()  # above the text box
    print(f"{scene + t:>8} {pic:12.1f} {diff.mean():12.1f}")
    d = Image.fromarray(np.clip(diff * 4, 0, 255).astype(np.uint8))
    row = Image.new("RGB", (480 * 3, 272))
    for i, im in enumerate((ref_full, port, d)):
        row.paste(im, (480 * i, 0))
    rows.append(row)
sheet = Image.new("RGB", (480 * 3, 272 * len(rows)))
for i, row in enumerate(rows):
    sheet.paste(row, (0, 272 * i))
sheet.save(out / f"{label}_sheet.png")
print("sheet:", out / f"{label}_sheet.png")
