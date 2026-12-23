#!/usr/bin/env python3
"""Convierte los videos del disco (.FLM) a lo que la PSP reproduce barato: JPEG con el sonido original en ADPCM.

  python videos.py disc.iso videos [--calidad 80] [--solo INTRO,EAGAMES] [--ffmpeg ruta]

Parte del disco del usuario (en el repo no va nada del juego). Deja un .rvd por video; la carpeta va junto al EBOOT y la lee
psp/src/video.c, que explica el formato. Conserva la proporción 4:3 de la PS2 y los 30 cuadros por segundo. Necesita Pillow y
ffmpeg, que decodifica el MPEG-2.
"""
import argparse
import io
import struct
import subprocess
import tempfile
from pathlib import Path

from PIL import Image

from caratula import iso_file

VIDEOS = {"EAGAMES": "DATA/OPENING", "INTRO": "DATA/OPENING", "PAYOFF": "DATA/ABOUTEA", "CREDITS": "DATA/ABOUTEA"}
SCREEN_W, SCREEN_H = 480, 272
PAGE = 128 * 1024
FPS = 30000, 1001
RATE, SAMPLES = 22050, 28      # muestras por bloque de ADPCM
LEAD = 0.25                    # el sonido va un poco adelantado en el archivo: el hilo de sonido siempre tiene de dónde leer


def split(d):
    """MPEG-2 y ADPCM de un .FLM: tramos de 0x6000 bytes con bloques MPG2 y VAGM (el canal izquierdo entero y luego el derecho)."""
    video, audio = bytearray(), bytearray()
    for b in range(0, len(d) - 0x5FFF, 0x6000):
        i = b
        while i < b + 0x6000 - 16:
            tag, size = d[i:i + 4][::-1], struct.unpack_from("<I", d, i + 4)[0]
            if tag == b"FILL" or size < 8:
                break
            if tag == b"MPG2":
                video += d[i + 0x40:i + 0x40 + min(size - 0x40, struct.unpack_from("<I", d, i + 0x14)[0])]
            elif tag == b"VAGM":
                n = struct.unpack_from("<H", d, i + 0x18)[0]
                left, right = d[i + 0x40:i + 0x40 + n], d[i + 0x40 + n:i + 0x40 + 2 * n]
                for k in range(0, n, 16):
                    audio += left[k:k + 16] + right[k:k + 16]
            i += size
    return bytes(video), bytes(audio)


def size_of(video):
    w = struct.unpack_from(">I", video, 4)[0]
    return w >> 20, w >> 8 & 0xFFF


def frames(video, ffmpeg, quality):
    """Cada cuadro en JPEG: a escala de la pantalla y con margen negro hasta un múltiplo de 16."""
    w, h = size_of(video)
    dh = SCREEN_H * h / 448
    dw = SCREEN_H * 4 / 3 * w / 512
    iw, ih = round(dw / 2) * 2, round(dh / 2) * 2
    fw, fh = (iw + 15) & ~15, (ih + 15) & ~15
    with tempfile.TemporaryDirectory() as t:
        src = Path(t) / "v.m2v"
        src.write_bytes(video)
        p = subprocess.Popen([ffmpeg, "-v", "error", "-r", f"{FPS[0]}/{FPS[1]}", "-i", str(src), "-vf",
                              f"scale={iw}:{ih}:flags=lanczos", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"], stdout=subprocess.PIPE)
        out = []
        while len(raw := p.stdout.read(iw * ih * 3)) == iw * ih * 3:
            im = Image.new("RGB", (fw, fh))
            im.paste(Image.frombytes("RGB", (iw, ih), raw), ((fw - iw) // 2, (fh - ih) // 2))
            b = io.BytesIO()
            im.save(b, "JPEG", quality=quality, subsampling=2)   # 4:2:0 con las tablas de Huffman estándar
            out.append(b.getvalue())
        if p.wait() or not out:
            raise SystemExit("ffmpeg could not decode the video")
    return fw, fh, out


def pack(fw, fh, jpgs, audio):
    up = lambda v: (v + 63) & ~63
    pages, i, sent, total = [], 0, 0, len(audio) // 32

    def need(end):   # bloques de sonido que deben estar en el archivo hasta el cuadro end
        return total if end >= len(jpgs) else min(total, int((end * FPS[1] / FPS[0] + LEAD) * RATE / SAMPLES))

    def fits(n):
        return up(16 + 8 * n) + (need(i + n) - sent) * 32 + 64 + sum(up(len(j)) for j in jpgs[i:i + n]) <= PAGE

    while i < len(jpgs):
        n = 1
        if not fits(n):
            raise SystemExit("a frame does not fit in its page: lower --calidad")
        while i + n < len(jpgs) and fits(n + 1):
            n += 1
        page, blocks = bytearray(PAGE), need(i + n) - sent
        at = up(16 + 8 * n)
        struct.pack_into("<4I", page, 0, i, n, at, blocks * 32)
        page[at:at + blocks * 32] = audio[sent * 32:(sent + blocks) * 32]
        at = up(at + blocks * 32)
        for k, j in enumerate(jpgs[i:i + n]):
            struct.pack_into("<2I", page, 16 + 8 * k, at, len(j))
            page[at:at + len(j)] = j
            at = up(at + len(j))
        pages.append(bytes(page))
        sent += blocks
        i += n
    head = struct.pack("<4s9I", b"RVD1", fw, fh, len(jpgs), len(pages), PAGE, *FPS, RATE, total)
    return head.ljust(2048, b"\0") + b"".join(pages)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("iso")
    ap.add_argument("salida")
    ap.add_argument("--calidad", type=int, default=80)
    ap.add_argument("--solo", default=",".join(VIDEOS))
    ap.add_argument("--ffmpeg", default="ffmpeg")
    a = ap.parse_args()
    out = Path(a.salida)
    out.mkdir(parents=True, exist_ok=True)
    for name in a.solo.split(","):
        video, audio = split(iso_file(a.iso, f"{VIDEOS[name]}/{name}.FLM"))
        fw, fh, jpgs = frames(video, a.ffmpeg, a.calidad)
        data = pack(fw, fh, jpgs, audio)
        (out / f"{name}.rvd").write_bytes(data)
        s = len(jpgs) * FPS[1] / FPS[0]
        print(f"{name}: {size_of(video)[0]}x{size_of(video)[1]} -> {fw}x{fh}, {len(jpgs)} cuadros, {s:.1f} s, sonido "
              f"{len(audio) / 32 * SAMPLES / RATE:.1f} s, {len(data) / 1e6:.1f} MB, {len(data) / s / 1e3:.0f} KB/s, "
              f"cuadro medio {sum(map(len, jpgs)) / len(jpgs) / 1024:.1f} KB, mayor {max(map(len, jpgs)) / 1024:.1f} KB")


if __name__ == "__main__":
    main()
