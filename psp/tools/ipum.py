#!/usr/bin/env python3
"""Decodifica las imágenes "ipum" del disco en la PC, sin compilador. Hace lo mismo que psp/src/ipu.c (de ahí lee las
tablas), así que solo hace falta Python con Pillow.

    python3 psp/tools/ipum.py imagen.ipu salida.png
"""
import re
import struct
import sys
from pathlib import Path

from PIL import Image

EOB, ESC = 64, 65
_t = None


def _tables():
    global _t
    if _t:
        return _t
    src = (Path(__file__).resolve().parents[1] / "src/ipu.c").read_text("utf-8")

    def nums(name):
        body = re.search(re.escape(name) + r"[^=]*=\s*(\{.*?\});", src, re.S).group(1)
        return [int(n, 0) for n in re.findall(r"0x[0-9A-Fa-f]+|\d+", body)]

    ac = []
    for name, eob in (("k_b14", (2, 2)), ("k_b15", (4, 6))):
        n = nums(name)
        t = [None] * 65536   # por los próximos 16 bits: (salto, nivel, largo)
        codes = [tuple(n[i:i + 4]) for i in range(0, len(n), 4)] + [(EOB, 0, *eob), (ESC, 0, 6, 1)]
        for run, level, size, code in codes:
            a = code << (16 - size)
            t[a:a + (1 << (16 - size))] = [(run, level, size)] * (1 << (16 - size))
        ac.append(t)
    zz = nums("k_zigzag")
    _t = ac, (zz[:64], zz[64:]), nums("k_quant"), nums("k_nonlinear")
    return _t


def _idct(v, a, s):
    x0, x1, x2, x3, x4, x5, x6, x7 = v[a:a + 8 * s:s]
    p, q = (x0 + x4) * 0.70710678, (x0 - x4) * 0.70710678
    r, t = x2 * 0.92387953 + x6 * 0.38268343, x2 * 0.38268343 - x6 * 0.92387953
    e0, e3, e1, e2 = p + r, p - r, q + t, q - t
    o0 = x1 * 0.98078528 + x3 * 0.83146961 + x5 * 0.55557023 + x7 * 0.19509032
    o1 = x1 * 0.83146961 - x3 * 0.19509032 - x5 * 0.98078528 - x7 * 0.55557023
    o2 = x1 * 0.55557023 - x3 * 0.98078528 + x5 * 0.19509032 + x7 * 0.83146961
    o3 = x1 * 0.19509032 - x3 * 0.55557023 + x5 * 0.83146961 - x7 * 0.98078528
    v[a:a + 8 * s:s] = ((e0 + o0) * .5, (e1 + o1) * .5, (e2 + o2) * .5, (e3 + o3) * .5,
                        (e3 - o3) * .5, (e2 - o2) * .5, (e1 - o1) * .5, (e0 - o0) * .5)


def decode(d):
    """Primer cuadro de los datos (desde "ipum") como imagen RGB."""
    d = d[d.index(b"ipum"):]
    w, h = struct.unpack_from("<HH", d, 8)
    acs, zigzags, quant, nonlinear = _tables()
    flags = d[16]
    prec, field_bit, mpeg1 = flags & 3, flags & 4, flags >> 7 & 1
    zz, ac, nl = zigzags[flags >> 4 & 1], acs[flags >> 5 & 1], flags >> 6 & 1
    q = nonlinear[1] if nl else 2
    data, pos, end = d[17:] + bytes(16), 0, (len(d) - 17) * 8

    def peek(k):
        b = pos >> 3
        return (int.from_bytes(data[b:b + 4], "big") << (pos & 7) & 0xFFFFFFFF) >> (32 - k)

    def get(k):
        nonlocal pos
        v = peek(k)
        pos += k
        return v

    def dc(chroma):
        nonlocal pos
        v = peek(10)
        if not chroma and v >> 7 < 7:
            size, n = ((1, 2), (1, 2), (2, 2), (2, 2), (0, 3), (3, 3), (4, 3))[v >> 7]
        elif chroma and v >> 8 < 3:
            size, n = v >> 8, 2
        else:   # una fila de unos: la cantidad da el tamaño
            top, ones = (10 if chroma else 9), 0
            while ones < top and v >> (9 - ones) & 1:
                ones += 1
            size, n = (11, top) if ones == top else (ones + (1 if chroma else 2), ones + 1)
        pos += n
        if not size:
            return 0
        x = get(size)
        return x if x >> (size - 1) else x - (1 << size) + 1

    pred, mw, mh = [128 << prec] * 3, w >> 4, h >> 4
    planes = bytearray(w * h), bytearray(w * h // 4), bytearray(w * h // 4)
    luma, cb, cr = planes
    for n in range(mw * mh):
        if n and not get(1):
            raise ValueError("imagen ipum dañada")
        new_q = not get(1)
        if new_q and not get(1):
            raise ValueError("imagen ipum dañada")
        field = get(1) if field_bit else 0
        if new_q:
            c = get(5)
            q = nonlinear[c] if nl else c * 2
        mx, my = n % mw, n // mw
        for b in range(6):
            c = max(0, b - 3)
            pred[c] += dc(c > 0)
            f = [0.0] * 64
            f[0] = float(pred[c] << (3 - prec))
            i, rows = 1, 0
            while True:
                e = ac[peek(16)]
                if not e or pos > end:
                    raise ValueError("imagen ipum dañada")
                run, level, size = e
                pos += size
                if run == EOB:
                    break
                if run == ESC:
                    run = get(6)
                    if mpeg1:
                        level = get(8)
                        level = get(8) if level == 0 else get(8) - 256 if level == 128 else level - 256 if level > 128 else level
                    else:
                        level = get(12)
                        level -= 4096 if level & 0x800 else 0
                elif get(1):
                    level = -level
                i += run
                if i > 63:
                    raise ValueError("imagen ipum dañada")
                k = zz[i]
                i += 1
                f[k] = float(max(-2048, min(2047, int(level * q * quant[k] / 16))))
                rows |= 1 << (k >> 3)
            if rows:
                rows |= 1
                for r in range(8):
                    if rows >> r & 1:
                        _idct(f, r * 8, 1)
                for x in range(8):
                    _idct(f, x, 8)
                px = bytes([0 if v < 0 else 255 if v > 255 else int(v + 0.5) for v in f])
            else:
                px = bytes([max(0, min(255, int(f[0] / 8 + 0.5)))]) * 64
            if c:
                out, a, step = planes[c], my * 8 * (w >> 1) + mx * 8, w >> 1
            elif field:   # bloques 0-1: líneas pares; 2-3: impares
                out, a, step = luma, (my * 16 + (b >> 1)) * w + mx * 16 + (b & 1) * 8, w * 2
            else:
                out, a, step = luma, (my * 16 + (b >> 1) * 8) * w + mx * 16 + (b & 1) * 8, w
            for r in range(8):
                out[a:a + 8] = px[r * 8:r * 8 + 8]
                a += step
    # a RGB, con el croma repetido 2x2 como el IPU
    yy = [(i - 16) * 1.1640625 + 0.5 for i in range(256)]
    rv, gv = [1.59375 * (i - 128) for i in range(256)], [-0.8125 * (i - 128) for i in range(256)]
    gu, bu = [-0.390625 * (i - 128) for i in range(256)], [2.015625 * (i - 128) for i in range(256)]
    clamp = [0] * 512 + list(range(256)) + [255] * 768
    rgb = bytearray(w * h * 3)
    for y in range(h):
        l, a = luma[y * w:(y + 1) * w], (y >> 1) * (w >> 1)
        u = [x for x in cb[a:a + (w >> 1)] for _ in (0, 1)]
        v = [x for x in cr[a:a + (w >> 1)] for _ in (0, 1)]
        o = y * w * 3
        rgb[o:o + w * 3:3] = bytes([clamp[int(yy[i] + rv[k] + 512)] for i, k in zip(l, v)])
        rgb[o + 1:o + w * 3:3] = bytes([clamp[int(yy[i] + gu[j] + gv[k] + 512)] for i, j, k in zip(l, u, v)])
        rgb[o + 2:o + w * 3:3] = bytes([clamp[int(yy[i] + bu[j] + 512)] for i, j in zip(l, u)])
    return Image.frombytes("RGB", (w, h), bytes(rgb))


if __name__ == "__main__":
    decode(Path(sys.argv[1]).read_bytes()).save(sys.argv[2])
