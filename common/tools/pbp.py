"""EBOOT.PBP pack / unpack, so a converter can ship only the compiled program and build the EBOOT on the user's
machine with icons made from the user's own copy of the game.

    python3 pbp.py unpack EBOOT.PBP out_dir/          -> PARAM.SFO ICON0.PNG ... DATA.PSP (only non-empty ones)
    python3 pbp.py pack   out.PBP --sfo PARAM.SFO --data DATA.PSP [--icon0 ICON0.PNG] [--pic1 PIC1.PNG] [...]

Layout: "\\0PBP", u32 version 0x00010000, 8 u32 offsets (PARAM.SFO, ICON0.PNG, ICON1.PMF, PIC0.PNG, PIC1.PNG,
SND0.AT3, DATA.PSP, DATA.PSAR), then the sections back to back. An empty section has the same offset as the next.
ICON0 is 144x80 PNG, PIC1 480x272 PNG, PIC0 310x180 PNG (overlay), SND0 ATRAC3 (XMB music).
"""
import argparse
import struct
from pathlib import Path

SECTIONS = ["PARAM.SFO", "ICON0.PNG", "ICON1.PMF", "PIC0.PNG", "PIC1.PNG", "SND0.AT3", "DATA.PSP", "DATA.PSAR"]


def unpack(pbp):
    b = Path(pbp).read_bytes()
    if b[:4] != b"\x00PBP":
        raise ValueError("not a PBP file")
    offs = list(struct.unpack_from("<8I", b, 8)) + [len(b)]
    return {name: b[offs[i]:offs[i + 1]] for i, name in enumerate(SECTIONS)}


def pack(out, parts):
    """parts: {section name: bytes}; missing sections are empty. PARAM.SFO and DATA.PSP are required."""
    for need in ("PARAM.SFO", "DATA.PSP"):
        if not parts.get(need):
            raise ValueError(f"{need} is required")
    data = [parts.get(n, b"") for n in SECTIONS]
    offs, pos = [], 8 + 4 * 8
    for d in data:
        offs.append(pos)
        pos += len(d)
    with open(out, "wb") as f:
        f.write(b"\x00PBP" + struct.pack("<I", 0x00010000) + struct.pack("<8I", *offs))
        for d in data:
            f.write(d)


def sfo_title(sfo):
    """Read TITLE (and DISC_ID) from a PARAM.SFO, for checks."""
    magic, ver, kt, dt, n = struct.unpack_from("<4sIIII", sfo)
    out = {}
    for i in range(n):
        ko, fmt, ln, mx, do = struct.unpack_from("<HHIII", sfo, 20 + 16 * i)
        key = sfo[kt + ko:sfo.index(b"\0", kt + ko)].decode()
        val = sfo[dt + do:dt + do + ln]
        out[key] = val.rstrip(b"\0").decode("utf-8", "replace") if fmt != 0x0404 else struct.unpack("<I", val)[0]
    return out


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    u = sub.add_parser("unpack"); u.add_argument("pbp"); u.add_argument("out")
    p = sub.add_parser("pack"); p.add_argument("out")
    FLAGS = ["--sfo", "--icon0", "--icon1", "--pic0", "--pic1", "--snd0", "--data", "--psar"]
    for flag, n in zip(FLAGS, SECTIONS):
        p.add_argument(flag, dest=n)
    a = ap.parse_args()
    if a.cmd == "unpack":
        o = Path(a.out); o.mkdir(parents=True, exist_ok=True)
        for name, d in unpack(a.pbp).items():
            if d:
                (o / name).write_bytes(d)
                print(f"{len(d):>10}  {name}")
        sfo = (o / "PARAM.SFO").read_bytes()
        print(sfo_title(sfo))
    else:
        pack(a.out, {n: Path(getattr(a, n)).read_bytes() for n in SECTIONS if getattr(a, n, None)})
