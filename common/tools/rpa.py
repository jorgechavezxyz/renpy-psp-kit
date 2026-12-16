"""Read Ren'Py .rpa archives (RPA-2.0 / RPA-3.0 / RPA-3.2): list or extract files.

    python3 rpa.py list    <archive.rpa>
    python3 rpa.py extract <archive.rpa> <out_dir> [glob ...]     e.g. '*.rpyc' 'images/*'

Only reads the archive; extract into a work folder, never into the game folder.
The index is a zlib-compressed pickle of {name: [(offset, length, prefix), ...]}. It is loaded with a restricted
unpickler that only builds plain containers, so a crafted archive can't run code.
"""
import fnmatch
import io
import pickle
import sys
import zlib
from pathlib import Path


class _SafeUnpickler(pickle.Unpickler):
    def find_class(self, module, name):
        import codecs
        allowed = {("builtins", "str"): str, ("builtins", "bytes"): bytes, ("__builtin__", "str"): str,
                   ("__builtin__", "bytes"): bytes, ("__builtin__", "unicode"): str, ("_codecs", "encode"): codecs.encode}
        if (module, name) in allowed:
            return allowed[(module, name)]
        raise pickle.UnpicklingError(f"refusing {module}.{name} in archive index")


def read_index(path):
    with open(path, "rb") as f:
        header = f.readline().decode("latin-1").split()
        if header[0] == "RPA-3.0":
            offset, key = int(header[1], 16), int(header[2], 16)
        elif header[0] == "RPA-3.2":
            offset, key = int(header[1], 16), int(header[3], 16)
        elif header[0] == "RPA-2.0":
            offset, key = int(header[1], 16), 0
        else:
            raise ValueError(f"{path}: unsupported archive header {header[:1]}")
        f.seek(offset)
        raw = _SafeUnpickler(io.BytesIO(zlib.decompress(f.read())), encoding="latin-1").load()
    index = {}
    for name, parts in raw.items():
        if isinstance(name, bytes):
            name = name.decode("utf-8")
        fixed = []
        for p in parts:
            off, ln = p[0] ^ key, p[1] ^ key
            prefix = p[2] if len(p) > 2 else b""
            if isinstance(prefix, str):
                prefix = prefix.encode("latin-1")
            fixed.append((off, ln, prefix))
        index[name] = fixed
    return index


def read_file(path, parts):
    out = bytearray()
    with open(path, "rb") as f:
        for off, ln, prefix in parts:
            f.seek(off)
            out += prefix + f.read(ln - len(prefix))
    return bytes(out)


def extract(path, out_dir, patterns=None):
    out_dir = Path(out_dir)
    n = 0
    for name, parts in read_index(path).items():
        if patterns and not any(fnmatch.fnmatch(name, p) for p in patterns):
            continue
        dest = (out_dir / name).resolve()
        if not str(dest).startswith(str(out_dir.resolve())):
            raise ValueError(f"unsafe path in archive: {name}")
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(read_file(path, parts))
        n += 1
    return n


if __name__ == "__main__":
    if len(sys.argv) < 3 or sys.argv[1] not in ("list", "extract"):
        sys.exit(__doc__)
    if sys.argv[1] == "list":
        for name, parts in sorted(read_index(sys.argv[2]).items()):
            print(f"{sum(p[1] for p in parts):>12}  {name}")
    else:
        print(extract(sys.argv[2], sys.argv[3], sys.argv[4:] or None), "files")
