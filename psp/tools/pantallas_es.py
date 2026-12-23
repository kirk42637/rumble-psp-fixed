#!/usr/bin/env python3
"""Arma pantallas_es.bin: en español, lo que el juego trae escrito dentro de sus imágenes.

  python pantallas_es.py disc.iso pantallas_es.bin [--vista carpeta]

Parte del disco del usuario, como pantallas.py: borra las letras, rellena con el fondo y escribe encima. Son los consejos y la
ayuda de controles de las pantallas de carga, los títulos verticales de los menús y las teclas para escribir el nombre. Va
junto al EBOOT y a pantallas.bin, con el mismo formato; el juego lo usa solo en español. Necesita Pillow y gcc.
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

import pantallas as P
import ipum
from caratula import iso_file

W, H, SW, SH, S = P.W, P.H, P.SW, P.SH, P.S
WHITE = (244, 244, 244)

P.CONFIG = [("Poder 1", "Acrobacia*", "Poder 2"), ("Acrobacia*", "Poder 1", "Poder 2"), ("Poder 1", "Poder 2", "Acrobacia*")]
P.LEFT = [None, "Cámara / Bocina", "Dirección", "Mirar atrás", "Dirección"]
P.RIGHT = [None, None, "Freno de mano", "Acelerar", "Freno/Reversa", "Pausa", "Volver a la pista"]
P.NOTE = "*Mantenlo en el aire y mueve el stick o la cruceta"

# Consejos: título, líneas (texto, x del centro, y, en la pantalla de 480x272) y consejo de abajo. Los íconos quedan donde están.
GAS, OIL = ["Gasolina mala: al que la pise", "le va a fallar el motor."], ["Aceite: deja la pista resbalosa", "para el que venga atrás."]
TIPS = {
    "HELPX1": ("PODERES", [(GAS, 255, 68), (["Hielo: déjalos fríos", "hasta los huesos."], 250, 104), (["Bomba: tírasela a un rival", "y hazlo volar."], 258, 140)],
               ["Consejo: si quedas mal parado, el botón", "SELECT te devuelve a la pista."]),
    "HELPX2": ("PODERES", [(OIL, 245, 67), (["Tornado: solo tú lo tienes. Manda", "la fuerza del viento contra los demás."], 258, 104),
                           (["Derrumbe: suelta un montón de rocas", "que no van a olvidar."], 252, 144)],
               ["Consejo: al soltar el tornado, quédate", "cerca, detrás de él. Así dura más."]),
    "HELPX3": ("PODERES", [(["Comodín: te puede ayudar o perjudicar.", "¿Te sientes con suerte?"], 250, 82),
                           (["Gran golpe: llévalo en el parachoques", "y llévate a todos por delante."], 250, 132)],
               ["Consejo: algunos poderes anulan", "el efecto de otros."]),
    "HELPX4": ("PODERES", [(["Nitro: si quieres más velocidad,", "úsalo y sal disparado."], 250, 68),
                           (["Invencible: te protege un rato", "de los peligros de la pista."], 238, 106),
                           (["Onda expansiva: un golpe supersónico", "que manda a volar a tus rivales."], 256, 146)],
               ["Consejo: haz acrobacias cada vez que", "puedas y gana ese impulso extra."]),
    "HELPX5": ("PODERES", [(GAS, 245, 68), (OIL, 240, 108), (["Supertracción: más agarre", "para tus llantas."], 248, 148)],
               ["Consejo: muchos poderes también se sueltan", "hacia atrás, para quien te persigue."]),
    "HELPX7": ("ACROBACIAS", [(["Prueba girar para el otro lado y combina", "acrobacias para sumar más puntos."], 240, 86),
                              (["Junta todos los cronómetros que puedas", "para ganar tiempo."], 240, 134)],
               ["Consejo: girar siempre hacia el mismo", "lado no es lo que más puntos da."]),
}
for _c, _b in (("A", "el botón R"), ("B", "el botón L"), ("C", "triángulo")):   # el botón de cada configuración
    TIPS["HELPX6" + _c] = ("ACROBACIAS", [([f"Mantén {_b} en el aire y mueve el auto", "para donde quieras: así haces acrobacias."], 240, 86),
                                          (["Si haces varias en un mismo salto,", "ganas más puntos."], 240, 134)],
                           ["Consejo: calcula el momento. Con las llantas", "en el piso te quedas sin dirección."])

ICONS = {"HELPX1": [(93, 112), (89, 180), (110, 241)], "HELPX2": [(75, 112), (92, 174), (113, 241)],   # centros en 512x448
         "HELPX3": [(66, 136), (66, 229)], "HELPX4": [(114, 111), (72, 176), (105, 248)], "HELPX5": [(91, 112), (75, 180), (88, 247)]}

TITLES = {0: "MENÚ PRINCIPAL", 1: "ELEGIR PISTA", 2: "TU NOMBRE", 3: "RÉCORDS DE PISTAS", 4: "CONTROLES", 5: "SALÓN DE CAMPEONES",
          6: "TABLA DEL CAMPEONATO", 7: "PREMIOS DEL CAMPEONATO", 8: "SALÓN DE RÉCORDS", 9: "ELEGIR AUTO", 10: "ELEGIR COPA",
          11: "OPCIONES DE CARRERA", 12: "MEMORY STICK", 13: "CONTRASEÑA", 14: "ELEGIR CARRERA", 15: "OPCIONES", 16: "TUS NÚMEROS",
          17: "GALERÍA", 18: "OPCIONES DE AUDIO", 19: "DESBLOQUEADO", 20: "MENÚ PRINCIPAL", 21: "MENÚ PRINCIPAL", 22: "MENÚ PRINCIPAL",
          23: "RÉCORDS DE ACROBACIAS"}

def arc(lay, bend, slope):
    """Curva una capa hacia arriba, como las letras del original."""
    w, h = lay.size
    mesh, step = [], 8 * S
    f = lambda x: (bend * (2 * x / w - 1) ** 2 + slope * (2 * x / w - 1)) * S
    for x in range(0, w, step):
        x1 = min(w, x + step)
        a, b = f(x), f(x1)
        mesh.append(((x, 0, x1, h), (x, -a, x, h - a, x1, h - b, x1, -b)))
    return lay.transform(lay.size, Image.MESH, mesh, Image.BICUBIC)


def tip(name, img):
    """Una pantalla de consejos."""
    title, blocks, foot = TIPS[name]
    zones = [(56, 88, 484, 254), (44, 352, 404, 392)] if title == "PODERES" else [(36, 80, 480, 254), (52, 352, 404, 392)]
    m = P.ink(img, zones, 118, 7)
    m = ImageChops.lighter(m, P.bright(img, (96, 24, 400, 72), False, 9))
    if title == "PODERES":   # los íconos no se tocan
        d = ImageDraw.Draw(m)
        for x, y in ICONS[name]:
            d.ellipse((x - 27, y - 27, x + 27, y + 27), fill=0)
    bg = P.fill(img, m).convert("RGBA")
    # velo: las letras se leen sobre cualquier fondo
    veil = Image.new("L", (SW, SH))
    for _, x, y in blocks:
        ImageDraw.Draw(veil).rounded_rectangle((x - 118, y - 12, x + 118, y + 14), 12, fill=75)
    veil = veil.filter(ImageFilter.GaussianBlur(9)).resize((W, H), Image.BICUBIC)
    bg.paste((4, 4, 12), (0, 0), veil)
    items = [(s, x, y + (i - (len(ls) - 1) / 2) * 13.5, 11.2, "c", WHITE) for ls, x, y in blocks for i, s in enumerate(ls)]
    bg.alpha_composite(P.down(arc(P.text((SW, SH), items), 5, 3), (W, H)))
    bg.alpha_composite(P.down(P.text((SW, SH), [(s, 220, 221 + i * 11, 9.6, "c", WHITE) for i, s in enumerate(foot)]), (W, H)))
    lay = P.neon(title, 21, (255, 206, 112), (150, 40, 40), 1.25 if len(title) < 9 else 1.0, 110, 1.1)
    bg.alpha_composite(lay, (246 - lay.width // 2, 47 - lay.height // 2))
    return bg.convert("RGB")


def label(img, box, s, px, color, bold=1):
    """Cambia una palabra dentro de una tecla o un rótulo. El fondo se rellena fila por fila con lo que hay a los lados."""
    x0, y0, x1, y1 = box
    for y in range(y0, y1):
        a, b = img.getpixel((x0, y)), img.getpixel((x1 - 1, y))
        for x in range(x0, x1):
            t = (x - x0) / (x1 - 1 - x0)
            img.putpixel((x, y), tuple(round(u + (v - u) * t) for u, v in zip(a, b)))
    n = 8
    t = Image.new("L", ((x1 - x0) * n, (y1 - y0) * n))
    f = ImageFont.load_default(px * n)
    P.put(t, (t.width - f.getlength(s)) / 2, t.height / 2, s, f, round(bold * n * 0.35))
    k = 0.2
    t = t.transform(t.size, Image.AFFINE, (1, k, -k * t.height / 2, 0, 1, 0), Image.BICUBIC).resize((x1 - x0, y1 - y0), Image.LANCZOS)
    img.paste(color, (x0, y0), t)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso")
    p.add_argument("out", type=Path)
    p.add_argument("--vista", type=Path)
    a = p.parse_args()
    if a.vista:
        a.vista.mkdir(parents=True, exist_ok=True)
    save = lambda im, n: a.vista and im.save(a.vista / f"{n}.png")
    patches = []

    def crop(key, im, box):
        patches.append((key, box[0] | box[1] << 16, box[2] - box[0], box[3] - box[1], im.crop(box).tobytes()))

    def changed(key, old, new):
        box = ImageChops.difference(old, new).getbbox()
        if box:
            crop(key, new, box)

    def decode(d):
        return P.checksum(d), ipum.decode(d)
    picture = lambda name: decode(iso_file(a.iso, name))

    screen = picture("DATA/OPENING/SPLASH1.LSC")[1].resize((SW, SH), Image.LANCZOS)
    helps = [picture(f"DATA/FEND/HELP{i}.LSC") for i in (1, 2, 3)]
    P.controls(helps, screen, crop, save)
    for key, img in helps:   # el rótulo junto al número
        box = (192, 326, 314, 364)
        m = Image.new("L", (W, H))
        ImageDraw.Draw(m).rectangle((200, 332, 308, 358), fill=255)
        new = P.fill(img, m).convert("RGBA")
        new.alpha_composite(P.down(P.text((SW, SH), [("Configuración", 238, 209.5, 13, "c", (250, 176, 40))]), (W, H)))
        crop(key, new.convert("RGB"), box)
        save(new, "configuracion")
    for name in TIPS:
        key, img = picture(f"DATA/FEND/{name}.LSC")
        new = tip(name, img)
        save(new.resize((SW, SH), Image.LANCZOS), name)
        for box in ((0, 20, 512, 266), (40, 346, 412, 398)):
            part = img.copy()
            part.paste(new.crop(box), box[:2])
            changed(key, img, part)
    for tag, par, d in P.chunks(iso_file(a.iso, "DATA/FEND/FE2.TRK")):
        if tag == "Bimg" and par in TITLES:
            key, img = decode(d)
            new = P.side(par, img, TITLES[par])
            save(new, f"titulo{par:02}")
            changed(key, img, new)
        elif tag == "Gimg" and par < 3:
            key, img = decode(d)
            new = img.copy()
            if par == 0:
                for box, s in (((5, 96, 59, 112), "Espacio"), ((68, 96, 123, 112), "Borrar"), ((131, 96, 186, 112), "Fin")):
                    label(new, box, s, 12, (62, 34, 12))
            else:
                label(new, (20, 2, 140, 20), f"Jugador {par}", 14, (215, 215, 225))
            save(new, f"nombre{par}")
            changed(key, img, new)

    P.write(a.out, patches)


if __name__ == "__main__":
    main()
