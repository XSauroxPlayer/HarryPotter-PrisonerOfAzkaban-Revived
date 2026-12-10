"""Builds game\\ (the playable folder) from the original game's files.

Source: an installed copy of the game (the folder with System\\hppoa.exe, Maps, Textures, ...), by default
"Harry Potter e il Prigioniero di Azkaban" next to this repository's tools folder (the Italian release). The installer's
and EA's extras (uninstaller, registration, the Linux libraries, Thumbs.db) are left out; the port's files are added
with --port.
English: the US release's game files (its CD's compressed.zip unpacked), by default "Harry Potter and the Prisoner of
Azkaban (US)". The two releases hold the same game but for the language: the English voices (Sounds\\alldialog.uax)
and the EA Games logo (Movies\\eag_*.bik) come from it, beside the Italian ones; the English texts (*.int) are in both.

    python tools\\build.py [--src <folder>] [--src-en <folder>] [--out game] [--port]
"""
import argparse
import hashlib
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# what the game needs, relative to the source folder
FOLDERS = ["Animations", "Help", "Maps", "Movies", "Music", "Sounds", "StaticMeshes", "System", "Textures"]
SKIP_NAMES = {"thumbs.db", "running.ini", "eauninstall.exe", "libsdl-1.2.so.0", "openal.so", "hppoa.ini",
              "user.ini", "hppoa.log", "detected.ini"}
# from the US release
ENGLISH = ["Sounds/alldialog.uax", "Movies/eag_512.bik", "Movies/eag_640.bik", "Movies/eag_800.bik",
           "Movies/eag_1024.bik", "Movies/eag_1280.bik"]
# the exe the port knows (PE time stamp 0x4097db66): hppoa.exe MD5 150f0d721e2ca78eab59f40aee2e857e


def find_dir(src: Path, name: str) -> Path | None:
    for p in src.iterdir():
        if p.is_dir() and p.name.lower() == name.lower():
            return p
    return None


def copy_tree(src: Path, dst: Path) -> int:
    n = 0
    for f in src.rglob("*"):
        if f.is_dir() or f.name.lower() in SKIP_NAMES:
            continue
        rel = f.relative_to(src)
        out = dst / rel
        if out.exists() and out.stat().st_size == f.stat().st_size and out.stat().st_mtime >= f.stat().st_mtime:
            continue
        out.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(f, out)
        n += 1
    return n


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", type=Path, default=ROOT / "Harry Potter e il Prigioniero di Azkaban")
    ap.add_argument("--src-en", type=Path, default=ROOT / "Harry Potter and the Prisoner of Azkaban (US)")
    ap.add_argument("--out", type=Path, default=ROOT / "game", help="the game folder to make (default game)")
    ap.add_argument("--port", action="store_true", help="also copy the port's d3d8.dll and default ini")
    args = ap.parse_args()
    src, game = args.src, args.out
    exe = src / "System" / "hppoa.exe"
    if not exe.exists():
        exe = next(src.glob("[Ss]ystem/hppoa.exe"), None)
    if not exe or not exe.exists():
        print(f"no System\\hppoa.exe in {src}", file=sys.stderr)
        return 1
    print(f"hppoa.exe md5 {hashlib.md5(exe.read_bytes()).hexdigest()}")
    game.mkdir(parents=True, exist_ok=True)
    total = 0
    for name in FOLDERS:
        d = find_dir(src, name)
        if not d:
            print(f"missing folder {name} in {src}", file=sys.stderr)
            return 1
        total += copy_tree(d, game / name)
    for rel in ENGLISH:
        folder, name = rel.split("/")
        d = find_dir(args.src_en, folder) if args.src_en.is_dir() else None
        f = next((p for p in d.iterdir() if p.name.lower() == name.lower()), None) if d else None
        if not f:
            print(f"missing {rel} in {args.src_en} (the US release)", file=sys.stderr)
            return 1
        out = game / folder / name
        if not out.exists() or out.stat().st_size != f.stat().st_size:
            shutil.copy2(f, out)
            total += 1
    print(f"{game}: {total} files copied")

    if args.port:
        dll = ROOT / "wrapper" / "build" / "out" / "Release" / "d3d8.dll"
        if not dll.exists():
            print("wrapper not built: run build.bat", file=sys.stderr)
            return 1
        shutil.copy2(dll, game / "System" / "d3d8.dll")
        launcher = ROOT / "launcher" / "build" / "Release" / "HarryPotterAzkaban.exe"
        if not launcher.exists():
            print("launcher not built: run build.bat", file=sys.stderr)
            return 1
        shutil.copy2(launcher, game / "HarryPotterAzkaban.exe")
        ini = ROOT / "wrapper" / "HP3Revived.ini"
        if ini.exists() and not (game / "HP3Revived.ini").exists():
            shutil.copy2(ini, game / "HP3Revived.ini")
        readme = ROOT / "docs" / "README-Revived.txt"
        if readme.exists():
            shutil.copy2(readme, game / "README-Revived.txt")
        print("port files copied")
    return 0


if __name__ == "__main__":
    sys.exit(main())
