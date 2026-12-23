#!/usr/bin/env python3
"""Arma pantallas.bin: las pantallas de ayuda y el menú de controles con el dibujo de una PSP en vez del control de PS2.

  python pantallas.py disc.iso pantallas.bin [--vista carpeta]

Parte de las imágenes del disco del usuario (en el repo no va arte del juego): borra el control y sus etiquetas, conserva el
fondo y dibuja una PSP con los botones de psp/src/pad.c. El archivo va junto al EBOOT y lo lee psp/src/adapta.c, que dice el
formato. Lo que va en español lo arma pantallas_es.py. Necesita Pillow y gcc (compila ipu_host.c). --vista deja las pantallas en
PNG para revisarlas.
"""
import argparse
import math
import struct
import subprocess
import tempfile
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

import ipum
from caratula import iso_file

LINE = (247, 172, 92)
W, H = 512, 448      # imágenes del juego
SW, SH = 480, 272    # pantalla: todo se dibuja en esta proporción y luego se estira a 512x448
S = 6                # muestras por píxel

# Botones que cambian con la configuración (L, R, triángulo); el resto es igual en las tres. Ver pad.c.
CONFIG = [("Power-Up 1", "Stunt*", "Power-Up 2"), ("Stunt*", "Power-Up 1", "Power-Up 2"), ("Power-Up 1", "Power-Up 2", "Stunt*")]
LEFT = [None, "Camera (hold: Horn)", "Steering", "Rear-View", "Steering"]
RIGHT = [None, None, "Hand Brake", "Accelerate", "Brake/Reverse", "Pause", "Reset Vehicle"]
NOTE = "*Hold it in the air and push the analog stick or directional buttons"


# ---- archivos del juego ---------------------------------------------------------------------------------------------
def lz(s, i, n):
    """Bloques 'Rdat': literales, repetición de un byte y copias hacia adelante o en espejo."""
    o = bytearray()
    while len(o) < n:
        t = s[i] << 8 | s[i + 1]
        i += 2
        k = t >> 12 & 7
        if t & 0x8800 == 0x8800:
            if k:
                o += bytes([o[-(k | t >> 5 & 0x38)]]) * ((t & 255) + 3)
            else:
                o += s[i:i + (t & 0x7FF)]
                i += t & 0x7FF
            continue
        if k == 7:
            k += s[i]
            i += 1
        p, step = (len(o) - (t & 0xFFF) + 2, -1) if t & 0x8000 else (len(o) - (t & 0xFFF), 1)
        for j in range(k + 3):
            o.append(o[p + j * step])
    return bytes(o[:n])


def chunks(d):
    """Recursos de un .TRK: tramos de 0x6000 bytes con bloques SHOC (cabecera, datos y datos comprimidos)."""
    cur = None
    for b in range(0, len(d) - 0x5FFF, 0x6000):
        i = b
        while i < b + 0x6000 - 32:
            tag, size = d[i:i + 4][::-1], struct.unpack_from("<I", d, i + 4)[0]
            if tag == b"FILL" or size < 8:
                break
            sub = d[i + 16:i + 20][::-1]
            if tag == b"SHOC" and sub == b"SHDR":
                cur = [d[i + 24:i + 28][::-1].decode("latin1").strip(), *struct.unpack_from("<II", d, i + 28), bytearray()]
            elif tag == b"SHOC" and cur and sub in (b"SDAT", b"Rdat"):
                cur[3] += d[i + 20:i + size] if sub == b"SDAT" else lz(d, i + 24, struct.unpack_from("<I", d, i + 20)[0])
                if len(cur[3]) >= cur[2]:
                    yield cur[0], cur[1], bytes(cur[3][:cur[2]])
                    cur = None
            i += size


def checksum(d):
    """Igual que sum() en adapta.c."""
    s = len(d)
    for w in struct.unpack(f"<{len(d) // 4}I", d[:len(d) & ~3]):
        s = ((s << 5 | s >> 27) & 0xFFFFFFFF) ^ w
    return s


class Txf:
    """Archivo de texturas de 8 bits: registros de 72 bytes por textura y paletas de 256 colores en el orden CSM1 del GS."""
    def __init__(self, d):
        self.d, self.tex, i, sec = d, [], 8, {}
        while i < len(d) - 8:
            tag, n = d[i:i + 4], struct.unpack_from("<I", d, i + 4)[0]
            if tag == b"ZTHE":
                cnt, = struct.unpack_from("<I", d, i + 8)
                self.tex += [d[i + 12 + k * 72:i + 84 + k * 72] for k in range(cnt)]
            sec[tag] = (i + 8, n)
            i += 8 + n
        self.pix, self.clut, self.clhe = sec[b"TXDA"][0], sec[b"CLDA"][0], sec[b"CLHE"][0]

    def find(self, x, y):
        """Posición, tamaño y posición de la paleta de la textura que empieza en (x, y) de su página."""
        for t in self.tex:
            u, v, _, _, w, h = struct.unpack_from("<6H", t, 0x36)
            if (u, v) == (x, y) and t[0x30] == 0x13:
                off, idx = struct.unpack_from("<I", t)[0], t[0x44]
                c = struct.unpack_from("<I", self.d, self.clhe + idx * 12)[0]
                return self.pix + off, w, h, self.clut + c, struct.unpack_from("<H", self.d, self.clhe + idx * 12 + 10)[0]
        raise SystemExit(f"no está la textura {x},{y}")


CSM1 = [(i & 0xE7) | (i & 8) << 1 | (i & 16) >> 1 for i in range(256)]


# ---- dibujo ---------------------------------------------------------------------------------------------------------
BASE = dict(zip("áéíóúñÁÉÍÓÚÑ¿¡", "aeiounAEIOUN?!"))


def put(im, x, y, s, f, stroke):
    """Escribe en una máscara, desde x y centrado en y. La letra que trae Pillow no tiene tildes, ñ ni ¿ ¡: se le ponen aquí."""
    plain = "".join(BASE.get(c, c) for c in s)
    d = ImageDraw.Draw(im)
    d.text((x, y), plain, font=f, fill=255, stroke_width=stroke, anchor="lm")
    box = lambda c: d.textbbox((0, y), c, font=f, anchor="lm")
    px, low = f.size, box("x")[1]
    for i, c in enumerate(s):
        if c not in BASE:
            continue
        x0, b = x + f.getlength(plain[:i + 1]) - f.getlength(plain[i]), box(plain[i])
        cx, top, w = x0 + (b[0] + b[2]) / 2, b[1], px * 0.085 + stroke
        if c in "¿¡":
            q = tuple(round(v) for v in (x0 + b[0] - stroke - 1, b[1] - stroke, x0 + b[2] + stroke + 1, b[3] + stroke))
            g = im.crop(q).rotate(180)
            im.paste(0, q)
            im.paste(g, (q[0], q[1] + round((low - top) * 0.8)))
            continue
        if c == "í":   # fuera el punto
            top = low
            d.rectangle((x0 + b[0] - stroke, b[1] - stroke - 1, x0 + b[2] + stroke, low - stroke - 1), fill=0)
        if c in "ñÑ":
            v = [(cx + (t / 8 - 0.5) * px * 0.34, top - px * (0.14 + 0.03 * math.sin(t / 8 * 2 * math.pi))) for t in range(9)]
        else:
            v = [(cx - px * 0.02, top - px * 0.085), (cx + px * 0.09, top - px * 0.2)]
        d.line(v, fill=255, width=round(w), joint="curve")
def text(size, items):
    """Capa con textos en cursiva y sombra, como los del original. items: (texto, x, y centro, alto, alineación, color)."""
    w, h = size
    ink = Image.new("RGBA", (w * S, h * S))
    for s, x, y, px, al, col in items:
        px = int(px * S)
        f = ImageFont.load_default(px)
        b = f.getbbox(s, stroke_width=1)
        t = Image.new("L", (int(b[2] - b[0]) + px, px * 2))
        put(t, px // 4 - b[0], t.height * 0.5, s, f, 1)
        k = 0.2
        t = t.transform(t.size, Image.AFFINE, (1, k, -k * t.height / 2, 0, 1, 0), Image.BICUBIC)
        bb = t.getbbox()
        t = t.crop((bb[0], 0, bb[2], t.height))
        px0 = x * S - (t.width if al == "r" else t.width / 2 if al == "c" else 0)
        ink.paste(col + (255,), (round(px0), round(y * S - t.height / 2)), t)
    a = ink.getchannel("A")
    sh = Image.new("RGBA", ink.size)
    soft = ImageChops.offset(a, round(1.1 * S), round(1.1 * S)).filter(ImageFilter.GaussianBlur(S * 0.55))
    sh.putalpha(soft.point(lambda v: min(255, int(v * 1.5))))
    sh.alpha_composite(ink)
    return sh


def vgrad(size, top, bottom):
    m = Image.linear_gradient("L").resize(size)
    return Image.composite(Image.new("RGB", size, bottom), Image.new("RGB", size, top), m)


def psp(k, screen):
    """La consola a k píxeles por milímetro (170 x 74 mm con margen de 8). Devuelve la capa y dónde está cada botón."""
    M = 8
    w, h = int((170 + 2 * M) * k), int((74 + 2 * M) * k)
    im = Image.new("RGBA", (w, h))
    p = lambda x, y: ((x + M) * k, (y + M) * k)
    box = lambda x, y, r, ry=None: (*p(x - r, y - (ry or r)), *p(x + r, y + (ry or r)))
    mask = lambda: Image.new("L", (w, h))

    def paint(m, top, bottom=None):
        c = vgrad((w, h), top, bottom or top).convert("RGBA")
        bb = m.getbbox()
        if bb:   # el degradado va de arriba a abajo de la pieza
            c.paste(vgrad((w, bb[3] - bb[1]), top, bottom or top), (0, bb[1]))
        c.putalpha(m)
        im.alpha_composite(c)

    def shape(inset, y0=3.0, y1=74.0):
        """Silueta: lados redondos, borde de arriba apenas curvo."""
        m = mask()
        d = ImageDraw.Draw(m)
        pts, a, b, cy, ry = [], 85 - inset, 85 - inset, (y0 + y1) / 2, (y1 - y0) / 2 - inset
        for i in range(721):
            t = math.radians(i / 2)
            c, s = math.cos(t), math.sin(t)
            pts.append(p(85 + a * math.copysign(abs(c) ** 0.33, c), cy + ry * math.copysign(abs(s) ** 0.5, s)))
        d.polygon(pts, fill=255)
        return m

    body = shape(0)
    # brillo alrededor, como el del control original
    glow = Image.new("RGBA", (w, h), (150, 140, 235, 0))
    glow.putalpha(body.filter(ImageFilter.GaussianBlur(2.6 * k)).point(lambda v: int(v * 0.75)))
    im.alpha_composite(glow)
    # L y R asoman por arriba
    for sx in (0, 1):
        m = mask()
        d = ImageDraw.Draw(m)
        x = lambda v: 170 - v if sx else v
        d.polygon([p(x(u), v) for u, v in [(4.5 + 15 * (1 - math.sin(t * math.pi / 60)), 0.4 + 15 * (1 - math.cos(t * math.pi / 60)))
                                           for t in range(30, -1, -1)] + [(44, 0.4), (47, 1.6), (50, 6), (50, 16), (4.5, 16)]], fill=255)
        paint(m, (225, 228, 238), (120, 124, 140))
        m2 = m.filter(ImageFilter.MinFilter(int(0.9 * k) // 2 * 2 + 1))
        paint(m2, (158, 163, 180), (70, 74, 88))
    paint(body, (214, 217, 230), (96, 98, 116))
    inner = shape(1.1)
    paint(inner, (62, 64, 76), (20, 21, 27))
    # reflejo en la mitad de arriba
    m = mask()
    ImageDraw.Draw(m).ellipse((*p(-40, -60), *p(210, 30)), fill=46)
    paint(ImageChops.multiply(m, inner), (255, 255, 255))
    # pantalla
    m = mask()
    ImageDraw.Draw(m).rounded_rectangle((*p(35.5, 7.5), *p(134.5, 64.5)), 2.5 * k, fill=255)
    paint(m, (6, 6, 9))
    x0, y0, x1, y1 = (*p(38, 9.5), *p(132, 62.7))
    im.paste(screen.resize((int(x1 - x0), int(y1 - y0)), Image.LANCZOS), (int(x0), int(y0)))
    m = mask()
    ImageDraw.Draw(m).polygon([(x0, y0), (x0 + (x1 - x0) * 0.42, y0), (x0 + (x1 - x0) * 0.2, y1), (x0, y1)], fill=26)
    paint(m, (255, 255, 255))
    # cruceta
    cx, cy, a, t = 18.5, 25, 10.6, 3.7
    m = mask()
    d = ImageDraw.Draw(m)
    d.ellipse(box(cx, cy, 12.6), fill=255)
    paint(m, (24, 25, 31), (58, 60, 72))
    for dx, dy in ((0, -1), (0, 1), (-1, 0), (1, 0)):
        def arm(g):
            q = [(-t + g, -2.2 - g), (-t + g, -a + g), (t - g, -a + g), (t - g, -2.2 - g), (0, 0.6)]
            return [p(cx + (-u * dy if dy else -v * dx), cy + (-v * dy if dy else u * dx)) for u, v in q]
        m = mask()
        ImageDraw.Draw(m).polygon(arm(0), fill=255)
        paint(m, (232, 234, 242), (150, 153, 168))
        m = mask()
        ImageDraw.Draw(m).polygon(arm(0.8), fill=255)
        paint(m, (120, 124, 140), (72, 75, 90))
        m = mask()
        tri = [(-1.5, -a + 4.6), (1.5, -a + 4.6), (0, -a + 2.2)]
        ImageDraw.Draw(m).polygon([p(cx + (-u * dy if dy else -v * dx), cy + (-v * dy if dy else u * dx)) for u, v in tri], fill=255)
        paint(m, (250, 250, 255))
    # stick
    sx, sy = 19.5, 49.5
    for r, c0, c1 in ((8.2, (18, 18, 23), (60, 62, 74)), (6.9, (236, 238, 246), (128, 131, 148)), (6.0, (96, 99, 114), (52, 54, 66))):
        m = mask()
        ImageDraw.Draw(m).ellipse(box(sx, sy, r), fill=255)
        paint(m, c0, c1)
    m = mask()
    d = ImageDraw.Draw(m)
    for i in range(-1, 2):
        for j in range(-1, 2):
            d.ellipse(box(sx + i * 2.6, sy + j * 2.6, 0.62), fill=255)
    paint(m, (22, 22, 28))
    # botones con sus símbolos
    bx, by, g, r = 151.5, 25, 8.9, 5.1
    P = {"T": (bx, by - g), "O": (bx + g, by), "X": (bx, by + g), "S": (bx - g, by)}
    for n, (x, y) in P.items():
        for rr, c0, c1 in ((r + 0.8, (16, 16, 20), (70, 72, 86)), (r, (222, 225, 236), (118, 121, 138)), (r - 0.8, (54, 56, 68), (30, 31, 39))):
            m = mask()
            ImageDraw.Draw(m).ellipse(box(x, y, rr), fill=255)
            paint(m, c0, c1)
        m = mask()
        d, q, lw = ImageDraw.Draw(m), 2.55, int(1.05 * k)
        if n == "T":
            v = [p(x, y - q - 0.2), p(x + q * 1.1, y + q * 0.72), p(x - q * 1.1, y + q * 0.72)]
            d.line(v + v[:2], fill=255, width=lw, joint="curve")
            col = (92, 232, 190)
        elif n == "O":
            d.ellipse(box(x, y, q + 0.1), outline=255, width=lw)
            col = (255, 112, 112)
        elif n == "X":
            q *= 0.82
            d.line((*p(x - q, y - q), *p(x + q, y + q)), fill=255, width=lw)
            d.line((*p(x - q, y + q), *p(x + q, y - q)), fill=255, width=lw)
            col = (140, 176, 255)
        else:
            q *= 0.86
            d.rectangle((*p(x - q, y - q), *p(x + q, y + q)), outline=255, width=lw)
            col = (255, 140, 214)
        paint(m, col)
    # barra de abajo: HOME, volumen y demás; SELECT y START más grandes
    for x, rw in ((44, 3.2), (55, 2.6), (63, 2.6), (74, 2.6), (83, 2.6), (113, 4.4), (126, 4.4)):
        for e, c0, c1 in ((0.45, (190, 193, 206), (110, 113, 128)), (0, (70, 73, 86), (40, 42, 52))):
            m = mask()
            ImageDraw.Draw(m).rounded_rectangle((*p(x - rw - e, 67.2 - e), *p(x + rw + e, 70.2 + e)), 1.8 * k, fill=255)
            paint(m, c0, c1)
    for s, x in (("L", 21), ("R", 149)):
        m = mask()
        ImageDraw.Draw(m).text(p(x, 3.4), s, font=ImageFont.load_default(5.6 * k), fill=255, anchor="mm", stroke_width=int(0.22 * k))
        paint(m, (18, 18, 24))
    spots = {"L": (30, 1.2), "R": (140, 1.2), "UP": (cx, cy - a + 1.2), "LR": (cx - a + 1.4, cy), "DOWN": (cx, cy + a - 1.2),
             "STICK": (sx, sy + 5.4), "SELECT": (113, 69.6), "START": (126, 69.6), "T": (bx, by - g - r + 1), "O": (bx + g + r - 1, by),
             "X": (bx, by + g + r - 1), "S": (bx - g, by + r - 1), "RIGHTX": (cx + a - 1.4, cy)}
    return im, {n: (x + M, y + M) for n, (x, y) in spots.items()}


def diagram(size, center, width, xl, xr, yl, yr, screen):
    """PSP con una línea por botón hasta la columna de etiquetas. yl, yr: centro de cada fila."""
    k = width / 170
    unit, spots = psp(k * S, screen)
    im = Image.new("RGBA", (size[0] * S, size[1] * S))
    ox, oy = center[0] - unit.width / S / 2, center[1] - unit.height / S / 2
    im.alpha_composite(unit, (round(ox * S), round(oy * S)))
    at = lambda n: (ox + spots[n][0] * k, oy + spots[n][1] * k)
    dr = ImageDraw.Draw(im)

    def line(*pts):
        for c, w in (((20, 10, 4, 120), 2.2), (LINE + (255,), 1.15)):
            q = [(x * S, y * S) for x, y in pts]
            lay = Image.new("RGBA", im.size) if c[3] < 255 else None
            t = ImageDraw.Draw(lay) if lay else dr
            t.line(q, fill=c, width=round(w * S))
            for x, y in q[:-1]:
                e = w * S / 2
                t.rectangle((x - e, y - e, x + e, y + e), fill=c)
            x, y = q[-1]
            e = (w + 0.55) * S * 0.8
            t.ellipse((x - e, y - e, x + e, y + e), fill=c)
            if lay:
                im.alpha_composite(lay)

    # izquierda: L, arriba, izquierda y derecha, abajo, stick
    for n, y in zip(("L", "UP", "LR", "DOWN", "STICK"), yl):
        x1, y1 = at(n)
        line((xl, y), (x1, y), (x1, y1)) if abs(y - y1) > 1.5 else line((xl, y1), (x1, y1))
    for n, y in zip(("R", "T", "O", "X", "S", "START", "SELECT"), yr):
        x1, y1 = at(n)
        line((xr, y), (x1, y), (x1, y1)) if abs(y - y1) > 1.5 else line((xr, y1), (x1, y1))
    return im


def down(im, size):
    """Reduce una capa con alfa sin bordes oscuros (con el color multiplicado por el alfa)."""
    return im.convert("RGBa").resize(size, Image.LANCZOS).convert("RGBA")


# ---- fondo ----------------------------------------------------------------------------------------------------------
def fill(img, mask):
    """Rellena la máscara con lo que la rodea: baja de tamaño ignorando lo tapado y vuelve a subir."""
    keep = mask.point(lambda v: 0 if v > 127 else 255)
    im = img.copy()
    im.putalpha(keep)
    lev = [im.convert("RGBa")]
    while min(lev[-1].size) > 4:
        lev.append(lev[-1].resize([(n + 1) // 2 for n in lev[-1].size], Image.BOX))
    cur = lev[-1].convert("RGBA").convert("RGB")
    for x in lev[-2::-1]:
        x = x.convert("RGBA")
        cur = Image.composite(x.convert("RGB"), cur.resize(x.size, Image.BICUBIC), x.getchannel("A"))
    for r in (6, 4, 3, 2, 2, 1, 1):
        cur = Image.composite(img, cur.filter(ImageFilter.GaussianBlur(r)), keep)
    return cur


def ink(img, zone, thr=150, grow=9):
    """Máscara de las letras claras (con su sombra) y las líneas naranjas dentro de unas zonas."""
    r, g, b = img.split()
    over = lambda c, n: c.point(lambda v: 255 if v > n else 0)
    white = over(ImageChops.darker(ImageChops.darker(r, g), b), thr)
    orange = ImageChops.darker(ImageChops.darker(over(r, 165), over(g, 95)), over(ImageChops.subtract(r, b), 60))
    z = Image.new("L", img.size)
    for q in zone:
        ImageDraw.Draw(z).rectangle(q, fill=255)
    out = ImageChops.darker(ImageChops.lighter(white, orange), z).filter(ImageFilter.MaxFilter(grow))
    return ImageChops.lighter(out, ImageChops.offset(out, 2, 2))


# ---- títulos ------------------------------------------------------------------------------------------------------
# Letras angulosas de trazo propio: ancho y líneas, con la altura de 0 (arriba) a 1.
BOX = [(0, 0), (1, 0), (1, 1), (0, 1), (0, 0), (0.5, 0)]
GLYPH = {
    "A": (1, [[(0, 1), (0, 0), (1, 0), (1, 1)], [(0, 0.62), (1, 0.62)]]),
    "B": (1, [[(0, 0.5), (1, 0.5), (1, 1), (0, 1), (0, 0), (0.8, 0), (0.8, 0.5)]]),
    "C": (0.95, [[(1, 0), (0, 0), (0, 1), (1, 1)]]),
    "D": (1, [[(0, 0.5), (0, 1), (0.75, 1), (1, 0.72), (1, 0), (0, 0), (0, 0.5)]]),
    "E": (0.9, [[(1, 0), (0, 0), (0, 1), (1, 1)], [(0, 0.5), (0.85, 0.5)]]),
    "G": (1, [[(1, 0), (0, 0), (0, 1), (1, 1), (1, 0.55), (0.55, 0.55)]]),
    "I": (0, [[(0, 0), (0, 1)]]),
    "J": (0.8, [[(1, 0), (1, 1), (0, 1), (0, 0.6)]]),
    "K": (0.95, [[(0, 0), (0, 1)], [(1, 0), (0.2, 0.5), (1, 1)]]),
    "L": (0.85, [[(0, 0), (0, 1), (1, 1)]]),
    "M": (1.3, [[(0, 1), (0, 0), (0.5, 0.6), (1, 0), (1, 1)]]),
    "N": (1.05, [[(0, 1), (0, 0), (1, 1), (1, 0)]]),
    "O": (1, [BOX]),
    "P": (0.95, [[(0, 1), (0, 0), (1, 0), (1, 0.58), (0, 0.58)]]),
    "Q": (1, [BOX, [(0.6, 0.6), (1.1, 1.15)]]),
    "R": (0.95, [[(0, 1), (0, 0), (1, 0), (1, 0.55), (0, 0.55)], [(0.45, 0.55), (1, 1)]]),
    "S": (0.95, [[(1, 0), (0, 0), (0, 0.5), (1, 0.5), (1, 1), (0, 1)]]),
    "T": (0.95, [[(0, 0), (1, 0)], [(0.5, 0), (0.5, 1)]]),
    "U": (1, [[(0, 0), (0, 1), (1, 1), (1, 0)]]),
    "Y": (0.95, [[(0, 0), (0.5, 0.5), (1, 0)], [(0.5, 0.5), (0.5, 1)]]),
}
MARK = {"Á": "A", "É": "E", "Í": "I", "Ó": "O", "Ú": "U", "Ñ": "N"}


def tube(s, cap, k=1.0, line=0.55, n=8):
    """Letrero de tubos: el contorno de unas letras gruesas. Devuelve contorno y relleno (L), con margen; k estira a lo ancho."""
    t, slant, gap = cap * 0.25, 0.22, cap * 0.5 * k
    x, pad, segs = 0.0, cap, []
    for ch in s:
        if ch == " ":
            x += cap * 0.55 * k
            continue
        w, lines = GLYPH[MARK.get(ch, ch)]
        w *= cap * 0.62 * k
        segs += [[(x + u * w, v * (cap - t) + t / 2) for u, v in g] for g in lines]
        if ch == "Ñ":
            segs.append([(x + w * 0.1, -t * 1.05), (x + w * 0.9, -t * 1.05)])
        elif ch in MARK:
            segs.append([(x + w / 2 - t * 0.3, -t * 0.75), (x + w / 2 + t * 0.9, -t * 1.5)])
        x += w + gap
    size = (int((x + 2 * pad + cap * slant) * n), int((cap + 2 * pad) * n))
    m = Image.new("L", size)
    d = ImageDraw.Draw(m)
    r = t * n / 2
    for seg in segs:
        q = [((pad + u + (cap - v) * slant) * n, (pad + v) * n) for u, v in seg]
        d.line(q, fill=255, width=round(2 * r), joint="curve")
        for u, v in (q[0], q[-1]):
            d.rectangle((u - r, v - r, u + r, v + r), fill=255)
    e = max(3, round(line * n)) | 1
    edge = ImageChops.subtract(m.filter(ImageFilter.MaxFilter(e)), m.filter(ImageFilter.MinFilter(e)))
    small = (size[0] // n, size[1] // n)
    return edge.resize(small, Image.LANCZOS), m.resize(small, Image.LANCZOS)


def neon(s, cap, color, glow, k=1.0, body=70, line=0.55):
    """El letrero con su brillo y su sombra, en una capa."""
    edge, fill = tube(s, cap, k, line)
    out = Image.new("RGBA", edge.size)

    def add(c, a):
        lay = Image.new("RGBA", edge.size, c)
        lay.putalpha(a)
        out.alpha_composite(lay)
    add((0, 0, 0), ImageChops.offset(edge, 1, 1).filter(ImageFilter.GaussianBlur(0.8)).point(lambda v: min(255, int(v * 0.9))))
    add(glow, edge.filter(ImageFilter.GaussianBlur(2.2)).point(lambda v: min(255, int(v * 0.8))))
    add((0, 0, 0), fill.point(lambda v: v * body // 255))
    add(color, edge.point(lambda v: min(255, int(v * 1.15))))
    return out


def bright(img, zone, more, grow, r=9):
    """Máscara de lo que resalta sobre su alrededor dentro de una zona."""
    x0, y0, x1, y1 = zone
    c = img.crop(zone)
    g = ImageChops.lighter(c.getchannel("G"), c.getchannel("B")) if more else c.convert("L")
    low = g.filter(ImageFilter.MinFilter(r)).filter(ImageFilter.GaussianBlur(3))
    m = ImageChops.subtract(g, low).point(lambda v: 255 if v > 26 else 0).filter(ImageFilter.MaxFilter(grow))
    out = Image.new("L", img.size)
    out.paste(m, (x0, y0))
    return out


def side(n, img, s):
    """Cambia el título vertical del menú de fondo n."""
    y0 = 58 if n == 4 else 90
    zone = (436 if n == 6 else 450, y0, 486, 420)
    m = bright(img, zone, True, 7)
    c = img.crop(zone)
    px = [q for q in (c.getpixel((x, y)) for y in range(c.height) for x in range(c.width)) if min(q[1], q[2]) > q[0] + 12]   # el tono del original, más fuerte o más apagado
    px.sort(key=lambda q: -q[1])
    px = px[:400] or [(130, 230, 215)]
    col = tuple(sum(q[i] for q in px) // len(px) for i in range(3))
    bg = fill(img, m).convert("RGBA")
    k = 1.0
    lay = neon(s, 14, col, tuple(int(v * 0.55) for v in col), k)
    if lay.width - 28 > 292:
        k *= 292 / (lay.width - 28)
        lay = neon(s, 14, col, tuple(int(v * 0.55) for v in col), k)
    lay = lay.rotate(-90, expand=True)
    bg.alpha_composite(lay, (467 - lay.width // 2, y0 + 4 - 14))
    return bg.convert("RGB")


# ---- pantallas ------------------------------------------------------------------------------------------------------
def controls(helps, screen, crop, save):
    """HELP1 a HELP3: el control con las funciones de cada configuración."""
    img = helps[0][1]
    hull = Image.new("L", (640, 480))
    ImageDraw.Draw(hull).polygon([(170, 168), (196, 146), (242, 146), (258, 164), (328, 164), (342, 142), (380, 146), (400, 178), (414, 238),
                                  (408, 278), (346, 278), (326, 252), (250, 256), (228, 278), (172, 278), (166, 236)], fill=255)
    hull = hull.resize((W, H), Image.LANCZOS).filter(ImageFilter.MaxFilter(5))
    bg = fill(img, ImageChops.lighter(hull, ink(img, [(30, 100, 466, 262), (40, 392, 470, 426)])))
    # velo suave detrás: las letras se leen mejor y el relleno no llama la atención
    veil = Image.new("L", (SW, SH))
    ImageDraw.Draw(veil).rounded_rectangle((46, 66, 434, 150), 30, fill=125)
    veil = veil.filter(ImageFilter.GaussianBlur(16)).resize((W, H), Image.BICUBIC)
    bg = Image.composite(Image.new("RGB", (W, H), (6, 6, 16)), bg, veil)
    save(bg.resize((SW, SH), Image.LANCZOS), "ayuda_fondo")
    yl, yr = [57, 76, 95, 112, 139], [57, 73, 95, 111, 125, 139, 157]
    xl, xr = 122, 358
    art = diagram((SW, SH), (240, 110), 212, xl, xr, yl, yr, screen)
    bg = bg.convert("RGBA")
    bg.alpha_composite(down(art, (W, H)))
    white, note = (244, 244, 244), NOTE
    first = None
    for i, (key, _) in enumerate(helps):
        l, r = [CONFIG[i][0]] + LEFT[1:], list(CONFIG[i][1:]) + RIGHT[2:]
        items = [(s, xl - 4, y, 9.5, "r", white) for s, y in zip(l, yl)] + [(s, xr + 4, y, 9.5, "l", white) for s, y in zip(r, yr)]
        im = bg.copy()
        im.alpha_composite(down(text((SW, SH), items + [(note, 240, 247, 9.5, "c", white)]), (W, H)))
        im = im.convert("RGB")
        save(im.resize((SW, SH), Image.LANCZOS), f"ayuda{i + 1}")
        first = first or im
        crop(key, first, (0, 52, 512, 274))
        crop(key, first, (40, 390, 472, 426))
        if i:   # solo cambian tres etiquetas
            for x, y in ((xl - 80, yl[0]), (xr, yr[0]), (xr, yr[1])):
                x0, y0 = int(x * W / SW), int((y - 8) * H / SH)
                crop(key, im, (x0, y0, x0 + 86, y0 + 26))


def stunts(tips, plain, crop, save):
    """HELPX6A a C: 'Hold the ... button'. El fondo sin letras sale de HELPX7, que usa el mismo."""
    box = (90, 164, 124, 208)
    for i, (key, img) in enumerate(tips):
        what = "LRT"[(1, 0, 2)[i]]
        im = img.copy()
        zone = Image.new("L", (W, H))
        ImageDraw.Draw(zone).polygon([(96, 181), (113, 174), (117.5, 193), (100, 203)], fill=255)
        im.paste(plain, (0, 0), zone.filter(ImageFilter.GaussianBlur(0.7)))
        t = Image.new("RGBA", (40 * S, 40 * S))
        d = ImageDraw.Draw(t)
        c = 20 * S
        if what == "T":
            r = 7.2 * S
            d.ellipse((c - r, c - r, c + r, c + r), fill=(28, 29, 36, 255), outline=(228, 230, 240, 255), width=S)
            q = 3.6 * S
            v = [(c, c - q * 1.1), (c + q * 1.1, c + q * 0.75), (c - q * 1.1, c + q * 0.75)]
            d.line(v + v[:2], fill=(92, 232, 190, 255), width=int(1.4 * S), joint="curve")
        else:
            d.text((c, c), what, font=ImageFont.load_default(18.5 * S), fill=(250, 250, 250, 255), anchor="mm", stroke_width=S // 3)
            t = t.resize((int(t.width * 0.84), t.height), Image.LANCZOS)
        t = t.rotate(15, Image.BICUBIC)
        a = t.getchannel("A")
        sh = Image.new("RGBA", t.size)
        sh.putalpha(ImageChops.offset(a, S, int(1.4 * S)).filter(ImageFilter.GaussianBlur(S * 0.6)))
        sh.alpha_composite(t)
        t = down(sh, (sh.width // S, 40))
        lay = im.convert("RGBA")
        lay.alpha_composite(t, (107 - t.width // 2, 188 - 20))
        im = lay.convert("RGB")
        save(im.resize((SW, SH), Image.LANCZOS), f"consejo{i + 1}")
        crop(key, im, box)


def icons(d, patches, save):
    """Íconos L1 y R1 de la línea de ayuda de los menús: quedan como L y R de la PSP."""
    f, key = Txf(d), checksum(d)
    for x, y, s in ((0, 96, "L"), (32, 96, "R")):
        off, w, h, clut, fmt = f.find(x, y)
        assert fmt == 2   # color de 16 bits; el juego lo lee con TEXA: negro = transparente, bit alto = medio transparente
        pal = [((v & 31) * 255 // 31, (v >> 5 & 31) * 255 // 31, (v >> 10 & 31) * 255 // 31, 64 if v >> 15 else 128 if v else 0)
               for v in (struct.unpack_from("<H", d, clut + 2 * c)[0] for c in CSM1)]
        n = 8
        old = Image.new("RGBA", (w, h))
        old.putdata([pal[v][:3] + (min(255, pal[v][3] * 2),) for v in d[off:off + w * h]])
        t = Image.new("RGBA", (w * n, h * n))
        dr = ImageDraw.Draw(t)
        for g, col in ((0, (150, 152, 160, 255)), (1, (30, 30, 34, 255))):
            dr.rounded_rectangle(((3 + g) * n, (0.5 + g) * n, (27 - g) * n, (12.5 - g) * n), (6 - g) * n, fill=col,
                                 corners=(s == "L", s == "R", False, False))
        dr.text((15 * n, 6.7 * n), s, font=ImageFont.load_default(10 * n), fill=(160, 140, 255, 255), anchor="mm", stroke_width=5)
        new = down(t, (w, h))
        if save:
            save(old, f"icono_{s}_antes")
            save(new, f"icono_{s}")
        near = {}   # el color más parecido de su paleta
        idx = bytearray()
        for v in (new.getpixel((c % w, c // w)) for c in range(w * h)):
            if v not in near:
                k = v[3] / 255
                near[v] = min(range(256), key=lambda j: (v[3] - 2 * pal[j][3]) ** 2 + sum(
                    (v[c] * k - pal[j][c] * pal[j][3] / 128) ** 2 for c in range(3)))
            idx.append(near[v])
        idx = bytes(idx)
        patches.append((key, off, len(idx) // 16, 0, idx))


def console(d, screen, patches, save):
    """El dibujo del menú de controles: textura de 256x256 con 160 filas usadas (TEX_H y las filas de adapta.c)."""
    f = Txf(d)
    off, w, h, clut, _ = f.find(256, 256)
    assert (w, h) == (256, 256)
    art = down(diagram((256, 160), (127, 72), 180, 30, 224, [8, 38, 59, 76, 100], [8, 32, 59, 76, 92, 108, 126], screen), (256, 160))
    save(art, "consola")
    # paleta (0x80 = opaco en la PS2): 152 colores para la consola, 48 fijos para que los símbolos de los botones no pierdan
    # su color, 55 transparencias (brillo, líneas y bordes) y al final el vacío
    pix, pal = Image.new("L", (256, 256), 255), []
    zone = Image.new("L", art.size)
    ImageDraw.Draw(zone).ellipse((180, 40, 214, 76), fill=255)
    solid = art.getchannel("A").point(lambda v: 255 if v >= 240 else 0)
    m = ImageChops.darker(solid, ImageChops.invert(zone))
    some = Image.composite(art.convert("RGB"), Image.new("RGB", art.size, art.getpixel((128, 100))[:3]), m)
    q = some.quantize(152, dither=Image.Dither.NONE)
    c = (q.getpalette() + [0] * 768)[:456]
    pix.paste(Image.frombytes("L", q.size, q.tobytes()), (0, 0), m)
    pal += [(*c[3 * j:3 * j + 3], 128) for j in range(152)]
    mix = lambda u, v, t: tuple(round(x + (y - x) * t) for x, y in zip(u, v))
    pal += [(*mix((16, 16, 20), (225, 228, 238), j / 15), 128) for j in range(16)]
    pal += [(*mix((42, 43, 53), c, (j + 1) / 6), 128) for c in ((92, 232, 190), (255, 112, 112), (140, 176, 255), (255, 140, 214)) for j in range(6)]
    pal += [(*mix((42, 43, 53), LINE, (j + 1) / 8), 128) for j in range(8)]
    pal += [(*c, 1 + j * 118 // (n - 1)) for c, n in (((150, 140, 235), 27), (LINE, 10), ((172, 174, 190), 10), ((20, 12, 8), 8)) for j in range(n)]
    near = {}
    for y in range(art.height):
        for x in range(art.width):
            v = art.getpixel((x, y))
            if 2 < v[3] < 240 or v[3] >= 240 and zone.getpixel((x, y)):
                if v not in near:
                    near[v] = min(range(152, 200) if v[3] >= 240 else range(200, 255), key=lambda j: (v[3] - 2 * pal[j][3]) ** 2 + sum(
                        (v[c] * v[3] / 255 - pal[j][c] * pal[j][3] / 128) ** 2 for c in range(3)))
                pix.putpixel((x, y), near[v])
    pal.append((0, 0, 0, 0))
    raw = bytearray(1024)
    for j, c in enumerate(CSM1):
        raw[c * 4:c * 4 + 4] = bytes(pal[j])
    key = checksum(d)
    patches.append((key, off, 65536 // 16, 0, pix.tobytes()))
    patches.append((key, clut, 64, 0, bytes(raw)))


def write(out, patches):
    """El archivo que lee adapta.c: cabecera, parches y datos."""
    body, seen, base = b"", {}, 8 + 16 * len(patches)
    head = struct.pack("<4sI", b"RPA1", len(patches))
    for key, at, w, h, data in patches:
        if data not in seen:   # las partes iguales se guardan una vez
            seen[data] = base + len(body)
            body += data
        head += struct.pack("<IIHHI", key, at, w, h, seen[data])
    out.write_bytes(head + body)
    print(f"{out}: {len(patches)} parches, {out.stat().st_size} bytes")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso")
    p.add_argument("out", type=Path)
    p.add_argument("--vista", type=Path)
    a = p.parse_args()
    if a.vista:
        a.vista.mkdir(parents=True, exist_ok=True)
    save = lambda im, n: a.vista and im.save(a.vista / f"{n}.png")
    patches = []   # (clave, posición, ancho, alto, datos)

    def decode(d):
        return checksum(d), ipum.decode(d)
    picture = lambda name: decode(iso_file(a.iso, name))

    def crop(key, im, box):
        patches.append((key, box[0] | box[1] << 16, box[2] - box[0], box[3] - box[1], im.crop(box).tobytes()))

    # lo que se ve en la pantallita: el logo del juego
    screen = picture("DATA/OPENING/SPLASH1.LSC")[1].resize((SW, SH), Image.LANCZOS)

    helps = [picture(f"DATA/FEND/HELP{i}.LSC") for i in (1, 2, 3)]
    tips = [picture(f"DATA/FEND/HELPX6{c}.LSC") for c in "ABC"]
    plain = picture("DATA/FEND/HELPX7.LSC")[1]

    controls(helps, screen, crop, save)
    stunts(tips, plain, crop, save)
    for tag, par, d in chunks(iso_file(a.iso, "DATA/FEND/FE2.TRK")):
        if tag == "txf" and par == 1:
            icons(d, patches, save)
        elif tag == "txf2" and par == 2:
            console(d, screen, patches, save)
        elif tag == "Bimg" and par == 12:   # decía "Memory Card"
            key, img = decode(d)
            im = side(12, img, "MEMORY STICK")
            save(im, "titulo12")
            crop(key, im, ImageChops.difference(img, im).getbbox())

    write(a.out, patches)


if __name__ == "__main__":
    main()
