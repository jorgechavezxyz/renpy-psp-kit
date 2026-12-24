"""Class of '09 PSP Converter: window app (no arguments) or command line. Converts Class of '09,
Class of '09: The Re-Up or Class of '09: The Flip Side (the game is recognised from its script; each installs to its
own folder).

    c09convert                          open the window
    c09convert --game DIR --out DIR     convert without a window
"""
import argparse
import os
import queue
import string
import sys
import threading
import traceback
from pathlib import Path

import pipeline

APP = "Class of '09 PSP Converter"
VERSION = "1.5.1"


# ---------------------------------------------------------------- guesses for the two folders
GAME_DIRS = ["Class of '09", "Class of '09 The Re-Up", "Class of '09 - The Re-Up", "Class of 09 The Re-Up",
             "Class of '09 The Flip Side", "Class of '09 - The Flip Side", "Class of 09 The Flip Side"]


def guess_game():
    """The first install found, in the order the games came out (any can be picked in the window)."""
    home = Path.home()
    cands = []
    for n in GAME_DIRS:
        if sys.platform == "win32":
            for d in ("C", "D", "E"):
                cands += [Path(f"{d}:/GOG Games/{n}"), Path(f"{d}:/Program Files (x86)/GOG Galaxy/Games/{n}"),
                          Path(f"{d}:/Program Files (x86)/Steam/steamapps/common/{n}"),
                          Path(f"{d}:/Program Files/Steam/steamapps/common/{n}"),
                          Path(f"{d}:/SteamLibrary/steamapps/common/{n}")]
        else:
            cands += [home / "Documents" / n, home / "Applications" / f"{n}.app", Path(f"/Applications/{n}.app"),
                      home / "GOG Games" / n, home / "Library/Application Support/Steam/steamapps/common" / n]
    for c in cands:
        try:
            pipeline.find_game(c)
            return str(c)
        except Exception:
            pass
    return ""


def find_memory_sticks():
    """Mounted drives that look like a PSP memory stick (have a PSP folder)."""
    roots = []
    if sys.platform == "win32":
        roots = [Path(f"{l}:/") for l in string.ascii_uppercase if l not in "AB" and Path(f"{l}:/PSP").is_dir()]
    elif sys.platform == "darwin":
        v = Path("/Volumes")
        roots = [p for p in v.iterdir() if (p / "PSP").is_dir()] if v.exists() else []
    else:
        for base in (Path("/media") / os.environ.get("USER", ""), Path("/run/media") / os.environ.get("USER", "")):
            if base.is_dir():
                roots += [p for p in base.iterdir() if (p / "PSP").is_dir()]
    return [str(r) for r in roots]


def installed_title(dest):
    """The game a finished conversion installed (its game.txt), for the messages."""
    try:
        for line in (Path(dest) / "game.txt").read_text(encoding="utf-8").splitlines():
            if line.startswith("title "):
                return line[6:]
    except OSError:
        pass
    return "The game"


def default_out():
    sticks = find_memory_sticks()
    return sticks[0] if sticks else str(Path.home() / "Desktop" / "Class of 09 for PSP")


# ---------------------------------------------------------------- command line
def cli(args):
    def progress(f, msg):
        print(f"\r[{f * 100:5.1f}%] {msg[:60]:<60}", end="", flush=True)
    try:
        dest = pipeline.run(args.game, args.out, log=lambda m: print("\n" + m), progress=progress, keep_work=args.keep_work)
    except pipeline.ConvertError as e:
        print(f"\n{e}")
        return 1
    on_stick = any(str(dest).startswith(s) for s in find_memory_sticks())
    print(f"\n{installed_title(dest)} is installed on your memory stick." if on_stick else
          f"\nCopy the PSP folder in {args.out} to the root of your memory stick.")
    return 0


# ---------------------------------------------------------------- window
def gui():
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk

    root = tk.Tk()
    root.title(APP)
    root.minsize(560, 430)
    pad = {"padx": 12, "pady": 4}
    events = queue.Queue()
    state = {"running": False, "cancel": False}

    ttk.Label(root, text=APP, font=("TkDefaultFont", 15, "bold")).grid(row=0, column=0, columnspan=3, sticky="w", padx=12, pady=(12, 0))
    ttk.Label(root, text="Makes a PSP version of Class of '09, The Re-Up or The Flip Side from your own copy. "
                         "Nothing is downloaded, and your game folder is never changed. Each game installs to its "
                         "own folder with its own saves, so all of them can be on one memory stick.", wraplength=520).grid(row=1, column=0, columnspan=3, sticky="w", **pad)

    game_v, out_v = tk.StringVar(value=guess_game()), tk.StringVar(value=default_out())

    def pick(var, title):
        d = filedialog.askdirectory(title=title, initialdir=var.get() or str(Path.home()))
        if d:
            var.set(d)
    ttk.Label(root, text="Game folder").grid(row=2, column=0, sticky="w", **pad)
    ttk.Entry(root, textvariable=game_v, width=48).grid(row=2, column=1, sticky="we", pady=4)
    ttk.Button(root, text="Choose…", command=lambda: pick(game_v, "Where is the game installed? (Class of '09, The Re-Up or The Flip Side)")).grid(row=2, column=2, **pad)
    ttk.Label(root, text="Save to").grid(row=3, column=0, sticky="w", **pad)
    ttk.Entry(root, textvariable=out_v, width=48).grid(row=3, column=1, sticky="we", pady=4)
    ttk.Button(root, text="Choose…", command=lambda: pick(out_v, "Memory stick, or a folder to copy from later")).grid(row=3, column=2, **pad)
    ttk.Label(root, text="Pick your memory stick to install straight onto it (saves on it are kept), "
                         "or any folder to copy its PSP folder over later.", foreground="#666", wraplength=520
              ).grid(row=4, column=0, columnspan=3, sticky="w", padx=12)

    bar = ttk.Progressbar(root, maximum=1000)
    bar.grid(row=5, column=0, columnspan=3, sticky="we", padx=12, pady=(12, 2))
    status = ttk.Label(root, text="Ready. Converting takes about 15–30 minutes, mostly the cutscenes.")
    status.grid(row=6, column=0, columnspan=3, sticky="w", padx=12)
    logbox = tk.Text(root, height=8, width=70, state="disabled", font=("TkFixedFont", 10))
    logbox.grid(row=7, column=0, columnspan=3, sticky="nsew", padx=12, pady=6)
    btn = ttk.Button(root, text="Convert")
    btn.grid(row=8, column=2, sticky="e", padx=12, pady=(0, 12))
    root.columnconfigure(1, weight=1)
    root.rowconfigure(7, weight=1)

    def log(msg):
        logbox.configure(state="normal"); logbox.insert("end", msg + "\n"); logbox.see("end"); logbox.configure(state="disabled")

    def worker(game, out):
        try:
            dest = pipeline.run(game, out, log=lambda m: events.put(("log", m)),
                                progress=lambda f, m: events.put(("prog", (f, m))), cancel=lambda: state["cancel"])
            events.put(("done", str(dest)))
        except pipeline.Cancelled:
            events.put(("cancelled", None))
        except pipeline.ConvertError as e:
            events.put(("error", str(e)))
        except Exception:
            events.put(("crash", traceback.format_exc()))

    def start():
        if state["running"]:
            state["cancel"] = True; btn.configure(state="disabled"); status.configure(text="Stopping after the current file…")
            return
        state.update(running=True, cancel=False)
        btn.configure(text="Stop"); bar["value"] = 0
        threading.Thread(target=worker, args=(game_v.get(), out_v.get()), daemon=True).start()

    def finish():
        state["running"] = False
        btn.configure(text="Convert", state="normal")

    def pump():
        try:
            while True:
                kind, val = events.get_nowait()
                if kind == "log":
                    log(val)
                elif kind == "prog":
                    bar["value"] = int(val[0] * 1000); status.configure(text=val[1])
                elif kind == "done":
                    finish(); bar["value"] = 1000; status.configure(text="Done!")
                    on_stick = any(val.startswith(s) for s in find_memory_sticks())
                    messagebox.showinfo(APP, f"{installed_title(val)} is installed on your memory stick. Enjoy!" if on_stick else
                                        f"Done! Copy the PSP folder from\n{Path(val).parents[2]}\nto the root of your memory stick.")
                elif kind == "cancelled":
                    finish(); status.configure(text="Stopped. Converting again picks up where it left off.")
                elif kind in ("error", "crash"):
                    finish(); status.configure(text="Stopped by a problem.")
                    log(val)
                    messagebox.showerror(APP, val if kind == "error" else "Something went wrong. The details are in the log box.")
        except queue.Empty:
            pass
        root.after(100, pump)

    btn.configure(command=start)
    root.after(100, pump)
    root.mainloop()


def main():
    for name in ("stdout", "stderr"):  # windowed Windows build has no console: printing must not crash
        if getattr(sys, name) is None:
            setattr(sys, name, open(os.devnull, "w"))
        elif hasattr(getattr(sys, name), "reconfigure"):  # a folder name the console's code page lacks must not either
            getattr(sys, name).reconfigure(errors="replace")
    ap = argparse.ArgumentParser(description=APP)
    ap.add_argument("--game", help="folder the game is installed in (Class of '09, The Re-Up or The Flip Side)")
    ap.add_argument("--out", help="memory stick or output folder")
    ap.add_argument("--keep-work", action="store_true", help="keep the intermediate files")
    ap.add_argument("--version", action="version", version=VERSION)
    args = ap.parse_args()
    if args.game or args.out:
        if not (args.game and args.out):
            ap.error("--game and --out go together")
        return cli(args)
    gui()
    return 0


if __name__ == "__main__":
    import multiprocessing
    multiprocessing.freeze_support()  # unrpyc imports multiprocessing; needed in frozen Windows builds
    sys.exit(main())
