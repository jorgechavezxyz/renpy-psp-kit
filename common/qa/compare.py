"""Compare Ren'Py reference frames with the port's renders at the same vo times.

Usage: compare.py <label> [ref_dir]
Renders the port with `player --shots` at each reference timestamp, then writes:
  build/compare/<label>_sheet.png   rows of [Ren'Py | port | abs diff x4]
  and prints per-frame mean absolute error (0-255) for the picture area above the text box and overall.
"""
import glob
import os
import re
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
label = sys.argv[1]
ref_dir = Path(sys.argv[2] if len(sys.argv) > 2 else os.path.expanduser("~/c09ref_frames"))
out = ROOT / "build" / "compare"
out.mkdir(parents=True, exist_ok=True)

refs = sorted(glob.glob(str(ref_dir / f"ref_{label}_*.png")))
times = [re.search(r"_(\d+\.\d+)\.png$", r).group(1) for r in refs]
# reference stamps are vo positions; convert to scene-script time using the timeline's VOSEEK table
seeks = [tuple(map(float, l.split()[1:3])) for l in (ROOT / "build/assets/tl" / f"{label}.tl").read_text().splitlines() if l.startswith("VOSEEK")]
if not seeks or seeks[0][0] > 0:
    seeks.insert(0, (0.0, 0.0)) if not seeks or seeks[0][1] != 0.0 else None


def vo_to_t(v):
    t_best = None
    for k, (ts, b) in enumerate(seeks):
        t_end = seeks[k + 1][0] if k + 1 < len(seeks) else 1e9
        t = ts + (v - b)
        if ts <= t < t_end:
            t_best = t
    return t_best if t_best is not None else v


shot_t = [f"{vo_to_t(float(t)):.3f}" for t in times]
subprocess.run([str(ROOT / "build/desktop/player"), str(ROOT / "build/assets"), label, "--shots", ",".join(shot_t)],
               cwd=out, check=True, stderr=subprocess.DEVNULL)

rows = []
print(f"{'time':>8} {'picture MAE':>12} {'overall MAE':>12}")
for r, t in zip(refs, times):
    ref = Image.open(r).convert("RGB").resize((480, 270), Image.LANCZOS)
    ref_full = Image.new("RGB", (480, 272))
    ref_full.paste(ref, (0, 1))
    port = Image.open(out / f"shot_{label}_{float(shot_t[times.index(t)]):07.3f}.png").convert("RGB")
    a, b = np.asarray(ref_full, dtype=np.int16), np.asarray(port, dtype=np.int16)
    diff = np.abs(a - b)
    pic = diff[1:1 + 200].mean()  # above the text box
    print(f"{t:>8} {pic:12.1f} {diff.mean():12.1f}")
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
