#!/usr/bin/env python3
"""Ordena las funciones para la caché de instrucciones de la PSP (16 KB): escribe psp/tools/orden.txt, que usa link_game.py.

  1. PSP_PERFIL=<a>,<b>,traza link_game.py ... y correr una carrera hasta pasar el cuadro b: deja perfil.bin junto al EBOOT con lo
     que corrió en cuatro cuadros. Guardar también su rumble.elf.
  2. link_game.py normal, con el mismo código.
  3. orden.py --traza <elf de trazas> --normal <out>/gen perfil1.bin [perfil2.bin ...]

--contra <n> deja los últimos n archivos fuera de la búsqueda y solo dice cómo les va. Los fallos son de una simulación."""
import argparse, bisect, collections, re, struct, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
TRACE = "<__sanitizer_cov_trace_pc>"


def run(*a):
    return subprocess.run([str(x) for x in a], capture_output=True, text=True, check=True).stdout


def disasm(elf):
    """{función: (dirección, [(instrucción, argumentos)])}; las repetidas llevan #n."""
    fns, cur = {}, None
    for l in run("psp-objdump", "-d", "--no-show-raw-insn", elf).splitlines():
        if l.endswith(">:"):
            base = name = l.split("<")[1][:-2]
            i = 2
            while name in fns:
                name = f"{base}#{i}"
                i += 1
            cur = fns[name] = (int(l.split()[0], 16), [])
        elif l.startswith(" "):
            c = l.split("\t")
            if len(c) > 1:
                cur[1].append((c[1].strip(), c[2] if len(c) > 2 else ""))
    return fns


def blocks(inst, norm):
    """Bloque por el PC que anota la traza: (función, tramos [(desde, hasta, función llamada)], si vuelve). Los bytes son los del
    ELF normal: se descuentan las llamadas a la traza y el resto se reparte según el tamaño de la función."""
    out, main = {}, inst["main"][0]
    for n, (a, x) in inst.items():
        at = [i for i, (_, g) in enumerate(x) if TRACE in g]
        if not at:
            continue
        cum, skip = [0], 0
        for _, g in x:
            if TRACE in g:
                skip = 2
            cum.append(cum[-1] + (0 if skip else 4))
            skip = max(0, skip - 1)
        k = len(norm[n][1]) * 4 / cum[-1] if n in norm and cum[-1] else .8
        off = lambda i: int(cum[i] * k)
        for q, i in enumerate(at):
            s, e = i + 2, at[q + 1] if q + 1 < len(at) else len(x)
            segs, st, ret = [], s, False
            for j in range(s, e):
                op, g = x[j]
                if op in ("jal", "jalr"):
                    m, en = re.search(r"<([^>+]+)>", g), min(j + 2, e)
                    segs.append((off(st), off(en), m[1] if m else "?"))
                    st = en
                ret |= op == "jr" and "ra" in g
            if st < e or not segs:
                segs.append((off(st), off(e), None))
            out[(a + (i + 2) * 4 - main) >> 2] = (n, segs, ret)
    return out


def replay(ks, blk):
    """Tramos de código en el orden en que corrieron, con las vueltas a quien llamó."""
    refs, stack = [], []

    def go(b, si, nxt):
        for i in range(si, len(b[1])):
            s = b[1][i]
            if s[1] > s[0]:
                refs.append((b[0], s[0], s[1]))
            if s[2] is not None and nxt and nxt[1][0][0] < 64 and s[2] in ("?", nxt[0].split("#")[0]):
                stack.append((b, i + 1))
                return True
        return False
    for i, k in enumerate(ks):
        b, nxt = blk.get(k), blk.get(ks[i + 1]) if i + 1 < len(ks) else None
        if not b or go(b, 0, nxt) or not nxt:
            continue
        while stack and (b[2] or nxt[0] != b[0]):
            b, si = stack.pop()
            if go(b, si, nxt):
                break
    return refs


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--traza", required=True)
    ap.add_argument("--normal", required=True)
    ap.add_argument("--segundos", type=int, default=120)
    ap.add_argument("--hilos", type=int, default=16)
    ap.add_argument("--contra", type=int, default=0)
    ap.add_argument("--salida", default=str(HERE / "orden.txt"))
    ap.add_argument("bins", nargs="+")
    a = ap.parse_args()
    gen = Path(a.normal)
    inst, norm = disasm(a.traza), disasm(gen / "rumble.elf")
    blk = blocks(inst, norm)
    refs, cuts, train = [], [], 0
    for i, p in enumerate(a.bins):
        raw, o = Path(p).read_bytes(), 0
        while o < len(raw):
            n = struct.unpack_from("<I", raw, o)[0]
            cuts.append(len(refs))
            refs += replay(struct.unpack_from(f"<{n}I", raw, o + 4), blk)
            o += 4 + n * 4
        if i < len(a.bins) - a.contra:
            train = len(cuts)

    # Lo que se puede mover: cada función del dibujo (zona 0) y cada objeto del juego (zona 1).
    draw = {p[3] for p in map(str.split, run("psp-nm", "-S", gen / "dibujo.o").splitlines()) if len(p) == 4 and p[2] in "tT"}
    owner, objs = {}, sorted((gen.parent / "obj").glob("*.o"))
    for i in range(0, len(objs), 200):
        for l in run("psp-nm", "-A", "--defined-only", *objs[i:i + 200]).splitlines():
            p = l.split()
            if p[-2] in "tT":
                owner.setdefault(p[-1], Path(l.split(".o:")[0]).name)
    units, where, game = [], {}, collections.OrderedDict()
    for at, n, size in sorted((at, n, len(x) * 4) for n, (at, x) in norm.items()):
        base = n.split(".cold")[0]
        if n in draw and base != n and base in where:   # lo que casi no corre va pegado a su función (pgo.py)
            k = where[base][0]
            where[n] = (k, at - units[k][3])
            units[k] = (0, max(units[k][1], at + size - units[k][3])) + units[k][2:]
        elif n in draw and not n.startswith("vu1_rec"):
            where[n] = (len(units), 0)
            units.append((0, size, 4, at, n))
        elif n in owner:
            game.setdefault(owner[n], []).append((at, n, size))
    for ob, v in game.items():
        for at, n, _ in v:
            where[n] = (len(units), at - v[0][0])
        units.append((1, max(at + s for at, _, s in v) - v[0][0], 16, v[0][0], ob))
    runs, cc, ci = [], [], 0
    for i, (n, s, e) in enumerate(refs):
        while ci < len(cuts) and cuts[ci] == i:
            cc.append(len(runs))
            ci += 1
        if n not in where and n in norm:
            where[n] = (len(units), 0)
            units.append((-1, len(norm[n][1]) * 4, 4, norm[n][0], n))
        if n in where:
            k, d = where[n]
            runs.append((k, s + d, e + d))
    zb = [min(x[3] for x in units if x[0] == z) for z in (0, 1)]

    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        with open(t / "e.txt", "w") as f:
            print(2, len(units), len(runs), len(cc), file=f)
            print(*zb, file=f)
            print(*cc, file=f)
            f.writelines(f"{z} {s} {al} {at}\n" for z, s, al, at, _ in units)
            f.writelines("%d %d %d\n" % x for x in runs)
        run("gcc", "-O2", "-o", t / "orden", HERE / "orden_host.c")
        one = lambda k: list(map(int, run(t / "orden", t / "e.txt", a.segundos, k, train, t / f"s{k}.txt").split())) + [k]
        with ThreadPoolExecutor(a.hilos) as ex:
            res = min(ex.map(one, range(1, (a.hilos if a.segundos else 1) + 1)), key=lambda x: x[1])
        lines = [list(map(int, l.split())) for l in open(t / f"s{res[-1]}.txt")]
    print(f"fallos de la caché de código por cuadro (simulados): {res[0]} -> {res[1]}"
          + (f"; en los apartados: {res[2]} -> {res[3]}" if a.contra else "") + f"; con el juego corrido: {res[4]}")
    top = sorted(lines, key=lambda x: -x[2])[:25]
    print("más fallos:", ", ".join(f"{units[k][4].split('__')[-1]} {m // train}" for _, k, m in top))
    if not a.segundos:
        return
    with open(a.salida, "w", encoding="utf-8", newline="\n") as f:
        f.write("# Orden de las funciones que corren en carrera, para la caché de código de 16 KB. Lo escribe psp/tools/orden.py.\n")
        for z, name in enumerate(("dibujo", "juego")):
            f.write(f"[{name}]\n")
            f.writelines((units[k][4].rsplit("__", 1)[-1] if z else units[k][4]) + "\n" for y, k, _ in lines if y == z)


if __name__ == "__main__":
    main()
