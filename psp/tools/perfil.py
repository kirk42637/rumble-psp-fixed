#!/usr/bin/env python3
"""Resume perfil.bin (ver psp/src/perfil.c): instrucciones y llamadas por cuadro de cada función del juego.

Uso: python3 psp/tools/perfil.py <out>/gen/rumble.elf perfil.bin [cuántas] [función]
Las instrucciones son las de cada bloque básico por sus pasadas, sin la llamada al contador (2 por bloque). El código que
no es del juego (psp/src, newlib) no se cuenta. Con una función, lista sus bloques con sus pasadas por cuadro."""
import collections
import re
import struct
import subprocess
import sys

elf, prof = sys.argv[1:3]
top = int(sys.argv[3]) if len(sys.argv) > 3 else 40
only = sys.argv[4] if len(sys.argv) > 4 else None
raw = open(prof, "rb").read()
frames = struct.unpack_from("<I", raw)[0]
cnt = struct.unpack_from(f"<{len(raw) // 4 - 1}I", raw, 4)
WORDS = 0x280000 // 4
miss = cnt[WORDS:]   # solo con PSP_PERFIL="a,b,cache"
dis = subprocess.run(["psp-objdump", "-d", "--no-show-raw-insn", elf], capture_output=True, text=True).stdout.splitlines()
main = next(int(l.split()[0], 16) for l in dis if l.endswith("<main>:"))
MEM = re.compile(r"^(l|s)(w|h|hu|b|bu|wl|wr|wc1|v\.\w)$")
total, calls, size, loads, slow, dmiss, imiss = (collections.Counter() for _ in range(7))
edges = collections.Counter()
fn, passes, delay = None, 0, 0
for l in dis:
    if l.endswith(">:"):
        fn, passes, first, delay = l.split("<")[1][:-2], 0, True, 0
        continue
    c = l.split("\t")
    if len(c) < 2 or not l.startswith(" "):
        continue
    a, op, arg = int(c[0].strip(" :"), 16), c[1].strip(), c[2] if len(c) > 2 else ""
    size[fn] += 1
    if "<__sanitizer_cov_trace_pc>" in arg:
        delay = 2
        k = (a + 8 - main) >> 2
        passes = cnt[k] if 0 <= k < WORDS else 0
        if miss and passes:
            imiss[fn] += miss[k + 1]
        if first:
            calls[fn] += passes
            first = False
        if only == fn and passes:
            print(f"  {a:06x}: {passes / frames:.1f}")
        continue
    if "<__tsan_" in arg:
        k = (a + 8 - main) >> 2
        dmiss[fn] += miss[k] if miss and 0 <= k < WORDS else 0
        continue
    if delay:
        delay -= 1
        if delay == 1 or op == "nop":
            continue
    total[fn] += passes
    if MEM.match(op):
        loads[fn] += passes
    if op in ("div.s", "sqrt.s", "div", "divu"):
        slow[fn] += passes
    if op == "jal":
        m = re.search(r"<([^>+]+)>", arg)
        if m:
            edges[m[1]] += passes
print(f"{frames} cuadros; por cuadro: {sum(total.values()) / frames:.0f} instrucciones, {sum(calls.values()) / frames:.0f} "
      f"llamadas, {sum(loads.values()) / frames:.0f} accesos a memoria, {sum(slow.values()) / frames:.0f} div/sqrt; código tocado "
      f"{sum(size[f] for f in total if total[f]) * 4 // 1024} KB")
print("   instr  acum%  llamadas  i/llam  memoria div/sqrt  tamaño  función")
acc, tot = 0, sum(total.values()) or 1
for f, n in total.most_common(top):
    acc += n
    print(f"{n / frames:8.0f} {acc * 100 / tot:5.1f} {calls[f] / frames:9.1f} {n / max(calls[f], 1):7.0f} {loads[f] / frames:8.0f} "
          f"{slow[f] / frames:7.0f} {size[f] * 4:7}  {f}")
if miss:
    print(f"fallos de caché por cuadro (simulados): datos {sum(dmiss.values()) / frames:.0f}, código {sum(imiss.values()) / frames:.0f}")
    both = dmiss + imiss
    for f, n in both.most_common(top):
        print(f"  {n / frames:7.0f} (datos {dmiss[f] / frames:6.0f}, código {imiss[f] / frames:6.0f})  {f}")
ext = [(f, n) for f, n in edges.most_common() if f not in calls and n >= frames]
print("sin contador (psp/src, libc), llamadas por cuadro:", ", ".join(f"{f} {n / frames:.0f}" for f, n in ext[:30]))
