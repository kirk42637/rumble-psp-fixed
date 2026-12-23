#!/usr/bin/env python3
"""Revisa las traducciones de psp/src/textos_es.inc con el disco del usuario: python idioma.py disc.iso SLUS_201.74 [--todo]

Avisa si falta traducir un texto que el juego muestra, si cambian los formatos (%s, %d) o los íconos, si una traducción no cabe
en el búfer del juego, o si usa una letra que no está. No copia textos del juego a ningún archivo; --todo los pone en pantalla
junto a su traducción.
"""
import argparse
import re
import struct
from pathlib import Path

from caratula import iso_file
from pantallas import chunks

SRC = Path(__file__).resolve().parents[1] / "src"
VA = 0xFFF00           # dirección menos posición en el archivo del ejecutable
# No se muestran, se comparan (contraseñas), o son nombres propios: pistas, copas y categorías.
SKIP = [(2110, 2176), (5000, 5099), (6000, 9999), (213, 213), (216, 216), (2200, 2200), (2500, 2506), (2508, 2508), (2601, 2602), (2900, 2901),
        (3015, 3015), (3027, 3027)]   # los últimos no se usan
SAME = {752, 754, 900, 4006, 4007, 4009}   # se dicen igual, o quedan igual a propósito
# Letras que caben donde el juego copia el texto a un búfer fijo.
LIMIT = {2604: 8, 2603: 10, 4000: 10, 4001: 10, 2103: 38, 2105: 38, 2611: 20, 2612: 20, 2609: 12, 2610: 19, 4002: 126, 4003: 126,
         **{i: 35 for i in range(2404, 2421)}, **{i: 127 for i in (2710, 2720, 2730, 2740, 2750)}, **{i: 159 for i in range(3000, 3031)}}
VALUES = [*range(122, 125), 132, 133, 203, 204, 214, 215, *range(304, 307), *range(314, 317), 612, 613, 622, 623, 632, 633, 642, 643,
          *range(742, 746), *range(752, 755)]
OK = set(map(chr, range(32, 127))) | set("áéíóúüñÁÉÍÓÚÑ¿¡\"")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso")
    p.add_argument("elf", type=Path)
    p.add_argument("--todo", action="store_true")
    a = p.parse_args()
    src = (SRC / "textos_es.inc").read_text("utf-8")
    es = [(int(i), s) for i, s in re.findall(r'^T\((\d+), "((?:[^"\\]|\\.)*)"\)', src, re.M)]
    exe = [(int(i, 16), s) for i, s in re.findall(r'^E\((0x\w+), "((?:[^"\\]|\\.)*)"\)', src, re.M)]
    raw = next(b for tag, _, b in chunks(iso_file(a.iso, "DATA/FEND/FE2.TRK")) if tag.lower() == "txtr")
    en = {}
    for t in raw.split(b"\0"):
        m = re.match(rb"\s*(\d+) (.*)", t, re.S)
        if m:
            en[int(m[1])] = m[2].decode("latin1")
    elf = a.elf.read_bytes()
    port = {int(i): s for i, s in re.findall(r'\{ (\d+), "((?:[^"\\]|\\.)*)" \}', (SRC / "adapta.c").read_text("utf-8"))}
    bad = []

    def check(where, s, o, limit):
        if re.findall(r"%[-\d.l]*\w", s) != re.findall(r"%[-\d.l]*\w", o):
            bad.append(f"{where}: cambian los formatos")
        if len(s) > limit:
            bad.append(f"{where}: {len(s)} letras, caben {limit}")
        if set(s) - OK:
            bad.append(f"{where}: letras que no están: {''.join(set(s) - OK)}")
        if a.todo:
            print(f"{where:>9} {o!r}  ->  {s!r}")

    if [i for i, _ in es] != sorted({i for i, _ in es}):
        bad.append("los números no están en orden o se repiten")
    for i, s in es:
        o = port.get(i, en.get(i))
        if o is None:
            if i < 9000:   # los del port los pone cada archivo
                bad.append(f"{i}: no existe en el disco")
            continue
        check(i, s, o, LIMIT.get(i, 32 if i in VALUES else 255))
        if 3000 <= i < 3031 and set(re.findall(r"[~*#@$^+_]", s)) != set(re.findall(r"[~*#@$^+_]", o)):
            bad.append(f"{i}: cambian los íconos de botones")
    have = {i for i, _ in es}
    for i in sorted({**en, **port}):
        if i not in have and i not in SAME and (i in port or not any(x <= i <= y for x, y in SKIP)):
            bad.append(f"{i}: sin traducir ({port.get(i, en.get(i))[:40]!r})")
    for at, s in exe:
        q, = struct.unpack_from("<I", elf, at - VA)
        o = elf[q - VA:elf.index(b"\0", q - VA)].decode("latin1") if 0x100000 < q < 0x200000 else None
        if o is None:
            bad.append(f"{at:#x}: ahí no hay un puntero a un texto")
        else:
            check(hex(at), s, o, 31 if at >= 0x1ECF40 or at < 0x1ECE34 else 47)
    print(f"{len(es)} textos del disco y {len(exe)} del ejecutable; {len(bad)} avisos")
    print("\n".join("  " + b for b in bad))
    return bool(bad)


if __name__ == "__main__":
    raise SystemExit(main())
