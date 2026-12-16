"""Phase 0a: build a tiny asset set (1 BG, 4 sprites, textbox, 2 fonts, 2 MP3s) for the platform spike."""
import shutil
import subprocess
import sys
from pathlib import Path
from PIL import Image

sys.path.insert(0, str(Path(__file__).parent))
from fontbake import bake  # noqa: E402

GAME = Path.home() / "Documents" / "Class of '09" / "game"
OUT = Path(__file__).resolve().parent.parent / "build" / "spike0a"
SCALE = 0.25  # 1920x1080 -> 480x270 (PSP screen is 480x272: 1px border top/bottom)


def scaled(src: Path, dst: Path):
    im = Image.open(src).convert("RGBA")
    w, h = round(im.width * SCALE), round(im.height * SCALE)
    im.resize((w, h), Image.LANCZOS).save(dst)
    return w, h


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    print("bg", scaled(GAME / "images" / "school front.jpg", OUT / "bg.png"))
    for i, name in enumerate(["nicole", "jecka sc2", "kylar", "crispin"]):
        print(name, scaled(GAME / "images" / f"{name}.png", OUT / f"spr{i}.png"))
    print("textbox", scaled(GAME / "gui" / "textbox.png", OUT / "textbox.png"))
    bake(GAME / "handwriting2.ttf", 15, OUT / "dialogue")
    bake(GAME / "HELVETICA_EXTRA_COMPRESSED.TTF", 19, OUT / "name")
    # Re-encode the scene voice track and one ambience loop at PSP-friendly rates.
    ff = ["ffmpeg", "-y", "-loglevel", "error"]
    subprocess.run(ff + ["-i", str(GAME / "audio" / "Scenes" / "0002.mp3"), "-ar", "44100", "-b:a", "96k", str(OUT / "vo.mp3")], check=True)
    subprocess.run(ff + ["-i", str(GAME / "audio" / "Ambience" / "Hallway_Ambience.mp3"), "-ar", "44100", "-ac", "1", "-b:a", "64k", str(OUT / "amb.mp3")], check=True)
    print("done ->", OUT)


if __name__ == "__main__":
    main()
