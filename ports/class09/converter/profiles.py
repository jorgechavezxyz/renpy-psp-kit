"""Which game a folder holds, and everything that differs between the games the converter supports.

One player program (payload/DATA.PSP) runs every game: it reads its identity from game.txt in its own folder (see
write_game_txt), so a game needs no build of its own. Detection reads the compiled script, never the folder name:
users rename install folders, and every game ships as "game/".
"""
import struct
import zlib
import re
from pathlib import Path

# Each profile:
#   key        short name, also game.txt's "profile" (the runtime switches menu layout etc. on it)
#   id         PSP/GAME/<id> folder and PSP/SAVEDATA/<id>DATA (the saves of different games never mix)
#   title      XMB title (PARAM.SFO) and the save data utility's title
#   install    bytes the converted game needs on the memory stick (checked before converting)
#   markers    byte strings found only in this game's script.rpyc (all must be present; a script that matches no
#              profile is another game, which the converter refuses)
#   required   files a usable copy must have, relative to its game/ folder
#   logo       title-screen logo used for the XMB icon
#   xmb_bg     title-screen art for the XMB background and icon (the Re-Up also ships the first game's main_menu.png)
#   icon_crop  part of xmb_bg for the icon (1920x1080 coordinates, 144:80); with it, no logo is pasted on (the art
#              has the logo painted in)
#   disc_id    PARAM.SFO DISC_ID: emulators key save states and per-game settings on it, so each game has its own
COMMON_REQUIRED = ["script.rpyc", "screens.rpyc", "images", "audio", "opening.webm", "gui/ClassOf09logo.png",
                   "gui/ending_tracker", "NewMessageSequence", "handwriting2.ttf", "FUTURA.TTF", "HELVETICA_LT_NARROW.TTF",
                   "HELVETICA_EXTRA_COMPRESSED.TTF", "18869_HELVETICABLK.TTF", "texting2007.ttf", "joystix monospace.ttf"]
PROFILES = [
    {
        "key": "flip", "id": "CLASSOF09FS", "title": "Class of ’09: The Flip Side", "short": "Class of '09: The Flip Side",
        "install": 260_000_000,
        "markers": [b"scene_S0001A", b"seen_last_video_message"],
        "required": COMMON_REQUIRED + ["gui/menu 2/menu_bg.png", "gui/menu 2/newgame2.png", "SparkleSequence"],
        "logo": "gui/ClassOf09logo.png", "xmb_bg": "gui/menu 2/menu_bg.png", "icon_crop": None,
        "disc_id": "CLS09FS01",
    },
    {
        "key": "reup", "id": "CLASSOF09RU", "title": "Class of ’09: The Re-Up", "short": "Class of '09: The Re-Up",
        "install": 300_000_000,
        "markers": [b"search_engine_screen", b"jump_start_label"],
        "required": COMMON_REQUIRED + ["gui/main_menu.png", "gui/menu 2/menu_bg.png", "gui/menu 2/hover_bar.png",
                                       "laptopsearch"],
        "logo": "gui/ClassOf09logo.png", "xmb_bg": "gui/menu 2/menu_bg.png", "icon_crop": (984, 130, 1920, 650),
        "disc_id": "CLS09RU01",
    },
    {
        "key": "c09", "id": "CLASSOF09", "title": "Class of ’09", "short": "Class of '09",
        "install": 260_000_000,
        "markers": [b"end_0039"],
        "required": COMMON_REQUIRED + ["gui/main_menu.png"],
        "logo": "gui/ClassOf09logo.png", "xmb_bg": "gui/main_menu.png", "icon_crop": None,
        "disc_id": "UCJS10041",
    },
]
BY_KEY = {p["key"]: p for p in PROFILES}


def script_bytes(game):
    """The pickled AST inside game/script.rpyc (Ren'Py 'RPC2': slot table, slot 1 = zlib data)."""
    b = Path(game, "script.rpyc").read_bytes()
    if not b.startswith(b"RENPY RPC2"):
        return zlib.decompress(b)  # RPC1: the whole file is zlib data
    pos, slots = 10, {}
    while True:
        s, start, ln = struct.unpack_from("<III", b, pos)
        pos += 12
        if s == 0:
            break
        slots[s] = (start, ln)
    start, ln = slots[1]
    return zlib.decompress(b[start:start + ln])


def detect(game):
    """The profile for a game/ folder (one with script.rpyc), or None for a game the converter doesn't know."""
    data = script_bytes(game)
    for p in PROFILES:
        if all(m in data for m in p["markers"]):
            return p
    return None


# ---------------------------------------------------------------- PARAM.SFO
def write_sfo(path, title, disc_id="UCJS10041"):
    """PARAM.SFO for the player's EBOOT: the keys and order pspsdk's mksfoex writes (MEMSIZE first, then the rest
    sorted), with the given title. MEMSIZE 2 asks for the PSP-2000+ extended RAM (ignored on a PSP-1000)."""
    t = title.encode("utf-8")
    entries = [  # key, format (0x204 utf-8 text, 0x404 u32), value, field size
        ("APP_VER", 0x204, b"", 4), ("BOOTABLE", 0x404, 1, 4), ("CATEGORY", 0x204, b"MG", 4),
        ("DISC_ID", 0x204, disc_id.encode("ascii"), 12), ("DISC_VERSION", 0x204, b"1.00", 8), ("MEMSIZE", 0x404, 2, 4),
        ("PARENTAL_LEVEL", 0x404, 1, 4), ("PSP_SYSTEM_VER", 0x204, b"1.00", 8), ("REGION", 0x404, 32768, 4),
        ("TITLE", 0x204, t, max(16, (len(t) + 1 + 3) // 4 * 4)),
    ]
    if len(t) > 127:
        raise ValueError("title too long")
    entries.sort(key=lambda e: (e[0] != "MEMSIZE", e[0]))
    keys, index, data = b"", b"", b""
    for k, fmt, v, size in entries:
        raw = struct.pack("<I", v) if fmt == 0x404 else v + b"\0"
        index += struct.pack("<HHIII", len(keys), fmt, len(raw), size, len(data))
        keys += k.encode() + b"\0"
        data += raw.ljust(size, b"\0")
    keys = keys.ljust((len(keys) + 3) // 4 * 4, b"\0")
    kt = 20 + len(index)
    Path(path).write_bytes(struct.pack("<4sIIII", b"\0PSF", 0x101, kt, kt + len(keys), len(entries)) + index + keys + data)


# ---------------------------------------------------------------- game.txt (read by the player at startup)
def write_game_txt(path, prof):
    # the player takes the id as the save data gameName (char[13]): A-Z 0-9, at most 12, or it falls back to CLASSOF09
    assert re.fullmatch(r"[A-Z0-9]{1,12}", prof["id"]), prof["id"]
    Path(path).write_bytes((f"profile {prof['key']}\nid {prof['id']}\ntitle {prof['short']}\n").encode("utf-8"))
