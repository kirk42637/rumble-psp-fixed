#!/usr/bin/env python3
"""Compila los fuentes de la decomp para PSP (solo -c) y clasifica los errores.

Uso (en WSL):
    python3 psp/tools/build_game.py --decomp /root/rumble-decomp --out /root/rumble-psp-build [--dirs src/game]

Deja los .o en --out/obj y un reporte en --out/report.json y --out/report.txt.

No se copia código de la decomp: los arreglos mecánicos se aplican en memoria al compilar (TRANSFORMS)
y el resultado va a gcc por stdin. Los archivos que necesitan reescritura a mano están en MANUAL.
"""
import argparse
import json
import os
import re
import subprocess
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import pgo

HERE = Path(__file__).resolve().parent.parent  # psp/
PSPDEV = Path(os.environ.get("PSPDEV", "/usr/local/pspdev"))
GCC = PSPDEV / "bin" / "psp-gcc"

FLAGS = [
    "-G0", "-std=gnu11", "-ffreestanding", "-fno-builtin", "-fno-strict-aliasing",
    "-fno-delete-null-pointer-checks", "-fno-isolate-erroneous-paths-dereference",
    "-fno-tree-loop-distribute-patterns", "-ffp-contract=off", "-fpermissive", "-w",
    *os.environ.get("PSP_OPT", "-O2").split(),
]

# Firma del error -> categoría. Se prueba en orden.
CATEGORIES = [
    ("asm_vu0_cop2", r"(lqc2|sqc2|vcallms|\bv(add|sub|mul|madd|msub|opm|ftoi|itof|div|sqrt|rsqrt|clip|mr32|mfir|mtir|nop|wait|iswr|ilwr|max|mini|abs|move)\w*|qmfc2|qmtc2|cfc2|ctc2)"),
    ("asm_r5900_128", r"\b(lq|sq|pextl\w*|pcpyld|pcpyud|pcpyh|por|pnor|pand|pxor|paddw|psubw|pmfhi|pmflo|pmthi|pmtlo|plzcw|mult1|div1|mfhi1|mflo1|madd1|qfsrv|ppac\w*|pext\w*|pinte\w*|psll\w*|psr\w*)\b"),
    ("asm_cop1_r5900", r"\b(rsqrt\.s|madd\.s|msub\.s|adda\.s|suba\.s|mula\.s|madda\.s|msuba\.s|max\.s|min\.s|c\.lt\.s|c\.le\.s)\b"),
    ("asm_64bit", r"\b(sd|ld|daddu|dsubu|dsll\w*|dsrl\w*|dsra\w*|daddiu|lwu)\b"),
    ("asm_cop0_sys", r"\b(mfc0|mtc0|ei|di|sync\.[lp]|cache|syscall|eret)\b|\.word"),
    ("asm_other", r"opcode not supported|unrecognized opcode|Error:|impossible constraint|invalid operand"),
    ("tipos_conflicto", r"conflicting types|redefinition of|redeclaration"),
    ("include_faltante", r"No such file or directory"),
]


# Variables atadas a un registro de la PS2 (`register u64 r_s1 __asm__("$17");`). En PSP los registros son de
# 32 bits y el valor que traían del código original no existe: pasan a variables normales. Revisar en fase 3.
# A nivel de archivo pasan a `static`; dentro de una función pierden `register`.
REG_BIND = re.compile(r'^([ \t]*)register\b([^;{}()]*?)\s*__asm__\s*\(\s*"\$\w+"\s*\)', re.M)


def _reg_bind(m: re.Match) -> str:
    indent, decl = m.group(1), m.group(2)
    return f"{indent}{'static ' if not indent else ''}{decl.strip()} __attribute__((unused))"


# Direcciones de PS2 escritas a mano (`(u8 *)0x001FD0B0`, `(void *)0x00167730`). Las de datos pasan a su lugar
# dentro del bloque cargado del ELF (constante de enlace); las de código, a la tabla de funciones (en ejecución).
PS2_TEXT_END = 0x001D7BB8
PS2_IMAGE_END = 0x0024B010
# 8 dígitos con 00 delante: siempre es una dirección. 6-7 dígitos (`0x1FD0B0`): puede ser un número (0x200000 = 2 MB),
# así que solo se toma si es un inicio exacto de función o un dato que no es múltiplo de 0x10000.
ADDR_LIT = re.compile(r'(?<![\w.])(0x(?:00)?0?(?:1[0-9A-Fa-f]{5}|2[0-4][0-9A-Fa-f]{4}))[uU]?\b')
FUNC_STARTS: set[int] = set()   # lo llena main() desde symbols/function_map.csv
FUNC_BODIES: list[tuple[int, int]] = []   # (inicio, fin) de cada función conocida
OVERRIDES: set[str] = set()     # lo llena main() desde psp/src/overrides.c


SIZE_WORDS = re.compile(r'SIZE|BYTES|_LEN\b|COUNT|size|bytes', re.I)
# Literal junto a una operación de bits (`x |= 0x00100000`, `f & 0x00200000`): es una máscara, no una dirección.
BIT_BEFORE = re.compile(r'(?:[|^~]=?|(?<![&(,=\s])\s*&|&=|<<|>>)\s*\(?\s*$')
BIT_AFTER = re.compile(r'\s*\)?\s*(?:[|^]|&(?!&)|<<|>>)')


def _addr_lit(m: re.Match) -> str:
    lit = m.group(1)
    v = int(lit, 16)
    if v < 0x00100000 or v >= PS2_IMAGE_END:
        return m.group(0)
    full = len(lit) == 10
    line_start = m.string.rfind("\n", 0, m.start()) + 1
    line_end = m.string.find("\n", m.end())
    if not full and not v & 0xFF and SIZE_WORDS.search(m.string[line_start:line_end if line_end >= 0 else None]):
        return m.group(0)   # tamaños como GS_OT_PAYLOAD_BYTES 0x138800 (redondos: 0x1FD8E0 sí es dirección)
    if BIT_BEFORE.search(m.string[line_start:m.start()]) or BIT_AFTER.match(m.string, m.end()):
        return m.group(0)
    if v < PS2_TEXT_END:
        # Un inicio de función, o (8 dígitos) código fuera de toda función conocida (callback sin mapear), pasa a
        # puntero de PSP. Una dirección a mitad de una función conocida (retorno guardado) se deja como número.
        # Con 6-7 dígitos se exige además que no sea un número redondo (0x180000 puede ser un tamaño).
        if v in FUNC_STARTS or ((full or v & 0xFFF) and not any(a <= v < b for a, b in FUNC_BODIES)):
            return f"PS2_CODE({lit})"
        return m.group(0)
    return f"PS2_DATA({lit})" if full or (v & 0xFFFF) else m.group(0)


# Instrucciones de sistema de la PS2 metidas como asm: di/ei (`.word 0x42000039/38`), sync.p/sync.l y
# lecturas de COP0. En modo usuario de PSP no existen o se cuelgan (heap_alloc espera a que un bit de Status
# baje). Interrupciones: no hacen nada; COP0: lo responde la capa de plataforma.
RAW_DI_EI = re.compile(r'\b(?:__asm__|asm)\s+(?:volatile|__volatile__)\s*\(\s*"\.word 0x4200003[89]"\s*(?::[^;]*)?\)')
RAW_SYNC = re.compile(r'\b(?:__asm__|asm)\s+(?:volatile|__volatile__)\s*\(\s*"\.word 0x0000040?f"\s*(?::[^;]*)?\)')
MFC0 = re.compile(r'\b(?:__asm__|asm)\s+(?:volatile|__volatile__)\s*\(\s*"mfc0 %0,\s*\$(\d+)"\s*:\s*"=r"\s*\((\w+)\)\s*\)')

# Scratchpad de la PS2 (16 KB en 0x70000000): pasa a un buffer propio (psp_spr).
SPR_LIT = re.compile(r'(?<![\w.])(0x7000[0-3][0-9A-Fa-f]{3})[uU]?\b')

# Valores que el original tomaba de un registro sin haberlo escrito ("lo que dejó quien llama"): la decomp los
# captura con un asm vacío que solo tiene salidas. En PSP eso es basura distinta en cada compilación: arrancan en 0.
# Dos casos necesitan el valor de verdad: el HUD (el objeto sigue en $a0) y el sector más cercano de la pista.
LIVE_IN = re.compile(r'(?:__asm__|\basm)\s+(?:volatile|__volatile__)\s*\(\s*""\s*:\s*((?:"=[rf]"\s*\(\w+\)\s*,?\s*)+)\)\s*;')
LIVE_A0 = re.compile(r'(?<!define )\bLIVE_A0\(\)')
LIVE_SECTOR = re.compile(r'\bbest_rem = a2_in;')


def _live_in(m: re.Match) -> str:
    return " ".join(f"{v} = 0;" for v in re.findall(r'\((\w+)\)', m.group(1)))


TRANSFORMS = [("live_in", LIVE_IN, _live_in), ("live_a0", LIVE_A0, "s0"),
              ("live_sector", LIVE_SECTOR, "best_rem = rem;"),
              ("register_asm", REG_BIND, _reg_bind), ("addr_literal", ADDR_LIT, _addr_lit),
              ("scratchpad", SPR_LIT, r"PS2_SPR(\1)"),
              ("cop0_di_ei", RAW_DI_EI, "((void)0)"),
              ("cop0_sync", RAW_SYNC, '__asm__ volatile("" ::: "memory")'),
              ("cop0_mfc0", MFC0, r"(\2) = psp_cop0_read(\1)")]

# Marcos de pila "opacos": la decomp usa __builtin_stack_address() + offset como almacenamiento propio, contando
# con que el marco tenga el tamaño del original (en PS2 lo fuerza gcc_stack.py). En PSP eso pisa el marco de quien
# llama. Cada archivo de la decomp es una sola función, así que se usa un buffer estático por archivo
# (no es reentrante; revisar si alguna es recursiva).
STACK_ADDR = re.compile(r'__builtin_stack_address\s*\(\s*\)')


class _StackFix:
    """Transformación de texto completo: reemplaza y agrega el buffer tras el primer #include."""
    def subn(self, repl, text):
        text, n = STACK_ADDR.subn("((void *)_psp_frame)", text)
        if n:
            decl = "static unsigned char _psp_frame[0x1000] __attribute__((aligned(16)));\n"
            m = re.search(r'^#include[^\n]*\n', text, re.M)
            pos = m.end() if m else 0
            text = text[:pos] + decl + text[pos:]
        return text, n

    def sub(self, repl, text):
        return self.subn(repl, text)[0]


TRANSFORMS.append(("stack_frame", _StackFix(), None))

# Registros de VU0 que la decomp pasa de una función a otra con asm (`lqc2 $vf20,0(%0)` en una, `sqc2 $vf20` en la
# siguiente; `qmfc2` para leer un carril que dejó otra función). En PSP pasan a un banco global, psp_vu0_vf[32][4].
VU0_ASM = re.compile(r'__asm__\s+(?:volatile|__volatile__)\s*\(\s*((?:"[^"]*"\s*)+):([^;]*?)\)\s*;', re.S)
VU0_LQSQ = re.compile(r'([ls])qc2 \$vf(\d+),\s*(-?(?:0x[0-9a-fA-F]+|\d+))\(%(\d)\)')
VU0_QMFC2 = re.compile(r'^qmfc2 %0, \$vf(\d+)\\n\\tpcpyud %0, %0, %0$')
VU0_SETVF = re.compile(r'^pextlw %0, %3, %2\\n\\tpextlw %1, %5, %4\\n\\tpcpyld %0, %1, %0\\n\\tqmtc2 %0, \$vf(\d+)$')


def _asm_args(ops: str) -> list[str]:
    """Expresiones de los operandos de un asm (salidas y entradas en orden: %0, %1, ...)."""
    args = []
    for part in ops.split(":")[:2]:
        for m in re.finditer(r'"[^"]*"\s*\(', part):
            depth, j = 1, m.end()
            while depth:
                depth += {"(": 1, ")": -1}.get(part[j], 0)
                j += 1
            args.append(part[m.end():j - 1].strip())
    return args


def _vu0_asm(m: re.Match) -> str:
    code = "".join(re.findall(r'"([^"]*)"', m.group(1)))
    args = _asm_args(m.group(2))
    ops = VU0_LQSQ.findall(code)
    if ops and len(ops) == len([l for l in code.split("\\n\\t") if l.strip()]):
        out = []
        for kind, reg, off, idx in ops:
            fn = "psp_vu0_lq" if kind == "l" else "psp_vu0_sq"
            out.append(f"{fn}({reg}, (unsigned char *)({args[int(idx)]}) + {off})")
        return "{ " + "; ".join(out) + "; }"
    q = VU0_QMFC2.match(code)
    if q:   # mitad alta de vfN (carriles z y w) en un entero de 64 bits
        return f"({args[0]}) = psp_vu0_hi({q.group(1)});"
    v = VU0_SETVF.match(code)
    if v:   # vfN = (%2, %3, %4, %5)
        return f"psp_vu0_set({v.group(1)}, {args[2]}, {args[3]}, {args[4]}, {args[5]});"
    return m.group(0)


class _Vu0Fix:
    def subn(self, repl, text):
        if "c2 " not in text and "qmtc2" not in text:
            return text, 0
        n = 0

        def f(m):
            nonlocal n
            r = _vu0_asm(m)
            n += r != m.group(0)
            return r
        return VU0_ASM.sub(f, text), n

    def sub(self, repl, text):
        return self.subn(repl, text)[0]


TRANSFORMS.append(("vu0_regs", _Vu0Fix(), None))

# Modo traza (PSP_TRACE=1): anota la entrada a cada función definida a nivel de archivo.
FUNC_DEF = re.compile(r'^(?!static\s+inline)(?![ \t#])[A-Za-z_][^;=(){}\n]*?\b(\w+)\s*\(([^;{}]*?)\)\s*\{', re.M)
CONTROL = {"__attribute__", "if", "for", "while", "switch", "return", "sizeof"}


# Funciones de carrera de la más a la menos pesada (perfil.py sobre una carrera). Las que llevan `*` se llaman tanto que la
# traza pesa: no la llevan (en el anillo sale quien las llama). link_game.py usa el orden para que queden juntas.
HOT = [l.split() for l in (HERE / "tools/calientes.txt").read_text("utf-8").splitlines() if l and l[0] != "#"]
HOT_NAMES = {w[0] for w in HOT}
COLD_FLAGS = os.environ.get("PSP_OPT_COLD", "").split()
NO_TRACE = {w[0] for w in HOT if "*" in w}


def _trace(m: re.Match) -> str:
    if m.group(1) in NO_TRACE and not os.environ.get("PSP_TRACE_ALL"):
        return m.group(0)
    if m.group(1) in CONTROL:
        return m.group(0)
    return m.group(0) + f' PSP_TRACE_ENTER("{m.group(1)}");'


# PSP_TRACE: "1" traza completa al log, "0" nada; por defecto el anillo de las últimas funciones.
if os.environ.get("PSP_TRACE", "ring") != "0":
    TRANSFORMS.append(("trace", FUNC_DEF, _trace))
if os.environ.get("PSP_TRACE") == "1":
    FLAGS.append("-DPSP_TRACE_FULL")
if os.environ.get("PSP_PERFIL"):   # cuenta de pasadas por bloque básico (psp/src/perfil.c); igual al enlazar
    FLAGS.append("-fsanitize-coverage=trace-pc")
    if os.environ["PSP_PERFIL"].endswith(",cache"):   # además, fallos de caché simulados
        FLAGS.append("-fsanitize=thread")


# Bucles: todo `while (cond)` lleva un contador local (un registro) y cada 16384 vueltas llama a
# psp_spin_slow; si en 2 s el cuadro no avanzó, lo anota en el log (función y línea) y corta el bucle. Así un cuelgue deja
# rastro en vez de congelar el juego. El contador se declara con un for, o en un bloque alrededor si es un do-while.
class _SpinFix:
    WHILE = re.compile(r'\bwhile\s*\(')

    @staticmethod
    def _do(text, brace):
        """Posición del `do` que abre el bloque cerrado en text[brace] == '}', o -1."""
        depth, j = 0, brace
        while j >= 0:
            depth += {"}": 1, "{": -1}.get(text[j], 0)
            if depth == 0:
                break
            j -= 1
        m = re.search(r'\bdo\s*$', text[max(0, j - 40):j]) if j >= 0 else None
        return max(0, j - 40) + m.start() if m else -1

    def subn(self, repl, text):
        n, pos = 0, 0
        while m := self.WHILE.search(text, pos):
            depth, j = 1, m.end()
            while j < len(text) and depth:
                depth += {"(": 1, ")": -1}.get(text[j], 0)
                j += 1
            cond = text[m.end():j - 1]
            pos = m.end()
            if depth or cond.strip() == "0":
                continue
            n += 1
            k = f"_psp_n{n}"
            before = text[:m.start()].rstrip()
            tail = re.match(r'\s*;', text[j:])
            if tail and before.endswith(("}", ";")):   # do { } while (x);   o   foo(); while (x);
                d = self._do(text, len(before) - 1) if before.endswith("}") else -1
                if d < 0:
                    new = f"while (({cond}) && PSP_SPIN())"
                    text = text[:m.start()] + new + text[j:]
                    pos = m.start() + 5
                    continue
                e = j + tail.end()
                open_ = f"{{ unsigned int {k} = 0; "
                text = (text[:d] + open_ + text[d:m.start()] + f"while (({cond}) && PSP_SPIN_N({k})); }}" + text[e:])
                pos = m.start() + len(open_) + 5
            else:
                text = text[:m.start()] + f"for (unsigned int {k} = 0; ({cond}) && PSP_SPIN_N({k});)" + text[j:]
                pos = m.start() + 3
        return text, n

    def sub(self, repl, text):
        return self.subn(repl, text)[0]


TRANSFORMS.append(("spin_wait", _SpinFix(), None))


class _Literal:
    """Reemplazos de texto exactos por archivo (arreglos puntuales que no valen una regla general)."""
    EDITS = [
        # Detalle automático: el juego mide cuánto tarda el cuadro (% de 1/60 s) y, pasado 80, descarta objetos chicos,
        # baja los LOD y simplifica la física. Aquí llega a 800 % (en PS2 casi nunca pasa de 100) y borraba las
        # llantas y autos enteros. Se topa en 80 y el otro factor queda fijo.
        ("D_001F4AD0.total) >> 32) >> 16;\n",
         "D_001F4AD0.total) >> 32) >> 16;\n    if (D_001F4AD0.average > 80) D_001F4AD0.average = 80;\n"),
        ("    env_rt_update_all();\n    gs_ot_kick();\n",
         "    D_001F08CC = 0.4f;\n    env_rt_update_all();\n    gs_ot_kick();\n"),
        # El mismo factor en más de 0 apaga las partículas (vapor de las tuberías, polvo, fuego): con 0.4 fijo no salía
        # ninguna. Y al recortar por carga a 3/4, un emisor de una partícula por cuadro se quedaba en cero.
        ("    if (D_001F08CC > 0.0f) {\n        return;\n    }\n", ""),
        ("        count = (t0 * 3) >> 2;\n", "        count = (t0 * 3 + 3) >> 2;\n"),
        # Cuatro puntos proyectados de 20 bytes no caben en 16 floats.
        ("                f32 proj[16] __attribute__((aligned(16)));\n", "                f32 proj[20] __attribute__((aligned(16)));\n"),
        # Sombra de los objetos de la pista: la decomp desreferencia dos veces el puntero (el ELF, una). Sale dos veces.
        *[("*(u32 *)(*(u8 **)D_001EDB00 + 0x178)", "*(u32 *)((u8 *)D_001EDB00 + 0x178)")] * 2,
        # Con 0.4 fijo los modelos lejanos pasan antes a su versión simple (la pantalla de PSP es chica). El mismo valor
        # decide qué objetos se descartan por tamaño: aquí solo los de menos de un píxel, para no perder las llantas.
        ("= (4.0f * f2) / *(f32 *)(s0 + 0x468);", "= (1.5f * f2) / *(f32 *)(s0 + 0x468);"),
        # Paso de la lógica: el juego topa cada paso en 40 unidades (33 ms) y perdía lo que sobraba, así que alternar cuadros
        # de 28 y 38 ms corría la carrera más lento que el reloj. Lo que no entró en un paso (hasta 17 ms) pasa al siguiente,
        # que igual respeta el tope: la física no ve pasos más largos.
        ("    D_001F20A8 = D_001F2098;\n\n    if (D_001F20D0 == 0) {",
         "    {\n        s64 rest_ = (s64)(D_001F2098 - D_001F20A8) - (s64)D_001F22B4 * 245760;\n"
         "        if (rest_ > 20 * 245760) rest_ = 20 * 245760;\n        if (rest_ < -245760) rest_ = 0;\n"
         "        D_001F20A8 = D_001F2098 - rest_;\n    }\n\n    if (D_001F20D0 == 0) {"),
        # Imagen de interfaz sin cargar (las comprimidas para el IPU mientras no se decodifiquen): no se dibuja.
        ("    gs_ot_select_layer(*(s32 *)(g_scene_mgr + 0x2344) - 1);\n\n    if (f16 == 1.0f) {\n",
         "    if (D_001E1440[s0 * 36] != 0 && D_001E1460[s0 * 9] == 0) return;\n"
         "    gs_ot_select_layer(*(s32 *)(g_scene_mgr + 0x2344) - 1);\n\n    if (f16 == 1.0f) {\n"),
        # El auto puede quedar fuera de la grilla de colisión: en PS2 leer fuera de la tabla da basura sin
        # caerse, en PSP es un acceso inválido. Se acota el rango de celdas a la grilla.
        ("    /* 2: collect the polygons of the covered grid cells */\n",
         "    if (x0 < 0) x0 = 0;\n    if (z0 < 0) z0 = 0;\n"
         "    if (x1 >= (s32)*(u16 *)(world + 16)) x1 = (s32)*(u16 *)(world + 16) - 1;\n"
         "    if (z1 >= (s32)*(u16 *)(world + 18)) z1 = (s32)*(u16 *)(world + 18) - 1;\n"
         "    /* 2: collect the polygons of the covered grid cells */\n"),
        # Las búsquedas de paredes (cámara y autos) tampoco miran si la celda es del mapa (las puntas las revisa psp/src/finitos.c).
        ("        u8 *list_hdr = *(u8 **)cell_ptr;\n",
         "        u32 cell_ = (u32)(cell_ptr - grid_base - 0x50) / 4;\n"
         "        u8 *list_hdr = cell_ < (u32)*(u16 *)(grid_base + 0x10) * *(u16 *)(grid_base + 0x12) ? *(u8 **)cell_ptr : NULL;\n"),
        ("        CellData *cell = (CellData *)*cell_ptr;\n",
         "        CellData *cell = (u32)(cell_ptr - grid->cells) < (u32)grid->width * *(u16 *)((u8 *)grid + 0x12) ? (CellData *)*cell_ptr : NULL;\n"),
        # Punteros nulos: en PS2 la dirección 0 se puede leer; en PSP es un acceso inválido.
        ("struct SubData *entry = (struct SubData *)0;", "struct SubData *entry = (struct SubData *)&D_001EA310[0];"),
        ("node = (struct GlyphNode *)table[(u8)str[0]];\n    glyph = node ? node->info : NULL;",
         "node = (struct GlyphNode *)table[(u8)str[0]];\n    static u32 no_glyph[8];\n"
         "    glyph = node ? node->info : (void *)no_glyph;"),
        ("node = (struct GlyphNode *)table[c];\n        glyph = node ? node->info : NULL;\n\n        total_advance",
         "node = (struct GlyphNode *)table[c];\n        glyph = node ? node->info : (void *)no_glyph;\n\n        total_advance"),
        ("node = (struct GlyphNode *)table[c];\n        glyph = node ? node->info : NULL;\n\n        params.u_coord",
         "node = (struct GlyphNode *)table[c];\n        if (!node) continue;\n        glyph = node->info;\n\n        params.u_coord"),
        # Sin audio (falta el módulo, memoria o canal): estas esperan respuestas del IOP que no van a llegar.
        ("    if (D_001F31C0 != 0) {\n        if (D_001F21D8 > 0) {\n",
         "    extern s32 psp_snd_on;\n    extern void stream_drain_chunks(void);\n"
         "    if (!psp_snd_on) { stream_drain_chunks(); return; }\n    if (D_001F31C0 != 0) {\n        if (D_001F21D8 > 0) {\n"),
        ("    buf = (u8 *)(AUDIO_CMD_QUEUE_BASE + AUDIO_CMD_BUF_IDX * AUDIO_CMD_QUEUE_STRIDE);\n",
         "    extern s32 psp_snd_on;\n    if (!psp_snd_on) return;\n"
         "    buf = (u8 *)(AUDIO_CMD_QUEUE_BASE + AUDIO_CMD_BUF_IDX * AUDIO_CMD_QUEUE_STRIDE);\n"),
        ("    if (AUDIO_XFER_IN_FLIGHT != 0) {\n", "    extern s32 psp_snd_on;\n    if (!psp_snd_on) return 1;\n    if (AUDIO_XFER_IN_FLIGHT != 0) {\n"),
        ("    s32 size = *(s32 *)(chunk + 4);\n    if ((size % 64) != 0) {\n",
         "    extern s32 psp_snd_on;\n    s32 size = *(s32 *)(chunk + 4);\n    if (!psp_snd_on || (size % 64) != 0) {\n"),
        # La música de los menús entra y sale en 120 cuadros: aquí, en 2 segundos aunque el juego vaya lento.
        ("            base[0x10] += 1;\n            i = (s32)((f32)D_0022A03E",
         "            extern s32 psp_audio_steps(void);\n            base[0x10] += psp_audio_steps();\n"
         "            if (base[0x10] > 0x78) base[0x10] = 0x78;\n            i = (s32)((f32)D_0022A03E"),
        ("            base[0x10] -= 1;\n            audio_set_ch2_volume(",
         "            extern s32 psp_audio_steps(void);\n            base[0x10] -= psp_audio_steps();\n"
         "            if (base[0x10] < 0) base[0x10] = 0;\n            audio_set_ch2_volume("),
        # Esperas sin cuadros a que termine la lectura del disco: en PS2 el aviso llega por interrupción.
        ("        res_dispatch_chunks();\n    } while (", "        extern s32 sceCdSync(s32);\n        sceCdSync(0);\n        res_dispatch_chunks();\n    } while ("),
        ("        /* wait for busy flag to clear */\n", "        extern s32 sceCdSync(s32);\n        sceCdSync(0);\n"),
        ("        pad_poll_all();\n    }\n    gfx_screen_fade_loop", "        extern s32 sceCdSync(s32);\n        sceCdSync(0);\n        pad_poll_all();\n    }\n    gfx_screen_fade_loop"),
        # Audio al entrar a los menús: en el original cada volumen se anota en la llamada siguiente (delay slot) y la decomp los
        # corrió un lugar: la música tomaba el volumen de los efectos, y así se guardaba.
        *[("        audio_get_ch2_volume();\n        D_0022A03E = audio_get_ch1_volume();\n        D_0022A03C = audio_get_ch4_volume();\n"
           "        D_0022A03F = audio_get_ch5_volume();\n        D_0022A03D = audio_get_output_mode();\n        D_0022A041 = 0;\n" + t,
           "        D_0022A03E = audio_get_ch2_volume();\n        D_0022A03C = audio_get_ch1_volume();\n"
           "        D_0022A03F = audio_get_ch4_volume();\n        D_0022A03D = audio_get_ch5_volume();\n"
           "        D_0022A041 = audio_get_output_mode();\n" + t)
          for t in ("        D_0022A040 = 1;\n", "        D_0022A040 = *(u8 *)")],
        ("extern void audio_get_ch2_volume(void);\n", "extern u8 audio_get_ch2_volume(void);\n"),
        # Guardado automático (psp/src/guardar.c): no hace falta preguntar "¿guardar?" al volver de una carrera.
        ("            is_popup = 1;\n", "            D_0022871E = 0;\n"),
        ("    text_flush_queued();\n    base = (s16 *)GP32(0x120C);\n    if (*((s8 *)base + 0x22) != 0) {\n",
         "    extern void guardar_menu(void);\n    guardar_menu();\n"
         "    text_flush_queued();\n    base = (s16 *)GP32(0x120C);\n    if (*((s8 *)base + 0x22) != 0) {\n"),
        # Variables sin valor en algún camino.
        ("    u16 inputBits;\n", "    u16 inputBits = 0;\n"),
        ("        s32 idx;\n\n        if (type == 4)", "        s32 idx = 0;\n\n        if (type == 4)"),
    ]

    def subn(self, _repl, text):
        n = 0
        for a, b in self.EDITS:
            if a in text:
                text = text.replace(a, b, 1)
                n += 1
        return text, n

    def sub(self, repl, text):
        return self.subn(repl, text)[0]


TRANSFORMS.append(("literal", _Literal(), None))

# Prototipos cruzados: el archivo que llama declara de 64 bits un valor que la función real maneja en 32. En PS2 da
# igual (los registros son de 64); en PSP la mitad alta sale de otro registro y un -1 o un 0 deja de reconocerse.
RET64 = ("ui_string_get|text_locate_char|hud_sprite_pool_spawn|race_calc_progress_delta|camera_create|heap_alloc")
TRANSFORMS.insert(0, ("proto_ret64", re.compile(rf'\b([su])64(\s+(?:{RET64})\s*\([^;{{}}]*\)\s*;)'), r"\g<1>32\2"))
TRANSFORMS.insert(0, ("proto_str64", re.compile(r'\b(str(?:cpy|len)\s*\()([^;(){}]*\b[su]64\b[^;(){}]*)(\)\s*;)'),
                      lambda m: m.group(1) + re.sub(r'\b([su])64\b', r'\g<1>32', m.group(2)) + m.group(3)))

# Archivos que leen $gp como variable de registro: en PSP ese registro es otro; se usa la base de globales del juego.
TRANSFORMS.insert(0, ("gp_reg", re.compile(r'^register (\w+) (\*?)(\w+) __asm__\("\$28"\);[^\n]*\n', re.M),
                      lambda m: f"#define {m.group(3)} (({m.group(1)} {m.group(2)})(u32)psp_gp_base)\n"))

# Selección de auto: la versión de la decomp reserva registros globales y escribe por desplazamiento en la pila del
# original. Aquí esos huecos de pila son un buffer propio y las reservas de registros sobran.
def _pila(m: re.Match) -> str:
    q = m.group(1)
    if q is None:
        return ""
    if q == "ARGS_HI0()":
        return "#define ARGS_HI0() ((void)0)\n"
    cast = "(f32 *)" if "(f32 *)(p_" in m.group(0) else ""   # cam_chase_update lo usa como float
    return ("static u8 __attribute__((aligned(16))) psp_frame_buf[0x800];\n"   # el marco mayor mide 1680 (car_create)
            f"#define SPB(off) ({cast}(psp_frame_buf + (off)))\n")


TRANSFORMS.insert(0, ("pila_ps2", re.compile(
    r'^register \w+ rsv_\w+ __asm__\("[^"]*"\);\n|^#define (SPB\(off\)|ARGS_HI0\(\))[^\n]*\n', re.M),
    _pila))

# Las variables que eran registros (reg_bind las dejó como `static`) pasan a locales cuando una sola función del archivo las
# usa: como estáticas de 64 bits cada lectura y escritura iba a memoria. Arrancan en 0, el valor que tenía la
# estática (cada función las guarda al entrar y las repone al salir).
class _RegLocal:
    DECL = re.compile(r'^static ([^;=\n()]*?)(\w+) __attribute__\(\(unused\)\);[^\n]*\n', re.M)
    BODY = re.compile(r'^(?![ \t#/*}])[^;{}#]*?\)\s*\{[^\n]*\n(.*?)^\}', re.M | re.S)

    def subn(self, repl, text):
        decls = [(m.group(1), m.group(2)) for m in self.DECL.finditer(text)]
        if not decls:
            return text, 0
        names = re.compile(r'\b(' + "|".join(n for _, n in decls) + r')\b')
        rest = self.DECL.sub("", text)
        users = [m for m in self.BODY.finditer(rest) if names.search(m.group(0))]
        defs = "".join(l for l in rest.splitlines(True) if l.lstrip().startswith("#define") and names.search(l))
        if len(users) > 1 or (not users and names.search(rest)):
            return text, 0
        if users:
            m = users[0]
            used = [(t, n) for t, n in decls if re.search(rf'\b{n}\b', m.group(0) + defs)]
            head = rest.index("{", m.start()) if rest.index("{", m.start()) < m.start(1) else m.start(1)
            body = re.sub(r'\bvolatile\s+(u64|u32|f32|u128)(\s+save\w*\s*\[)', r'\1\2', rest[head + 1:m.end()])
            body = re.sub(r'\(\(volatile f32 \*\)save\)', '((f32 *)save)', body)
            rest = rest[:head + 1] + " ".join(f"{t}{n} = 0;" for t, n in used) + body + rest[m.end():]
        return rest, len(decls)

    def sub(self, repl, text):
        return self.subn(repl, text)[0]


TRANSFORMS.insert([t[0] for t in TRANSFORMS].index("register_asm") + 1, ("reg_local", _RegLocal(), None))

# Divisiones e inversos de raíz que la decomp hace "bit a bit" como la PS2 (redondeo hacia cero, con productos de 64
# bits): aquí basta la instrucción de la FPU, con los mismos topes para cero. psp_rsqrt y psp_div están en ps2types.h.
RZ_BODY = {"vu_rsqrt": "return psp_rsqrt(1.0f, {0});", "vu_div_rz": "return psp_div({0}, {1});"}
RZ_DEF = re.compile(r'^(static inline f32 (vu_rsqrt|vu_div_rz)\s*\(([^)]*)\)\s*)\{.*?^\}', re.M | re.S)
TRANSFORMS.insert(0, ("div_rz", RZ_DEF, lambda m: m.group(1) + "{ " + RZ_BODY[m.group(2)].format(
    *[a.split()[-1] for a in m.group(3).split(",")]) + " }"))

# Usan VU0/MMI con estado entre funciones (registros vf vivos): se reescriben a mano en fase 3.
# La física y math_euler_to_matrix ya compilan con la transformación vu0_regs.
MANUAL = {
    "src/game/camera/cam_queue_gif_clear_tag.c",   # arma paquetes GIF del GS: se reemplaza con gráficos PSP
}


# Funciones reemplazadas por psp/src/*.c: su archivo de la decomp no se compila.
OVERRIDE_DEF = re.compile(r'^[A-Za-z_][\w \t\*]*?\b(\w+)\s*\([^;{}]*\)\s*\{', re.M)


def overridden() -> set[str]:
    """Funciones definidas en psp/src/*.c (salvo main.c): reemplazan a las de la decomp."""
    names: set[str] = set()
    for f in (HERE / "src").glob("*.c"):
        if f.name != "main.c":
            names |= set(OVERRIDE_DEF.findall(f.read_text("utf-8")))
    return names


# Lectura de D_STAT (0x1000E010) para esperar el fin de un DMA: en PSP no hay DMA de PS2 pendiente, así que lee
# una variable con todos los bits de "canal terminado" en 1. Va antes del filtro de hardware.
DMAC_STAT = re.compile(r'\*\s*\(\s*volatile\s+u32\s*\*\s*\)\s*0x1000[eE]010[uU]?\b')


# DMA del canal 8 (scratchpad -> memoria), con el que spr_vif_* manda sus paquetes: los registros pasan a variables
# y el arranque (CHCR = 0x100) copia en el momento.
SPR_DMA_START = re.compile(r'(\*\s*(?:\(\s*volatile\s+u32\s*\*\s*\)\s*0x1000[dD]000|DMAC_CHCR8)|REG_DMAC_8_SPR_FROM_CHCR)'
                           r'\s*=\s*0x100\s*;')


def spr_dma(text: str) -> str:
    if not SPR_DMA_START.search(text):
        return text
    text = SPR_DMA_START.sub("psp_spr_dma();", text)
    names = {"D00": "CHCR", "D10": "MADR", "D20": "QWC", "D80": "SADR", "E00": "CTRL", "E10": "STAT"}
    text = re.sub(r'0x1000([dDeE])0([0128]0)[uU]?\b',
                  lambda m: f"(u32)&psp_spr_{names[(m.group(1).upper() + m.group(2))]}", text)
    decl = "".join(f"extern volatile u32 psp_spr_{n};\n" for n in names.values()) + "extern void psp_spr_dma(void);\n"
    return re.sub(r'^(#include[^\n]*\n)', lambda m: m.group(1) + decl, text, count=1, flags=re.M)


# Archivos que escriben registros de hardware de la PS2 (DMA, GS, VIF, IPU: punteros a 0x10/0x11/0x12xxxxxx).
# No se compilan: quedan como stubs hasta reescribirlos para PSP (fase 3).
HW_ACCESS = re.compile(r'\*\s*\)\s*\(?\s*0x1[012]00[0-9A-Fa-f]{4}')


# Archivos que hablan con el IOP (procesador de E/S de la PS2) por SIF: la memory card espera sus respuestas.
# No se compilan; quedan como stubs hasta tener su versión PSP. Los de audio sí: su SIF está en psp/src/snd_psp.c.
IOP_CALL = re.compile(r'\b(sceSif\w*|iop_sif_\w+|iop_load_module|sceSd\w*)\s*\(')


# div.s y sqrt.s con los topes de la PS2, sobre el ensamblador que saca GCC. Divisor cero (o denormal): el mayor número con el
# signo que toca, y se anota dónde fue (psp/src/finitos.c). El caso raro va aparte (.subsection) para no ocupar la caché.
FP_OP = re.compile(r'^\s*(div|sqrt)\.s\s+(\$f\d+)\s*,\s*(\$f\d+)(?:\s*,\s*(\$f\d+))?\s*$')
BRANCH = re.compile(r'^\t(b\w*|j\w*)\t(.*)$')


def finite_asm(asm: str) -> str:
    out, n, noreorder = [], 0, False

    def safe(m, home=0):   # home: subsección a la que se vuelve
        nonlocal n
        op, d, a, b = m.groups()
        if op == "sqrt":
            return ["\t.set\tpush", "\t.set\tnoreorder", f"\tabs.s\t{d},{a}", f"\tsqrt.s\t{d},{d}", "\t.set\tpop"]
        n += 1
        c, e = f".Ldz{n}", f".Ldze{n}"
        div = f"\tdiv.s\t{d},{a},{b}"
        s = ["\t.set\tpush", "\t.set\tnoat", "\t.set\tnoreorder", f"\tmfc1\t$1,{b}", "\text\t$1,$1,23,8", f"\tbeq\t$1,$0,{c}"]
        s += [div] if d not in (a, b) else ["\tnop", div]
        s += [f"{e}:", "\t.subsection\t1", f"{c}:", "\tsw\t$2,-8($29)", "\tlui\t$1,%hi(psp_dz)", "\taddiu\t$1,$1,%lo(psp_dz)",
              "\tlw\t$2,0($1)", "\taddiu\t$2,$2,1", "\tsw\t$2,0($1)", f"\tlui\t$2,%hi({c})", f"\taddiu\t$2,$2,%lo({c})",
              "\tsw\t$2,4($1)", f"\tmfc1\t$1,{a}", f"\tmfc1\t$2,{b}", "\txor\t$1,$1,$2", "\tsrl\t$1,$1,31", "\tsll\t$1,$1,31",
              "\tlui\t$2,0x7f7f", "\tori\t$2,$2,0xffff", "\tor\t$1,$1,$2", "\tlw\t$2,-8($29)", f"\tb\t{e}", f"\tmtc1\t$1,{d}",
              f"\t.subsection\t{home}", "\t.set\tpop"]
        return s

    for line in asm.split("\n"):
        if line.startswith("\t.set\tnoreorder"):
            noreorder = True
        elif line.startswith("\t.set\treorder"):
            noreorder = False
        m = FP_OP.match(line)
        if not m:
            out.append(line)
            continue
        br = BRANCH.match(out[-1]) if noreorder else None
        if not br:
            out += safe(m)
        elif br.group(1).endswith("l") and br.group(1) not in ("jal", "bal"):   # salto "likely": solo corre si salta
            ops = br.group(2).split(",")
            n += 1
            out[-1] = f"\t{br.group(1)}\t{','.join(ops[:-1] + [f'.Ldzl{n}'])}"
            out += ["\tnop", "\t.subsection\t2", f".Ldzl{n}:", *safe(m, 2), f"\tb\t{ops[-1]}", "\tnop", "\t.subsection\t0"]
        else:   # siempre corre: va antes del salto
            b = out.pop()
            out += [*safe(m), b, "\tnop"]
    return "\n".join(out)


def classify(log: str) -> str:
    for name, pat in CATEGORIES:
        if re.search(pat, log):
            return name
    return "otro"


def first_error(log: str) -> str:
    for line in log.splitlines():
        if "error" in line.lower() or "Error:" in line:
            return line.strip()[:240]
    return log.strip().splitlines()[0][:240] if log.strip() else ""


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--decomp", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--dirs", default="src/game", help="carpetas separadas por coma, relativas a --decomp")
    ap.add_argument("-j", type=int, default=os.cpu_count() or 8)
    args = ap.parse_args()

    decomp = Path(args.decomp).resolve()
    OVERRIDES.update(overridden())
    import csv
    for r in csv.DictReader(open(decomp / "symbols/function_map.csv")):
        a = int(r["address"], 16)
        FUNC_STARTS.add(a)
        FUNC_BODIES.append((a, a + int(r["size"])))
    out = Path(args.out).resolve()
    obj_dir = out / "obj"
    pgo.unpack(out / "pgo")   # cuentas de carreras reales, para que GCC sepa qué corre y qué no
    obj_dir.mkdir(parents=True, exist_ok=True)
    # Copia de include/ con las mismas transformaciones (salvo ps2types.h, que reemplaza psp/compat)
    inc_out = out / "include"
    for h in (decomp / "include").rglob("*.h"):
        dst = inc_out / h.relative_to(decomp / "include")
        dst.parent.mkdir(parents=True, exist_ok=True)
        text = h.read_text("utf-8", errors="replace")
        if h.name != "ps2types.h":
            for name, pat, repl in TRANSFORMS:
                if name != "trace":
                    text = pat.sub(repl, text)
        dst.write_text(text, "utf-8")
    incs = ["-I", str(HERE / "compat"), "-I", str(inc_out)]

    files = sorted(f for d in args.dirs.split(",") for f in (decomp / d.strip()).rglob("*.c"))

    def one(src: Path):
        rel = src.relative_to(decomp).as_posix()
        obj = obj_dir / (rel.replace("/", "__")[:-2] + ".o")
        obj.unlink(missing_ok=True)   # que no quede el de una compilación anterior si ahora se reemplaza o falla
        if src.stem in OVERRIDES:
            return rel, {"cat": "override_psp", "error": "reemplazada en psp/src/overrides.c", "transforms": []}
        if rel in MANUAL:
            return rel, {"cat": "manual_vu0", "error": "pendiente de reescritura a mano", "transforms": []}
        text = src.read_text("utf-8", errors="replace")
        text = spr_dma(text)
        text = DMAC_STAT.sub("*(volatile u32 *)&psp_hw_dmac_stat", text)
        if HW_ACCESS.search(text):
            return rel, {"cat": "hardware_ps2", "error": "escribe registros de hardware de PS2", "transforms": []}
        if IOP_CALL.search(text) and not rel.startswith("src/engine/audio/"):
            return rel, {"cat": "iop_ps2", "error": "habla con el IOP de la PS2 (SIF)", "transforms": []}
        applied = []
        for name, pat, repl in TRANSFORMS:
            # PSP_TRACE_EXCLUDE: regex de rutas que no llevan traza (para aislar un cuelgue)
            if name == "trace" and re.search(os.environ.get("PSP_TRACE_EXCLUDE", "^$"), rel):
                continue
            text, n = pat.subn(repl, text)
            if n:
                applied.append(name)
        # stdin: los #include "..." relativos se resuelven con -iquote al directorio del fuente
        extra = COLD_FLAGS if src.stem not in HOT_NAMES else []
        p = subprocess.run([str(GCC), *FLAGS, *pgo.flags(), *extra, *incs, "-iquote", str(src.parent), "-dumpdir", "", "-dumpbase",
                            obj.stem + ".c", "-dumpbase-ext", ".c", "-x", "c", "-S", "-", "-o", "-"], input=text, cwd=out / "pgo", capture_output=True, text=True)
        if p.returncode == 0:
            p = subprocess.run([str(GCC), "-G0", "-x", "assembler", "-c", "-", "-o", str(obj)], input=finite_asm(p.stdout),
                               capture_output=True, text=True)
        if p.returncode == 0:
            return rel, ({"cat": "ok_transformado", "transforms": applied} if applied else None)
        log = p.stderr
        return rel, {"cat": classify(log), "error": first_error(log), "transforms": applied}

    with ThreadPoolExecutor(max_workers=args.j) as ex:
        results = dict(ex.map(one, files))

    transformed = sorted(k for k, v in results.items() if v and "register_asm" in v.get("transforms", []))
    fails = {k: v for k, v in results.items() if v and v["cat"] != "ok_transformado"}
    cats = Counter(v["cat"] for v in fails.values())
    by_dir = Counter(k.split("/")[2] if k.count("/") >= 3 else k.split("/")[1] for k in fails)
    report = {"total": len(results), "ok": len(results) - len(fails), "fail": len(fails),
              "by_category": dict(cats.most_common()), "by_dir": dict(by_dir.most_common()), "fails": fails,
              "transformed": transformed}
    (out / "report.json").write_text(json.dumps(report, indent=1), "utf-8")
    lines = [f"compilan: {report['ok']} / {report['total']}  (fallan {report['fail']})",
             f"con arreglo mecánico (revisar en fase 3): {len(transformed)}", "", "por categoría:"]
    lines += [f"  {c:18} {n}" for c, n in cats.most_common()]
    lines += ["", "por carpeta:"] + [f"  {d:18} {n}" for d, n in by_dir.most_common()]
    (out / "report.txt").write_text("\n".join(lines) + "\n", "utf-8")
    print("\n".join(lines))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
