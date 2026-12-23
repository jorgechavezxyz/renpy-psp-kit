"""Press random buttons in converted games on the desktop player, several runs at once.

    python3 -I input_fuzz.py <player> <PSP/GAME/ID> [more games] [--seconds 45] [--jobs 6] [--presses 300] [--seed 1]
                             [--start LABEL:SECONDS]

Best with a player built with the address and undefined-behaviour sanitizers (docs/06-testing.md). Every run gets its own
folder for saves and settings, half of them with a save to continue from (--start: a scene shortly before a choice reaches
more menus), and logs the menu it is in after each press. The report counts those: a crash found nothing if no button was
ever pressed. Prints the seed of every run that crashed or hung, so it can be repeated. Exit code 1 if any did.
"""
import argparse
import collections
import random
import re
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

BUTTONS = ["UP", "DOWN", "LEFT", "RIGHT"] * 4 + ["OK"] * 9 + ["BACK"] * 3 + ["START"] * 3 + ["SELECT", "L", "L", "TRI"]
BAD = re.compile(r"runtime error|ERROR: \w*Sanitizer")


def script(seed, presses):
    r = random.Random(seed)
    out = ["wait 5"]
    for _ in range(presses):
        out.append("press " + r.choice(BUTTONS))
        if r.random() < .12:
            out.append("wait %.2f" % r.choice([.1, .3, .9]))
        if r.random() < .01:
            out += ["hold R", "wait 0.8", "release R"]
        out.append("log fuzz")
    return "\n".join(out + ["quit"]) + "\n"


def one(player, game, seed, a):
    with tempfile.TemporaryDirectory() as td:
        d = Path(td)
        (d / "s.txt").write_text(script(seed, a.presses))
        if a.start and seed % 2:
            label, t = a.start.rsplit(":", 1)
            (d / "saves").mkdir()
            for i in (0, 1, 3):
                (d / f"saves/slot{i}.txt").write_text(f"{label} {float(t):.1f} {1700000000 + i}\nTest: a line\n")
        try:
            p = subprocess.run([player, game, "--script", "s.txt"], cwd=d, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               timeout=a.presses * .5 + 60)
            return p.returncode, p.stdout.decode("utf-8", "replace")
        except subprocess.TimeoutExpired as e:
            return "hang", (e.stdout or b"").decode("utf-8", "replace")


def main():
    ap = argparse.ArgumentParser(description="Random button presses on the desktop player")
    ap.add_argument("player")
    ap.add_argument("games", nargs="+")
    ap.add_argument("--seconds", type=float, default=45, help="start no new run after this long")
    ap.add_argument("--jobs", type=int, default=6)
    ap.add_argument("--presses", type=int, default=300)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--start", help="LABEL:SECONDS of a scene to put in the save slots (one game at a time)")
    a = ap.parse_args()
    if a.start and len(a.games) > 1:
        sys.exit("--start names a scene of one game: run the games one by one.")
    player = str(Path(a.player).resolve())
    end = time.time() + a.seconds
    failed = 0

    def worker(k):
        game, res, seed = a.games[k % len(a.games)], [], a.seed + k
        while time.time() < end:
            res.append((seed, *one(player, str(Path(game).resolve()), seed, a)))
            seed += a.jobs
        return game, res

    total = collections.defaultdict(lambda: [0, 0, collections.Counter()])
    with ThreadPoolExecutor(a.jobs) as ex:
        for game, res in ex.map(worker, range(max(a.jobs, len(a.games)))):
            t = total[game]
            for seed, code, log in res:
                states = re.findall(r"SCRIPT state (\d+)", log)
                t[0] += 1
                t[1] += len(states)
                t[2].update(states)
                err = [x for x in log.splitlines() if BAD.search(x)]
                if code != 0 or err or not states:
                    failed += 1
                    print(f"FAILED {Path(game).name} seed {seed}: exit {code}, {len(states)} presses"
                          + "".join(f"\n  {x[:200]}" for x in err[:3] or log.splitlines()[-3:]))
    for game, (n, presses, states) in total.items():
        print(f"{Path(game).name}: {n} runs, {presses} presses, menus reached "
              + ", ".join(f"{k} ({v})" for k, v in sorted(states.items(), key=lambda x: int(x[0]))))
    print(f"{failed} failed runs")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
