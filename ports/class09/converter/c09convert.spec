# PyInstaller spec for the Class of '09 PSP Converter (macOS .app / Windows .exe).
#   macOS:   converter/build_mac.sh
#   Windows: .github/workflows/converter.yml (or: pyinstaller converter/c09convert.spec on Windows)
# ffmpeg/ffprobe come from converter/bin/<platform>/ (fetched separately; GPL builds with libx264 + libmp3lame).
import platform
import sys
from pathlib import Path

from PyInstaller.utils.hooks import collect_submodules

HERE = Path(SPECPATH)
ROOT = HERE.parent
if sys.platform == "win32":
    plat, exe = "windows-x64", ".exe"
elif sys.platform == "darwin":
    plat, exe = "macos-" + ("arm64" if platform.machine() == "arm64" else "x64"), ""
else:
    plat, exe = "linux-x64", ""
ffdir = HERE / "bin" / plat
binaries = [(str(ffdir / f"{n}{exe}"), "bin") for n in ("ffmpeg", "ffprobe") if (ffdir / f"{n}{exe}").exists()]
if len(binaries) != 2:
    raise SystemExit(f"ffmpeg and ffprobe are missing from {ffdir}")

sys.path[:0] = [str(ROOT / "tools"), str(HERE / "third_party" / "unrpyc")]
hidden = ["assets", "extract", "fontbake", "pmfmux", "pack", "profiles", "unrpyc", "deobfuscate", "lz4.frame", "numpy"]
hidden += collect_submodules("decompiler")

a = Analysis(
    [str(HERE / "c09convert.py")],
    pathex=[str(HERE), str(ROOT / "tools"), str(HERE / "third_party" / "unrpyc")],
    binaries=binaries,
    datas=[(str(HERE / "payload" / "DATA.PSP"), "payload"), (str(HERE / "payload" / "PARAM.SFO"), "payload"),
           (str(HERE / "third_party" / "unrpyc" / "LICENSE"), "licenses/unrpyc"),
           (str(HERE / "LICENSES.txt"), ".")],
    hiddenimports=hidden,
    excludes=["matplotlib", "scipy", "pandas", "IPython"],
)
pyz = PYZ(a.pure)
icon = str(HERE / "icon" / ("icon.ico" if sys.platform == "win32" else "icon.icns"))

if sys.platform == "darwin":
    exe_ = EXE(pyz, a.scripts, [], exclude_binaries=True, name="Class09Converter", console=False, icon=icon)
    coll = COLLECT(exe_, a.binaries, a.datas, name="Class09Converter")
    app = BUNDLE(coll, name="Class of 09 PSP Converter.app", icon=icon,
                 bundle_identifier="io.github.c09psp.converter",
                 info_plist={"CFBundleShortVersionString": "1.5.1", "NSHighResolutionCapable": True,
                             "NSRemovableVolumesUsageDescription": "To install the game onto your PSP memory stick.",
                             "NSDocumentsFolderUsageDescription": "To read your installed copy of Class of '09."})
else:  # one-file .exe
    exe_ = EXE(pyz, a.scripts, a.binaries, a.datas, [], name="Class09Converter", console=False, icon=icon, upx=False)
