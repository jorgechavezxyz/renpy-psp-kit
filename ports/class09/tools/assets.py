"""Convert game assets for the runtime.

Usage: assets.py [scene_label ...]     (no labels = every scene in build/story/tl)

Naming rule (mirrored in the runtime, see asset_path() in player.c):
    original game-relative path -> lowercase, spaces -> '_', images get a .png extension.
    e.g. 'images/school front.jpg' -> build/assets/images/school_front.png
Images are scaled by 0.25 (1920x1080 -> 480x270). Flips are applied at runtime.
"""
import contextlib
import re
import subprocess
import sys
from pathlib import Path
from PIL import Image

sys.path.insert(0, str(Path(__file__).parent))
from fontbake import bake  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
GAME = Path.home() / "Documents" / "Class of '09" / "game"
TL = ROOT / "build" / "story" / "tl"
OUT = ROOT / "build" / "assets"
SCALE = 0.25
try:  # re-pack textures when this converter changes (not available inside a packaged app)
    _SELF_MTIME = Path(__file__).stat().st_mtime
except OSError:
    _SELF_MTIME = 0
FFMPEG, FFPROBE = "ffmpeg", "ffprobe"
SCREENS = ROOT / "reference" / "decompiled" / "screens.rpy"  # decompiled screens.rpyc (endings, credits)


def _run(*a, **k):
    """subprocess.run without a console window popping up per ffmpeg call on Windows (converter app)"""
    if sys.platform == "win32":
        k.setdefault("creationflags", 0x08000000)  # CREATE_NO_WINDOW
    return subprocess.run(*a, **k)


PROGRESS = None  # converter app: callable(done, total, message)


PROFILE = "c09"  # converter/profiles.py key: which game's menus and extras to convert
MPEG1 = True  # also make every cutscene's .m1v, the software fallback of test builds (package.sh KEEP_M1V=1)


def configure(game, out, tl, ffmpeg="ffmpeg", ffprobe="ffprobe", progress=None, screens=None, profile="c09", mpeg1=True):
    """Point the converter at a game folder, timelines and an output folder (converter app)."""
    global GAME, OUT, TL, FFMPEG, FFPROBE, PROGRESS, SCREENS, PROFILE, MPEG1
    PROFILE, MPEG1 = profile, mpeg1
    if screens:
        SCREENS = Path(screens)
    GAME, OUT, TL = Path(game), Path(out), Path(tl)
    FFMPEG, FFPROBE, PROGRESS = str(ffmpeg), str(ffprobe), progress
    CROPS.clear()


def out_name(rel: str) -> Path:
    p = Path(rel.lower().replace(" ", "_"))
    if p.suffix in (".jpg", ".jpeg", ".webp", ".png"):
        p = p.with_suffix(".png")
    return OUT / p


def find_src(rel: str) -> Path:
    """A game file by the name the script uses. The scripts are loose about case ('audio/ambience/house_ambience.mp3'
    is audio/Ambience/House_Ambience.mp3) and Ren'Py ignores it, so a case-sensitive disk needs a search."""
    p = GAME / rel
    if p.exists():
        return p
    q = GAME
    for part in Path(rel).parts:
        hit = [f for f in q.iterdir() if f.name.lower() == part.lower()] if q.is_dir() else []
        if not hit:
            return p  # opening it names the missing file
        q = hit[0]
    return q


@contextlib.contextmanager
def finished(dst: Path):
    """Write to a temporary name and rename when done: a file cut short (stopped, disk full) must not pass for a
    finished one in the next run, which skips what exists. '_' names are never packaged."""
    tmp = dst.with_name("_part_" + dst.name)
    yield tmp
    tmp.replace(dst)


CROPS = {}  # out-relative path -> (x, y, full_w, full_h) at 480x270 scale
HALF_RES = ("smokeloop/",)  # the Re-Up's smoke flipbook frames: soft, screen-wide and 40 of them, kept at half size


def slim(im):
    """The Flip Side: two kinds of full-screen picture that cost more than they show. A solid one (white.png) needs only
    8x8 pixels, which the player stretches. A few cut-ins and rooms are opaque except for alpha 249-254 or a handful of
    edge pixels: on black (what is behind them) they look the same as an opaque texture, at half the memory."""
    if im.width * im.height <= 64:
        return im
    if all(lo == hi for lo, hi in im.getextrema()):
        return im.crop((0, 0, 8, 8))
    hist = im.getchannel("A").histogram()
    clear = sum(hist[:255])
    if im.width >= 480 and clear and (not sum(hist[:240]) or clear < im.width * im.height // 1000):
        return Image.alpha_composite(Image.new("RGBA", im.size, (0, 0, 0, 255)), im)
    return im


def conv_image(rel):
    """Scale by 0.25, then crop to the visible (alpha > 0) box. Textures are padded to powers of two on PSP, so a
    150x270 sprite costs 256x512 but its ~150x250 visible part only 256x256: cropping cuts texture memory ~2.6x.
    The offset and full size go to images/crop.txt so placement and rotation stay exact."""
    dst = out_name(rel)
    key = dst.relative_to(OUT).as_posix()  # same key on every OS (the runtime looks it up with /)
    if dst.exists() and key in CROPS:
        return
    dst.parent.mkdir(parents=True, exist_ok=True)
    im = Image.open(find_src(rel)).convert("RGBA")
    im = im.resize((max(1, round(im.width * SCALE)), max(1, round(im.height * SCALE))), Image.LANCZOS)
    box = im.getchannel("A").getbbox() or (0, 0, 1, 1)
    CROPS[key] = (box[0], box[1], box[2] - box[0], box[3] - box[1], im.width, im.height)
    im = im.crop(box)
    if key.startswith(HALF_RES):  # the runtime stretches a texture to its crop box, so it may be smaller
        im = im.resize((max(1, round(im.width / 2)), max(1, round(im.height / 2))), Image.LANCZOS)
    if im.width > 512 or im.height > 512:  # PSP texture limit; only 4K backgrounds shown at zoom ~0.5 hit this
        f = 512 / max(im.width, im.height)
        im = im.resize((round(im.width * f), round(im.height * f)), Image.LANCZOS)
    if PROFILE == "flip":
        im = slim(im)
    im.save(dst, optimize=True)


def load_crops():
    f = OUT / "images" / "crop.txt"
    if f.exists():
        for line in f.read_text(encoding="utf-8").splitlines():
            k, *v = line.split(" ")
            if len(v) == 6:
                CROPS[k] = tuple(map(int, v))


def save_crops():
    f = OUT / "images" / "crop.txt"
    # path  visible-box x y w h  full w h   (all in 480x270-scale px; the texture itself may be smaller)
    # bytes: LF and UTF-8 on every OS (write_text would give CRLF in the ANSI code page on Windows)
    f.write_bytes("".join(k + " " + " ".join(map(str, v)) + "\n" for k, v in sorted(CROPS.items()) if not k.startswith("gui/")).encode("utf-8"))


def _mp3_info(src):
    """(sample rate, channels, bit rate) of an MP3, or None for anything else."""
    r = _run([FFPROBE, "-v", "error", "-select_streams", "a:0", "-show_entries", "stream=codec_name,sample_rate,channels,bit_rate",
              "-of", "csv=p=0", str(src)], capture_output=True, text=True)
    f = r.stdout.strip().split(",")
    if len(f) != 4 or f[0] != "mp3" or not all(x.isdigit() for x in f[1:]):
        return None
    return int(f[1]), int(f[2]), int(f[3])


def _loudness(src, af=""):
    """(mean over all channels, peak) of a sound file in dB, or None if ffmpeg does not say."""
    r = _run([FFMPEG, "-nostdin", "-hide_banner", "-i", str(src), "-map", "0:a:0", "-af", af + "volumedetect", "-f", "null", "-"],
             capture_output=True, text=True, encoding="utf-8", errors="replace")
    m = re.search(r"mean_volume: (-?[0-9.]+) dB.*max_volume: (-?[0-9.]+) dB", r.stderr, re.S)
    return (float(m[1]), float(m[2])) if m else None


HALF = "aformat=sample_fmts=fltp:channel_layouts=stereo,pan=mono|c0=0.5*c0+0.5*c1"


def mono_filter(src):
    """Stereo to mono at the same loudness. How much a plain mix loses depends on how alike the two sides are, so the room
    sounds came out from 2 dB softer to 2.6 dB louder against the voices than on the PC: measure both, make up the
    difference (as far as the highest peak allows)."""
    a, b = _loudness(src), _loudness(src, HALF + ",")
    gain = max(0.0, min(12.0, a[0] - b[0], -1.0 - b[1])) if a and b else 0.0
    return f"{HALF},volume={gain:.2f}dB"


def conv_audio(rel, mono=False):
    dst = out_name(rel)
    if dst.exists():
        return
    dst.parent.mkdir(parents=True, exist_ok=True)
    src = find_src(rel)
    # an MP3 already at or under the target bit rate is shipped as it is: re-encoding it could only add loss and
    # bytes (15 of the voice tracks are 64 kbps / 22 kHz, which a 96 kbps / 44.1 kHz encode made 1.5x bigger).
    # The runtime plays 44.1 and 22.05 kHz (upsampling the latter 2x).
    info = _mp3_info(src)
    if info and info[0] in (44100, 22050) and (info[1] == 1 or not mono) and info[2] <= (64000 if mono else 96000):
        import shutil
        with finished(dst) as tmp:
            shutil.copyfile(src, tmp)
        return
    args = [FFMPEG, "-y", "-loglevel", "error", "-i", str(src), "-ar", "44100"]
    args += ["-af", mono_filter(src), "-ac", "1", "-b:a", "64k"] if mono else ["-b:a", "96k"]
    with finished(dst) as tmp:
        _run(args + [str(tmp)], check=True)


LCD_SRC = (126, 39, 334, 177)   # the Sidekick's screen (with its thin rim) in the cropped choice_window, 473x223
LCD_DST = (110, 36, 348, 182)   # widened into the black bezel: clear of the camera dot (x ~105) and the logos


def widen_lcd(im):
    """The original screen is ~205 px wide at PSP size, too narrow for the choice text. Stretch it (rim and
    gradient included) over the surrounding black bezel, so it reads as the same phone with a bigger screen."""
    lcd = im.crop(LCD_SRC).resize((LCD_DST[2] - LCD_DST[0], LCD_DST[3] - LCD_DST[1]), Image.LANCZOS)
    im = im.copy(); im.paste(lcd, LCD_DST[:2])
    return im


def conv_gui(rel, name, manifest):
    """Full-screen overlays are cropped to their visible box; the manifest keeps the offset (480x270 screen px)."""
    dst = OUT / "gui" / f"{name}.png"
    im = Image.open(find_src(rel)).convert("RGBA")
    if name == "logo" and PROFILE == "flip":
        # The Flip Side's 5500x3000 logo is on the title screen at zoom 0.16-0.18 (880x480 and up) and in the pause menu
        # at size (700, 395): the player stretches this one texture to both
        im = im.resize((880, 480), Image.LANCZOS)
    if name == "logo" and PROFILE == "reup":
        # the Re-Up's pause menu shows its 5500x3000 logo (wide transparent margins) at size (700, 395): stretched
        # whole, so it is converted at that size and not cropped (the first game's 580x395 has no margins)
        im = im.resize((round(700 * SCALE), round(395 * SCALE)), Image.LANCZOS)
    w, h = max(1, round(im.width * SCALE)), max(1, round(im.height * SCALE))
    if name == "logo" and PROFILE == "reup":
        w, h = im.width, im.height
    im = im.resize((w, h), Image.LANCZOS)
    box = im.getbbox() or (0, 0, 1, 1)
    if name == "logo" and PROFILE in ("reup", "flip"):
        box = (0, 0, w, h)
    if rel.endswith(("main_menu.png", "menu_bg.png")) or "game_menu" in rel or name == "hover_bar":
        box = (0, 0, w, h)
    im = im.crop(box)
    if name == "choice_window" and PROFILE != "flip":
        im = widen_lcd(im)
    shown = im.width, im.height  # the manifest keeps the size it is drawn at
    if im.width > 512 or im.height > 512:  # PSP texture limit; the player stretches the texture to the manifest size
        f = 512 / max(im.width, im.height)
        im = im.resize((round(im.width * f), round(im.height * f)), Image.LANCZOS)
    dst.parent.mkdir(parents=True, exist_ok=True)
    im.save(dst, optimize=True)
    manifest.append(f"{name} {box[0]} {box[1]} {shown[0]} {shown[1]}")


GUI_ITEMS = [
    ("gui/textbox.png", "textbox"), ("gui/choice_window.png", "choice_window"), ("gui/main_menu.png", "main_menu"),
    ("gui/ClassOf09logo.png", "logo"), ("gui/nvl.png", "nvl"), ("gui/ending_tracker/text_access.png", "text_access"),
    ("gui/ending_tracker/ending_tracker_pda.png", "et_pda"), ("gui/ending_tracker/base_screen.png", "et_base"),
    ("gui/ending_tracker/screen_overlay.png", "et_overlay"), ("gui/ending_tracker/faceplate.png", "et_faceplate"),
    ("gui/ending_tracker/highlight_bar.png", "et_highlight"), ("gui/ending_tracker/texting_back.png", "et_back"),
    ("gui/ending_tracker/texting_scrollbar.png", "et_scroll"), ("gui/ending_tracker/confirm_bubble.png", "et_bubble"),
    ("gui/game_menu.png", "game_menu"), ("gui/about_feather.png", "about_feather"),
] + [(f"images/{b}{sfx}.png", f"{b.lower()}{sfx.lower()}") for b in ("NEWGAME", "CONTINUE", "OPTIONS", "ABOUT", "EXIT")
     for sfx in ("", "_selected")]

def conv_laptop(manifest):
    """The Re-Up's search_engine_screen: a 1336x751 frame centred on the 1920x1080 screen (padding 6) with the laptop
    shell as background, the screen, a 104x20 search result at (556, 285) that lights up on hover, and an overlay.
    Each layer is placed on a full-screen canvas and goes through conv_gui (cropped, with its offset)."""
    import tempfile
    fx, fy = (1920 - 1336) // 2, round((1080 - 751) / 2)
    with tempfile.TemporaryDirectory() as td:
        for rel, name, (x, y) in [("laptopsearch/laptopshell.png", "laptop_shell", (fx, fy)),
                                  ("laptopsearch/laptopscreen.png", "laptop_screen", (fx + 6, fy + 6)),
                                  ("laptopsearch/laptopsearchrollover.png", "laptop_hover", (fx + 6 + 556, fy + 6 + 285)),
                                  ("laptopsearch/laptopscreenoverlay.png", "laptop_overlay", (fx + 6, fy + 6))]:
            canvas = Image.new("RGBA", (1920, 1080))
            src = Image.open(find_src(rel)).convert("RGBA")
            canvas.alpha_composite(src, (x, y))
            tmp = Path(td) / f"{name}.png"
            canvas.save(tmp)
            conv_gui(str(tmp), name, manifest)


# The Re-Up's title screen (gui/menu 2): its background and buttons go under the first game's names, so every
# screen that draws them works unchanged; the hover bar is new; the logo is painted on the background
MM_BUTTONS = ("NEWGAME", "CONTINUE", "OPTIONS", "ABOUT", "EXIT")
REUP_MENU = [("gui/menu 2/menu_bg.png", "main_menu"), ("gui/menu 2/hover_bar.png", "hover_bar")] + \
    [(f"gui/menu 2/{b.lower()}2{sfx}.png", f"{b.lower()}{name}") for b in MM_BUTTONS for sfx, name in (("", ""), ("_ro", "_selected"))]
REUP_MENU_VIDEO = "gui/menu 2/BG living.webm"  # both later games; main_menu_bg = Movie(play=..., start_image="gui/menu 2/menu_bg.png")


# The Flip Side's title screen: five free-standing 380x110 buttons at these 1920x1080 positions (screen main_menu's
# `buttons`), the logo in the middle, the phone at xalign .96 yalign .925
FLIP_BUTTONS = {"newgame": (520, 140), "continue": (1000, 140), "about": (300, 480), "options": (1250, 480), "exit": (790, 850)}
SPARKLE_BOX, SPARKLE_COLS, SPARKLE_ROWS = (20, 0, 580, 350), 3, 5  # visible part of a 600x350 frame; frames per sheet


def widen(im, zones, extra):
    """Stretch only the column ranges `zones` of an image, `extra` px each: a phone gets a wider screen while its logo,
    buttons and corners keep their shape. Grows to both sides, so the middle stays where it was (the canvas is cut to
    its old size; the phones have room)."""
    out = Image.new("RGBA", (im.width + extra * len(zones), im.height))
    x, src = 0, 0
    for a, b in zones:
        out.paste(im.crop((src, 0, a, im.height)), (x, 0)); x += a - src
        out.paste(im.crop((a, 0, b, im.height)).resize((b - a + extra, im.height), Image.LANCZOS), (x, 0)); x += b - a + extra
        src = b
    out.paste(im.crop((src, 0, im.width, im.height)), (x, 0))
    cut = extra * len(zones) // 2
    return out.crop((cut, 0, cut + im.width, im.height))


# The Flip Side's flip phones have a narrow upright screen: 128 px wide at PSP size on the choice screen, 194 on the
# endings phone, with 30 px text (7 at PSP size). Widened as above; src/player.c has the matching text positions.
CHOICE_ZONES, CHOICE_EXTRA = [(706, 820), (1112, 1210)], 180
PHONE_ZONES, PHONE_EXTRA = [(640, 790), (1190, 1330)], 200
PHONE_BASE_ZONES = [(752, 792), (1062, 1200)]  # between the icons drawn on the screen itself


def conv_flip_menu(manifest):
    import tempfile
    with tempfile.TemporaryDirectory() as td:
        def put(name, im, xy=(0, 0)):
            canvas = Image.new("RGBA", (1920, 1080))
            canvas.alpha_composite(im, xy)
            canvas.save(Path(td) / f"{name}.png", compress_level=1)
            conv_gui(str(Path(td) / f"{name}.png"), name, manifest)

        def src(rel):
            return Image.open(find_src(rel)).convert("RGBA")
        conv_gui("gui/menu 2/menu_bg.png", "main_menu", manifest)
        for b, xy in FLIP_BUTTONS.items():
            put(b, src(f"gui/menu 2/{b}2.png"), xy)
            put(f"{b}_selected", src(f"gui/menu 2/{b}2_ro.png"), xy)
        put("choice_window", widen(src("gui/choice_window.png"), CHOICE_ZONES, CHOICE_EXTRA))
        tr = "gui/ending_tracker/"
        put("et_base", widen(src(tr + "base_screen.png"), PHONE_BASE_ZONES, PHONE_EXTRA))
        for n, name in (("screen_overlay", "et_overlay"), ("faceplate", "et_faceplate")):
            put(name, widen(src(tr + n + ".png"), PHONE_ZONES, PHONE_EXTRA))
        hl = src(tr + "highlight_bar.png")
        hl.resize((hl.width + 2 * PHONE_EXTRA, hl.height), Image.LANCZOS).save(Path(td) / "hl.png")
        conv_gui(str(Path(td) / "hl.png"), "et_highlight", manifest)
        bub = src(tr + "confirm_bubble.png")  # its tip is painted in, 9 px high at PSP size: a third larger here
        bub.resize((round(bub.width * 1.35), round(bub.height * 1.35)), Image.LANCZOS).save(Path(td) / "bub.png")
        conv_gui(str(Path(td) / "bub.png"), "et_bubble", manifest)
    # the hovered button's sparkle: every second of its 60 frames, 15 to a 420x440 sheet (60 separate textures would
    # take 8 MB padded, these two sheets 2 MB)
    frames = sorted((GAME / "SparkleSequence").glob("*.png"))[::2]
    cw, ch = (SPARKLE_BOX[2] - SPARKLE_BOX[0]) // 4, 88
    per = SPARKLE_COLS * SPARKLE_ROWS
    for s in range(0, len(frames), per):
        sheet = Image.new("RGBA", (cw * SPARKLE_COLS, ch * SPARKLE_ROWS))
        for i, f in enumerate(frames[s:s + per]):
            im = Image.open(f).convert("RGBA").crop(SPARKLE_BOX).resize((cw, ch), Image.LANCZOS)
            sheet.paste(im, (i % SPARKLE_COLS * cw, i // SPARKLE_COLS * ch))
        sheet.save(OUT / "gui" / f"sparkle_{s // per}.png", optimize=True)
        manifest.append(f"sparkle_{s // per} 0 0 {sheet.width} {sheet.height}")


def gui_items():
    if PROFILE == "flip":  # its own title screen, phones and buttons: conv_flip_menu
        own = {"main_menu", "choice_window", "et_base", "et_overlay", "et_faceplate", "et_highlight", "et_bubble", "about_feather"}
        return [(r, n) for r, n in GUI_ITEMS if n not in own and not r.startswith("images/")]
    if PROFILE != "reup":
        return GUI_ITEMS
    menu = dict(REUP_MENU)
    keep = [(r, n) for r, n in GUI_ITEMS if n not in {v for v in menu.values()}]
    return keep + REUP_MENU


SFX = ["MainMenuPress", "MainMenuRollover", "NewTextAlert", "PhoneSelect", "Phone_button", "Phone_close", "Phone_slide"]


PMF_VF = "scale=480:270:flags=lanczos,pad=480:272:0:1,fps=30000/1001"


def encode_pmf(inputs: list, out: Path, vf: str = PMF_VF):
    """PSP hardware-decoded cutscene (sceMpeg on the Media Engine), encoded and muxed like Sony-authored PMF files:
    H.264 Main@2.1 480x272 29.97 fps, CABAC, 1 reference frame, no B-frames, fixed 59-frame GOPs, access-unit
    delimiters and HRD/picture-timing SEI; packed by tools/pmfmux.py (PSMF header, per-GOP AU tables)."""
    import pmfmux
    tmp = out.with_suffix(".h264")
    _run([FFMPEG, "-y", "-loglevel", "error", *inputs, "-an", "-vf", vf + ",format=yuv420p",
                    "-c:v", "libx264", "-profile:v", "main", "-level:v", "2.1", "-preset", "slow",
                    "-crf", "20", "-maxrate", "2500k", "-bufsize", "2500k", "-bf", "0", "-refs", "1",
                    "-g", "59", "-keyint_min", "59", "-sc_threshold", "0",
                    "-x264opts", "aud=1:weightp=0:nal-hrd=vbr:pic-struct=1:8x8dct=0", "-f", "h264", str(tmp)], check=True)
    with finished(out) as part:
        part.write_bytes(pmfmux.build(tmp.read_bytes()))
    tmp.unlink()


def conv_video(src: Path):
    """Cutscenes: MPEG-1 video (pl_mpeg on device) + MP3 audio. 480x272, 29.97 fps, <=1.5 Mbps (see PLAN 0c)."""
    n = src.stem.lower().replace(" ", "_")
    vdir = OUT / "video"
    vdir.mkdir(parents=True, exist_ok=True)
    m1v, mp3 = vdir / f"{n}.m1v", vdir / f"{n}.mp3"
    if MPEG1 and not m1v.exists():
        with finished(m1v) as tmp:
            _run([FFMPEG, "-y", "-loglevel", "error", "-i", str(src), "-an", "-vf",
                        "scale=480:270:flags=lanczos,pad=480:272:0:1,fps=30000/1001", "-c:v", "mpeg1video",
                        "-b:v", "900k", "-maxrate", "1500k", "-bufsize", "1000k", "-g", "30", "-bf", "0",
                        "-f", "mpeg1video", str(tmp)], check=True)
    pmf = vdir / f"{n}.pmf"
    if not pmf.exists():
        encode_pmf(["-i", str(src)], pmf)
    has_audio = _run([FFPROBE, "-v", "error", "-select_streams", "a", "-show_entries", "stream=codec_name",
                                "-of", "csv=p=0", str(src)], capture_output=True, text=True).stdout.strip()
    if has_audio and not mp3.exists():
        with finished(mp3) as tmp:
            _run([FFMPEG, "-y", "-loglevel", "error", "-i", str(src), "-vn", "-ar", "44100", "-b:a", "96k",
                        str(tmp)], check=True)


def conv_endings():
    """Ending-tracker texts from screens.rpy (Python dict literals) -> endings.txt for the runtime."""
    import ast, re
    src = SCREENS.read_text(encoding="utf-8")
    dicts = {}
    for key in ("endings_name", "endings_details", "ending_text"):
        m = re.search(r"default " + key + r" = (\{.*?\n    \})", src, re.S)
        dicts[key] = ast.literal_eval(m.group(1))
    with open(OUT / "endings.txt", "w", encoding="utf-8", newline="\n") as f:
        for e in sorted(dicts["ending_text"]):
            if e not in dicts["endings_name"]:  # The Flip Side's "0000": the author's message after the last secret video
                dicts["endings_name"][e], dicts["endings_details"][e] = "SBN3", "Thanks for playing!"
            txt = dicts["ending_text"][e].replace("\n", "\\n")
            f.write(f"E {e}\t{dicts['endings_name'][e].rstrip()}\t{dicts['endings_details'][e].strip()}\t{txt}\n")


def conv_about():
    """About / Actors / Artists texts -> about.txt (sections start with '#', Ren'Py {tags} stripped)."""
    import re
    src = SCREENS.read_text(encoding="utf-8")
    strip = lambda t: re.sub(r"\{[^}]*\}", "", t).replace("\\n", "\n").strip("\n")
    about = re.search(r'screen about\(\):.*?text _\("(.*?)"\)', src, re.S).group(1)
    parts = {k: re.search(k + r' = _\("""(.*?)"""\)', src, re.S).group(1) for k in ("actor_credits", "char_credits", "artist_credits")}
    actors = [f"{a}\t{c}" for a, c in zip(strip(parts["actor_credits"]).split("\n"), strip(parts["char_credits"]).split("\n"))]
    actors += strip(parts["actor_credits"]).split("\n")[len(actors):]
    with open(OUT / "about.txt", "w", encoding="utf-8", newline="\n") as f:
        f.write("#ABOUT\n" + strip(about).strip() + "\n#ACTORS\n" + "\n".join(actors) + "\n#ARTISTS\n" + strip(parts["artist_credits"]) + "\n")


def conv_newmessage():
    """Main-menu 'new message' animation (59 full-screen RGBA frames, 0.041 s each) pre-composited over the static
    main menu (background, idle buttons, logo at its base size, phone icon) and encoded like a cutscene: 59 full-screen
    textures would never fit in PSP memory, and MPEG-1 has no alpha."""
    out = OUT / "video" / "newmessage.m1v"
    pmf = out.with_suffix(".pmf")
    if out.exists() and pmf.exists():
        return
    W, H = 480, 270
    reup, flip = PROFILE == "reup", PROFILE == "flip"
    base = Image.open(GAME / ("gui/menu 2/menu_bg.png" if reup or flip else "gui/main_menu.png")).convert("RGBA").resize((W, H), Image.LANCZOS)
    for b, (x, y) in FLIP_BUTTONS.items() if flip else ():
        im = Image.open(GAME / f"gui/menu 2/{b}2.png").convert("RGBA").resize((95, 27), Image.LANCZOS)
        base.alpha_composite(im, (x // 4, y // 4))
    for b in () if flip else MM_BUTTONS:
        im = Image.open(GAME / (f"gui/menu 2/{b.lower()}2.png" if reup else f"images/{b}.png")).convert("RGBA").resize((W, H), Image.LANCZOS)
        base.alpha_composite(im)
    if flip:
        logo = Image.open(GAME / "gui/ClassOf09logo.png").convert("RGBA").resize((220, 120), Image.LANCZOS)
        base.alpha_composite(logo, ((W - 220) // 2, (H - 120) // 2))
    elif not reup:  # the Re-Up's logo is part of its background
        logo = Image.open(GAME / "gui/ClassOf09logo.png").convert("RGBA").resize((round(580 * 1.2 / 4), round(395 * 1.2 / 4)), Image.LANCZOS)
        base.alpha_composite(logo, (round(W * 0.7 - logo.width / 2), round(H * 0.3 - logo.height / 2)))
    ph = Image.open(GAME / "gui/ending_tracker/text_access.png").convert("RGBA")
    ph = ph.resize((50, 50) if flip else (56, 30), Image.LANCZOS)
    ax, ay = (0.96, 0.925) if flip else (0.925, 0.9)
    base.alpha_composite(ph, (round((W - ph.width) * ax), round((H - ph.height) * ay)))
    frames = sorted((GAME / "NewMessageSequence").glob("*.png"))
    tmp = OUT / "video" / "_nm"
    tmp.mkdir(parents=True, exist_ok=True)
    for i, f in enumerate(frames):
        fr = base.copy()
        fr.alpha_composite(Image.open(f).convert("RGBA").resize((W, H), Image.LANCZOS))
        canvas = Image.new("RGB", (W, 272))
        canvas.paste(fr.convert("RGB"), (0, 1))
        canvas.save(tmp / f"{i:03d}.png")
    with finished(out) as part:
        _run([FFMPEG, "-y", "-loglevel", "error", "-framerate", "24.39", "-i", str(tmp / "%03d.png"),
                    "-vf", "fps=30000/1001", "-c:v", "mpeg1video", "-b:v", "1500k", "-maxrate", "1500k", "-bufsize", "1000k",
                    "-g", "30", "-bf", "0", "-f", "mpeg1video", str(part)], check=True)
    encode_pmf(["-framerate", "24.39", "-i", str(tmp / "%03d.png")], pmf, "fps=30000/1001")
    import shutil
    shutil.rmtree(tmp)


def conv_c9t():
    """Pre-decoded textures for the PSP: PNG decoding was 95% of scene-load time there. Each image also gets a .c9t:
    'C9T1', width, height, format (0 = BGR565 for opaque images, 1 = RGBA8888), all u32 little-endian, then the
    pixels as one LZ4 frame (lz4 -12; decompresses far faster than PNG's zlib + filters)."""
    import numpy as np, struct
    dirs = ["images", "gui"] + sorted({k.split("/")[0] for k in CROPS} - {"images", "gui"})  # + flipbook frame folders
    for png in [p for d in dirs for p in (OUT / d).rglob("*.png")]:
        dst = png.with_suffix(".c9t")
        if dst.exists() and dst.stat().st_mtime >= max(png.stat().st_mtime, _SELF_MTIME):
            continue
        a = np.asarray(Image.open(png).convert("RGBA"))
        h, w = a.shape[:2]
        if (a[:, :, 3] == 255).all():
            # 4x4 ordered dither before cutting to 5/6/5 bits: hides banding in skies and gradients
            bayer = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]], np.float32) / 16 - 0.5
            th = np.tile(bayer, (h // 4 + 1, w // 4 + 1))[:h, :w]
            f = a[:, :, :3].astype(np.float32)
            f[:, :, 0] += th * 8; f[:, :, 1] += th * 4; f[:, :, 2] += th * 8
            q = np.clip(f + np.array([4, 2, 4], np.float32), 0, 255).astype(np.uint16)
            r, g, b = q[:, :, 0], q[:, :, 1], q[:, :, 2]
            raw = (((b >> 3) << 11) | ((g >> 2) << 5) | (r >> 3)).astype("<u2").tobytes(); fmt = 0
        else:
            raw = a.tobytes(); fmt = 1
        import lz4.frame
        z = lz4.frame.compress(raw, compression_level=12)  # LZ4HC max: smaller files, same decode speed
        with finished(dst) as tmp:
            tmp.write_bytes(struct.pack("<4sIII", b"C9T1", w, h, fmt) + z)


BTN_SIZE = 15  # final px at 480x272


def conv_buttons(manifest):
    """Button prompt icons in the PlayStation style, drawn here (no Sony artwork): dark round face with a soft
    gradient and a light rim, symbol in its classic colour; START as a pill; d-pad with the active arms lit.
    Drawn at 8x and downscaled for clean anti-aliasing. Listed in gui.txt at 0,0 (drawn at an explicit position)."""
    from PIL import ImageDraw, ImageFont, ImageFilter
    S8 = 8
    COL = {"cross": (124, 178, 232), "circle": (255, 102, 102), "triangle": (64, 226, 160), "square": (255, 105, 248)}

    def face(w, h, radius):
        W, H = w * S8, h * S8
        im = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        # shadow
        sh = Image.new("L", (W, H), 0)
        ImageDraw.Draw(sh).rounded_rectangle((S8 * 0.5, S8 * 1.2, W - S8 * 0.5, H - 1), radius * S8, fill=120)
        im.putalpha(sh.filter(ImageFilter.GaussianBlur(S8 * 0.6)))
        im = Image.composite(Image.new("RGBA", (W, H), (0, 0, 0, 255)), Image.new("RGBA", (W, H), (0, 0, 0, 0)), im.getchannel("A"))
        # rim + vertical gradient face
        d = ImageDraw.Draw(im)
        box = (S8 * 0.5, S8 * 0.3, W - S8 * 0.5, H - S8 * 1.0)
        d.rounded_rectangle(box, radius * S8, fill=(150, 150, 155, 255))
        inner = (box[0] + S8 * 0.9, box[1] + S8 * 0.9, box[2] - S8 * 0.9, box[3] - S8 * 0.9)
        grad = Image.new("RGBA", (W, H))
        for y in range(H):
            k = y / H
            c = int(78 - 52 * k)
            ImageDraw.Draw(grad).line((0, y, W, y), fill=(c, c, c + 3, 255))
        m = Image.new("L", (W, H), 0)
        ImageDraw.Draw(m).rounded_rectangle(inner, max(1, radius * S8 - S8), fill=255)
        im.paste(grad, (0, 0), m)
        return im, inner

    def finish(im, name):
        w, h = im.width // S8, im.height // S8
        out = im.resize((w, h), Image.LANCZOS)
        out.save(OUT / "gui" / f"{name}.png")
        manifest.append(f"{name} 0 0 {w} {h}")

    n = BTN_SIZE
    for sym, col in COL.items():
        im, (x0, y0, x1, y1) = face(n, n, n / 2)
        d = ImageDraw.Draw(im)
        cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
        r = (x1 - x0) * 0.27
        lw = int(S8 * 1.35)
        if sym == "cross":
            d.line((cx - r, cy - r, cx + r, cy + r), fill=col, width=lw)
            d.line((cx - r, cy + r, cx + r, cy - r), fill=col, width=lw)
        elif sym == "circle":
            d.ellipse((cx - r * 1.08, cy - r * 1.08, cx + r * 1.08, cy + r * 1.08), outline=col, width=lw)
        elif sym == "triangle":
            rr = r * 1.2
            pts = [(cx, cy - rr), (cx + rr * 0.95, cy + rr * 0.62), (cx - rr * 0.95, cy + rr * 0.62)]
            d.line(pts + [pts[0], pts[1]], fill=col, width=lw, joint="curve")
        else:
            rr = r * 0.95
            d.rectangle((cx - rr, cy - rr, cx + rr, cy + rr), outline=col, width=lw)
        finish(im, f"btn_{sym}")

    # START / SELECT / R / L pills
    font = ImageFont.truetype(str(GAME / "18869_HELVETICABLK.TTF"), int(5.2 * S8))
    for word in ("START", "SELECT", "R", "L"):
        tw = font.getlength(word) / S8
        w = int(tw + 9)
        im, (x0, y0, x1, y1) = face(w, n - 2, (n - 2) / 2)
        d = ImageDraw.Draw(im)
        bb = d.textbbox((0, 0), word, font=font)
        d.text(((x0 + x1) / 2 - (bb[2] + bb[0]) / 2, (y0 + y1) / 2 - (bb[3] + bb[1]) / 2), word, font=font, fill=(235, 235, 235, 255))
        finish(im, f"btn_{word.lower()}")

    # d-pad: solid grey cross with a dark outline, the active arms lit white with a small arrow
    for which in ("lr", "ud"):
        W = n * S8
        im = Image.new("RGBA", (W, W), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        a = W * 0.38
        c = W / 2
        e = S8 * 0.6
        def cross(grow, fill):
            d.rounded_rectangle((c - a / 2 - grow, e - grow, c + a / 2 + grow, W - e + grow), S8 * 1.4, fill=fill)
            d.rounded_rectangle((e - grow, c - a / 2 - grow, W - e + grow, c + a / 2 + grow), S8 * 1.4, fill=fill)
        cross(S8 * 0.9, (25, 25, 28, 255))
        cross(0, (120, 120, 126, 255))
        g = S8 * 0.7
        arms = {"u": (c - a / 2 + g, e + g, c + a / 2 - g, c - a / 2), "d": (c - a / 2 + g, c + a / 2, c + a / 2 - g, W - e - g),
                "l": (e + g, c - a / 2 + g, c - a / 2, c + a / 2 - g), "r": (c + a / 2, c - a / 2 + g, W - e - g, c + a / 2 - g)}
        for k, b in arms.items():
            if (k in "lr") == (which == "lr"):
                d.rounded_rectangle(b, S8 * 0.8, fill=(240, 240, 240, 255))
                bx, by = (b[0] + b[2]) / 2, (b[1] + b[3]) / 2
                t = S8 * 1.5
                tri = {"u": [(bx, by - t), (bx - t, by + t * 0.7), (bx + t, by + t * 0.7)],
                       "d": [(bx, by + t), (bx - t, by - t * 0.7), (bx + t, by - t * 0.7)],
                       "l": [(bx - t, by), (bx + t * 0.7, by - t), (bx + t * 0.7, by + t)],
                       "r": [(bx + t, by), (bx - t * 0.7, by - t), (bx - t * 0.7, by + t)]}[k]
                d.polygon(tri, fill=(70, 70, 76, 255))
        finish(im, f"btn_dpad_{which}")


def main(labels=None):
    labels = labels or sys.argv[1:] or [p.stem for p in TL.glob("*.tl")]
    imgs, vos, ambs = set(), set(), set()
    for label in labels:
        for line in (TL / f"{label}.tl").read_text(encoding="utf-8").splitlines():
            f = line.split(" ")
            if f[0] == "IMG" and not f[2].startswith(("SOLID:", "MOVIE:", "MOVIE1:")):
                imgs.add(f[2].replace("%20", " "))
            elif f[0] == "SCENE" and f[2] != "-":
                vos.add(f[2])
            elif f[0] == "AMB" and f[2] == "play":
                ambs.add(f[3].replace("%20", " "))
    videos = sorted(GAME.glob("*.webm"))
    # progress weights: an image ~1, an mp3 ~3, a cutscene ~80 (x264 slow preset dominates the whole run)
    total = len(imgs) + 3 * (len(vos) + len(ambs)) + 80 * len(videos) + 60
    done = [0]

    def tick(w, msg):
        done[0] += w
        if PROGRESS:
            PROGRESS(min(done[0], total), total, msg)
    load_crops()
    for r in sorted(imgs):
        conv_image(r); tick(1, f"Image {Path(r).name}")
    save_crops()
    for r in sorted(vos):
        conv_audio(r); tick(3, f"Scene audio {Path(r).name}")
    for r in sorted(ambs):
        conv_audio(r, mono=True); tick(3, f"Ambience {Path(r).name}")
    for r in ["gui/textbox.png", "gui/namebox.png", "gui/choice_window.png"]:
        conv_image(r)
    manifest = []
    for rel, name in gui_items():
        conv_gui(rel, name, manifest)
    conv_buttons(manifest)
    if PROFILE == "reup":
        conv_laptop(manifest)
    elif PROFILE == "flip":
        conv_flip_menu(manifest)
    (OUT / "gui" / "gui.txt").write_bytes(("\n".join(manifest) + "\n").encode("utf-8"))
    for n in SFX + ["menu_piano"]:
        conv_audio(f"audio/{n}.mp3")
    tick(10, "Menus and buttons")
    if PROFILE in ("reup", "flip") and (GAME / REUP_MENU_VIDEO).exists():
        videos.append(GAME / REUP_MENU_VIDEO)  # -> video/bg_living.pmf, the title screen's moving background
    for v in videos:
        if PROGRESS:
            PROGRESS(done[0], total, f"Cutscene {v.stem} (this takes a while)")
        conv_video(v); tick(80, f"Cutscene {v.stem}")
    conv_endings()
    conv_about()
    conv_newmessage(); tick(20, "New-message animation")
    conv_c9t(); tick(20, "Packing textures")
    fonts = OUT / "fonts"
    fonts.mkdir(parents=True, exist_ok=True)
    bake(GAME / "handwriting2.ttf", 13, fonts / "dialogue")
    # Text Size option (Medium, Large): sizes chosen so every line still wraps to <= 3 lines at the 350 px width
    bake(GAME / "handwriting2.ttf", 15, fonts / "dialogue_1")
    bake(GAME / "handwriting2.ttf", 16, fonts / "dialogue_2")
    bake(GAME / "HELVETICA_EXTRA_COMPRESSED.TTF", 19, fonts / "name")
    bake(GAME / "HELVETICA_LT_NARROW.TTF", 15, fonts / "choice")
    bake(GAME / "HELVETICA_LT_NARROW.TTF", 16, fonts / "choice_1")
    bake(GAME / "HELVETICA_LT_NARROW.TTF", 17, fonts / "choice_2")
    bake(GAME / "FUTURA.TTF", 15, fonts / "ui")
    bake(GAME / "FUTURA.TTF", 11, fonts / "ui_small")
    bake(GAME / "texting2007.ttf", 12, fonts / "texting")
    bake(GAME / "joystix monospace.ttf", 12, fonts / "joystix")
    if PROFILE in ("reup", "flip"):
        # the later games' `csbox` captions: HELVETICA_LT_NARROW 42 px at 1080p (10.5 here), a little larger for the small
        # screen, one size per Text Size option
        bake(GAME / "HELVETICA_LT_NARROW.TTF", 12, fonts / "cs")
        bake(GAME / "HELVETICA_LT_NARROW.TTF", 13, fonts / "cs_1")
        bake(GAME / "HELVETICA_LT_NARROW.TTF", 14, fonts / "cs_2")
    import shutil
    (OUT / "tl").mkdir(parents=True, exist_ok=True)
    for label in labels:
        shutil.copy(TL / f"{label}.tl", OUT / "tl")
    shutil.copy(TL / "menus.txt", OUT / "tl")
    print(f"{len(labels)} scenes: {len(imgs)} images, {len(vos)} vo, {len(ambs)} ambience -> {OUT}")


if __name__ == "__main__":
    main()
