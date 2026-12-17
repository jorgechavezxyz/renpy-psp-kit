"""data.pak: the timelines (tl/*.tl) and textures (*.c9t) in one file, bytes unchanged.

Memory sticks store files in 32 KB clusters, so ~500 small files wasted ~9 MB of card space, and the player opened
one file per image on every scene load. Format (read by pak_init in runtime/src/player.c), little-endian:
    "C9PK", u32 count, u32 index_bytes,
    index: count x (u32 offset, u32 size, name UTF-8, NUL)   names relative to the assets folder, '/', sorted bytewise
    data:  the files back to back
Usage: pack.py ASSETS_DIR OUT_FILE   (packs the files packed_files() picks)
"""
import struct
import sys
from pathlib import Path

MAGIC = b"C9PK"


def is_packed(rel: str) -> bool:
    """rel: path relative to the assets folder, with '/'. Everything else stays a loose file."""
    return (rel.startswith("tl/") and rel.endswith(".tl")) or rel.endswith(".c9t")


def packed_files(assets: Path):
    out = []
    for p in assets.rglob("*"):
        if p.is_file():
            rel = p.relative_to(assets).as_posix()
            if is_packed(rel) and not p.name.startswith("_"):
                out.append(rel)
    return sorted(out, key=lambda r: r.encode("utf-8"))  # the player looks names up with strcmp + bsearch


def write_pack(assets: Path, out: Path, rels=None) -> int:
    assets, out = Path(assets), Path(out)
    rels = sorted(rels if rels is not None else packed_files(assets), key=lambda r: r.encode("utf-8"))
    names = [r.encode("utf-8") for r in rels]
    if any(b"\0" in n or not n for n in names) or len(set(names)) != len(names):
        raise ValueError("bad or duplicate name in pack list")
    index_bytes = sum(8 + len(n) + 1 for n in names)
    off = 12 + index_bytes
    index, sizes = [], []
    for r, n in zip(rels, names):
        sz = (assets / r).stat().st_size
        index.append(struct.pack("<II", off, sz) + n + b"\0")
        sizes.append(sz)
        off += sz
    if off >= 2 ** 31:
        raise ValueError("pack over 2 GB")
    tmp = out.with_name(out.name + ".tmp")
    with open(tmp, "wb") as f:
        f.write(MAGIC + struct.pack("<II", len(names), index_bytes) + b"".join(index))
        for r, sz in zip(rels, sizes):
            b = (assets / r).read_bytes()
            if len(b) != sz:
                raise IOError(f"{r} changed while packing")
            f.write(b)
    tmp.replace(out)
    return len(names)


def read_pack(path: Path) -> dict:
    """name -> bytes (for tests and checking a pack)."""
    b = Path(path).read_bytes()
    assert b[:4] == MAGIC, "not a data.pak"
    n, ib = struct.unpack_from("<II", b, 4)
    q, out = 12, {}
    for _ in range(n):
        off, sz = struct.unpack_from("<II", b, q)
        z = b.index(b"\0", q + 8)
        out[b[q + 8:z].decode("utf-8")] = b[off:off + sz]
        q = z + 1
    assert q == 12 + ib
    return out


if __name__ == "__main__":
    print(write_pack(Path(sys.argv[1]), Path(sys.argv[2])), "files packed")
