"""Run converted games in PPSSPP without touching them: the every-scene test and, if given, a scripted session, all at once.

    python3 -I ppsspp_test.py <PSP/GAME/ID> [more games] [--script FILE] [--start LABEL:SECONDS] [--timeout 120]

Each test gets its own copy under a temporary game id (its own saves and save data), deleted afterwards. PPSSPP stays open
when a game has quit, so the end is read from player.log and PPSSPP is closed then. --script is an inputscript.txt
(docs/06-testing.md) that ends in `log ...` and `quit`; its `log` lines are printed. --start puts a save in the automatic slot and slot 1.
Exit code 1 if a test did not reach its end or logged a failure.
"""
import argparse
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

APP = "/Applications/PPSSPPSDL.app/Contents/MacOS/PPSSPPSDL"
FAIL = re.compile(r"\bfail|missing|did not load|cannot |error", re.I)


def main():
    ap = argparse.ArgumentParser(description="Scene test and scripted session in PPSSPP")
    ap.add_argument("games", nargs="+")
    ap.add_argument("--script")
    ap.add_argument("--start", help="LABEL:SECONDS (one game at a time)")
    ap.add_argument("--logs", help="keep the players' logs in this folder")
    ap.add_argument("--timeout", type=float, default=120)
    ap.add_argument("--ppsspp", default=APP)
    ap.add_argument("--memstick", default="~/.config/ppsspp/PSP", help="PPSSPP's PSP folder")
    a = ap.parse_args()
    if a.start and len(a.games) > 1:
        sys.exit("--start names a scene of one game: run the games one by one.")
    logs = sum(x.startswith("log ") for x in Path(a.script).read_text().splitlines()) if a.script else 0
    if a.script and not logs:
        sys.exit("The script needs at least one `log` line, just before `quit`: that is how its end is seen.")
    psp = Path(a.memstick).expanduser()
    runs, made, ok = [], [], True
    try:
        for n, g in enumerate(a.games):
            for kind in ("scenes", "script") if a.script else ("scenes",):
                gid = f"KITTEST{n}" + ("S" if kind == "scenes" else "P")
                d, sd = psp / "GAME" / gid, psp / "SAVEDATA" / (gid + "DATA")
                if d.exists() or sd.exists():
                    sys.exit(f"{d} or {sd} is already there (an interrupted run?): look at it, then delete it yourself.")
                made += [d, sd]
                shutil.copytree(g, d, ignore=shutil.ignore_patterns("saves", "persist.txt", "hwvideo.txt", "player.log", "._*"))
                t = (d / "game.txt").read_text(encoding="utf-8")
                (d / "game.txt").write_bytes(re.sub(r"(?m)^id .*$", f"id {gid}", t).encode("utf-8"))
                if kind == "scenes":
                    (d / "scenetest").write_bytes(b"")
                else:
                    shutil.copyfile(a.script, d / "inputscript.txt")
                    if a.start:
                        label, at = a.start.rsplit(":", 1)
                        (d / "saves").mkdir()
                        for i in (0, 1):
                            (d / f"saves/slot{i}.txt").write_text(f"{label} {float(at):.1f} {1700000000 + i}\nTest: a line\n")
                p = subprocess.Popen([a.ppsspp, str(d / "EBOOT.PBP")], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                runs.append((Path(g).name, kind, d / "player.log", p, time.time()))
        for name, kind, log, p, t0 in runs:
            done = False
            last, since = "", time.time()
            while time.time() - t0 < a.timeout and p.poll() is None and not done:
                time.sleep(1)
                t = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
                if t != last:
                    last, since = t, time.time()
                # a script is over when its last `log` line is there and the player has stopped writing (it logs its exit)
                done = "SCENETEST DONE" in t if kind == "scenes" else t.count("SCRIPT ") >= logs and time.time() - since > 4
            if p.poll() is None:
                p.kill()
            p.wait()
            lines = log.read_text(encoding="utf-8", errors="replace").splitlines() if log.exists() else []
            bad = [x for x in lines if FAIL.search(x)]
            if a.logs:
                Path(a.logs).mkdir(parents=True, exist_ok=True)
                (Path(a.logs) / f"{name}-{kind}.log").write_text("\n".join(lines) + "\n", encoding="utf-8")
            ok &= done and not bad
            print(f"{name} {kind}: {'finished' if done else 'DID NOT FINISH'}")
            for x in [x for x in lines if "SCENETEST DONE" in x or x.startswith(("SCRIPT ", "wake:"))] + bad[:10]:
                print(f"  {x[:200]}")
    finally:
        for r in runs:
            if r[3].poll() is None:
                r[3].kill()
                r[3].wait()
        for d in made:  # only the folders made above
            if d.exists():
                shutil.rmtree(d)
    print("all passed" if ok else "SOME TESTS FAILED")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
