#!/usr/bin/env python3
"""Revisa que el repo no lleve archivos del juego ni salidas de compilación. La corre GitHub en cada pull request."""
import ast
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BAD_EXT = set(".iso .bin .cue .img .elf .pbp .prx .irx .rvd .at3 .wav .mp3 .bmp .png .jpg .gif .exe .dll .o .a .gcda .log".split())
BAD_NAME = ("slus_", "rumblepsp")
MAGIC = {b"\x7fELF": "ejecutable ELF", b"\0PBP": "EBOOT.PBP", b"~PSP": "módulo de PSP", b"MZ": "ejecutable de Windows", b"RIFF": "audio"}
BIG = 400_000


def main():
    files = subprocess.run(["git", "ls-files", "-z"], cwd=ROOT, capture_output=True, check=True).stdout.decode().split("\0")
    bad = []
    for f in filter(None, files):
        p = ROOT / f
        data = p.read_bytes()
        if p.suffix.lower() in BAD_EXT or any(part.lower().startswith(BAD_NAME) for part in Path(f).parts):
            bad.append(f"{f}: este tipo de archivo no va en el repo")
        for m, what in MAGIC.items():
            if data.startswith(m):
                bad.append(f"{f}: es un {what}")
        if len(data) > BIG:
            bad.append(f"{f}: pesa {len(data) // 1024} KB")
        if b"\0" in data and f != "psp/tools/pgo.zip":
            bad.append(f"{f}: es binario")
        if p.suffix == ".py":
            try:
                ast.parse(data, f)
            except SyntaxError as e:
                bad.append(f"{f}: {e}")
    print(*(bad or [f"{len(files) - 1} archivos, todo bien"]), sep="\n")
    return bool(bad)


if __name__ == "__main__":
    sys.exit(main())
