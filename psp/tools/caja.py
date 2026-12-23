#!/usr/bin/env python3
"""Lee caja.bin (junto al EBOOT): los últimos segundos de la carrera antes de un cuelgue de la consola.
Uso: caja.py caja.bin [cuántas muestras]"""
import re
import sys

data = open(sys.argv[1], "rb").read()
rows = []
for i in range(0, len(data), 512):
    t = data[i:i + 512].split(b"\0")[0].decode("latin-1").strip()
    m = re.match(r"#(\d+) ", t)
    if m:
        rows.append((int(m[1]), t))
rows.sort()
print("\n".join(t for _, t in rows[-int(sys.argv[2]) if len(sys.argv) > 2 else -20:]))
