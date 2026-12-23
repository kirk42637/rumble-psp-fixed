#!/usr/bin/env python3
"""Recompilador estático del microcódigo de VU1 a C.

Lee el microcódigo que el juego sube a VU1 (cadena DMA con comandos MPG en 0x001D8730 del ELF) y escribe
vu1_rec.inc: una función `vu1_rec_run(pc)` con un bloque de C por instrucción y saltos con goto. Repite la semántica
de psp/src/vu1.c instrucción por instrucción (mitad superior escrita después de la inferior, Q y P con latencia,
historial de flags de 4 instrucciones, ranura de retardo, bit E), pero sin decodificar en ejecución y tocando solo
los carriles de cada instrucción. vu1.c lo incluye si existe y solo lo usa mientras el microcódigo cargado sea igual.

Uso: vu1_recomp.py <ELF de PS2> <salida vu1_rec.inc>
El archivo generado sale del ELF del usuario: no va al repo.
"""
import re
import struct
import sys

MICRO_TADR = 0x001D8730


def elf_reader(path: str):
    data = open(path, "rb").read()
    phoff, = struct.unpack_from("<I", data, 0x1C)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x2A)
    segs = []
    for i in range(phnum):
        p_type, p_off, p_vaddr, _, p_filesz = struct.unpack_from("<5I", data, phoff + i * phentsize)
        if p_type == 1:
            segs.append((p_vaddr, data[p_off:p_off + p_filesz]))

    def words(addr: int, n: int) -> list[int]:
        for va, b in segs:
            if va <= addr and addr + n * 4 <= va + len(b):
                return list(struct.unpack_from(f"<{n}I", b, addr - va))
        raise ValueError(f"dirección fuera del ELF: {addr:#x}")
    return words


def load_micro(elf: str) -> list[int]:
    """Recorre la cadena DMA (con TTE) y aplica los MPG de VIF1 sobre 2048 instrucciones."""
    rd = elf_reader(elf)
    micro = [0] * 0x1000
    stream: list[int] = []
    t = MICRO_TADR
    for _ in range(1000):
        w0, addr, v0, v1 = rd(t, 4)
        qwc, tid = w0 & 0xFFFF, (w0 >> 28) & 7
        stream += [v0, v1]
        if tid == 1:        # CNT
            stream += rd(t + 16, qwc * 4)
            t += 16 + qwc * 16
        elif tid == 2:      # NEXT
            stream += rd(t + 16, qwc * 4)
            t = addr
        elif tid in (3, 4):  # REF
            stream += rd(addr, qwc * 4)
            t += 16
        elif tid == 0:      # REFE
            stream += rd(addr, qwc * 4)
            break
        else:               # END (7) y otros
            stream += rd(t + 16, qwc * 4)
            break
    i, cl, wl = 0, 1, 1
    while i < len(stream):
        code = stream[i]
        i += 1
        cmd, num, imm = (code >> 24) & 0x7F, (code >> 16) & 0xFF, code & 0xFFFF
        if cmd == 0x4A:
            n = (num or 256) * 2
            for k in range(n):
                micro[(imm * 2 + k) & 0xFFF] = stream[i + k]
            i += n
        elif cmd == 0x01:
            cl, wl = imm & 0xFF, (imm >> 8) & 0xFF
        elif cmd >= 0x60:
            vn, vlb = (cmd >> 2) & 3, cmd & 3
            n = num or 256
            if wl > cl:
                n = cl * (n // wl) + min(n % wl, cl)
            bits = 16 if (vn == 3 and vlb == 3) else (32 >> vlb) * (vn + 1)
            i += (n * bits + 31) // 32
        elif cmd == 0x20:
            i += 1
        elif cmd in (0x30, 0x31):
            i += 4
        elif cmd in (0x50, 0x51):
            i += (imm or 0x10000) * 4
    return micro


L = "xyzw"


def lanes(d: int) -> list[int]:
    return [i for i in range(4) if d & (8 >> i)]


def simm11(ins: int) -> int:
    v = ins & 0x7FF
    return v - 0x800 if v & 0x400 else v


def is_branch(lo: int, up: int) -> bool:
    return not (up & 0x80000000) and not (lo & 0x80000000) and (lo >> 25) in (
        0x20, 0x21, 0x24, 0x25, 0x28, 0x29, 0x2C, 0x2D, 0x2E, 0x2F)


def upper(ins: int) -> tuple[list[str], str | None, int, int, bool]:
    """Código de la mitad superior. Devuelve (líneas, destino 'vf'/'acc'/None, reg, dest, calcula MAC)."""
    d = (ins >> 21) & 0xF
    fn = ins & 0x3F
    ft, fs, fd = (ins >> 16) & 0x1F, (ins >> 11) & 0x1F, (ins >> 6) & 0x1F
    S = lambda i: f"vf[{fs}].f[{i}]"
    T = lambda i: f"vf[{ft}].f[{i}]"
    A = lambda i: f"acc.f[{i}]"
    b = f"vf[{ft}].f[{ins & 3}]"
    expr = None
    kind, reg, mac, clamp = "vf", fd, True, True
    if fn < 0x3C:
        g = fn >> 2
        table = {
            0: lambda i: f"{S(i)} + B", 1: lambda i: f"{S(i)} - B", 2: lambda i: f"{A(i)} + {S(i)} * B",
            3: lambda i: f"{A(i)} - {S(i)} * B", 4: lambda i: f"({S(i)} > B ? {S(i)} : B)",
            5: lambda i: f"({S(i)} < B ? {S(i)} : B)", 6: lambda i: f"{S(i)} * B",
        }
        single = {
            0x1C: lambda i: f"{S(i)} * reg_q", 0x1D: lambda i: f"({S(i)} > reg_i ? {S(i)} : reg_i)",
            0x1E: lambda i: f"{S(i)} * reg_i", 0x1F: lambda i: f"({S(i)} < reg_i ? {S(i)} : reg_i)",
            0x20: lambda i: f"{S(i)} + reg_q", 0x21: lambda i: f"{A(i)} + {S(i)} * reg_q",
            0x22: lambda i: f"{S(i)} + reg_i", 0x23: lambda i: f"{A(i)} + {S(i)} * reg_i",
            0x24: lambda i: f"{S(i)} - reg_q", 0x25: lambda i: f"{A(i)} - {S(i)} * reg_q",
            0x26: lambda i: f"{S(i)} - reg_i", 0x27: lambda i: f"{A(i)} - {S(i)} * reg_i",
            0x28: lambda i: f"{S(i)} + {T(i)}", 0x29: lambda i: f"{A(i)} + {S(i)} * {T(i)}",
            0x2A: lambda i: f"{S(i)} * {T(i)}", 0x2B: lambda i: f"({S(i)} > {T(i)} ? {S(i)} : {T(i)})",
            0x2C: lambda i: f"{S(i)} - {T(i)}", 0x2D: lambda i: f"{A(i)} - {S(i)} * {T(i)}",
            0x2F: lambda i: f"({S(i)} < {T(i)} ? {S(i)} : {T(i)})",
        }
        if fn < 0x1C:
            expr = table[g]
        elif fn == 0x2E:   # OPMSUB
            ops = {0: f"{A(0)} - {S(1)} * {T(2)}", 1: f"{A(1)} - {S(2)} * {T(0)}", 2: f"{A(2)} - {S(0)} * {T(1)}",
                   3: "0.0f"}
            expr = lambda i: ops[i]
        elif fn in single:
            expr = single[fn]
        else:
            return [], None, 0, 0, False
    else:
        op = ((ins >> 6) & 0x1F) << 2 | (fn & 3)
        kind = "acc"
        accb = {0: lambda i: f"{S(i)} + B", 1: lambda i: f"{S(i)} - B", 2: lambda i: f"{A(i)} + {S(i)} * B",
                3: lambda i: f"{A(i)} - {S(i)} * B", 6: lambda i: f"{S(i)} * B"}
        single = {
            0x1C: lambda i: f"{S(i)} * reg_q", 0x1E: lambda i: f"{S(i)} * reg_i",
            0x20: lambda i: f"{S(i)} + reg_q", 0x21: lambda i: f"{A(i)} + {S(i)} * reg_q",
            0x22: lambda i: f"{S(i)} + reg_i", 0x23: lambda i: f"{A(i)} + {S(i)} * reg_i",
            0x24: lambda i: f"{S(i)} - reg_q", 0x25: lambda i: f"{A(i)} - {S(i)} * reg_q",
            0x26: lambda i: f"{S(i)} - reg_i", 0x27: lambda i: f"{A(i)} - {S(i)} * reg_i",
            0x28: lambda i: f"{S(i)} + {T(i)}", 0x29: lambda i: f"{A(i)} + {S(i)} * {T(i)}",
            0x2A: lambda i: f"{S(i)} * {T(i)}", 0x2C: lambda i: f"{S(i)} - {T(i)}",
            0x2D: lambda i: f"{A(i)} - {S(i)} * {T(i)}",
        }
        if op < 0x10 or 0x18 <= op < 0x1C:
            expr = accb[op >> 2]
        elif 0x10 <= op < 0x14:   # ITOF
            k = ["1.0f", "(1.0f / 16)", "(1.0f / 4096)", "(1.0f / 32768)"][op & 3]
            expr = lambda i: f"(float)(int)vf[{fs}].u[{i}] * {k}"
            kind, reg = "vf", ft
        elif 0x14 <= op < 0x18:   # FTOI: sin MAC ni saturación
            k = ["1.0f", "16.0f", "4096.0f", "32768.0f"][op & 3]
            lines = []
            for i in lanes(d):
                lines.append(f"{{ float x = {S(i)} * {k}; u{i}.u = x >= 2147483647.0f ? 0x7FFFFFFF : "
                             f"x <= -2147483648.0f ? 0x80000000 : (u32)(int)x; }}")
            return lines, "vf", ft, d, False
        elif op == 0x1D:          # ABS
            return [f"u{i}.f = fabsf({S(i)});" for i in lanes(d)], "vf", ft, d, False
        elif op == 0x1F:          # CLIP
            return [f"{{ float w = fabsf({T(3)}); u32 c = 0;",
                    f"  if ({S(0)} > w) c |= 1; if ({S(0)} < -w) c |= 2;",
                    f"  if ({S(1)} > w) c |= 4; if ({S(1)} < -w) c |= 8;",
                    f"  if ({S(2)} > w) c |= 16; if ({S(2)} < -w) c |= 32;",
                    "  clip = ((clip << 6) | c) & 0xFFFFFF; }"], None, 0, 0, False
        elif op == 0x2E:          # OPMULA
            ops = {0: f"{S(1)} * {T(2)}", 1: f"{S(2)} * {T(0)}", 2: f"{S(0)} * {T(1)}", 3: "0.0f"}
            expr = lambda i: ops[i]
        elif op in single:
            expr = single[op]
        else:
            return [], None, 0, 0, False
    lines = [f"const float B = {b}; (void)B;"]
    for i in lanes(d):
        # sin saturar: un resultado infinito ya es un caso roto en el juego, y saturar cada carril cuesta caro
        lines.append(f"u{i}.f = {expr(i)};")
    if mac:
        terms = []
        for i in lanes(d):
            terms.append(f"(u{i}.f == 0.0f ? {1 << (3 - i)}u : 0u) | ((u{i}.u >> 31) << {7 - i})")
        lines.append("mac = " + (" | ".join(terms) if terms else "0") + ";")
    return lines, kind, reg, d, mac


def lower(ins: int, pc: int) -> tuple[list[str], int, str | None]:
    """Código de la mitad inferior. Devuelve (líneas, VF que escribe o -1, salto: None, destino fijo o 'jr')."""
    d = (ins >> 21) & 0xF
    it, is_, id_ = (ins >> 16) & 0x1F, (ins >> 11) & 0x1F, (ins >> 6) & 0x1F
    lit = lanes(d)

    def setvi(r, v):
        return [f"vi[{r}] = (u16)({v});"] if r else [f"(void)({v});"]

    def wvf(r, src):
        return [f"vf[{r}].u[{i}] = {src(i)};" for i in lit] if r else []
    tgt = (pc + 1 + simm11(ins)) & 0x7FF
    if not (ins & 0x80000000):
        op = ins >> 25
        if op == 0x00:
            return ["{ V4 *m = qmem(vi[%d] + %d);" % (is_, simm11(ins))] + wvf(it, lambda i: f"m->u[{i}]") + ["}"], it, None
        if op == 0x01:
            return ["{ V4 *m = qmem(vi[%d] + %d);" % (it, simm11(ins))] + [f"m->u[{i}] = vf[{is_}].u[{i}];" for i in lit] + ["}"], -1, None
        if op == 0x04:
            if not lit:
                return [], -1, None
            return setvi(it, f"qmem(vi[{is_}] + {simm11(ins)})->u[{lit[0]}]"), -1, None
        if op == 0x05:
            return ["{ V4 *m = qmem(vi[%d] + %d);" % (is_, simm11(ins))] + [f"m->u[{i}] = vi[{it}];" for i in lit] + ["}"], -1, None
        imm15 = (ins & 0x7FF) | ((ins >> 10) & 0x7800)
        if op == 0x08:
            return setvi(it, f"vi[{is_}] + {imm15}"), -1, None
        if op == 0x09:
            return setvi(it, f"vi[{is_}] - {imm15}"), -1, None
        if op == 0x11:
            return [f"clip = {ins & 0xFFFFFF}u;"], -1, None
        if op == 0x12:
            return setvi(1, f"(clip_hist[cyc & 3] & {ins & 0xFFFFFF}u) != 0"), -1, None
        if op == 0x13:
            return setvi(1, f"((clip_hist[cyc & 3] | {ins & 0xFFFFFF}u) & 0xFFFFFF) == 0xFFFFFF"), -1, None
        if op == 0x10:
            return setvi(1, f"(clip_hist[cyc & 3] & 0xFFFFFF) == {ins & 0xFFFFFF}u"), -1, None
        if op == 0x1C:
            return setvi(it, "clip_hist[cyc & 3] & 0xFFF"), -1, None
        if op == 0x1A:
            return setvi(it, f"vi[{is_}] & mac_hist[cyc & 3]"), -1, None
        if op == 0x18:
            return setvi(it, f"(mac_hist[cyc & 3] & 0xFFFF) == vi[{is_}]"), -1, None
        if op == 0x1B:
            return setvi(it, f"vi[{is_}] | mac_hist[cyc & 3]"), -1, None
        if op == 0x20:
            return [f"branch = {tgt};"], -1, str(tgt)
        if op == 0x21:
            return setvi(it, pc + 2) + [f"branch = {tgt};"], -1, str(tgt)
        if op == 0x24:
            return [f"branch = vi[{is_}];"], -1, "jr"
        if op == 0x25:
            return [f"{{ int t = vi[{is_}];"] + setvi(it, pc + 2) + ["branch = t; }"], -1, "jr"
        conds = {0x28: f"vi[{it}] == vi[{is_}]", 0x29: f"vi[{it}] != vi[{is_}]", 0x2C: f"(short)vi[{is_}] < 0",
                 0x2D: f"(short)vi[{is_}] > 0", 0x2E: f"(short)vi[{is_}] <= 0", 0x2F: f"(short)vi[{is_}] >= 0"}
        if op in conds:
            return [f"branch = ({conds[op]}) ? {tgt} : -1;"], -1, str(tgt)
        return [], -1, None
    fn = ins & 0x3F
    if fn < 0x3C:
        imm5 = ((ins >> 6) & 0x1F)
        imm5 = imm5 - 32 if imm5 & 0x10 else imm5
        m = {0x30: (id_, f"vi[{is_}] + vi[{it}]"), 0x31: (id_, f"vi[{is_}] - vi[{it}]"),
             0x32: (it, f"vi[{is_}] + {imm5}"), 0x34: (id_, f"vi[{is_}] & vi[{it}]"),
             0x35: (id_, f"vi[{is_}] | vi[{it}]")}
        if fn in m:
            return setvi(*m[fn]), -1, None
        return [], -1, None
    op = ((ins >> 6) & 0x1F) << 2 | (fn & 3)
    fsf, ftf = (ins >> 21) & 3, (ins >> 23) & 3
    if op == 0x30:
        return ["{ V4 v = vf[%d];" % is_] + wvf(it, lambda i: f"v.u[{i}]") + ["}"], it, None
    if op == 0x31:
        return ["{ V4 v = vf[%d];" % is_] + wvf(it, lambda i: f"v.u[{(i + 1) & 3}]") + ["}"], it, None
    if op == 0x34:
        return ["{ V4 v = *qmem(vi[%d]);" % is_] + wvf(it, lambda i: f"v.u[{i}]") + setvi(is_, f"vi[{is_}] + 1") + ["}"], it, None
    if op == 0x35:
        return ["{ V4 *m = qmem(vi[%d]);" % it] + [f"m->u[{i}] = vf[{is_}].u[{i}];" for i in lit] + setvi(it, f"vi[{it}] + 1") + ["}"], -1, None
    if op == 0x36:
        return setvi(is_, f"vi[{is_}] - 1") + ["{ V4 v = *qmem(vi[%d]);" % is_] + wvf(it, lambda i: f"v.u[{i}]") + ["}"], it, None
    if op == 0x37:
        return setvi(it, f"vi[{it}] - 1") + ["{ V4 *m = qmem(vi[%d]);" % it] + [f"m->u[{i}] = vf[{is_}].u[{i}];" for i in lit] + ["}"], -1, None
    if op in (0x38, 0x39, 0x3A):
        a, bb = f"vf[{is_}].f[{fsf}]", f"vf[{it}].f[{ftf}]"
        if op == 0x39:
            r = f"sqrtf(fabsf({bb}))"
        elif op == 0x38:
            r = f"({bb} != 0 ? {a} / {bb} : clampf((({a}) < 0) != (({bb}) < 0) ? -INFINITY : INFINITY))"
        else:
            r = f"({bb} != 0 ? {a} / sqrtf(fabsf({bb})) : clampf({a} < 0 ? -INFINITY : INFINITY))"
        return ["if (q_busy) { reg_q = q_pend; q_busy = 0; }", f"q_pend = clampf({r}); q_busy = 1;",
                f"q_ready = cyc + {13 if op == 0x3A else 7};"], -1, None
    if op == 0x3B:
        return ["if (q_busy) { reg_q = q_pend; q_busy = 0; }"], -1, None
    if op == 0x3C:
        return setvi(it, f"vf[{is_}].u[{fsf}]"), -1, None
    if op == 0x3D:
        return wvf(it, lambda i: f"(u32)(int)(short)vi[{is_}]"), it, None
    if op == 0x3E:
        if not lit:
            return [], -1, None
        return setvi(it, f"qmem(vi[{is_}])->u[{lit[0]}]"), -1, None
    if op == 0x3F:
        return ["{ V4 *m = qmem(vi[%d]);" % is_] + [f"m->u[{i}] = vi[{it}];" for i in lit] + ["}"], -1, None
    if op == 0x64:
        return ["{ union { float f; u32 u; } p = { reg_p };"] + wvf(it, lambda i: "p.u") + ["}"], it, None
    if op == 0x68:
        return setvi(it, "top"), -1, None
    if op == 0x69:
        return setvi(it, "itop"), -1, None
    if op == 0x6C:
        return ["psp_vu1_kicks++;",
                f"psp_gif_run(&psp_vu1_data[(vi[{is_}] & 0x3FF) * 4], 0x400 - (vi[{is_}] & 0x3FF), 1);"], -1, None
    if op in (0x72, 0x73, 0x7A):
        s = f"vf[{is_}]"
        if op == 0x7A:
            r = f"({s}.f[{fsf}] != 0 ? 1.0f / {s}.f[{fsf}] : 3.4e38f)"
            pre = []
        else:
            pre = [f"float l = sqrtf({s}.f[0] * {s}.f[0] + {s}.f[1] * {s}.f[1] + {s}.f[2] * {s}.f[2]);"]
            r = "l" if op == 0x72 else "(l != 0 ? 1.0f / l : 3.4e38f)"
        lat = 24 if op == 0x73 else 18 if op == 0x72 else 12
        return ["if (p_busy) { reg_p = p_pend; p_busy = 0; }", "{"] + pre + [
            f"p_pend = {r}; p_busy = 1; p_ready = cyc + {lat}; }}"], -1, None
    if op == 0x7B:
        return ["if (p_busy) { reg_p = p_pend; p_busy = 0; }"], -1, None
    return [], -1, None


def flag_reader(lo: int, up: int) -> str | None:
    """'mac' o 'clip' si la mitad inferior lee el historial de flags."""
    if up & 0x80000000 or lo & 0x80000000:
        return None
    op = lo >> 25
    if op in (0x18, 0x1A, 0x1B):
        return "mac"
    if op in (0x10, 0x12, 0x13, 0x1C):
        return "clip"
    return None


def waits_q(lo: int, up: int) -> bool:
    """DIV, SQRT, RSQRT o WAITQ: detienen la VU mientras haya una división en curso."""
    if up & 0x80000000 or lo >> 25 != 0x40 or lo & 0x3C != 0x3C:
        return False
    return 0x38 <= (((lo >> 6) & 0x1F) << 2 | (lo & 3)) <= 0x3B


def waits_p(lo: int, up: int) -> bool:
    """EFU (ELENG, ERLENG, ERCPR) o WAITP: lo mismo con P."""
    if up & 0x80000000 or lo >> 25 != 0x40 or lo & 0x3C != 0x3C:
        return False
    return (((lo >> 6) & 0x1F) << 2 | (lo & 3)) in (0x72, 0x73, 0x7A, 0x7B)


# Esperas por datos: lo que escribe la mitad superior, y LQ, MOVE, MR32, MFIR y MFP en la inferior, se puede leer 4
# ciclos después (ILW e ILWR, igual); quien lo pide antes detiene la VU. Importa porque DIV y RSQRT siguen avanzando
# en esos ciclos: el microcódigo cuenta con ellos para que Q ya esté lista.
FMAC_LAT = 4


def deps(lo: int, up: int) -> tuple[set, set]:
    """(regs leídos, regs escritos con latencia): conjuntos de ('f', reg, carril) y ('i', reg)."""
    rd, wr = set(), set()
    F = lambda s, reg, ls: s.update(("f", reg, i) for i in ls if reg)
    d, ft, fs, fd, fn = lanes((up >> 21) & 0xF), (up >> 16) & 0x1F, (up >> 11) & 0x1F, (up >> 6) & 0x1F, up & 0x3F
    if fn < 0x3C:
        if fn < 0x30:
            xyz = fn == 0x2E
            F(rd, fs, (0, 1, 2) if xyz else d)
            if fn < 0x1C:
                F(rd, ft, (fn & 3,))
            elif fn >= 0x28:
                F(rd, ft, (0, 1, 2) if xyz else d)
            F(wr, fd, d)
    else:
        op = ((up >> 6) & 0x1F) << 2 | (fn & 3)
        if op < 0x10 or 0x18 <= op < 0x1C:
            F(rd, fs, d)
            F(rd, ft, (op & 3,))
        elif 0x10 <= op < 0x18 or op == 0x1D:
            F(rd, fs, d)
            F(wr, ft, d)
        elif op == 0x1F:
            F(rd, fs, (0, 1, 2))
            F(rd, ft, (3,))
        elif op == 0x2E:
            F(rd, fs, (0, 1, 2))
            F(rd, ft, (0, 1, 2))
        elif op < 0x2E:
            F(rd, fs, d)
            if op >= 0x28:
                F(rd, ft, d)
    if up & 0x80000000:
        return rd, wr
    I = lambda s, reg: s.add(("i", reg)) if reg & 15 else None
    d, it, is_ = lanes((lo >> 21) & 0xF), (lo >> 16) & 0x1F, (lo >> 11) & 0x1F
    if not lo & 0x80000000:
        op = lo >> 25
        if op == 0x00:
            I(rd, is_); F(wr, it, d)
        elif op == 0x01:
            I(rd, it); F(rd, is_, d)
        elif op == 0x04:
            I(rd, is_); I(wr, it)
        elif op in (0x05, 0x28, 0x29):
            I(rd, is_); I(rd, it)
        elif op in (0x08, 0x09, 0x18, 0x1A, 0x1B, 0x24, 0x25, 0x2C, 0x2D, 0x2E, 0x2F):
            I(rd, is_)
        return rd, wr
    fn = lo & 0x3F
    if fn < 0x3C:
        if fn in (0x30, 0x31, 0x34, 0x35):
            I(rd, is_); I(rd, it)
        elif fn == 0x32:
            I(rd, is_)
        return rd, wr
    op, fsf, ftf = ((lo >> 6) & 0x1F) << 2 | (fn & 3), (lo >> 21) & 3, (lo >> 23) & 3
    if op == 0x30:
        F(rd, is_, d); F(wr, it, d)
    elif op == 0x31:
        F(rd, is_, [(i + 1) & 3 for i in d]); F(wr, it, d)
    elif op in (0x34, 0x36):
        I(rd, is_); F(wr, it, d)
    elif op in (0x35, 0x37):
        I(rd, it); F(rd, is_, d)
    elif op in (0x38, 0x39, 0x3A):
        F(rd, it, (ftf,))
        if op != 0x39:
            F(rd, is_, (fsf,))
    elif op == 0x3C:
        F(rd, is_, (fsf,))
    elif op == 0x3D:
        I(rd, is_); F(wr, it, d)
    elif op in (0x3E, 0x3F):
        I(rd, is_)
        (I(wr, it) if op == 0x3E else I(rd, it))
    elif op == 0x64:
        F(wr, it, d)
    elif op == 0x6C:
        I(rd, is_)
    elif op in (0x72, 0x73):
        F(rd, is_, (0, 1, 2))
    elif op == 0x7A:
        F(rd, is_, (fsf,))
    return rd, wr


def data_stalls(ins: list[tuple[int, int]], entries: list[int]) -> dict[int, int]:
    """Ciclos que espera cada instrucción por un dato, recorriendo cada programa con lo que está pendiente (registros,
    Q y P). Si depende del camino, vale el menor: el que da el recorrido más corto."""
    n = len(ins)
    dep = [deps(lo, up) for lo, up in ins]
    seen, found = set(), {}
    work = [(e, None, False, -1, frozenset(), 0, 0) for e in entries if e < n]
    while work:
        st = work.pop()
        if st in seen:
            continue
        seen.add(st)
        pc, pend, end, link, wait, q, p = st
        lo, up = ins[pc]
        rd, wr = dep[pc]
        busy = dict(wait)
        data = max([busy.get(r, 0) for r in rd], default=0)
        found.setdefault(pc, set()).add(data)
        t = max(data, q if waits_q(lo, up) else 0, p if waits_p(lo, up) else 0) + 1
        busy = {r: k - t for r, k in busy.items() if k > t}
        busy.update({r: FMAC_LAT - 1 for r in wr})
        q, p = max(q - t, 0), max(p - t, 0)
        if not up & 0x80000000 and lo >> 25 == 0x40 and lo & 0x3C == 0x3C:
            op = ((lo >> 6) & 0x1F) << 2 | (lo & 3)
            q = {0x38: 6, 0x39: 6, 0x3A: 12}.get(op, q)
            p = {0x72: 17, 0x73: 23, 0x7A: 11}.get(op, p)
        new = None
        if is_branch(lo, up):
            op = lo >> 25
            new = ("jr",) if op in (0x24, 0x25) else ((pc + 1 + simm11(lo)) & 0x7FF, op in (0x20, 0x21))
            if op == 0x21:
                link = pc + 2
        if pend == ("jr",):
            tos = {link} if link >= 0 else set()
        elif pend:
            tos = {pend[0]} if pend[1] else {pend[0], pc + 1}
        else:
            tos = {pc + 1}
        for to in tos:
            if to < n:
                # al terminar un programa se vacía la tubería: el siguiente (MSCNT) empieza sin nada pendiente
                work.append((to, None, False, -1, frozenset(), 0, 0) if end else
                            (to, new, bool(up & 0x40000000), link, frozenset(busy.items()), q, p))
    for pc, v in sorted(found.items()):
        if len(v) > 1:
            print(f"vu1_recomp: espera distinta según el camino en {pc:03x}: {sorted(v)}", file=sys.stderr)
    return {pc: min(v) for pc, v in found.items()}


def flag_liveness(ins: list[tuple[int, int]]) -> tuple[set[int], set[int], set[int]]:
    """Dónde hace falta guardar el historial de MAC, el de clip, y calcular MAC (análisis de flujo).

    Una lectura FM*/FC* en r ve el historial guardado 4 instrucciones antes; se marcan las instrucciones desde las que
    se llega a una lectura en 1 a 4 pasos, y también las 4 últimas de cada programa (otra corrida podría leerlas al
    empezar). MAC se calcula en una instrucción si su valor llega a un historial necesario sin que otra lo pise."""
    n = len(ins)
    links = sorted({pc + 2 for pc, (lo, up) in enumerate(ins)
                    if is_branch(lo, up) and (lo >> 25) in (0x21, 0x25)})
    succ: list[list[int]] = [[] for _ in range(n)]
    ends = set()
    for pc in range(n):
        lo, up = ins[pc]
        if pc > 0 and ins[pc - 1][1] & 0x40000000:   # hueco del bit E: termina
            ends.add(pc)
            continue
        nxt = [pc + 1] if pc + 1 < n else []
        if pc > 0 and is_branch(*ins[pc - 1]):
            plo = ins[pc - 1][0]
            if (plo >> 25) in (0x24, 0x25):
                nxt += links
            else:
                nxt.append((pc + simm11(plo)) & 0x7FF)
        succ[pc] = [s for s in nxt if s < n]
    need = {"mac": set(), "clip": set()}
    for kind in need:
        readers = {pc for pc in range(n) if flag_reader(*ins[pc]) == kind}
        if not readers:
            continue
        for pc in range(n):
            frontier = {pc}
            for _ in range(4):
                frontier = {s for f in frontier for s in succ[f]}
                if frontier & readers:
                    need[kind].add(pc)
                    break
        for e in ends:
            need[kind].update(range(max(0, e - 4), e + 1))
    writes_mac = [upper(up)[4] for lo, up in ins]
    live = [pc in need["mac"] for pc in range(n)]   # el MAC que deja pc hace falta
    changed = True
    while changed:
        changed = False
        for pc in range(n - 1, -1, -1):
            if not live[pc] and any(live[s] and not writes_mac[s] for s in succ[pc]):
                live[pc] = True
                changed = True
    calc_mac = {pc for pc in range(n) if live[pc]}
    return need["mac"], need["clip"], calc_mac


# Entradas (MSCAL): todas las de la tabla del juego (gp-0x7C10: 12 modos, con recorte o sin él, primera vez o seguido) y
# 0x1B2, que se arma aparte. De cada una, y de donde sigue cada MSCNT, sale una función propia con solo las instrucciones
# a las que se llega y solo los registros que usan: vu1_rec_gen (todo el microcódigo) carga y guarda los 32 VF en cada
# llamada, y eso pesa más que los programas cortos que preparan matrices.
ENTRIES = (0x000, 0x068, 0x07C, 0x0B2, 0x0B4, 0x0FE, 0x100, 0x104, 0x15B, 0x15D, 0x15F, 0x163, 0x1AE, 0x1B0, 0x1B2, 0x1E6, 0x213,
           0x215, 0x245, 0x247, 0x272, 0x281, 0x2BD, 0x2BF, 0x2FF, 0x3CA, 0x400, 0x402, 0x443, 0x445, 0x492, 0x494,
           0x4F3, 0x4F5, 0x53F, 0x541, 0x59E)


def reach(ins: list[tuple[int, int]], entry: int) -> tuple[set[int], set[int], set[int]] | None:
    """Instrucciones a las que se llega desde entry, vueltas de BAL (destinos de JR) y dónde sigue el MSCNT
    siguiente. None si sale del microcódigo o hay un JALR. Los estados son (pc, salto pendiente, fin)."""
    n = len(ins)
    seen, links, nexts = set(), set(), set()
    jr_slots: set[tuple[int, bool]] = set()
    work = [(entry, None, False)]   # salto pendiente: None, (destino, siempre) o 'jr'
    done = set()
    while work:
        st = work.pop()
        if st in done:
            continue
        done.add(st)
        pc, pend, end = st
        if pc >= n:
            return None
        seen.add(pc)
        lo, up = ins[pc]
        new = None
        if is_branch(lo, up):
            op = lo >> 25
            if op == 0x25:
                return None
            tgt = (pc + 1 + simm11(lo)) & 0x7FF
            if op == 0x24:
                new = "jr"
            else:
                new = (tgt, op in (0x20, 0x21))
            if op == 0x21 and pc + 2 not in links:
                links.add(pc + 2)
                for p, e in jr_slots:
                    (nexts.add(pc + 2) if e else work.append((pc + 2, None, False)))
        if pend == "jr":
            jr_slots.add((pc, end))
            tos = set(links)
        elif pend:
            tos = {pend[0]} if pend[1] else {pend[0], pc + 1}
        else:
            tos = {pc + 1}
        if end:
            nexts |= tos
            continue
        for t in tos:
            work.append((t, new, bool(up & 0x40000000)))
    return seen, links, nexts


def generate(micro: list[int]) -> str:
    last = max((pc for pc in range(0x800) if micro[pc * 2] or micro[pc * 2 + 1]), default=0)
    n = min(last + 8, 0x7FF)
    ins = [(micro[pc * 2], micro[pc * 2 + 1]) for pc in range(n + 1)]
    after_e = {pc + 1 for pc, (lo, up) in enumerate(ins) if up & 0x40000000}
    need_mac_hist, need_clip_hist, calc_mac = flag_liveness(ins)
    stalls = data_stalls(ins, list(ENTRIES))
    out = ["/* Generado por psp/tools/vu1_recomp.py desde el ELF del usuario. No editar. */",
           f"static const u32 rec_micro[{(n + 1) * 2}] = {{"]
    for k in range(0, (n + 1) * 2, 8):
        out.append("    " + ", ".join(f"0x{w:08X}" for w in micro[k:k + 8]) + ",")
    out += ["};", ""]
    special = []
    todo, tried = list(ENTRIES), set()
    while todo:
        e = todo.pop(0)
        if e in tried or e > n:
            continue
        tried.add(e)
        got = reach(ins, e)
        if got:
            special.append((e, got[0], got[1]))
            todo += sorted(got[2])
    special.sort()
    start = len(out)
    out += ["/* Todo el microcódigo. Devuelve 1 si corrió el programa; 0 si pc está fuera de lo compilado. */",
            "static __attribute__((noinline)) int vu1_rec_gen(u32 pc) {",
            "    int branch = -1, pending = -1, end = 0;",
            "    u32 cy = cyc, guard = 0, n0 = cyc;   /* ciclos en local; se devuelven a cyc al salir */",
            "    union { float f; u32 u; } u0, u1, u2, u3;",
            "    (void)pending;",
            "dispatch:",
            "    switch (pc & 0x7FF) {"]
    for pc in range(n + 1):
        out.append(f"    case {pc}: goto L{pc};")
    out += ["    default:",
            "        if (cyc == n0) return 0;   /* fuera de lo compilado: que siga el intérprete */",
            '        psp_log("vu1: el recompilado salió del microcódigo en %x", pc);',
            "        psp_vu1_instr += cyc - n0;",
            "        return 1;",
            "    }"]
    blocks = {}
    for pc, (lo, up) in enumerate(ins):
        first = len(out)
        prev_br = pc > 0 and is_branch(*ins[pc - 1])
        prev_tgt = None
        if prev_br:
            _, _, prev_tgt = lower(ins[pc - 1][0], pc - 1)
        out.append(f"L{pc}:")
        out.append("    {")
        body = []
        if prev_br:
            body.append("pending = branch; branch = -1;")
        uq = upper(up)
        u_lines, u_kind, u_reg, u_dest, _ = uq
        if pc not in calc_mac:
            u_lines = [l for l in u_lines if not l.startswith("mac = ")]
        reads_q = any("reg_q" in l for l in u_lines)
        if up & 0x80000000:
            l_lines, l_vf, l_tgt = [f"{{ union {{ u32 u; float f; }} c = {{ 0x{lo:08X}u }}; reg_i = c.f; }}"], -1, None
        else:
            l_lines, l_vf, l_tgt = lower(lo, pc)
        reads_p = any("reg_p" in l and "p_busy) {" not in l for l in l_lines)
        # igual que stall_to(), q_stall() y p_stall() de vu1.c
        fill = [f"{k}_hist[(cyc + k) & 3] = {k};" for k, need in (("mac", need_mac_hist), ("clip", need_clip_hist))
                if pc in need]
        if stalls.get(pc):
            if fill:
                body.append(f"for (int k = 0; k < {stalls[pc]}; k++) {{ {' '.join(fill)} }}")
            body.append(f"cyc += {stalls[pc]};")
        for on, r in ((waits_q(lo, up), "q"), (waits_p(lo, up), "p")):
            if on:
                loop = f"for (int k = 0; k < n && k < 4; k++) {{ {' '.join(fill)} }} " if fill else ""
                body.append(f"if ({r}_busy) {{ int n = (int)({r}_ready - cyc); {loop}if (n > 0) cyc = {r}_ready; "
                            f"reg_{r} = {r}_pend; {r}_busy = 0; }}")
        if reads_q or reads_p:
            body.append("q_sync();")
        body += u_lines
        body += l_lines
        if u_kind == "vf" and u_reg != l_vf and u_reg != 0:
            body += [f"vf[{u_reg}].u[{i}] = u{i}.u;" for i in lanes(u_dest)]
        elif u_kind == "acc":
            body += [f"acc.u[{i}] = u{i}.u;" for i in lanes(u_dest)]
        hist = []
        if pc in need_mac_hist:
            hist.append("mac_hist[cy & 3] = mac;")
        if pc in need_clip_hist:
            hist.append("clip_hist[cy & 3] = clip;")
        body.append(" ".join(hist + ["cy++;"]))
        if pc in after_e:
            nxt = f"(pending >= 0 ? (u32)pending : {pc + 1}u)" if prev_br else f"{pc + 1}u"
            body.append(f"if (end) {{ tpc = {nxt}; psp_vu1_instr += cyc - n0; return 1; }}")
        if up & 0x40000000:
            body.append("end = 1;")
        if prev_br:
            if prev_tgt == "jr":
                body.append("if (pending >= 0) { if (++guard > 2000000) goto runaway; pc = (u32)pending; goto dispatch; }")
            else:
                go = f"goto L{prev_tgt};" if int(prev_tgt) <= n else f"pc = {prev_tgt}; goto dispatch;"
                body.append(f"if (pending >= 0) {{ if (++guard > 2000000) goto runaway; {go} }}")
        out += ["        " + l for l in body]
        out.append("    }")
        blocks[pc] = out[first:]
    out += [f"    pc = {n + 1}; goto dispatch;",
            "runaway:",
            '    psp_log("vu1: programa sin fin (recompilado)");',
            "    psp_vu1_instr += cyc - n0;",
            "    return 1;",
            "}", ""]
    prefix = "\n".join(out[:start])
    head, body = "\n".join(out[start:]).split("dispatch:", 1)
    body = finish(body).replace("return 1;", "SAVE_STATE(); cyc = cy; return 1;")
    head = head.replace("    (void)pending;", "    (void)pending;\n" + LOAD_STATE)
    funcs = [special_fn(e, pcs, links, blocks) for e, pcs, links in special]
    disp = ["/* Devuelve 1 si corrió el programa; 0 si pc está fuera del microcódigo compilado. */",
            "static int vu1_rec_run(u32 pc) {", "    switch (pc) {"]
    disp += [f"    case 0x{e:03X}: return vu1_rec_{e:03x}();" for e, _, _ in special]
    disp += ["    default: {   /* lento y sin las esperas por datos: hay que sumarlo a ENTRIES */",
             "        static int said;",
             '        if (said++ < 4) psp_log("vu1: programa %x sin función propia (falta en ENTRIES)", pc);',
             "        return vu1_rec_gen(pc);", "    }", "    }", "}", ""]
    return prefix + "\n" + SAVE_DEF + head + "dispatch:" + body + "\n" + "\n".join(funcs) + "\n".join(disp)


def finish(body: str) -> str:
    body = re.sub(r"\bcyc\b", "cy", body)
    # la resta con signo deja que GCC resuelva la latencia al compilar cuando DIV y uso están en el mismo tramo
    body = body.replace("q_sync();", "if (q_busy && (int)(cy - q_ready) >= 0) { reg_q = q_pend; q_busy = 0; } "
                        "if (p_busy && (int)(cy - p_ready) >= 0) { reg_p = p_pend; p_busy = 0; }")
    return localize(body)


def special_fn(entry: int, pcs: set[int], links: set[int], blocks: dict[int, list[str]]) -> str:
    """Un programa como función: solo sus instrucciones, y solo los registros que lee o escribe."""
    order = sorted(pcs)
    text = []
    for k, pc in enumerate(order):
        b = [re.sub(r"goto L(\d+);", lambda m: m[0] if int(m[1]) in pcs else "goto away;", l) for l in blocks[pc]]
        text += b
        if k + 1 == len(order) or order[k + 1] != pc + 1:
            text.append(f"    goto L{pc + 1};" if pc + 1 in pcs else f"    pc = {pc + 1}; goto away;")
    body = finish("\n".join(text))
    ret = "SAVE(); cyc = cy; return 1;"
    body = body.replace("return 1;", ret)
    used = lambda pat: sorted(set(re.findall(pat, body)))
    written = lambda v: re.search(rf"\b{v} = ", body) is not None
    load, save = [], []
    for v, r, i in used(r"\b(F(\d+)_(\d))\b"):
        load.append(f"float {v} = vf[{r}].f[{i}];")
        if written(v) and r != "0":
            save.append(f"vf[{r}].f[{i}] = {v};")
    for v, i in used(r"\b(A(\d))\b"):
        load.append(f"float {v} = acc.f[{i}];")
        if written(v):
            save.append(f"acc.f[{i}] = {v};")
    for v, r in used(r"\b(I(\d+))\b"):
        load.append(f"u16 {v} = vi[{r}];")
        if written(v) and r != "0":
            save.append(f"vi[{r}] = {v};")
    for g, l in _SCAL:
        if re.search(rf"\b{l}\b", body):
            load.append(f"{'float' if g in ('reg_q', 'reg_i', 'reg_p', 'q_pend', 'p_pend') else 'u32'} {l} = {g};")
            if written(l):
                save.append(f"{g} = {l};")
    out = [f"static __attribute__((noinline)) int vu1_rec_{entry:03x}(void) {{",
           "    int branch = -1, pending = -1, end = 0;",
           f"    u32 pc = {entry}, cy = cyc, guard = 0; const u32 n0 = cyc;",
           "    union { float f; u32 u; } u0, u1, u2, u3;",
           "    (void)pending; (void)branch; (void)guard; (void)u0; (void)u1; (void)u2; (void)u3;"]
    out += ["    " + l for l in load]
    out += ["#define SAVE() do { \\"] + [f"    {l} \\" for l in save] + ["} while (0)",
            f"    goto L{entry};", body]
    if "goto dispatch;" in body:
        out += ["dispatch:", "    switch (pc) {"] + [f"    case {p}: goto L{p};" for p in sorted(links & pcs)] + ["    }"]
    out += ["away:   /* un destino que no se vio al analizar: sigue la versión completa */ __attribute__((unused));",
            "    SAVE(); psp_vu1_instr += cy - n0; cyc = cy;", "    return vu1_rec_gen(pc);"]
    if "goto runaway;" in body:
        out += ["runaway:", '    psp_log("vu1: programa sin fin (recompilado)");',
                "    SAVE(); psp_vu1_instr += cy - n0; cyc = cy;", "    return 1;"]
    out += ["#undef SAVE", "}", ""]
    return "\n".join(out)


# Estado de la VU en variables locales (GCC las puede tener en registros): VF como floats sueltos F<reg>_<carril>,
# ACC como A<carril>, VI como I<n>, y Q, P, I, flags. Se cargan al entrar y se guardan al salir.
_SCAL = [("reg_q", "lq"), ("reg_i", "li_"), ("reg_p", "lp"), ("q_pend", "lqp"), ("q_busy", "lqb"),
         ("q_ready", "lqr"), ("p_pend", "lpp"), ("p_busy", "lpb"), ("p_ready", "lpr"), ("mac", "lmac"),
         ("clip", "lclip")]


def localize(body: str) -> str:
    sub = re.sub
    body = sub(r"vf\[(\d+)\]\.u\[(\d)\] = u(\d)\.u;", r"F\1_\2 = u\3.f;", body)
    body = sub(r"m->u\[(\d)\] = vf\[(\d+)\]\.u\[\1\];", r"m->f[\1] = F\2_\1;", body)
    body = sub(r"vf\[(\d+)\]\.u\[(\d)\] = m->u\[(\d)\];", r"F\1_\2 = m->f[\3];", body)
    body = sub(r"V4 v = vf\[(\d+)\];", r"V4 v; v.f[0] = F\1_0; v.f[1] = F\1_1; v.f[2] = F\1_2; v.f[3] = F\1_3;", body)
    body = sub(r"vf\[(\d+)\]\.u\[(\d)\] = v\.u\[(\d)\];", r"F\1_\2 = v.f[\3];", body)
    body = sub(r"vf\[(\d+)\]\.u\[(\d)\] = p\.u;", r"F\1_\2 = p.f;", body)
    body = sub(r"vf\[(\d+)\]\.u\[(\d)\] = (\(u32\)\(int\)\(short\)vi\[\d+\]);", r"F\1_\2 = UF(\3);", body)
    body = sub(r"vf\[(\d+)\]\.f\[(\d)\]", r"F\1_\2", body)
    body = sub(r"vf\[(\d+)\]\.u\[(\d)\]", r"FU(F\1_\2)", body)
    body = sub(r"acc\.u\[(\d)\] = u(\d)\.u;", r"A\1 = u\2.f;", body)
    body = sub(r"acc\.f\[(\d)\]", r"A\1", body)
    body = sub(r"\bvi\[(\d+)\]", r"I\1", body)
    for g, l in _SCAL:
        body = sub(rf"\b{g}\b", l, body)
    left = re.findall(r"\bvf\[|\bacc\.|\bvi\[", body)
    if left:
        raise SystemExit(f"vu1_recomp: quedó estado global sin pasar a local: {set(left)}")
    return body


LOAD_STATE = "\n".join(
    ["    float " + ", ".join(f"F{r}_{i} = vf[{r}].f[{i}]" for i in range(4)) + ";" for r in range(32)]
    + ["    float " + ", ".join(f"A{i} = acc.f[{i}]" for i in range(4)) + ";",
       "    u16 " + ", ".join(f"I{r} = vi[{r}]" for r in range(16)) + ";",
       "    float lq = reg_q, li_ = reg_i, lp = reg_p, lqp = q_pend, lpp = p_pend;",
       "    u32 lqb = q_busy, lqr = q_ready, lpb = p_busy, lpr = p_ready, lmac = mac, lclip = clip;"])

SAVE_DEF = """static inline u32 FU(float f) { union { float f; u32 u; } c; c.f = f; return c.u; }
static inline float UF(u32 u) { union { float f; u32 u; } c; c.u = u; return c.f; }
#define SAVE_STATE() do { \\
""" + "".join(f"    vf[{r}].f[0] = F{r}_0; vf[{r}].f[1] = F{r}_1; vf[{r}].f[2] = F{r}_2; vf[{r}].f[3] = F{r}_3; \\\n"
              for r in range(1, 32)) + """    acc.f[0] = A0; acc.f[1] = A1; acc.f[2] = A2; acc.f[3] = A3; \\
""" + "".join(f"    vi[{r}] = I{r}; \\\n" for r in range(1, 16)) + """    reg_q = lq; reg_i = li_; reg_p = lp; q_pend = lqp; p_pend = lpp; \\
    q_busy = lqb; q_ready = lqr; p_busy = lpb; p_ready = lpr; mac = lmac; clip = lclip; \\
} while (0)

"""


def main() -> int:
    micro = load_micro(sys.argv[1])
    open(sys.argv[2], "w").write(generate(micro))
    return 0


if __name__ == "__main__":
    sys.exit(main())
