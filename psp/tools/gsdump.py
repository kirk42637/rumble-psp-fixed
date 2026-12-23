#!/usr/bin/env python3
"""Analiza gsdump.bin (un cuadro del GS volcado por gs_psp.c).

Registros de 9 palabras: tipo 0 = escritura de registro (reg, lo, hi); tipo 1 = vértice (prim|kick<<16, x, y, z, rgba,
u/s, v/t, q). Agrupa los vértices por el estado del GS en ese momento y muestra cuántos hay, su rango en pantalla
(coordenadas de PS2 menos XYOFFSET), z, color y alfa.

Uso: gsdump.py gsdump.bin [--orden]   (--orden: grupos en el orden en que se dibujan, no por cantidad)
"""
import struct
import sys
from collections import OrderedDict

PRIMS = ["pt", "ln", "ls", "tri", "ts", "fan", "spr", "?"]


def main() -> int:
    data = open(sys.argv[1], "rb").read()
    n = len(data) // 36
    regs = {}
    groups = OrderedDict()
    for i in range(n):
        w = struct.unpack_from("<9I", data, i * 36)
        if w[0] == 0:
            regs[w[1]] = w[2] | w[3] << 32
            continue
        prim = w[1] & 0x7FF
        ctx = (prim >> 9) & 1
        tex0 = regs.get(0x06 + ctx, 0)
        key = (ctx, prim & 7, (prim >> 4) & 1, (prim >> 6) & 1, (prim >> 8) & 1,
               tex0 & 0x3FFFFFFFF if prim & 0x10 else 0, (tex0 >> 35) & 3 if prim & 0x10 else 0,
               regs.get(0x42 + ctx, 0) & 0xFF00000000FF, regs.get(0x47 + ctx, 0) & 0x7FFFF, regs.get(0x4E + ctx, 0) >> 24 & 0x1FF)
        ofx = regs.get(0x18 + ctx, 0) & 0xFFFF
        ofy = (regs.get(0x18 + ctx, 0) >> 32) & 0xFFFF
        x = (w[2] - ofx) / 16
        y = (w[3] - ofy) / 16
        g = groups.setdefault(key, {"n": 0, "x": [x, x], "y": [y, y], "z": [w[4], w[4]], "a": set(), "rgb": set(),
                                    "first": i})
        g["n"] += 1
        g["x"] = [min(g["x"][0], x), max(g["x"][1], x)]
        g["y"] = [min(g["y"][0], y), max(g["y"][1], y)]
        g["z"] = [min(g["z"][0], w[4]), max(g["z"][1], w[4])]
        if len(g["a"]) < 6:
            g["a"].add(w[5] >> 24)
        if len(g["rgb"]) < 3:
            g["rgb"].add(w[5] & 0xFFFFFF)
    items = list(groups.items())
    if "--orden" not in sys.argv:
        items.sort(key=lambda kv: -kv[1]["n"])
    print(f"{n} registros, {len(groups)} grupos")
    print("ctx prim tme abe fst  tex0(tbp,tbw,psm,tw,th)  tfx alpha  test  zbuf | n  x  y  z  alfa  rgb")
    for k, g in items[:60]:
        ctx, pt, tme, abe, fst, tex0, tfx, alpha, test, zbuf = k
        t = (f"{tex0 & 0x3FFF:x},{tex0 >> 14 & 0x3F},{tex0 >> 20 & 0x3F:02x},{1 << (tex0 >> 26 & 0xF)}x{1 << (tex0 >> 30 & 0xF)}"
             if tme else "-")
        print(f"{ctx + 1} {PRIMS[pt]:>4} {tme} {abe} {fst} {t:>24} {tfx} {alpha:x} {test:05x} {zbuf:03x} | {g['n']:6d} "
              f"x {g['x'][0]:.0f}..{g['x'][1]:.0f} y {g['y'][0]:.0f}..{g['y'][1]:.0f} z {g['z'][0]}..{g['z'][1]} "
              f"a {sorted(g['a'])} rgb {[hex(c) for c in sorted(g['rgb'])]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
