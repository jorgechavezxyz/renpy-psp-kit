"""Look for a game's own text in what is about to be published. Run it before every push to a public repository.

    python3 -I check_content.py --game DIR [--game DIR ...] [--repo DIR] [--range A..B] [FILE ...]

--game   text of the game: decompiled scripts, converted timelines, endings... (*.rpy, *.tl, *.txt are read, subfolders
         too). It is only read, and never printed beyond the words that matched.
--repo   git repository to check (default: this folder). Without --range, its uncommitted changes, staged ones and new
         files included; with it, what those commits add.
FILE     more files to check whole, e.g. a compiled player (the text inside a binary is searched too).

Reports runs of 5 words in a row that the game also has, and home folders and e-mail addresses. Exit code 1 if there are
any. Everyday phrases and the game's title match by chance: read each hit. A clean result covers text only, not images,
audio or anything reworded.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

RUN = 5
PRIVATE = re.compile(r"/Users/\w+|/home/\w+|C:\\Users\\\w+|[\w.+-]+@[\w-]+\.\w+")
PUBLIC = ("noreply@", "@users.noreply.github.com", "git@")


def words(s):
    # letters only: runs of numbers (coordinates, tables) match by chance all the time
    return re.findall(r"[a-z][a-z']*", s.lower().replace("\u2019", "'"))


def runs(s):
    w = words(s)
    return (tuple(w[i:i + RUN]) for i in range(len(w) - RUN + 1))


def git(repo, *args):
    return subprocess.run(["git", "-C", str(repo), *args], check=True, capture_output=True).stdout.decode("utf-8", "replace")


def added(repo, rng):
    """(file, line) for every line the changes add."""
    diff = git(repo, "diff", "--no-ext-diff", "--no-color", "-U0", rng or "HEAD")
    name = "?"
    for line in diff.split("\n"):
        if line.startswith("+++ "):
            name = line[6:]
        elif line.startswith("+"):
            yield name, line[1:]
    if not rng:
        for f in git(repo, "ls-files", "--others", "--exclude-standard", "-z").split("\0"):
            if f:
                yield from whole(Path(repo) / f, f)


def whole(path, name):
    b = path.read_bytes()
    if b"\0" in b:  # binary: its printable strings
        for m in re.finditer(rb"[\x20-\x7e]{8,}", b):
            yield name, m.group().decode()
    else:
        for line in b.decode("utf-8", "replace").split("\n"):
            yield name, line


def main():
    ap = argparse.ArgumentParser(description="Look for game text and private details in changes")
    ap.add_argument("--game", action="append", required=True)
    ap.add_argument("--repo", default=".")
    ap.add_argument("--range", default=None)
    ap.add_argument("files", nargs="*")
    a = ap.parse_args()
    known, n = set(), 0
    for g in a.game:
        for f in Path(g).expanduser().rglob("*"):
            if f.suffix in (".rpy", ".tl", ".txt") and f.is_file():
                n += 1
                for line in f.read_text(encoding="utf-8", errors="replace").split("\n"):
                    known.update(runs(line))
    if not known:
        sys.exit("No game text found in the --game folders: nothing to compare with.")
    checked = hits = 0
    seen = set()
    lines = list(added(a.repo, a.range))
    for f in a.files:
        lines += whole(Path(f), f)
    for name, line in lines:
        checked += 1
        found = [" ".join(r) for r in runs(line) if r in known]
        found += [m.group() for m in PRIVATE.finditer(line) if not any(p in m.group() for p in PUBLIC)]
        for x in found:
            if (name, x) not in seen:
                seen.add((name, x))
                hits += 1
                print(f"{name}: {x}")
    print(f"{checked} lines checked against {n} files of game text: {hits} to look at")
    sys.exit(1 if hits else 0)


if __name__ == "__main__":
    main()
