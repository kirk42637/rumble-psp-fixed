#!/usr/bin/env python3
"""Elige qué funciones del dibujo corren desde la memoria interna de la PSP (psp/src/interna.c) y escribe psp/tools/interna.txt.

  interna.py --normal <rumble.elf> --traza <elf de trazas> perfil1.bin [perfil2.bin ...]

Las trazas son las de orden.py. Simula la caché de código y agrega de a una la función que más fallos quita por byte. La lista queda
de la más útil a la menos útil: si no cabe, link_game.py quita del final."""
import argparse, collections, struct
from pathlib import Path
import orden

HERE = Path(__file__).resolve().parent
SIZE = 0x4000


def load(files, inst, norm, every):
    blk, out = orden.blocks(inst, norm), []
    for p in files:
        raw, o, k = Path(p).read_bytes(), 0, 0
        while o < len(raw):
            n = struct.unpack_from("<I", raw, o)[0]
            if k % every == 0:
                out.append([(f, (norm[f][0] + s) >> 6, (norm[f][0] + e - 1) >> 6)
                            for f, s, e in orden.replay(struct.unpack_from(f"<{n}I", raw, o + 4), blk) if f in norm])
            k += 1
            o += 4 + n * 4
    return out


def misses(frames, inner):
    top = collections.Counter()
    for q in frames:
        c = [[-1, -1] for _ in range(128)]
        for f, a, b in q:
            if f in inner:
                continue
            for l in range(a, b + 1):
                w = c[l & 127]
                if w[0] == l:
                    continue
                if w[1] == l:
                    w.reverse()
                    continue
                w[1], w[0] = w[0], l
                top[f] += 1
    return top


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--normal", required=True)
    ap.add_argument("--traza", required=True)
    ap.add_argument("--cada", type=int, default=2, help="usa uno de cada tantos cuadros")
    ap.add_argument("--salida", default=str(HERE / "interna.txt"))
    ap.add_argument("perfil", nargs="+")
    a = ap.parse_args()
    norm = orden.disasm(a.normal)
    frames = load(a.perfil, orden.disasm(a.traza), norm, a.cada)
    draw, on = set(), False
    for l in (HERE / "orden.txt").read_text("utf-8").splitlines():
        if l[:1] == "[":
            on = l == "[dibujo]"
        elif on and l and l[0] != "#":
            draw.add(l)
    size = lambda f: len(norm[f][1]) * 4 + 8
    pick, used = [], 0
    top = misses(frames, set())
    first = sum(top.values())
    while True:
        base = sum(top.values())
        cand = sorted((f for f in top if f in draw and f not in pick and used + size(f) <= SIZE - 64), key=lambda f: -top[f] / size(f))[:14]
        gain = sorted(((base - sum(misses(frames, set(pick) | {f}).values())) / size(f), f) for f in cand)[::-1]
        if not gain or gain[0][0] <= 0:
            break
        for _, f in gain[:3]:
            if used + size(f) <= SIZE - 64:
                pick.append(f)
                used += size(f)
        top = misses(frames, set(pick))
    k = len(frames)
    print(f"fallos por cuadro: {first // k} -> {sum(top.values()) // k} con {used} bytes")
    Path(a.salida).write_text("# Funciones del dibujo que corren desde la memoria interna de 16 KB (psp/src/interna.c), de la más útil a la menos.\n"
                              "# La escribe psp/tools/interna.py.\n" + "\n".join(pick) + "\n", "utf-8", newline="\n")


main()
