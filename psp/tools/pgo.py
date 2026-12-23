#!/usr/bin/env python3
"""Junta las cuentas de varias carreras (pgo.bin, ver psp/src/pgo.c) en psp/tools/pgo.zip, que usan build_game.py y link_game.py.

  1. PGO=gen build_game.py ... y PGO=gen link_game.py ... (con el mismo código que se va a publicar)
  2. Correr carreras en varias pistas: cada una deja pgo.bin junto al EBOOT.
  3. pgo.py carrera1.bin [carrera2.bin ...]

Si después cambia una función, GCC descarta sus cuentas y la compila como siempre: conviene repetirlo cada tanto."""
import os, struct, subprocess, sys, tempfile, zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ZIP = HERE / "pgo.zip"
MODE = os.environ.get("PGO", "")   # "gen" cuenta, "0" ignora pgo.zip
# -freorder-blocks-and-partition deja lo que no corrió al final de la función. En otra sección no se puede: en MIPS las mitades
# %hi y %lo de una dirección tienen que estar en la misma, y -fno-reorder-functions lo asegura.
# Con las cuentas GCC también agranda bucles y duplica código, que en una caché de 16 KB sale perdiendo.
USE = ("-fprofile-use -Wno-missing-profile -Wno-coverage-mismatch -Wno-error=coverage-mismatch -freorder-blocks-and-partition -fno-reorder-functions -fno-unroll-loops "
       "-fno-peel-loops -fno-tracer -fno-inline-functions -fno-ipa-cp-clone -fno-split-loops -fno-unswitch-loops "
       "-fno-tree-loop-vectorize -fno-tree-slp-vectorize -fno-version-loops-for-strides").split()
GEN = "-fprofile-generate -fno-profile-values -fprofile-update=single -fprofile-info-section=pgo_tab".split()


def flags():
    return GEN if MODE == "gen" else USE if MODE != "0" and ZIP.exists() else []


def unpack(dst):
    """Deja las cuentas en dst: GCC las busca en la carpeta desde donde se le llama."""
    dst.mkdir(parents=True, exist_ok=True)
    for f in dst.glob("*.gcda"):
        f.unlink()
    if flags() and MODE != "gen":
        with zipfile.ZipFile(ZIP) as z:
            for n in z.namelist():
                (dst / Path(n).name).write_bytes(z.read(n))


def main():
    with tempfile.TemporaryDirectory() as t:
        t, total = Path(t), None
        for k, p in enumerate(sys.argv[1:]):
            raw, at, d = Path(p).read_bytes(), 0, t / f"r{k}"
            d.mkdir()
            while at < len(raw):
                ln, n = struct.unpack_from("<II", raw, at)
                name = raw[at + 8:at + 8 + ln].decode().rsplit("/", 1)[-1]
                at += 8 + ln
                (d / name).write_bytes(raw[at:at + n])
                at += n
            print(f"{p}: {len(list(d.iterdir()))} tablas")
            if total:
                subprocess.run(["psp-gcov-tool", "merge", str(total), str(d), "-o", str(t / f"m{k}")], check=True,
                               stdout=subprocess.DEVNULL)
                total = t / f"m{k}"
            else:
                total = d
        with zipfile.ZipFile(ZIP, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for f in sorted(total.rglob("*.gcda")):
                z.writestr(zipfile.ZipInfo(f.name, (2000, 1, 1, 0, 0, 0)), f.read_bytes(), zipfile.ZIP_DEFLATED)
    print(f"{ZIP.name}: {ZIP.stat().st_size // 1024} KB")


if __name__ == "__main__":
    main()
