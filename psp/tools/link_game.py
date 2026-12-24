#!/usr/bin/env python3
"""Genera lo que falta para enlazar los objetos de build_game.py en un EBOOT de PSP y lo enlaza.

Uso (en WSL, después de build_game.py):
    python3 psp/tools/link_game.py --decomp /root/rumble-decomp --out /root/rpb

Genera en --out/gen:
  * data_syms.S   el bloque ps2_image (1,3 MB) y cada D_XXXXXXXX / global con nombre como dirección dentro de él
  * stubs.c       una función vacía que avisa por cada función que el juego llama y no está compilada
  * fn_table.c    dirección original -> función PSP, para punteros a función guardados en los datos del ELF
  * Makefile      usa build.mak de PSPSDK
No contiene nada del juego: el contenido de ps2_image se carga en ejecución desde tu propio ELF.
"""
import argparse
import csv
import os
import re
import shutil
import subprocess
from pathlib import Path

import pgo

HERE = Path(__file__).resolve().parent.parent  # psp/
PSPDEV = Path(os.environ.get("PSPDEV", "/usr/local/pspdev"))
NM = PSPDEV / "bin" / "psp-nm"

IMAGE_BASE = 0x00100000
IMAGE_END = 0x0024B010
TEXT_END = 0x001D7BB8
GP = 0x001F16F0


def nm_symbols(paths, defined: bool) -> set[str]:
    out = set()
    for i in range(0, len(paths), 100):
        args = [str(NM), "-g", "--defined-only" if defined else "-u", *map(str, paths[i:i + 100])]
        p = subprocess.run(args, capture_output=True, text=True)
        for line in p.stdout.splitlines():
            parts = line.split()
            if defined and len(parts) == 3 and parts[1] not in "Uw":
                out.add(parts[2])
            elif not defined and len(parts) >= 2 and parts[-2] in ("U", "w"):
                out.add(parts[-1])
    return out


def d_addr(name: str) -> int | None:
    m = re.fullmatch(r"D_([0-9A-Fa-f]{8})", name)
    if not m:
        return None
    v = int(m.group(1), 16)
    if v < 0x10000:                      # D_0000xxxx: offset de 16 bits CON SIGNO desde $gp (0x99B8 = -0x6648)
        return GP + (v - 0x10000 if v >= 0x8000 else v)
    if v >= 0xFFFF0000:                  # D_FFFFxxxx: offset negativo desde $gp
        return GP + (v - 0x100000000)
    return v


PRIV = re.compile(r"^(mfc0|mtc0|cfc0|ctc0|cache|eret|tlb\w+|di|ei|halt|dbreak|dret|c0|l[ql]|s[qc]|ld|sd|dmfc1|dmtc1|0x[0-9a-f]+|\.word)$")


def make(folder: Path, env: dict) -> tuple[int, str]:
    """make si está instalado; si no (Windows), sin_make.py hace los mismos pasos."""
    if shutil.which("make") and os.environ.get("SIN_MAKE") != "1":
        p = subprocess.run(["make", "-j8"], cwd=folder, env=env, capture_output=True, text=True)
        return p.returncode, p.stdout + p.stderr
    import sin_make
    return sin_make.build(folder, PSPDEV, env)


def privileged(elf: Path, env: dict) -> list[str]:
    """Instrucciones de kernel o de PS2 que quedaron en el código: la consola se cae al ejecutarlas."""
    out = subprocess.run(["psp-objdump", "-d", str(elf)], env=env, capture_output=True, text=True).stdout
    fn, bad = "?", []
    for line in out.splitlines():
        if line.endswith(">:"):
            fn = line.split("<")[1][:-2]
            continue
        c = line.split("\t")
        if len(c) > 2 and PRIV.match(c[2].strip()) and not fn.startswith("me_"):   # me_*: corre en el Media Engine
            bad.append(f"{fn}: {' '.join(c[2:])}")
    return bad


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--decomp", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--no-make", action="store_true")
    args = ap.parse_args()
    decomp, out = Path(args.decomp), Path(args.out)
    gen = out / "gen"
    gen.mkdir(parents=True, exist_ok=True)
    objs = sorted((out / "obj").glob("*.o"))
    # Lo que corre en carrera primero y junto, en el orden que menos falla en la caché de instrucciones (psp/tools/orden.py).
    order = {}
    for l in (HERE / "tools/orden.txt").read_text("utf-8").splitlines():
        if l[:1] == "[":
            sect = order.setdefault(l.strip("[]"), [])
        elif l and l[0] != "#":
            sect.append(l)
    heat = [l.split()[0] for l in (HERE / "tools/calientes.txt").read_text("utf-8").splitlines() if l and l[0] != "#"]
    heat = {f: i for i, f in enumerate(dict.fromkeys(order["juego"] + heat))}
    objs.sort(key=lambda o: heat.get(o.stem.rsplit("__", 1)[-1], 1 << 20))

    fmap = list(csv.DictReader(open(decomp / "symbols/function_map.csv")))
    dmap = {r["readable"]: int(r["address"], 16) for r in csv.DictReader(open(decomp / "symbols/data_map.csv"))
            if r["readable"]}
    addr_of_func = {}
    for r in fmap:
        a = int(r["address"], 16)
        addr_of_func[r["readable"] or r["original"]] = a
        addr_of_func[r["original"]] = a
    name_at = {int(r["address"], 16): (r["readable"] or r["original"]) for r in fmap}
    # Funciones propias que reemplazan código de PS2 sin mapear: `/* ps2 0x001C0440 */` antes de la definición.
    own_at = {}
    for src in sorted(Path(__file__).resolve().parents[1].glob("src/*.c")):
        for m in re.finditer(r'/\*\s*ps2\s+(0x[0-9A-Fa-f]{8})\s*\*/\s*[^;{(]*?\b(\w+)\s*\(',
                             src.read_text(encoding="utf-8")):
            own_at[int(m.group(1), 16)] = m.group(2)
    name_at.update(own_at)

    import importlib.util
    spec = importlib.util.spec_from_file_location("build_game", Path(__file__).with_name("build_game.py"))
    bg = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(bg)
    defined = nm_symbols(objs, True) | bg.overridden() | set(own_at.values())
    undefined = nm_symbols(objs, False)
    libdirs = [PSPDEV / "psp/lib", PSPDEV / "psp/sdk/lib",
               *(PSPDEV / "lib/gcc/psp").glob("*")]
    libs = [p for d in libdirs for n in ("libc.a", "libm.a", "libgcc.a", "libpspuser.a", "libpspkernel.a")
            if (p := d / n).exists()]
    lib_defined = nm_symbols(libs, True)
    platform = {"psp_gp_base", "psp_dz", "psp_cop0_read", "psp_vu0_vi28", "psp_hw_dmac_stat", "psp_spr", "psp_vu1_data", "psp_ring", "psp_ring_i", "psp_frame", "psp_spin_slow", "psp_vu0_vf", "psp_prof", "psp_call_00156830", "psp_fn_lookup",
                "ps2_image", "psp_trace", "psp_spr_dma", "psp_log", "__ubsan_handle_type_mismatch_v1", "psp_spr_CHCR", "psp_spr_MADR", "psp_spr_QWC", "psp_spr_SADR",
                "psp_spr_CTRL", "psp_spr_STAT", "psp_snd_on", "__sanitizer_cov_trace_pc", "__gcov_merge_add"}

    undefined = {s for s in undefined if not s.startswith("__tsan_")}   # PSP_PERFIL con caché (perfil.c)
    missing = sorted(undefined - defined - lib_defined - platform)
    data_syms, func_stubs, aliases, unknown_data = {}, [], {}, []
    for s in missing:
        a = d_addr(s)
        if a is None and s in dmap:
            a = d_addr("D_%08X" % dmap[s]) if dmap[s] < 0x10000 or dmap[s] >= 0xFFFF0000 else dmap[s]
        if a is not None:
            if IMAGE_BASE <= a < TEXT_END:
                # "Dato" que en realidad es código (p. ej. &D_001C0440 como callback): alias a la función
                # si existe, o stub si la decomp no la tiene. Nunca apuntar al código MIPS de PS2 cargado.
                fname = name_at.get(a)
                if fname and (fname in defined or fname in lib_defined):
                    aliases[s] = fname
                else:
                    func_stubs.append(s)
                    addr_of_func[s] = a
            elif IMAGE_BASE <= a < IMAGE_END:
                data_syms[s] = a
            else:
                unknown_data.append((s, a))
            continue
        if s.startswith("g_"):
            unknown_data.append((s, None))
            continue
        m = re.fullmatch(r"func_([0-9A-Fa-f]{8})", s)
        if m:
            target = next((r["readable"] for r in fmap if r["original"].upper() == s.upper()
                           and r["readable"] in defined), None)
            if target:
                aliases[s] = target
                continue
        func_stubs.append(s)

    # Funciones originales que nadie referencia por nombre pero pueden llegar como dirección (PS2_CODE o
    # punteros en datos): también llevan stub, así la tabla cubre todas las funciones del ELF.
    known = set(func_stubs) | {"_start", "main", "_init", "_fini", "module_start", "module_stop"}
    for r in fmap:
        name = r["readable"] or r["original"]
        if name not in defined and r["original"] not in defined and name not in known and name not in lib_defined:
            func_stubs.append(name)
            known.add(name)

    # data_syms.S: ps2_image + un símbolo absoluto relativo por dato
    lines = ["# Generado por link_game.py. Sin datos del juego: ps2_image se llena en ejecución.",
             '\t.section .bss.ps2image,"aw",@nobits', "\t.align 7", "\t.globl ps2_image", "ps2_image:",
             f"\t.space 0x{IMAGE_END - IMAGE_BASE:X}", ""]
    for s, a in sorted(data_syms.items(), key=lambda x: x[1]):
        lines += [f"\t.globl {s}", f"\t.set {s}, ps2_image + 0x{a - IMAGE_BASE:X}"]
    # Memoria de datos de VU1 (0x1100C000-0x1100FFFF en PS2): psp_vu1_data, 16 KB, la usa vu1.c.
    # Se define aquí porque .set solo resuelve símbolos del mismo archivo.
    lines += ['\t.section .bss.vu1,"aw",@nobits', "\t.align 6", "\t.globl psp_vu1_data", "psp_vu1_data:",
              "\t.space 0x4000"]
    vu1_syms = [(s, a) for s, a in unknown_data if a is not None and 0x1100C000 <= a < 0x11010000]
    for s, a in vu1_syms:
        lines += [f"\t.globl {s}", f"\t.set {s}, psp_vu1_data + 0x{a - 0x1100C000:X}"]
    unknown_data = [x for x in unknown_data if x not in vu1_syms]
    # Globales con nombre sin dirección conocida: zona propia en cero (registros de hardware de PS2)
    if unknown_data:
        lines += ['\t.section .bss.unknown,"aw",@nobits', "\t.align 4"]
        for s, _ in unknown_data:
            lines += [f"\t.globl {s}", f"{s}:", "\t.space 0x400"]
    (gen / "data_syms.S").write_text("\n".join(lines) + "\n")

    # stubs.c
    st = ['/* Generado por link_game.py: funciones que el juego llama y aún no existen en PSP. */',
          '#include "platform.h"', ""]
    for s in func_stubs:
        a = addr_of_func.get(s)
        st.append(f'PSP_STUB({s}, 0x{a or 0:08X})')
    (gen / "stubs.c").write_text("\n".join(st) + "\n")

    # fn_table.c: todas las funciones originales que existen (compiladas o stub), ordenadas por dirección
    stubset = set(func_stubs)
    entries = {}
    for r in fmap:
        a = int(r["address"], 16)
        for name in (r["readable"], r["original"]):
            if name and (name in defined or name in stubset or name in lib_defined):
                entries[a] = name
                break
    entries.update(own_at)
    ft = ['/* Generado por link_game.py */', '#pragma GCC diagnostic ignored "-Wbuiltin-declaration-mismatch"',
          '#include "platform.h"', ""]
    ft += [f"extern void {n}(void);" for n in sorted(set(entries.values()))]
    ft += ["", "const psp_fn_entry psp_fn_table[] = {"]
    ft += [f"    {{0x{a:08X}u, (void *){n}}}," for a, n in sorted(entries.items())]
    ft += ["};", f"const int psp_fn_table_len = {len(entries)};"]
    (gen / "fn_table.c").write_text("\n".join(ft) + "\n")

    # Makefile
    # build.mak no aguanta rutas con espacios: la capa de plataforma se copia junto a lo generado
    for f in (HERE / "src").iterdir():
        if f.suffix in (".c", ".h", ".inc", ".S"):
            (gen / f.name).write_bytes(f.read_bytes())
    # VU1 recompilado desde el microcódigo del ELF del usuario (config.toml de la decomp): vu1.c lo incluye
    import re as _re
    import vu1_recomp
    cfg = (Path(args.decomp) / "config.toml").read_text()
    m_elf = _re.search(r'^elf\s*=\s*"([^"]+)"', cfg, _re.M)
    rec = gen / "vu1_rec.inc"
    if m_elf:
        rec.write_text(vu1_recomp.generate(vu1_recomp.load_micro(m_elf.group(1))))
    elif rec.exists():
        rec.unlink()
    obj_list = " \\\n\t".join(f"../obj/{o.name}" for o in objs)   # relativa: la ruta puede tener espacios
    defsyms = " ".join(f"-Wl,--defsym={k}={v}" for k, v in aliases.items()) + " -Wl,--wrap=sceGeListUpdateStallAddr"
    # AUTO_TRACE=1: traza de qué se dibuja de cada auto (psp/src/trace_car.inc)
    trace = os.environ.get("AUTO_TRACE") == "1"
    if trace:
        defsyms += "".join(f" -Wl,--wrap={f}" for f in ("car_mesh_submit_base", "render_obj_draw", "gs_ot_add_ref"))
    tdef = " -DAUTO_TRACE" if trace else ""
    if os.environ.get("PAD_SCRIPT") == "1":   # botones desde mando.txt, para probar
        tdef += " -DPAD_SCRIPT"
    if os.environ.get("PSP_PERFIL"):   # "a,b": cuadros que se cuentan (psp/src/perfil.c)
        pf = os.environ["PSP_PERFIL"].split(",")
        tdef += f" -DPERFIL_A={pf[0]} -DPERFIL_B={pf[1]}" + ("" if len(pf) < 3 else " -DPERFIL_TRAZA" if pf[2] == "traza" else " -DPERFIL_CACHE")
    if os.environ.get("SND_DUMP") == "1":   # graba el sonido y los paquetes del juego (psp/src/snd_psp.c)
        tdef += " -DSND_DUMP"
    if os.environ.get("SND_DIAG") == "1":   # compara los dos mezcladores en plena carrera y guarda en WAV lo que suena (psp/src/snd_me.c)
        tdef += " -DSND_DIAG"
    if os.environ.get("ME_HILO") == "1":   # un hilo de la CPU hace de Media Engine, para probar en un emulador (psp/src/snd_me_core.c)
        tdef += " -DME_HILO"
    if os.environ.get("SND_REVERB"):   # 0: sin reverberación; 2: red a 11025 Hz en vez de 5512 (psp/src/snd_spu.c)
        tdef += {"0": " -DSND_SIN_REVERB", "2": " -DSND_REVERB_FINA"}.get(os.environ["SND_REVERB"], "")
    if os.environ.get("SND_LENTO"):   # juego lento a propósito
        tdef += f" -DSND_LENTO={int(os.environ['SND_LENTO'])}"
    if os.environ.get("GU_CHECK"):
        tdef += " -DGU_CHECK"
    if os.environ.get("GEO_CHECK"):   # avisa si el juego escribe en una malla ya convertida (psp/src/geo.inc)
        tdef += " -DGEO_CHECK"
    if os.environ.get("GE_SERIE"):   # CPU y GE por turnos: separa un fallo de la CPU de uno del GE
        tdef += " -DGE_SERIE"
    defsyms += "".join(f" -Wl,--wrap={f}" for f in ("heap_free", "heap_reset_ranges", "heap_release_arena",
                                                        "phys_body_integrate", "track_raycast_walls", "track_grid_raycast_walls", "cam_resolve_world_collision", "hud_dial_draw_segments"))   # el GE puede estar leyendo lo que se libera (psp/src/presenta.inc)
    if os.environ.get("NAN_PRUEBA"):   # estropea cuerpos a propósito para probar psp/src/finitos.c
        tdef += " -DNAN_PRUEBA"
    pilot = ""
    if os.environ.get("AUTOPILOTO"):   # la IA conduce el auto del jugador y los menús van solos (psp/src/piloto.c)
        tdef += " -DAUTOPILOTO"
        pilot = " piloto.o"
        defsyms += "".join(f" -Wl,--wrap={f}" for f in ("car_powerup_reset_all", "race_update_player_car", "car_actor_init", "frontend_build_race_roster",
                                                            "game_run_race_mode", "race_sim_update_frame"))
    if os.environ.get("GE_ESPERA"):   # modo anterior: la CPU espera al GE y al vblank en cada cuadro
        tdef += " -DGE_ESPERA"
    if os.environ.get("GE_REVISA"):   # avisa si algo cambia mientras el GE puede leerlo
        tdef += " -DGE_REVISA"
    if os.environ.get("IPU_REVISA"):   # compara las imágenes de la VFPU con la versión en C
        tdef += " -DIPU_REVISA"
    if os.environ.get("CUADRO_LENTO"):   # "20,45": alarga los cuadros de carrera a esos ms, uno y uno
        a, b = os.environ["CUADRO_LENTO"].split(",")
        tdef += f" -DCUADRO_LENTO={int(a)},{int(b)}"
    if "alignment" in os.environ.get("PSP_OPT", ""):   # PSP_OPT="-O2 -fsanitize=alignment": anota accesos desalineados
        tdef += " -DALIGN_CHECK -fsanitize=alignment"
        (gen / "libubsan.a").write_bytes(b"!<arch>\n")   # vacía: el aviso lo da main.c
        defsyms += " -L."
    cover = ""   # CARATULA=carpeta de caratula.py: ícono, fondo y música del menú de la consola
    for var, name in (("ICON", "ICON0.PNG"), ("PIC1", "PIC1.PNG"), ("SND0", "SND0.AT3")):
        src = Path(os.environ.get("CARATULA", "")) / name
        if os.environ.get("CARATULA") and src.exists():
            shutil.copy(src, gen)
            cover += f"PSP_EBOOT_{var} = {name}\n"
    # El dibujo en un solo objeto con sus funciones en el orden en que corren: la caché de instrucciones es de 16 KB
    # y con otro orden unas funciones echan a las otras (psp/tools/orden.py).
    hot = order["dibujo"]
    base = list(dict.fromkeys(f.split(".")[0] for f in hot))   # variantes (.part.0, .isra.0) que el compilador haya puesto después
    # Primero, en un solo bloque, lo que en la consola se copia a la memoria interna (psp/src/interna.c).
    inner = [l.strip() for l in (HERE / "tools/interna.txt").read_text("utf-8").splitlines() if l.strip() and l[0] != "#"]
    def draw_order():
        sect = lambda names: "".join(f"    *(.text.{f} .text.hot.{f})\n" for f in names)
        (gen / "dibujo.ld").write_text("SECTIONS\n{\n  .text : ALIGN(64)\n  {\n    psp_int_ini = .;\n" + sect(inner) + "    psp_int_fin = .;\n" + sect(hot) +
                                       "".join(f"    *(.text.{f} .text.{f}.* .text.hot.{f}.*)\n" for f in base) + "    *(.text .text.hot* .text.[!u]*)\n  }\n}\n")
    draw_order()
    perfil = os.environ.get("PSP_PERFIL", "")
    if perfil.count(",") > 1:   # también el dibujo, menos el microcódigo recompilado
        if rec.exists():
            skip = '__attribute__((no_sanitize_coverage, no_sanitize("thread"))) '
            rec.write_text(re.sub(r"^static (?=__attribute__|inline)", "static " + skip, rec.read_text(), flags=re.M))
        perfil = ("logica.o texto.o math_vfpu.o finitos.o gs_psp.o gs_mem.o vu1.o: CFLAGS += -fsanitize-coverage=trace-pc" +
                  (" -fsanitize=thread" if perfil.endswith(",cache") else ""))
    elif perfil:
        perfil = "logica.o texto.o math_vfpu.o: CFLAGS += -fsanitize-coverage=trace-pc"
    pgo.unpack(gen)
    (gen / "version.h").write_text(f'#define PORT_VERSION "{(HERE / "VERSION").read_text().strip()}"\n')
    if pgo.MODE == "gen":   # PGO_AT: cuadro en que se escribe pgo.bin
        tdef += f" -DPGO_GEN -DPGO_AT={int(os.environ.get('PGO_AT', 6000))}"
    mk = f"""# Generado por link_game.py
TARGET = rumble
OBJS = main.o kubridge.o overrides.o faltan.o logica.o adapta.o guardar.o finitos.o idioma.o texto.o math_vfpu.o perfil.o pgo.o captura.o interna.o video.o pad.o ipu.o dibujo.o snd_spu.o snd_irx.o snd_psp.o snd_me.o snd_me_core.o{pilot} stubs.o fn_table.o data_syms.o \\
\t{obj_list}
INCDIR = .
CFLAGS = -O2 -G0 -Wall -Wno-unused{tdef} {" ".join(pgo.flags())}
ASFLAGS = $(CFLAGS)
LIBS = {"-lgcov " if pgo.MODE == "gen" else ""}-lpspgu -lpspjpeg -lpspaudio -lpsppower -lm
LDFLAGS = {defsyms}
BUILD_PRX = 1
PSP_LARGE_MEMORY = 1
EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = Rumble Racing
{cover}PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
gs_psp.o gs_mem.o vu1.o: CFLAGS += -ffunction-sections
pgo.o: CFLAGS += -fno-profile-arcs
dibujo.o: gs_psp.o gs_mem.o vu1.o dibujo.ld
	psp-ld -r -T dibujo.ld -o $@ gs_psp.o gs_mem.o vu1.o
{perfil}
"""
    (gen / "Makefile").write_text(mk)

    print(f"objetos: {len(objs)}  datos D_/globales: {len(data_syms)}  sin dirección: {len(unknown_data)}")
    print(f"stubs de función: {len(func_stubs)}  alias func_X: {len(aliases)}  tabla de punteros: {len(entries)}")
    if unknown_data:
        print("globales sin dirección (zona en cero):", " ".join(s for s, _ in unknown_data))
    (gen / "stubs.txt").write_text("\n".join(func_stubs) + "\n")

    if args.no_make:
        return 0
    for f in ("PARAM.SFO", "EBOOT.PBP"):   # make no nota un cambio de nombre o de carátula
        (gen / f).unlink(missing_ok=True)
    env = dict(os.environ, PSPDEV=str(PSPDEV), PATH=f"{PSPDEV / 'bin'}{os.pathsep}" + os.environ.get("PATH", ""))
    code, log = make(gen, env)
    (gen / "make.log").write_text(log, "utf-8")
    while not code:   # el tamaño cambia con cada compilación: si no cabe en los 16 KB, sale lo menos útil
        syms = {n: (int(x, 16), int(y, 16)) for x, y, _, n in
                (l.split() for l in subprocess.run(["psp-nm", "-S", str(gen / "dibujo.o")], env=env, capture_output=True, text=True).stdout.splitlines()
                 if len(l.split()) == 4)}
        over = sum((syms[f][1] + 7) & ~7 for f in inner if f in syms) - 0x4000
        if over <= 0 or not inner:
            break
        while over > 0 and inner:
            f = inner.pop()
            over -= (syms[f][1] + 7) & ~7 if f in syms else 0
        draw_order()
        code, log = make(gen, env)
        (gen / "make.log").write_text(log, "utf-8")
    print("\n".join(log.splitlines()[-25:]))
    if code:
        return code
    for mod in ("crash", "vram", "me"):   # módulos de kernel, van junto al EBOOT: caja negra, 4 MB de video y Media Engine
        box = gen / mod
        shutil.copytree(Path(__file__).resolve().parents[1] / mod, box, dirs_exist_ok=True)
        shutil.copy(gen / "snd_me.h", box)
        code, log = make(box, env)
        if code:
            print(log)
            return 1
        shutil.copy(box / f"rumble_{mod}.prx", gen)
    bad = privileged(gen / "rumble.elf", env)
    if bad:
        print("instructions a real PSP rejects in user mode (PPSSPP ignores them):")
        print("\n".join("  " + b for b in bad[:40]))
        (gen / "EBOOT.PBP").unlink(missing_ok=True)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
