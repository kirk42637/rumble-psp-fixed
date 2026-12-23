#!/usr/bin/env python3
"""Arma la carpeta RUMBLEPSP completa a partir de tu propio disco de Rumble Racing (PS2, USA, SLUS-20174).

    python3 psp/tools/armar.py "Rumble Racing.iso" salida [--trabajo carpeta] [--pspdev carpeta] [--decomp carpeta]

Acepta .iso, .bin o .cue. Baja la decomp pública en una versión fija y, en Windows, el compilador de PSP; todo lo demás se
hace en esta PC. Nada del disco se envía a ningún lado. La carpeta que sale lleva partes del juego: es solo para ti.
"""
import argparse
import hashlib
import io
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ELF = "SLUS_201.74"
ELF_SHA = "e3c2c19b5fdeeac9fb1f5a9b893346e7892e564796fa2f74fc40ae17a8ade594"
DIRS = ("src/game,src/engine/core,src/engine/math,src/engine/resource,src/engine/graphics,src/engine/stream,"
        "src/engine/platform/cdrom,src/engine/platform/pad,src/engine/audio")

DECOMP_REV = "fcbb4731777fc15fe80f0d016aa40510bfe89ec8"
DECOMP_URL = f"https://codeload.github.com/ChrisCoy/rumble-racing-ps2-decomp/zip/{DECOMP_REV}"
DECOMP_SHA = "abd8760921edb85205c89ff3d48380c653ea205298eb54a8ee3daec5582c1067"   # de src, include y symbols (tree_sha)

# Compilador de PSP para Windows (GCC 15.2.0) y la biblioteca de MSYS2 que necesita para correr
WIN_PSPDEV = ("https://github.com/dmang-dev/pspdev-win/releases/download/v2/pspdev-win-15.2.0-v2.zip",
              "037f902acd90cfcf4711aeee6462479a6d0eabee6faf93ff44fe1081e653d512", "compilador de PSP (125 MB)")
WIN_MSYS = ("https://github.com/msys2/msys2-installer/releases/download/2026-12-16/msys2-base-x86_64-20261216.tar.xz",
            "4fc0648206189b7a97146dcd52ab305e26f64475910d7933f2e905d3d5c2b702", "bibliotecas de MSYS2 (43 MB)")


class Fallo(Exception):
    """Error que se le explica a la persona, sin traza."""


def say(text):
    print(text, flush=True)


# ---------------------------------------------------------------- disco

def image_file(path: Path) -> Path:
    if path.suffix.lower() != ".cue":
        return path
    tracks = re.findall(r'^\s*FILE\s+"?(.+?)"?\s+BINARY', path.read_text("utf-8", errors="replace"), re.M | re.I)
    named = path.with_name(Path(tracks[0]).name) if tracks else path
    beside = [path.with_suffix(".bin"), *sorted(path.parent.glob("*.[bB][iI][nN]"))]   # si renombraron el .bin
    found = next((p for p in ([named] if tracks else []) + beside if p.exists()), None)
    if not found:
        raise Fallo(f"No encuentro el archivo .bin de {path.name}. Tienen que estar en la misma carpeta.")
    return found


def layout(f) -> tuple[int, int]:
    """(tamaño de sector, dónde empiezan los datos) según dónde aparece la cabecera ISO 9660."""
    for size, start in ((2048, 0), (2352, 24), (2352, 16), (2336, 8), (2448, 24)):
        f.seek(16 * size + start)
        if f.read(6) == b"\x01CD001":
            return size, start
    raise Fallo("El archivo no parece la imagen de un disco. Tiene que ser .iso, .bin o .cue; si está en .zip, .7z o .chd, "
                "conviértelo primero.")


def read_disc(image: Path, out: Path):
    """Deja la imagen en sectores de 2048 bytes y revisa que sea el juego correcto. Devuelve el ejecutable."""
    if not image.exists():
        raise Fallo(f"No encuentro {image}")
    with open(image, "rb") as f:
        size, start = layout(f)

        def sectors(lba, length):
            data = bytearray()
            for i in range((length + 2047) // 2048):
                f.seek((lba + i) * size + start)
                data += f.read(2048)
            return bytes(data[:length])

        lba, length = struct.unpack("<I4xI", sectors(16, 2048)[158:170])
        root, i, elf = sectors(lba, length), 0, None
        names = []
        while i < len(root):
            n = root[i]
            if not n:
                i = (i // 2048 + 1) * 2048
                continue
            name = root[i + 33:i + 33 + root[i + 32]].split(b";")[0].decode("ascii", "replace")
            names.append(name)
            if name == ELF:
                elf = sectors(*struct.unpack("<I4xI", root[i + 2:i + 14]))
            i += n
        if elf is None:
            other = next((n for n in names if re.match(r"S[CL][EUPK][SMD]_\d", n)), "ninguno")
            raise Fallo(f"Este disco no es Rumble Racing USA (SLUS-20174). Ejecutable encontrado: {other}.")
        if hashlib.sha256(elf).hexdigest() != ELF_SHA:
            raise Fallo("El ejecutable del disco no coincide con el original: la copia está dañada o modificada. "
                        "Vuelve a sacar la imagen de tu disco.")
        total = image.stat().st_size // size
        if out.exists() and out.stat().st_size == total * 2048:
            return elf
        if shutil.disk_usage(out.parent).free < total * 2048 + (200 << 20):
            raise Fallo(f"Falta espacio: hacen falta {total * 2048 // (1 << 20) + 200} MB libres en {out.parent}")
        tmp = out.with_suffix(".parte")
        with open(tmp, "wb") as o:
            f.seek(0)
            for _ in range(0, total, 4096):
                block = f.read(size * 4096)
                if size == 2048:
                    o.write(block)
                else:
                    o.write(b"".join(block[p + start:p + start + 2048] for p in range(0, len(block) - size + 1, size)))
        if tmp.stat().st_size < total * 2048:
            raise Fallo("No se pudo leer la imagen completa.")
        tmp.replace(out)
    return elf


# ---------------------------------------------------------------- descargas

def fetch(url: str, what: str, sha: str | None, dest: Path) -> Path:
    if sha and dest.exists() and file_sha(dest) == sha:
        return dest
    say(f"  bajando {what}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_suffix(".parte")
    try:
        with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "armar"}), timeout=60) as r, open(tmp, "wb") as o:
            shutil.copyfileobj(r, o, 1 << 20)
    except OSError as e:
        raise Fallo(f"No se pudo bajar {what} de {url}\n  ({e})\nRevisa tu conexión y vuelve a intentarlo.")
    if sha and file_sha(tmp) != sha:
        tmp.unlink()
        raise Fallo(f"La descarga de {what} no coincide con la esperada, así que no se usa. Vuelve a intentarlo.")
    tmp.replace(dest)
    return dest


def file_sha(p: Path) -> str:
    with open(p, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def tree_sha(root: Path) -> str:
    """Huella del código que se compila: el zip de GitHub puede cambiar de bytes sin cambiar de contenido."""
    h = hashlib.sha256()
    files = [f for d in ("src", "include", "symbols") for f in (root / d).rglob("*") if f.suffix in (".c", ".h", ".csv")]
    for f in sorted(files, key=lambda f: f.relative_to(root).as_posix()):
        h.update(f.relative_to(root).as_posix().encode() + b"\0" + f.read_bytes().replace(b"\r\n", b"\n") + b"\0")
    return h.hexdigest()


def get_decomp(work: Path) -> Path:
    out = work / "decomp"
    if out.exists() and tree_sha(out) == DECOMP_SHA:
        return out
    data = fetch(DECOMP_URL, "la decomp (código público del juego)", None, work / "bajadas/decomp.zip")
    shutil.rmtree(out, ignore_errors=True)
    with zipfile.ZipFile(data) as z:   # solo lo que se compila; ningún script suyo
        for m in z.infolist():
            rel = m.filename.partition("/")[2]
            if not m.is_dir() and rel.startswith(("src/", "include/", "symbols/")) and rel.endswith((".c", ".h", ".csv")) \
                    and ".." not in rel:
                (out / rel).parent.mkdir(parents=True, exist_ok=True)
                (out / rel).write_bytes(z.read(m))
    if tree_sha(out) != DECOMP_SHA:
        raise Fallo("La decomp descargada no es la versión esperada.")
    data.unlink()
    return out


def get_pspdev(work: Path, given: Path | None) -> Path:
    exe = ".exe" if os.name == "nt" else ""
    for p in (given, Path(os.environ["PSPDEV"]) if os.environ.get("PSPDEV") else None):
        if p and (p / f"bin/psp-gcc{exe}").exists():
            return p.resolve()
    if os.name != "nt":
        p = Path("/usr/local/pspdev")
        if (p / "bin/psp-gcc").exists():
            return p
        raise Fallo("Instala el compilador de PSP (github.com/pspdev/pspdev) e indica su carpeta con --pspdev.")
    out = work / "pspdev"
    if (out / "listo").exists():
        return out
    tools = fetch(WIN_PSPDEV[0], WIN_PSPDEV[2], WIN_PSPDEV[1], work / "bajadas/pspdev.zip")
    msys = fetch(WIN_MSYS[0], WIN_MSYS[2], WIN_MSYS[1], work / "bajadas/msys2.tar.xz")
    say("  descomprimiendo el compilador")
    shutil.rmtree(out, ignore_errors=True)
    with zipfile.ZipFile(tools) as z:
        z.extractall(out)
    if not (out / "bin").exists():   # el zip trae una carpeta adentro
        inner = next(p.parent for p in out.glob("*/bin"))
        for p in list(inner.iterdir()):
            shutil.move(p, out / p.name)
    with tarfile.open(msys, "r:xz") as t:
        for m in t:
            if m.isfile() and re.search(r"/usr/bin/msys-[^/]+\.dll$", m.name):
                name = m.name.rsplit("/", 1)[1]
                if not (out / "bin" / name).exists():
                    (out / "bin" / name).write_bytes(t.extractfile(m).read())
    (out / "listo").write_text("ok")
    tools.unlink()   # ya no hacen falta
    msys.unlink()
    return out


# ---------------------------------------------------------------- pasos

def anon(data: bytes) -> bytes:
    """El registro se comparte al reportar una falla: la carpeta personal, que lleva el usuario, sale como ~."""
    for home in {str(Path.home()), os.environ.get("USERPROFILE", ""), os.environ.get("HOME", "")}:
        parts = [re.escape(x.encode()) for x in re.split(r"[\\/:]+", home) if x]
        if len(parts) > 1:
            data = re.sub(rb"(?i)[\\/]?" + parts[0] + rb":?[\\/]+" + rb"[\\/]+".join(parts[1:]) + rb"(?![\w.-])", b"~", data)
    return data


def steps(log: Path, env, *jobs):
    """Corre a la vez herramientas que no dependen entre sí. jobs: (nombre, argumentos...)."""
    procs = []
    for name, *args in jobs:
        out = open(log.with_name(f"{Path(args[0]).stem}.txt"), "w+b")
        procs.append((name, out, subprocess.Popen([sys.executable, *map(str, args)], env=env, stdout=out, stderr=subprocess.STDOUT)))
    failed = None
    for name, out, p in procs:
        code = p.wait()
        out.seek(0)
        data = anon(out.read())
        out.close()
        with open(log, "ab") as f:
            f.write(f"\n===== {name}\n".encode() + data)
        if code and not failed:
            failed = name, data
    if failed:
        tail = "\n".join(failed[1].decode("utf-8", "replace").splitlines()[-12:])
        raise Fallo(f"Falló este paso: {failed[0]}\n{tail}\n\nEl registro completo está en {log}")


README = """Rumble Racing para PSP (port no oficial)

1. Conecta la PSP por USB.
2. Copia la carpeta RUMBLEPSP a PSP/GAME de la Memory Stick.
3. Expulsa la PSP desde la PC y abre el juego en Juego > Memory Stick.

Hace falta una PSP 2000 o posterior con custom firmware.
Esta carpeta lleva partes de tu disco: no la compartas.
"""


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("disco", type=Path)
    p.add_argument("salida", type=Path)
    p.add_argument("--trabajo", type=Path, help="carpeta para descargas y compilación (por defecto, salida/_trabajo)")
    p.add_argument("--pspdev", type=Path)
    p.add_argument("--ffmpeg", default=shutil.which("ffmpeg"), help="para incluir los videos del juego")
    p.add_argument("--decomp", type=Path, help="usar una copia propia de la decomp")
    a = p.parse_args()
    work = (a.trabajo or a.salida / "_trabajo").resolve()
    final = a.salida.resolve() / "RUMBLEPSP"
    work.mkdir(parents=True, exist_ok=True)
    final.mkdir(parents=True, exist_ok=True)
    log = work / "registro.txt"
    log.write_bytes(b"")

    say("1/5 Revisando tu disco")
    iso = final / "disc.iso"
    elf = read_disc(image_file(a.disco), iso)
    (final / ELF).write_bytes(elf)

    say("2/5 Preparando las herramientas")
    pspdev = get_pspdev(work, a.pspdev)
    decomp = a.decomp.resolve() if a.decomp else get_decomp(work)
    if not a.decomp:
        (decomp / "config.toml").write_text(f'elf = "{(final / ELF).as_posix()}"\n', "utf-8")
    env = {k: v for k, v in os.environ.items() if not k.startswith(("PSP_", "PYTHON"))}   # sin opciones de diagnóstico sueltas
    env |= {"PSPDEV": str(pspdev), "PYTHONUTF8": "1", "SIN_MAKE": "1", "CARATULA": str(work / "caratula"),
            "PATH": str(pspdev / "bin") + os.pathsep + os.environ.get("PATH", "")}
    build = work / "psp"
    shutil.rmtree(build / "gen", ignore_errors=True)

    say("3/5 Compilando el juego y sacando el ícono y las pantallas (tarda unos minutos)")
    videos = [("videos", HERE / "videos.py", iso, final / "videos", "--ffmpeg", a.ffmpeg)] if a.ffmpeg else []
    if not videos:
        say("    (sin los videos del juego: para incluirlos hace falta ffmpeg)")
    steps(log, env, *videos,
          ("compilar", HERE / "build_game.py", "--decomp", decomp, "--out", build, "--dirs", DIRS),
          ("ícono y fondo", HERE / "caratula.py", iso, work / "caratula"),
          ("pantallas", HERE / "pantallas.py", iso, final / "pantallas.bin"),
          ("pantallas en español", HERE / "pantallas_es.py", iso, final / "pantallas_es.bin"))
    say("4/5 Enlazando")
    steps(log, env, ("enlazar", HERE / "link_game.py", "--decomp", decomp, "--out", build))
    say("5/5 Copiando el resultado")
    for name in ("EBOOT.PBP", "rumble_crash.prx"):
        shutil.copy(build / "gen" / name, final)
    (final.parent / "LEEME.txt").write_text(README, "utf-8")
    say(f"\nListo: {final}\nCópiala a PSP/GAME de tu Memory Stick.")


if __name__ == "__main__":
    for s in (sys.stdout, sys.stderr):
        if isinstance(s, io.TextIOWrapper):
            s.reconfigure(encoding="utf-8")
    try:
        main()
    except Fallo as e:
        say(f"\nNo se pudo armar.\n{e}")
        sys.exit(1)
