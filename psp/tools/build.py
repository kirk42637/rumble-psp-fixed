#!/usr/bin/env python3
"""Builds the complete RUMBLEPSP folder from your own Rumble Racing disc (PS2, USA, SLUS-20174).

    python3 psp/tools/build.py "Rumble Racing.iso" output [--work folder] [--pspdev folder] [--decomp folder]

Accepts .iso, .bin or .cue. Downloads a pinned version of the public decompilation and, on Windows, the PSP compiler; everything
else happens on this computer. Nothing from the disc is sent anywhere. The resulting folder contains parts of the game: keep it to yourself.
"""
import argparse
import hashlib
import io
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ELF = "SLUS_201.74"
ELF_SHA = "e3c2c19b5fdeeac9fb1f5a9b893346e7892e564796fa2f74fc40ae17a8ade594"
DIRS = ("src/game,src/engine/core,src/engine/math,src/engine/resource,src/engine/graphics,src/engine/stream,"
        "src/engine/platform/cdrom,src/engine/platform/pad,src/engine/audio")

DECOMP_REV = "fcbb4731777fc15fe80f0d016aa40510bfe89ec8"
DECOMP_URL = f"https://codeload.github.com/ChrisCoy/rumble-racing-ps2-decomp/zip/{DECOMP_REV}"
DECOMP_SHA = "abd8760921edb85205c89ff3d48380c653ea205298eb54a8ee3daec5582c1067"   # of src, include and symbols (tree_sha)

# PSP compiler for Windows (GCC 15.2.0) and the MSYS2 library it needs to run
WIN_PSPDEV = ("https://github.com/dmang-dev/pspdev-win/releases/download/v2/pspdev-win-15.2.0-v2.zip",
              "037f902acd90cfcf4711aeee6462479a6d0eabee6faf93ff44fe1081e653d512", "PSP compiler (125 MB)")
WIN_MSYS = ("https://github.com/msys2/msys2-installer/releases/download/2026-12-16/msys2-base-x86_64-20261216.tar.xz",
            "4fc0648206189b7a97146dcd52ab305e26f64475910d7933f2e905d3d5c2b702", "MSYS2 libraries (43 MB)")


class BuildError(Exception):
    """An error explained to the user, without a traceback."""


def say(text):
    print(text, flush=True)


# ---------------------------------------------------------------- disc

def image_file(path: Path) -> Path:
    if path.suffix.lower() != ".cue":
        return path
    tracks = re.findall(r'^\s*FILE\s+"?(.+?)"?\s+BINARY', path.read_text("utf-8", errors="replace"), re.M | re.I)
    named = path.with_name(Path(tracks[0]).name) if tracks else path
    beside = [path.with_suffix(".bin"), *sorted(path.parent.glob("*.[bB][iI][nN]"))]   # in case the .bin was renamed
    found = next((p for p in ([named] if tracks else []) + beside if p.exists()), None)
    if not found:
        raise BuildError(f"Cannot find the .bin file for {path.name}. Both must be in the same folder.")
    return found


def layout(f) -> tuple[int, int]:
    """(sector size, data offset), found by locating the ISO 9660 header."""
    for size, start in ((2048, 0), (2352, 24), (2352, 16), (2336, 8), (2448, 24)):
        f.seek(16 * size + start)
        if f.read(6) == b"\x01CD001":
            return size, start
    raise BuildError("This file does not look like a disc image. It must be .iso, .bin or .cue; if it is .zip, .7z or .chd, "
                "convert it first.")


def read_disc(image: Path, out: Path):
    """Writes the image with 2048-byte sectors and checks it is the right game. Returns the executable."""
    if not image.exists():
        raise BuildError(f"Cannot find {image}")
    with open(image, "rb") as f:
        size, start = layout(f)

        def sectors(lba, length):
            data = bytearray()
            for i in range((length + 2047) // 2048):
                f.seek((lba + i) * size + start)
                data += f.read(2048)
            return bytes(data[:length])

        lba, length = struct.unpack("<I4xI", sectors(16, 2048)[158:170])
        root, i, elf = sectors(lba, length), 0, None
        names = []
        while i < len(root):
            n = root[i]
            if not n:
                i = (i // 2048 + 1) * 2048
                continue
            name = root[i + 33:i + 33 + root[i + 32]].split(b";")[0].decode("ascii", "replace")
            names.append(name)
            if name == ELF:
                elf = sectors(*struct.unpack("<I4xI", root[i + 2:i + 14]))
            i += n
        if elf is None:
            other = next((n for n in names if re.match(r"S[CL][EUPK][SMD]_\d", n)), "none")
            raise BuildError(f"This disc is not Rumble Racing USA (SLUS-20174). Executable found: {other}.")
        if hashlib.sha256(elf).hexdigest() != ELF_SHA:
            raise BuildError("The executable on the disc does not match the original: the copy is damaged or modified. "
                        "Dump your disc again.")
        total = image.stat().st_size // size
        if out.exists() and out.stat().st_size == total * 2048:
            return elf
        if shutil.disk_usage(out.parent).free < total * 2048 + (200 << 20):
            raise BuildError(f"Not enough space: {total * 2048 // (1 << 20) + 200} MB free are needed in {out.parent}")
        tmp = out.with_suffix(".part")
        with open(tmp, "wb") as o:
            f.seek(0)
            for _ in range(0, total, 4096):
                block = f.read(size * 4096)
                if size == 2048:
                    o.write(block)
                else:
                    o.write(b"".join(block[p + start:p + start + 2048] for p in range(0, len(block) - size + 1, size)))
        if tmp.stat().st_size < total * 2048:
            raise BuildError("Could not read the whole image.")
        tmp.replace(out)
    return elf


# ---------------------------------------------------------------- downloads

def fetch(url: str, what: str, sha: str | None, dest: Path) -> Path:
    if sha and dest.exists() and file_sha(dest) == sha:
        return dest
    say(f"  downloading {what}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_suffix(".part")
    try:
        with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "rumble-psp-build"}), timeout=60) as r, open(tmp, "wb") as o:
            shutil.copyfileobj(r, o, 1 << 20)
    except OSError as e:
        raise BuildError(f"Could not download {what} from {url}\n  ({e})\nCheck your connection and try again.")
    if sha and file_sha(tmp) != sha:
        tmp.unlink()
        raise BuildError(f"The download of {what} does not match the expected file, so it was discarded. Please try again.")
    tmp.replace(dest)
    return dest


def file_sha(p: Path) -> str:
    with open(p, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def tree_sha(root: Path) -> str:
    """Hash of the code being compiled: the bytes of a GitHub zip can change while its contents do not."""
    h = hashlib.sha256()
    files = [f for d in ("src", "include", "symbols") for f in (root / d).rglob("*") if f.suffix in (".c", ".h", ".csv")]
    for f in sorted(files, key=lambda f: f.relative_to(root).as_posix()):
        h.update(f.relative_to(root).as_posix().encode() + b"\0" + f.read_bytes().replace(b"\r\n", b"\n") + b"\0")
    return h.hexdigest()


def get_decomp(work: Path) -> Path:
    out = work / "decomp"
    if out.exists() and tree_sha(out) == DECOMP_SHA:
        return out
    data = fetch(DECOMP_URL, "the decompilation (public source code)", None, work / "downloads/decomp.zip")
    shutil.rmtree(out, ignore_errors=True)
    with zipfile.ZipFile(data) as z:   # only what gets compiled; none of its scripts
        for m in z.infolist():
            rel = m.filename.partition("/")[2]
            if not m.is_dir() and rel.startswith(("src/", "include/", "symbols/")) and rel.endswith((".c", ".h", ".csv")) \
                    and ".." not in rel:
                (out / rel).parent.mkdir(parents=True, exist_ok=True)
                (out / rel).write_bytes(z.read(m))
    if tree_sha(out) != DECOMP_SHA:
        raise BuildError("The downloaded decompilation is not the expected version.")
    data.unlink()
    return out


def get_pspdev(work: Path, given: Path | None) -> Path:
    exe = ".exe" if os.name == "nt" else ""
    for p in (given, Path(os.environ["PSPDEV"]) if os.environ.get("PSPDEV") else None):
        if p and (p / f"bin/psp-gcc{exe}").exists():
            return p.resolve()
    if os.name != "nt":
        p = Path("/usr/local/pspdev")
        if (p / "bin/psp-gcc").exists():
            return p
        raise BuildError("Install the PSP compiler (github.com/pspdev/pspdev) and pass its folder with --pspdev.")
    out = work / "pspdev"
    if (out / "ready").exists():
        return out
    tools = fetch(WIN_PSPDEV[0], WIN_PSPDEV[2], WIN_PSPDEV[1], work / "downloads/pspdev.zip")
    msys = fetch(WIN_MSYS[0], WIN_MSYS[2], WIN_MSYS[1], work / "downloads/msys2.tar.xz")
    say("  unpacking the compiler")
    shutil.rmtree(out, ignore_errors=True)
    with zipfile.ZipFile(tools) as z:
        z.extractall(out)
    if not (out / "bin").exists():   # the zip has a folder inside
        inner = next(p.parent for p in out.glob("*/bin"))
        for p in list(inner.iterdir()):
            shutil.move(p, out / p.name)
    with tarfile.open(msys, "r:xz") as t:
        for m in t:
            if m.isfile() and re.search(r"/usr/bin/msys-[^/]+\.dll$", m.name):
                name = m.name.rsplit("/", 1)[1]
                if not (out / "bin" / name).exists():
                    (out / "bin" / name).write_bytes(t.extractfile(m).read())
    (out / "ready").write_text("ok")
    tools.unlink()   # no longer needed
    msys.unlink()
    return out


# ---------------------------------------------------------------- steps

def anon(data: bytes) -> bytes:
    """The log is shared in bug reports: the home folder, which contains the user name, is written as ~."""
    for home in {str(Path.home()), os.environ.get("USERPROFILE", ""), os.environ.get("HOME", "")}:
        parts = [re.escape(x.encode()) for x in re.split(r"[\\/:]+", home) if x]
        if len(parts) > 1:
            data = re.sub(rb"(?i)[\\/]?" + parts[0] + rb":?[\\/]+" + rb"[\\/]+".join(parts[1:]) + rb"(?![\w.-])", b"~", data)
    return data


def steps(log: Path, env, *jobs):
    """Runs independent tools at the same time. jobs: (name, arguments...)."""
    procs = []
    for name, *args in jobs:
        out = open(log.with_name(f"{Path(args[0]).stem}.txt"), "w+b")
        procs.append((name, out, subprocess.Popen([sys.executable, *map(str, args)], env=env, stdout=out, stderr=subprocess.STDOUT)))
    failed = None
    for name, out, p in procs:
        code = p.wait()
        out.seek(0)
        data = anon(out.read())
        out.close()
        with open(log, "ab") as f:
            f.write(f"\n===== {name}\n".encode() + data)
        if code and not failed:
            failed = name, data
    if failed:
        tail = "\n".join(failed[1].decode("utf-8", "replace").splitlines()[-12:])
        raise BuildError(f"This step failed: {failed[0]}\n{tail}\n\nThe full log is in {log}")


README = """Rumble Racing for PSP (unofficial port)

1. Connect the PSP over USB.
2. Copy the RUMBLEPSP folder to PSP/GAME on the Memory Stick.
3. Eject the PSP from the computer and open the game in Game > Memory Stick.

You need a PSP-2000 or later with custom firmware.
The game starts in English. To play in Spanish: Game Options > Language.
This folder contains parts of your disc: do not share it.
"""


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("disc", type=Path)
    p.add_argument("output", type=Path)
    p.add_argument("--work", type=Path, help="folder for downloads and compilation (default: output/_work)")
    p.add_argument("--pspdev", type=Path)
    p.add_argument("--ffmpeg", default=shutil.which("ffmpeg"), help="to include the game videos")
    p.add_argument("--decomp", type=Path, help="use your own copy of the decompilation")
    a = p.parse_args()
    work = (a.work or a.output / "_work").resolve()
    final = a.output.resolve() / "RUMBLEPSP"
    work.mkdir(parents=True, exist_ok=True)
    final.mkdir(parents=True, exist_ok=True)
    log = work / "build_log.txt"
    log.write_bytes(b"")

    say("1/5 Checking your disc")
    iso = final / "disc.iso"
    elf = read_disc(image_file(a.disc), iso)
    (final / ELF).write_bytes(elf)

    say("2/5 Getting the tools ready")
    pspdev = get_pspdev(work, a.pspdev)
    decomp = a.decomp.resolve() if a.decomp else get_decomp(work)
    if not a.decomp:
        (decomp / "config.toml").write_text(f'elf = "{(final / ELF).as_posix()}"\n', "utf-8")
    env = {k: v for k, v in os.environ.items() if not k.startswith(("PSP_", "PYTHON"))}   # no stray diagnostic options
    env |= {"PSPDEV": str(pspdev), "PYTHONUTF8": "1", "SIN_MAKE": "1", "CARATULA": str(work / "caratula"),
            "PATH": str(pspdev / "bin") + os.pathsep + os.environ.get("PATH", "")}
    build = work / "psp"
    shutil.rmtree(build / "gen", ignore_errors=True)

    say("3/5 Compiling the game and extracting the icon and screens (takes a few minutes)")
    videos = [("videos", HERE / "videos.py", iso, final / "videos", "--ffmpeg", a.ffmpeg)] if a.ffmpeg else []
    if not videos:
        say("    (without the game videos: ffmpeg is needed to include them)")
    steps(log, env, *videos,
          ("compile", HERE / "build_game.py", "--decomp", decomp, "--out", build, "--dirs", DIRS),
          ("icon and background", HERE / "caratula.py", iso, work / "caratula"),
          ("screens", HERE / "pantallas.py", iso, final / "pantallas.bin"),
          ("Spanish screens", HERE / "pantallas_es.py", iso, final / "pantallas_es.bin"))
    say("4/5 Linking")
    steps(log, env, ("link", HERE / "link_game.py", "--decomp", decomp, "--out", build))
    say("5/5 Copying the result")
    for name in ("EBOOT.PBP", "rumble_crash.prx", "rumble_vram.prx", "rumble_me.prx"):
        shutil.copy(build / "gen" / name, final)
    (final.parent / "README.txt").write_text(README, "utf-8")
    say(f"\nDone: {final}\nCopy it to PSP/GAME on your Memory Stick.")


if __name__ == "__main__":
    for s in (sys.stdout, sys.stderr):
        if isinstance(s, io.TextIOWrapper):
            s.reconfigure(encoding="utf-8")
    try:
        main()
    except BuildError as e:
        say(f"\nThe build failed.\n{e}")
        sys.exit(1)
