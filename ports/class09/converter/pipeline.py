"""Class of '09 PSP converter: turns the user's own copy of a game into a ready memory-stick folder.
Handles Class of '09, Class of '09: The Re-Up and Class of '09: The Flip Side (converter/profiles.py says which is
which).

Nothing from the game ships with the converter. Every converted file is made here, on the user's machine, from
their installed copy; the converter itself contains only our player program (payload/DATA.PSP), its PARAM.SFO,
the conversion tools and the MIT-licensed unrpyc decompiler. The game folder is only ever read.

    run(game_dir, out_dir, log=print, progress=None, cancel=None) -> path of PSP/GAME/<game id>
"""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(getattr(sys, "_MEIPASS", Path(__file__).resolve().parent))  # PyInstaller unpack dir, or source dir
TOOLS = HERE / "tools" if (HERE / "tools").exists() else HERE.parent / "tools"
PAYLOAD = HERE / "payload"
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(HERE / "third_party" / "unrpyc"))
from pack import is_packed, write_pack  # noqa: E402  (tools/ is on the path now)
sys.path.insert(0, str(Path(__file__).resolve().parent))
import profiles  # noqa: E402


class Cancelled(Exception):
    pass


class ConvertError(Exception):
    """A problem the user can fix (wrong folder, missing ffmpeg...): the message is shown as is."""


# ---------------------------------------------------------------- finding things
def find_game(path):
    """The game/ folder inside whatever the user picked: the install folder, game/ itself, or a macOS .app.
    Any supported game; game_profile() then says which one it is."""
    p = Path(path).expanduser()
    if not p.exists():
        raise ConvertError(f"The folder {p} doesn't exist.")
    def walk():  # a few levels down only: picking a whole drive must not scan all of it
        base = len(p.parts)
        for r, d, f in os.walk(p):
            if len(Path(r).parts) - base >= 6:
                d[:] = []
            if "script.rpyc" in f and Path(r).name == "game":
                yield Path(r)
    import itertools
    other = None
    for c in itertools.chain([p, p / "game"], walk()):
        if (c / "script.rpyc").is_file():
            try:
                prof = game_profile(c)
            except ConvertError as e:  # another Ren'Py game next to the right one (a "GOG Games" folder): keep looking
                other = other or e
                continue
            missing = [r for r in prof["required"] if not (c / r).exists()]
            if missing:
                raise ConvertError(f"This looks like {prof['short']}, but some files are missing:\n  " + "\n  ".join(missing)
                                   + "\nTry verifying or reinstalling the game.")
            return c
    if other:
        raise other
    raise ConvertError(f"Couldn't find a Class of '09 game (the first game, The Re-Up or The Flip Side) in {p}.\nPick the folder the game is "
                       "installed in (the one containing the 'game' folder).")


def game_profile(game):
    """Which supported game a game/ folder holds (from its compiled script; see profiles.py)."""
    try:
        prof = profiles.detect(game)
    except Exception as e:
        raise ConvertError(f"Couldn't read {Path(game) / 'script.rpyc'} ({e}). Is this the original, unmodified game?")
    if not prof:
        raise ConvertError(f"The game in {Path(game).parent} isn't one this converter knows. It converts "
                           + ", ".join(p["short"] for p in reversed(profiles.PROFILES)) + ".")
    return prof


def find_ffmpeg():
    """Bundled ffmpeg (next to the app) first, then one on PATH. Checks the encoders the conversion needs."""
    exe = ".exe" if sys.platform == "win32" else ""
    for d in (HERE / "bin", Path(sys.executable).parent, Path(sys.executable).parent / "bin"):
        f, p = d / f"ffmpeg{exe}", d / f"ffprobe{exe}"
        if f.is_file() and p.is_file():
            break
    else:
        f, p = shutil.which("ffmpeg"), shutil.which("ffprobe")
        if not f or not p:
            raise ConvertError("ffmpeg wasn't found. It should come with the converter; reinstall it, "
                               "or install ffmpeg and make sure it is on your PATH.")
        f, p = Path(f), Path(p)
    kw = {"creationflags": 0x08000000} if sys.platform == "win32" else {}
    enc = subprocess.run([str(f), "-hide_banner", "-encoders"], capture_output=True, text=True, **kw).stdout
    need = [e for e in ("libx264", "libmp3lame", "mpeg1video") if e not in enc]
    if need:
        raise ConvertError(f"The ffmpeg at {f} is missing: {', '.join(need)}. A full (GPL) ffmpeg build is needed.")
    return f, p


# ---------------------------------------------------------------- steps
def decompile(game, work, log, name="script"):
    """<name>.rpyc -> work/decompiled/<name>.rpy (copied first: unrpyc writes next to its input)."""
    import unrpyc
    d = work / "decompiled"
    d.mkdir(parents=True, exist_ok=True)
    src = d / f"{name}.rpyc"
    shutil.copy2(game / f"{name}.rpyc", src)
    out = d / f"{name}.rpy"
    if out.exists():
        out.unlink()
    ctx = unrpyc.Context()
    unrpyc.decompile_rpyc(src, ctx, overwrite=True)
    if ctx.state != "ok" or not out.exists():
        log("\n".join(ctx.log_contents[-20:]))
        raise ConvertError(f"Couldn't read the game's {name}.rpyc. Is this the original, unmodified game?")
    return out


def make_icons(game, media, prof):
    """XMB icon (144x80) and background (480x272) from the title screen art and logo."""
    from PIL import Image, ImageEnhance, ImageFilter
    media.mkdir(parents=True, exist_ok=True)
    src = Image.open(game / prof["xmb_bg"])
    if "A" in src.getbands():  # the Re-Up's menu_bg.png: opaque, but stored with alpha
        bg = Image.new("RGB", src.size)
        bg.paste(src.convert("RGB"), mask=src.getchannel("A"))
    else:
        bg = src.convert("RGB")
    # background: whole title art, a touch darker so XMB text stays readable
    pic = bg.resize((480, 272), Image.LANCZOS)
    ImageEnhance.Brightness(pic).enhance(0.85).save(media / "PIC1.PNG", optimize=True)
    # icon: the art's right part with the logo big on it
    if prof["icon_crop"]:
        icon = bg.crop(prof["icon_crop"]).resize((144, 80), Image.LANCZOS)
    else:
        icon = bg.crop((bg.width - bg.height * 144 // 80, 0, bg.width, bg.height)).resize((144, 80), Image.LANCZOS)
        lg = Image.open(game / prof["logo"]).convert("RGBA")
        lg = lg.crop(lg.getbbox())  # The Flip Side's logo has margins as wide as itself
        lg.thumbnail((118, 70), Image.LANCZOS)
        icon.paste(lg, ((144 - lg.width) // 2, (80 - lg.height) // 2), lg)
    icon.filter(ImageFilter.UnsharpMask(1.0, 60, 1)).save(media / "ICON0.PNG", optimize=True)


def write_pbp(out, sfo, icon0, pic1, data_psp):
    """EBOOT.PBP: 'PBP' header with 8 section offsets, then PARAM.SFO, ICON0, ICON1, PIC0, PIC1, SND0, DATA.PSP, PSAR."""
    parts = [Path(sfo).read_bytes(), Path(icon0).read_bytes(), b"", b"", Path(pic1).read_bytes(), b"",
             Path(data_psp).read_bytes(), b""]
    offs, pos = [], 8 + 4 * 8
    for p in parts:
        offs.append(pos)
        pos += len(p)
    with open(out, "wb") as f:
        f.write(b"\x00PBP" + struct.pack("<I", 0x00010000) + struct.pack("<8I", *offs))
        for p in parts:
            f.write(p)


def package(assets, media, dest, log, prof):
    """Copy the runtime files into PSP/GAME/<game id> (same selection as tools/package.sh); saves are kept."""
    dest.mkdir(parents=True, exist_ok=True)
    keep = 0
    for src in assets.rglob("*"):
        if not src.is_file():
            continue
        rel = src.relative_to(assets)
        name, top = rel.name, rel.parts[0]
        if name.startswith("_") or top in ("saves",) or name in ("persist.txt", "hwvideo.txt", "game.txt") or name.endswith(".log"):
            continue
        if src.suffix == ".png" and top != "fonts":
            continue  # images ship as .c9t
        if src.suffix == ".m1v" and str(rel).replace("\\", "/") != "video/newmessage.m1v":
            continue
        if is_packed(rel.as_posix()):
            continue  # in data.pak
        t = dest / rel
        t.parent.mkdir(parents=True, exist_ok=True)
        if not t.exists() or t.stat().st_size != src.stat().st_size or t.stat().st_mtime < src.stat().st_mtime:
            shutil.copy2(src, t)
        keep += 1
    n = write_pack(assets, dest / "data.pak")  # timelines + textures in one file: no 32 KB cluster slack per file
    for f in list(dest.rglob("*")):  # loose copies from an older install would only waste space now
        if f.is_file() and is_packed(f.relative_to(dest).as_posix()):
            f.unlink()
    log(f"Packed {n} timelines and textures into data.pak")
    profiles.write_game_txt(dest / "game.txt", prof)  # the player's identity: save data name, title, menu layout
    profiles.write_sfo(media / "PARAM.SFO", prof["title"], prof["disc_id"])
    write_pbp(dest / "EBOOT.PBP", media / "PARAM.SFO", media / "ICON0.PNG", media / "PIC1.PNG", PAYLOAD / "DATA.PSP")
    log(f"Wrote {keep} files and EBOOT.PBP")


def folder_size(p):
    return sum(f.stat().st_size for f in Path(p).rglob("*") if f.is_file())


def work_dir(prof):
    """Intermediate files (as big as the converted game): on this computer, never on the memory stick (slow, and they
    could fill it); one folder per game."""
    if sys.platform == "win32":
        base = Path(os.environ.get("LOCALAPPDATA") or Path.home() / "AppData" / "Local")
    elif sys.platform == "darwin":
        base = Path.home() / "Library" / "Caches"
    else:
        base = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache")
    return base / "Class09Converter" / "work" / prof["id"]


def work_stamp(game):
    """What the intermediate files depend on: this converter and the game's script. A stopped run leaves them for the
    next one, which takes every finished file as it is; after an update of either they would be the wrong ones."""
    h = hashlib.sha256()
    if getattr(sys, "frozen", False):  # packaged app: the tools are inside the program file
        st = os.stat(sys.executable)
        h.update(f"{st.st_size} {st.st_mtime_ns}".encode())
    else:
        for f in sorted(TOOLS.glob("*.py")) + [Path(__file__), Path(profiles.__file__)]:
            h.update(f.read_bytes())
    for n in ("script.rpyc", "screens.rpyc"):
        h.update((game / n).read_bytes())
    return h.hexdigest()


def open_work(work, game):
    """The work folder, emptied first unless a stopped run of this same converter and game left it."""
    stamp, f = work_stamp(game), work / "stamp.txt"
    if work.is_dir() and not (f.is_file() and f.read_text(encoding="ascii", errors="replace") == stamp):
        shutil.rmtree(work, ignore_errors=True)
        if work.is_dir() and any(work.iterdir()):
            raise ConvertError(f"Couldn't clear old temporary files. Please delete this folder and try again:\n{work}")
    work.mkdir(parents=True, exist_ok=True)
    f.write_bytes(stamp.encode("ascii"))


def check_space(out, dest, work, need):
    """Fail before the long conversion, not after it, when the destination or this computer's disk is too full. The
    intermediate files take a little more than the converted game."""
    need_work = need + 40_000_000
    def disk(p):
        while not p.exists() and p != p.parent:
            p = p.parent
        return p
    def size(p):
        return folder_size(p) if p.is_dir() else 0
    o, w = disk(out), disk(work)
    same = os.stat(o).st_dev == os.stat(w).st_dev
    have = shutil.disk_usage(o).free + size(dest) + (size(work) if same else 0)  # an older install is replaced
    todo = [(out, have, need + need_work if same else need)]
    if not same:
        todo.append((work.parent, shutil.disk_usage(w).free + size(work), need_work))
    for where, have, need in todo:
        if have < need:
            raise ConvertError(f"There isn't enough free space in {where}: about {need // 1_000_000} MB is needed, "
                               f"{have // 1_000_000} MB is available.")


# ---------------------------------------------------------------- the whole run
def run(game_dir, out_dir, log=print, progress=None, cancel=None, keep_work=False):
    """Convert. progress(fraction 0..1, message); cancel() -> True to stop between items."""
    t0 = time.time()
    game = find_game(game_dir)
    prof = game_profile(game)
    out = Path(out_dir).expanduser()
    install = game.parent.resolve()
    if out.resolve() == install or install in out.resolve().parents:
        raise ConvertError("Please choose an output folder outside the game's install folder.")
    dest = out / "PSP" / "GAME" / prof["id"]
    work = work_dir(prof)
    check_space(out, dest, work, prof["install"])
    ffmpeg, ffprobe = find_ffmpeg()
    open_work(work, game)
    log(f"Game: {prof['short']} ({game})")
    log(f"Output: {out}")

    def prog(frac, msg):
        if cancel and cancel():
            raise Cancelled()
        if progress:
            progress(frac, msg)

    prog(0.0, "Reading the game's script")
    script = decompile(game, work, log)
    screens = decompile(game, work, log, "screens")

    prog(0.02, "Building scene timelines")
    import extract
    extract.configure(game, script, work / "story")
    rep = extract.main(quiet=True)
    log(rep[0])
    if len(rep) > 4:  # none in the known versions of the games: a statement or a name extract.py does not understand
        log("Warning: parts of this version's script weren't understood and may look or sound wrong on the PSP:")
        for line in rep[4:24]:
            log(line)

    import assets
    assets.configure(game, work / "assets", work / "story" / "tl", ffmpeg, ffprobe,
                     progress=lambda d, t, m: prog(0.05 + 0.90 * d / t, m), screens=screens, profile=prof["key"],
                     mpeg1=False)
    assets.main([p.stem for p in (work / "story" / "tl").glob("*.tl")])

    prog(0.96, "Making the XMB icon")
    make_icons(game, work / "media", prof)
    prog(0.97, "Writing the PSP folder")
    package(work / "assets", work / "media", dest, log, prof)
    if not keep_work:
        shutil.rmtree(work, ignore_errors=True)
    if prof["key"] == "c09":  # converter 1.0 kept its intermediate files in the output folder
        shutil.rmtree(out / ".c09-work", ignore_errors=True)
    mb = folder_size(dest) / 1e6
    log(f"Done in {(time.time() - t0) / 60:.0f} min: {dest} ({mb:.0f} MB)")
    prog(1.0, "Done")
    return dest
