#!/usr/bin/env python3
"""Arma la carátula del EBOOT con el arte y la música del disco del usuario (no se guarda nada del juego en el repo).

  python caratula.py disc.iso carpeta_salida [--musica musica.wav --atracdenc ruta/atracdenc]

Deja ICON0.PNG (144x80) y PIC1.PNG (480x272) y, con --musica, SND0.AT3 (ATRAC3 de 132 kbps, 28 s como mucho). link_game.py
los mete en el EBOOT con CARATULA=carpeta_salida. Necesita Pillow y gcc (compila ipu_host.c). El WAV (44100 Hz, estéreo, 16
bits) sale de snd_host; atracdenc es libre: https://github.com/dcherednik/atracdenc
"""
import argparse
import struct
import subprocess
import tempfile
import wave
from array import array
from pathlib import Path

from PIL import Image, ImageDraw, ImageEnhance, ImageFilter

import ipum

PSP = Path(__file__).resolve().parent.parent


def iso_file(iso, path):
    with open(iso, "rb") as f:
        def rd(lba, n):
            f.seek(lba * 2048)
            return f.read(n)
        lba, size = struct.unpack("<I4xI", rd(16, 2048)[158:170])
        for part in path.split("/"):
            d, i = rd(lba, size), 0
            while i < len(d):
                n = d[i]
                if not n:
                    i = (i // 2048 + 1) * 2048
                    continue
                if d[i + 33:i + 33 + d[i + 32]].split(b";")[0] == part.encode():
                    lba, size = struct.unpack("<I4xI", d[i + 2:i + 14])
                    break
                i += n
            else:
                raise SystemExit(f"no está {path} en {iso}")
        return rd(lba, size)


def picture(iso, path):
    """Primera imagen del archivo de pantalla, en proporción 4:3."""
    d = iso_file(iso, path)
    return ipum.decode(d).resize((640, 480), Image.LANCZOS)


def images(iso, out):
    logo = picture(iso, "DATA/OPENING/SPLASH1.LSC")
    back = picture(iso, "DATA/LOCBB/BB2.LSC")
    icon = logo.crop((67, 97, 573, 378)).resize((144, 80), Image.LANCZOS)
    ImageEnhance.Contrast(icon).enhance(1.08).save(out / "ICON0.PNG")
    # Fondo: un auto en carrera, desde debajo del título de la pista. La barra de carga se tapa con lo que tiene arriba y abajo.
    x0, x1, y0, y1 = 100, 540, 288, 356
    a = back.crop((x0, y0 - 6, x1, y0)).resize((x1 - x0, 1), Image.BOX).filter(ImageFilter.BoxBlur(25))
    b = back.crop((x0, y1, x1, y1 + 6)).resize((x1 - x0, 1), Image.BOX).filter(ImageFilter.BoxBlur(25))
    fill = Image.new("RGB", (x1 - x0, y1 - y0))
    for y in range(y1 - y0):
        fill.paste(Image.blend(a, b, min(1.0, y / 40)), (0, y))
    mask = Image.new("L", back.size, 0)
    ImageDraw.Draw(mask).rectangle((x0 + 10, y0 + 5, x1 - 10, y1 - 5), fill=255)
    cover = back.copy()
    cover.paste(fill, (x0, y0))
    back.paste(cover, (0, 0), mask.filter(ImageFilter.GaussianBlur(3)))
    pic = back.crop((0, 112, 640, 474)).resize((480, 272), Image.LANCZOS)
    pic.save(out / "PIC1.PNG")


def sound(wav, atracdenc, out, tmp, secs=28):
    with wave.open(str(wav)) as w:
        if (w.getframerate(), w.getnchannels(), w.getsampwidth()) != (44100, 2, 2):
            raise SystemExit("la música debe ser WAV de 44100 Hz, estéreo y 16 bits")
        s = array("h", w.readframes(44100 * secs))
    n, fade = len(s) // 2, 44100
    peak = max(1, max(s), -min(s))
    for i in range(n):
        g = min(1.0, i / (fade / 8), (n - i) / fade) * 29000 / peak
        s[2 * i], s[2 * i + 1] = int(s[2 * i] * g), int(s[2 * i + 1] * g)
    with wave.open(str(tmp / "m.wav"), "wb") as w:
        w.setparams((2, 2, 44100, n, "NONE", ""))
        w.writeframes(s.tobytes())
    subprocess.run([str(Path(atracdenc).resolve()), "-e", "atrac3", "-i", "m.wav", "-o", "m.oma"], cwd=tmp, check=True,
                   stdout=subprocess.DEVNULL)
    d = (tmp / "m.oma").read_bytes()
    k = d.index(b"EA3\x01")   # cabecera OMA de 96 bytes; después, tramas de 384
    d = d[k + d[k + 5]:]
    d = d[:len(d) // 384 * 384]
    fmt = struct.pack("<HHIIHHHHIHHHH", 0x270, 2, 44100, 384 * 44100 // 1024, 384, 0, 14, 1, 0x1000, 0, 0, 1, 0)
    fact = struct.pack("<II", len(d) // 384 * 1024, 1024)
    body = b"WAVE" + b"".join(t + struct.pack("<I", len(c)) + c for t, c in ((b"fmt ", fmt), (b"fact", fact), (b"data", d)))
    (out / "SND0.AT3").write_bytes(b"RIFF" + struct.pack("<I", len(body)) + body)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso")
    p.add_argument("out", type=Path)
    p.add_argument("--musica")
    p.add_argument("--atracdenc", default="atracdenc")
    a = p.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as t:
        images(a.iso, a.out)
        if a.musica:
            sound(a.musica, a.atracdenc, a.out, Path(t))
    for f in sorted(a.out.iterdir()):
        print(f.name, f.stat().st_size)


if __name__ == "__main__":
    main()
