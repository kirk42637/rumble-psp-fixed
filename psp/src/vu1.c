/* VU1 y VIF1 de la PS2 en software. Código propio del port.
 *
 * VIF1: recibe palabras de la cadena DMA (gs_psp.c) y las ejecuta como en PS2: UNPACK escribe en la memoria de
 * datos de VU1 (con STCYCL, STMASK, STMOD, STROW/STCOL y doble buffer BASE/OFFSET/TOPS), MPG carga microcódigo,
 * DIRECT pasa paquetes GIF al GS y MSCAL/MSCNT ejecutan el microcódigo. Un comando cuyos datos quedan repartidos
 * entre dos bloques DMA se junta en un buffer antes de ejecutarse.
 *
 * VU1: intérprete de las instrucciones que usa el microcódigo del juego (unas 66). Cada instrucción tiene una
 * mitad superior (FMAC) y una inferior (enteros, memoria, saltos, DIV/EFU) que se ejecutan en paralelo: ambas leen
 * los registros de antes y luego se escriben. Q y P llegan con la latencia de la PS2, y los flags MAC y de clip se
 * leen con 4 instrucciones de retraso, porque el microcódigo cuenta con eso. */
#include <string.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "platform.h"
#include "gs_fast.h"
extern int psp_gs_dumping;
void psp_dump_file(const char *name, const void *a, unsigned n, const void *b, unsigned m);

typedef unsigned int u32;
typedef unsigned short u16;

/* gs_psp.c */
void psp_gif_run(const u32 *p, u32 qw, int stop_at_eop);

/* ------------------------------------------------------------------------------------------ */
/* Estado                                                                                       */
/* ------------------------------------------------------------------------------------------ */
/* Quadwords 0 a 15 y 122 (bit 16) de la memoria de VU1 escritos desde que se cargaron en vf (nat_consts). */
u32 psp_vu1_low = ~0u;
extern u32 psp_vu1_data[0x1000];   /* 16 KB: 1024 quadwords (0x1100C000 en PS2); lo define data_syms.S */
static u32 g_micro[0x1000];                              /* 16 KB: 2048 instrucciones de 64 bits */

typedef union { float f[4]; u32 u[4]; } V4;
static V4 vf[32] __attribute__((aligned(16))) = { { { 0.0f, 0.0f, 0.0f, 1.0f } } };   /* vf0 es la constante (0,0,0,1) del hardware */
static u16 vi[16];
static V4 acc;
static float reg_i, reg_q, reg_p;
static float q_pend, p_pend;
static u32 q_ready, p_ready, q_busy, p_busy;
static u32 mac, clip;
static u32 mac_hist[4], clip_hist[4];
static u32 cyc;
static u32 tpc;                                          /* dónde sigue MSCNT */

/* VIF1 */
static u32 cl = 1, wl = 1, mode, mask;
static u32 row[4], col[4];
static u32 base, ofst, tops, top, itops, itop, dbf;

/* estadísticas */
u32 psp_vu1_runs, psp_vu1_instr, psp_vu1_kicks, psp_vif_bad;

/* ------------------------------------------------------------------------------------------ */
/* Intérprete VU1                                                                               */
/* ------------------------------------------------------------------------------------------ */
#define DEST(ins) (((ins) >> 21) & 0xF)        /* bit 3 = x ... bit 0 = w */
#define FT(ins) (((ins) >> 16) & 0x1F)
#define FS(ins) (((ins) >> 11) & 0x1F)
#define FD(ins) (((ins) >> 6) & 0x1F)
#define HAS(d, i) ((d) & (8 >> (i)))

static inline V4 *qmem(u32 a) { return (V4 *)&psp_vu1_data[(a & 0x3FF) * 4]; }

static inline float clampf(float x) {
    union { float f; u32 u; } c = { x };
    if ((c.u & 0x7F800000) == 0x7F800000)               /* inf/nan: la VU satura al máximo con signo */
        c.u = (c.u & 0x80000000) | 0x7F7FFFFF;
    return c.f;
}

static void q_sync(void) {
    if (q_busy && cyc >= q_ready) { reg_q = q_pend; q_busy = 0; }
    if (p_busy && cyc >= p_ready) { reg_p = p_pend; p_busy = 0; }
}

/* Cuando algo no está listo la VU se detiene, y recién después corren las dos mitades de la instrucción. Los ciclos de
 * espera cuentan para la latencia de los flags. */
static void stall_to(u32 t) {
    int n = (int)(t - cyc);
    if (n <= 0) return;
    for (int k = 0; k < n && k < 4; k++) {
        mac_hist[(cyc + k) & 3] = mac;
        clip_hist[(cyc + k) & 3] = clip;
    }
    cyc = t;
}

static void q_stall(void) {   /* WAITQ, y DIV con otra división en curso */
    if (!q_busy) return;
    stall_to(q_ready);
    reg_q = q_pend; q_busy = 0;
}
static void p_stall(void) {   /* WAITP y la EFU */
    if (!p_busy) return;
    stall_to(p_ready);
    reg_p = p_pend; p_busy = 0;
}

/* Espera por datos: un VF escrito (o un VI cargado con ILW) se puede leer 4 ciclos después. DIV y RSQRT siguen en esos
 * ciclos, y el microcódigo cuenta con ellos para usar Q: sin la espera leería la división anterior. vu1_recomp.py hace
 * la misma cuenta al compilar (deps). */
static u32 vf_rdy[32], vf_wait[32];   /* ciclo en que está listo (un byte por carril) y máscara de carriles pendientes */
static u32 vi_wait[16];               /* ciclo en que está listo un VI cargado con ILW; 0: ya está */
static void data_need(u32 r, u32 d, int *n) {
    for (int i = 0; r && i < 4; i++)
        if (HAS(d & vf_wait[r], i)) {
            int k = (signed char)((vf_rdy[r] >> (i * 8)) - cyc);
            if (k <= 0) vf_wait[r] &= ~(8u >> i);
            else if (k > *n) *n = k;
        }
}
static void data_mark(u32 r, u32 d) {
    if (!r) return;
    for (int i = 0; i < 4; i++)
        if (HAS(d, i)) vf_rdy[r] = (vf_rdy[r] & ~(0xFFu << (i * 8))) | ((cyc + 4) & 0xFF) << (i * 8);
    vf_wait[r] |= d;
}
static void data_vi(u32 r, int *n) {
    r &= 15;
    if (r && vi_wait[r]) {
        int k = (int)(vi_wait[r] - cyc);
        if (k <= 0) vi_wait[r] = 0;
        else if (k > *n) *n = k;
    }
}
static void data_reset(void) {           /* al terminar un programa se vacía la tubería */
    memset(vf_wait, 0, sizeof vf_wait);
    memset(vi_wait, 0, sizeof vi_wait);
}
static void data_stall(u32 lo, u32 up) {
    u32 d = DEST(up), fn = up & 0x3F, ft = FT(up), fs = FS(up), wu = 0, wl_ = 0, wd = 0, wi = 0;
    int n = 0;
    if (fn < 0x30) {
        int xyz = fn == 0x2E;
        data_need(fs, xyz ? 14 : d, &n);
        if (fn < 0x1C) data_need(ft, 8 >> (fn & 3), &n);
        else if (fn >= 0x28) data_need(ft, xyz ? 14 : d, &n);
        wu = FD(up);
    } else if (fn >= 0x3C) {
        u32 op = ((up >> 6) & 0x1F) << 2 | (fn & 3);
        if (op < 0x10 || (op >= 0x18 && op < 0x1C)) { data_need(fs, d, &n); data_need(ft, 8 >> (op & 3), &n); }
        else if (op < 0x18 || op == 0x1D) { data_need(fs, d, &n); wu = ft; }
        else if (op == 0x1F) { data_need(fs, 14, &n); data_need(ft, 1, &n); }
        else if (op == 0x2E) { data_need(fs, 14, &n); data_need(ft, 14, &n); }
        else if (op < 0x2E) { data_need(fs, d, &n); if (op >= 0x28) data_need(ft, d, &n); }
    }
    if (!(up & 0x80000000)) {
        u32 l = DEST(lo), it = FT(lo), is = FS(lo), op = lo >> 25;
        if (!(lo & 0x80000000)) {
            if (op == 0x00) { data_vi(is, &n); wl_ = it; wd = l; }
            else if (op == 0x01) { data_vi(it, &n); data_need(is, l, &n); }
            else if (op == 0x04) { data_vi(is, &n); wi = it; }
            else if (op == 0x05 || op == 0x28 || op == 0x29) { data_vi(is, &n); data_vi(it, &n); }
            else if (op == 0x08 || op == 0x09 || op == 0x18 || op == 0x1A || op == 0x1B || op == 0x24 || op == 0x25 || op >= 0x2C)
                data_vi(is, &n);
        } else if ((lo & 0x3F) < 0x3C) {
            data_vi(is, &n);
            if ((lo & 0x3F) != 0x32) data_vi(it, &n);
        } else {
            u32 fsf = 8 >> ((lo >> 21) & 3), ftf = 8 >> ((lo >> 23) & 3);
            op = ((lo >> 6) & 0x1F) << 2 | (lo & 3);
            switch (op) {
            case 0x30: data_need(is, l, &n); wl_ = it; wd = l; break;
            case 0x31: data_need(is, l >> 1 | (l & 1) << 3, &n); wl_ = it; wd = l; break;
            case 0x34: case 0x36: data_vi(is, &n); wl_ = it; wd = l; break;
            case 0x35: case 0x37: data_vi(it, &n); data_need(is, l, &n); break;
            case 0x38: case 0x3A: data_need(is, fsf, &n); data_need(it, ftf, &n); break;
            case 0x39: data_need(it, ftf, &n); break;
            case 0x3C: case 0x7A: data_need(is, fsf, &n); break;
            case 0x3D: data_vi(is, &n); wl_ = it; wd = l; break;
            case 0x3E: data_vi(is, &n); wi = it; break;
            case 0x3F: data_vi(is, &n); data_vi(it, &n); break;
            case 0x64: wl_ = it; wd = l; break;
            case 0x6C: data_vi(is, &n); break;
            case 0x72: case 0x73: data_need(is, 14, &n); break;
            default: break;
            }
            if (op >= 0x38 && op <= 0x3B && q_busy && (int)(q_ready - cyc) > n) n = q_ready - cyc;
            if ((op == 0x72 || op == 0x73 || op == 0x7A || op == 0x7B) && p_busy && (int)(p_ready - cyc) > n) n = p_ready - cyc;
            stall_to(cyc + n);
            n = 0;
            if (op >= 0x38 && op <= 0x3B) q_stall();
            if (op == 0x72 || op == 0x73 || op == 0x7A || op == 0x7B) p_stall();
        }
    }
    stall_to(cyc + n);
    data_mark(wu, d);
    data_mark(wl_, wd);
    if (wi & 15) vi_wait[wi & 15] = cyc + 4;
}

/* Resultado de la mitad superior, pendiente de escribir. */
static struct { int kind; int reg; u32 dest; V4 v; } up_res;   /* kind 0 nada, 1 VF, 2 ACC */

static void upper(u32 ins) {
    u32 d = DEST(ins), fn = ins & 0x3F;
    V4 *s = &vf[FS(ins)], *t = &vf[FT(ins)];
    V4 r;
    int to_acc = 0, reg = FD(ins);
    float b;
    up_res.kind = 0;
    if (fn < 0x3C) {
        b = t->f[ins & 3];
        switch (fn) {
        case 0x00: case 0x01: case 0x02: case 0x03: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] + b; break;
        case 0x04: case 0x05: case 0x06: case 0x07: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] - b; break;
        case 0x08: case 0x09: case 0x0A: case 0x0B: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] + s->f[i] * b; break;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] - s->f[i] * b; break;
        case 0x10: case 0x11: case 0x12: case 0x13: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] > b ? s->f[i] : b; break;
        case 0x14: case 0x15: case 0x16: case 0x17: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] < b ? s->f[i] : b; break;
        case 0x18: case 0x19: case 0x1A: case 0x1B: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] * b; break;
        case 0x1C: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] * reg_q; break;
        case 0x1D: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] > reg_i ? s->f[i] : reg_i; break;
        case 0x1E: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] * reg_i; break;
        case 0x1F: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] < reg_i ? s->f[i] : reg_i; break;
        case 0x20: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] + reg_q; break;
        case 0x21: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] + s->f[i] * reg_q; break;
        case 0x22: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] + reg_i; break;
        case 0x23: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] + s->f[i] * reg_i; break;
        case 0x24: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] - reg_q; break;
        case 0x25: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] - s->f[i] * reg_q; break;
        case 0x26: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] - reg_i; break;
        case 0x27: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] - s->f[i] * reg_i; break;
        case 0x28: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] + t->f[i]; break;
        case 0x29: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] + s->f[i] * t->f[i]; break;
        case 0x2A: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] * t->f[i]; break;
        case 0x2B: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] > t->f[i] ? s->f[i] : t->f[i]; break;
        case 0x2C: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] - t->f[i]; break;
        case 0x2D: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] - s->f[i] * t->f[i]; break;
        case 0x2E:   /* OPMSUB */
            r.f[0] = acc.f[0] - s->f[1] * t->f[2];
            r.f[1] = acc.f[1] - s->f[2] * t->f[0];
            r.f[2] = acc.f[2] - s->f[0] * t->f[1];
            r.f[3] = 0;
            break;
        case 0x2F: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] < t->f[i] ? s->f[i] : t->f[i]; break;
        default: return;
        }
    } else {
        u32 op = ((ins >> 6) & 0x1F) << 2 | (fn & 3);
        b = t->f[ins & 3];
        to_acc = 1;
        switch (op) {
        case 0x00: case 0x01: case 0x02: case 0x03: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] + b; break;
        case 0x04: case 0x05: case 0x06: case 0x07: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] - b; break;
        case 0x08: case 0x09: case 0x0A: case 0x0B: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] + s->f[i] * b; break;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] - s->f[i] * b; break;
        case 0x18: case 0x19: case 0x1A: case 0x1B: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] * b; break;
        case 0x10: case 0x11: case 0x12: case 0x13: {   /* ITOF0/4/12/15 */
            static const float k[4] = { 1.0f, 1.0f / 16, 1.0f / 4096, 1.0f / 32768 };
            for (int i = 0; i < 4; i++) r.f[i] = (float)(int)s->u[i] * k[op & 3];
            to_acc = 0; reg = FT(ins);
            break;
        }
        case 0x14: case 0x15: case 0x16: case 0x17: {   /* FTOI0/4/12/15 */
            static const float k[4] = { 1.0f, 16.0f, 4096.0f, 32768.0f };
            for (int i = 0; i < 4; i++) {
                float x = s->f[i] * k[op & 3];
                r.u[i] = x >= 2147483647.0f ? 0x7FFFFFFF : x <= -2147483648.0f ? 0x80000000 : (u32)(int)x;
            }
            up_res.kind = 1; up_res.reg = FT(ins); up_res.dest = d; up_res.v = r;
            return;   /* sin flags MAC */
        }
        case 0x1C: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] * reg_q; break;
        case 0x1D: for (int i = 0; i < 4; i++) r.f[i] = fabsf(s->f[i]); to_acc = 0; reg = FT(ins);
            up_res.kind = 1; up_res.reg = reg; up_res.dest = d; up_res.v = r; return;
        case 0x1E: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] * reg_i; break;
        case 0x1F: {   /* CLIP: compara xyz de fs con |ft.w| */
            float w = fabsf(t->f[3]);
            u32 c = 0;
            if (s->f[0] > w) c |= 1;
            if (s->f[0] < -w) c |= 2;
            if (s->f[1] > w) c |= 4;
            if (s->f[1] < -w) c |= 8;
            if (s->f[2] > w) c |= 16;
            if (s->f[2] < -w) c |= 32;
            clip = ((clip << 6) | c) & 0xFFFFFF;
            return;
        }
        case 0x20: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] + reg_q; break;
        case 0x21: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] + s->f[i] * reg_q; break;
        case 0x22: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] + reg_i; break;
        case 0x23: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] + s->f[i] * reg_i; break;
        case 0x24: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] - reg_q; break;
        case 0x25: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] - s->f[i] * reg_q; break;
        case 0x26: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] - reg_i; break;
        case 0x27: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] - s->f[i] * reg_i; break;
        case 0x28: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] + t->f[i]; break;
        case 0x29: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] + s->f[i] * t->f[i]; break;
        case 0x2A: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] * t->f[i]; break;
        case 0x2C: for (int i = 0; i < 4; i++) r.f[i] = s->f[i] - t->f[i]; break;
        case 0x2D: for (int i = 0; i < 4; i++) r.f[i] = acc.f[i] - s->f[i] * t->f[i]; break;
        case 0x2E:   /* OPMULA */
            r.f[0] = s->f[1] * t->f[2];
            r.f[1] = s->f[2] * t->f[0];
            r.f[2] = s->f[0] * t->f[1];
            r.f[3] = 0;
            break;
        default: return;   /* NOP y lo no usado */
        }
    }
    /* flags MAC de los campos escritos */
    u32 m = 0;
    for (int i = 0; i < 4; i++) {
        if (!HAS(d, i))
            continue;
        r.f[i] = clampf(r.f[i]);
        if (r.f[i] == 0.0f) m |= 1u << (3 - i);
        if (r.u[i] & 0x80000000) m |= 0x10u << (3 - i);
    }
    mac = m;
    up_res.kind = to_acc ? 2 : 1;
    up_res.reg = reg;
    up_res.dest = d;
    up_res.v = r;
}

static void write_vf(int reg, u32 d, const V4 *v) {
    if (reg == 0)
        return;
    for (int i = 0; i < 4; i++)
        if (HAS(d, i))
            vf[reg].u[i] = v->u[i];
}

static inline void set_vi(int r, u32 v) { if (r) vi[r] = (u16)v; }
static inline int simm11(u32 ins) { return ((int)(ins << 21)) >> 21; }

/* Mitad inferior. Devuelve el destino de salto (en instrucciones) o -1; escribe *vf_w con el VF que tocó. */
static int lower(u32 ins, u32 pc, int *vf_w) {
    u32 d = DEST(ins);
    int it = FT(ins), is = FS(ins), id = FD(ins);
    *vf_w = -1;
    if (!(ins & 0x80000000)) {
        u32 op = ins >> 25;
        switch (op) {
        case 0x00: { V4 v = *qmem(vi[is] + simm11(ins)); write_vf(it, d, &v); *vf_w = it; break; }   /* LQ */
        case 0x01: { V4 *m = qmem(vi[it] + simm11(ins));                                              /* SQ */
            for (int i = 0; i < 4; i++) if (HAS(d, i)) m->u[i] = vf[is].u[i];
            break; }
        case 0x04: { V4 *m = qmem(vi[is] + simm11(ins));                                              /* ILW */
            for (int i = 0; i < 4; i++) if (HAS(d, i)) { set_vi(it, m->u[i]); break; }
            break; }
        case 0x05: { V4 *m = qmem(vi[is] + simm11(ins));                                              /* ISW */
            for (int i = 0; i < 4; i++) if (HAS(d, i)) m->u[i] = vi[it];
            break; }
        case 0x08: set_vi(it, vi[is] + ((ins & 0x7FF) | ((ins >> 10) & 0x7800))); break;              /* IADDIU */
        case 0x09: set_vi(it, vi[is] - ((ins & 0x7FF) | ((ins >> 10) & 0x7800))); break;              /* ISUBIU */
        case 0x11: clip = ins & 0xFFFFFF; break;                                                       /* FCSET */
        case 0x12: set_vi(1, (clip_hist[cyc & 3] & ins & 0xFFFFFF) != 0); break;                      /* FCAND */
        case 0x13: set_vi(1, ((clip_hist[cyc & 3] | ins) & 0xFFFFFF) == 0xFFFFFF); break;             /* FCOR */
        case 0x10: set_vi(1, (clip_hist[cyc & 3] & 0xFFFFFF) == (ins & 0xFFFFFF)); break;             /* FCEQ */
        case 0x1C: set_vi(it, clip_hist[cyc & 3] & 0xFFF); break;                                     /* FCGET */
        case 0x1A: set_vi(it, vi[is] & mac_hist[cyc & 3]); break;                                     /* FMAND */
        case 0x18: set_vi(it, (mac_hist[cyc & 3] & 0xFFFF) == vi[is]); break;                          /* FMEQ */
        case 0x1B: set_vi(it, vi[is] | mac_hist[cyc & 3]); break;                                     /* FMOR */
        case 0x20: return pc + 1 + simm11(ins);                                                        /* B */
        case 0x21: set_vi(it, pc + 2); return pc + 1 + simm11(ins);                                    /* BAL */
        case 0x24: return vi[is];                                                                      /* JR */
        case 0x25: { int t = vi[is]; set_vi(it, pc + 2); return t; }                                   /* JALR */
        case 0x28: return vi[it] == vi[is] ? (int)(pc + 1 + simm11(ins)) : -1;                         /* IBEQ */
        case 0x29: return vi[it] != vi[is] ? (int)(pc + 1 + simm11(ins)) : -1;                         /* IBNE */
        case 0x2C: return (short)vi[is] < 0 ? (int)(pc + 1 + simm11(ins)) : -1;                        /* IBLTZ */
        case 0x2D: return (short)vi[is] > 0 ? (int)(pc + 1 + simm11(ins)) : -1;                        /* IBGTZ */
        case 0x2E: return (short)vi[is] <= 0 ? (int)(pc + 1 + simm11(ins)) : -1;                       /* IBLEZ */
        case 0x2F: return (short)vi[is] >= 0 ? (int)(pc + 1 + simm11(ins)) : -1;                       /* IBGEZ */
        default: break;
        }
        return -1;
    }
    u32 fn = ins & 0x3F;
    if (fn < 0x3C) {
        switch (fn) {
        case 0x30: set_vi(id, vi[is] + vi[it]); break;                           /* IADD */
        case 0x31: set_vi(id, vi[is] - vi[it]); break;                           /* ISUB */
        case 0x32: set_vi(it, vi[is] + (((int)(ins << 21)) >> 27)); break;       /* IADDI: imm5 en bits 6-10 */
        case 0x34: set_vi(id, vi[is] & vi[it]); break;                           /* IAND */
        case 0x35: set_vi(id, vi[is] | vi[it]); break;                           /* IOR */
        default: break;
        }
        return -1;
    }
    u32 op = ((ins >> 6) & 0x1F) << 2 | (fn & 3);
    int fsf = (ins >> 21) & 3, ftf = (ins >> 23) & 3;
    switch (op) {
    case 0x30: write_vf(it, d, &vf[is]); *vf_w = it; break;                      /* MOVE */
    case 0x31: { V4 v; v.u[0] = vf[is].u[1]; v.u[1] = vf[is].u[2]; v.u[2] = vf[is].u[3]; v.u[3] = vf[is].u[0];
        write_vf(it, d, &v); *vf_w = it; break; }                                 /* MR32 */
    case 0x34: { V4 v = *qmem(vi[is]); write_vf(it, d, &v); *vf_w = it; set_vi(is, vi[is] + 1); break; } /* LQI */
    case 0x35: { V4 *m = qmem(vi[it]);                                           /* SQI */
        for (int i = 0; i < 4; i++) if (HAS(d, i)) m->u[i] = vf[is].u[i];
        set_vi(it, vi[it] + 1); break; }
    case 0x36: { set_vi(is, vi[is] - 1); V4 v = *qmem(vi[is]); write_vf(it, d, &v); *vf_w = it; break; } /* LQD */
    case 0x37: { set_vi(it, vi[it] - 1); V4 *m = qmem(vi[it]);                   /* SQD */
        for (int i = 0; i < 4; i++) if (HAS(d, i)) m->u[i] = vf[is].u[i];
        break; }
    case 0x38: case 0x39: case 0x3A: {                                           /* DIV / SQRT / RSQRT */
        if (q_busy) { reg_q = q_pend; q_busy = 0; }
        float a = vf[is].f[fsf], b = vf[it].f[ftf], r;
        if (op == 0x39) r = sqrtf(fabsf(b));
        else if (op == 0x38) r = b != 0 ? a / b : clampf((a < 0) != (b < 0) ? -INFINITY : INFINITY);
        else r = b != 0 ? a / sqrtf(fabsf(b)) : clampf(a < 0 ? -INFINITY : INFINITY);
        q_pend = clampf(r); q_busy = 1; q_ready = cyc + (op == 0x3A ? 13 : 7);
        break;
    }
    case 0x3B: if (q_busy) { reg_q = q_pend; q_busy = 0; } break;                /* WAITQ */
    case 0x3C: set_vi(it, vf[is].u[fsf]); break;                                 /* MTIR */
    case 0x3D: { V4 v; for (int i = 0; i < 4; i++) v.u[i] = (u32)(int)(short)vi[is];
        write_vf(it, d, &v); *vf_w = it; break; }                                 /* MFIR */
    case 0x3E: { V4 *m = qmem(vi[is]);                                           /* ILWR */
        for (int i = 0; i < 4; i++) if (HAS(d, i)) { set_vi(it, m->u[i]); break; }
        break; }
    case 0x3F: { V4 *m = qmem(vi[is]);                                           /* ISWR */
        for (int i = 0; i < 4; i++) if (HAS(d, i)) m->u[i] = vi[it];
        break; }
    case 0x64: { V4 v; for (int i = 0; i < 4; i++) v.f[i] = reg_p;               /* MFP */
        write_vf(it, d, &v); *vf_w = it; break; }
    case 0x68: set_vi(it, top); break;                                           /* XTOP */
    case 0x69: set_vi(it, itop); break;                                          /* XITOP */
    case 0x6C:                                                                   /* XGKICK */
        psp_vu1_kicks++;
        psp_gif_run(&psp_vu1_data[(vi[is] & 0x3FF) * 4], 0x400 - (vi[is] & 0x3FF), 1);
        break;
    case 0x72: case 0x73: case 0x7A: {                                           /* ELENG / ERLENG / ERCPR */
        if (p_busy) { reg_p = p_pend; p_busy = 0; }
        V4 *s = &vf[is];
        float r;
        if (op == 0x7A) r = s->f[fsf] != 0 ? 1.0f / s->f[fsf] : 3.4e38f;
        else {
            float l = sqrtf(s->f[0] * s->f[0] + s->f[1] * s->f[1] + s->f[2] * s->f[2]);
            r = op == 0x72 ? l : (l != 0 ? 1.0f / l : 3.4e38f);
        }
        p_pend = r; p_busy = 1; p_ready = cyc + (op == 0x73 ? 24 : op == 0x72 ? 18 : 12);
        break;
    }
    case 0x7B: if (p_busy) { reg_p = p_pend; p_busy = 0; } break;                /* WAITP */
    default: break;
    }
    return -1;
}

/* ------------------------------------------------------------------------------------------ */
/* UNPACK diferidos                                                                             */
/* ------------------------------------------------------------------------------------------ */
/* Los UNPACK de vértices (V3-32 con w de ROW, V2-32 con z y w de ROW, V4-8 sin signo, relativos a TOPS) no se copian:
 * se anota de dónde salen. Los programas en C leen directo del paquete (24 bytes por vértice en vez de 48 escritos y
 * 48 leídos en la memoria de VU1, que en la consola son sobre todo fallos de caché). Antes de cualquier otro programa,
 * vif_flush hace las copias pendientes y el resultado es el de siempre. g_dbm tiene un bit por quadword con copia
 * pendiente: una escritura encima obliga a copiar primero, así que el orden de los UNPACK se respeta. */
enum { D_V3, D_V2, D_C8 };
typedef struct { u32 key; const u32 *src; u32 z, w; } VDefer;   /* key: dirección | n << 10 | tipo << 20 */
#define DEFER_MAX 256
static VDefer g_def[DEFER_MAX];
static u32 g_def_n, g_dbm[32];
static u32 g_def_direct, g_def_copied;   /* estadísticas: leídos del paquete / copiados después */

static inline int dbm_hit(u32 a, u32 n) {
    while (n) {
        u32 b = a & 31, k = 32 - b < n ? 32 - b : n;
        if (g_dbm[a >> 5] & ((0xFFFFFFFFu >> (32 - k)) << b)) return 1;
        a += k; n -= k;
    }
    return 0;
}
static inline void dbm_set(u32 a, u32 n) {
    while (n) {
        u32 b = a & 31, k = 32 - b < n ? 32 - b : n;
        g_dbm[a >> 5] |= (0xFFFFFFFFu >> (32 - k)) << b;
        a += k; n -= k;
    }
}

static void vif_drop(void) {
    if (!g_def_n) return;
    g_def_n = 0;
    memset(g_dbm, 0, sizeof g_dbm);
}

static __attribute__((noinline)) void vif_flush(void) {
    for (u32 i = 0; i < g_def_n; i++) {
        const VDefer *r = &g_def[i];
        const u32 *s = r->src;
        u32 *d = &psp_vu1_data[(r->key & 0x3FF) * 4], *e = d + (r->key >> 10 & 0x3FF) * 4, z = r->z, w = r->w;
        switch (r->key >> 20) {
        case D_V3: for (; d < e; d += 4, s += 3) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = w; } break;
        case D_V2: for (; d < e; d += 4, s += 2) { d[0] = s[0]; d[1] = s[1]; d[2] = z; d[3] = w; } break;
        default:
            for (; d < e; d += 4) {
                u32 c = *s++;
                d[0] = c & 0xFF; d[1] = (c >> 8) & 0xFF; d[2] = (c >> 16) & 0xFF; d[3] = c >> 24;
            }
        }
    }
    g_def_copied += g_def_n;
    psp_vu1_low = ~0u;
    vif_drop();
}

static void vu1_run_(u32 pc);
extern u32 psp_prof[8];
unsigned int sceKernelGetSystemTimeLow(void);

/* Perfil: psp_prof[2] = VU1 sin el GIF que dispara (psp_prof[3]). */
static struct { u32 pc, calls, instr, us, nv; } g_pst[24];
u32 psp_nverts(void);   /* gs_psp.c */

u32 psp_vu1_pc = 0xFFFF;   /* programa en curso (0xFFFF: el GIF viene directo del juego) */
static int nat_consts(u32 pc);
static u32 g_vf_id = 1;     /* cambia cuando algo escribe otra cosa en vf1..vf21 */
static int g_native, g_rec_ok;
static void vu1_run(u32 pc) {
    if (g_rec_ok == 1 && g_native && nat_consts(pc)) return;
    if (psp_prof_on != 1) {
        int was = psp_part(T_VU1);
        psp_vu1_pc = pc;
        vu1_run_(pc);
        psp_vu1_pc = 0xFFFF;
        psp_part(was);
        return;
    }
    u32 t = sceKernelGetSystemTimeLow(), g = psp_prof[3], n = psp_vu1_instr, v = psp_nverts();
    psp_vu1_pc = pc;
    vu1_run_(pc);
    psp_vu1_pc = 0xFFFF;
    u32 us = sceKernelGetSystemTimeLow() - t - (psp_prof[3] - g) / PROF_EVERY;
    us *= PROF_EVERY;
    psp_prof[2] += us;
    for (int i = 0; i < 24; i++) {
        if (g_pst[i].calls && g_pst[i].pc != pc) continue;
        g_pst[i].pc = pc; g_pst[i].calls += PROF_EVERY; g_pst[i].instr += (psp_vu1_instr - n) * PROF_EVERY; g_pst[i].us += us;
        g_pst[i].nv += (psp_nverts() - v) * PROF_EVERY;
        break;
    }
}

static u32 g_vif_slow[128];   /* códigos VIF que pasaron por el camino largo */
static u32 g_mask_seen, g_unp[128], g_unp_calls;
u32 psp_unpacks;   /* quadwords por la ruta lenta, por formato de UNPACK: vn/vl | 0x10 máscara | 0x20 STMOD | 0x40 CL != WL */

/* Perfil por programa de VU1 (entrada pc): llamadas, instrucciones y ms por cuadro, promedio de 120 cuadros. */
void vu1_prof_log(void) {
    char b[200];
    int o = 0;
    for (int i = 0; i < 128; i++) {
        if (g_unp[i] >= 1200 && o < 180) o += snprintf(b + o, sizeof b - o, " %02x:%u", i, g_unp[i] / 120);
        g_unp[i] = 0;
    }
    b[o] = 0;
    if (g_unp_calls) psp_log("vif: %u unpack por cuadro, quadwords fuera del camino corto%s (máscara %x)", g_unp_calls / 120, b, g_mask_seen);
    if (g_def_direct | g_def_copied)
        psp_log("vif: por cuadro, %u unpack leídos del paquete, %u copiados después", g_def_direct / 120, g_def_copied / 120);
    g_unp_calls = g_def_direct = g_def_copied = 0;
    for (int i = o = 0; i < 128; i++) {
        if (g_vif_slow[i] >= 1200 && o < 180) o += snprintf(b + o, sizeof b - o, " %02x:%u", i, g_vif_slow[i] / 120);
        g_vif_slow[i] = 0;
    }
    if (o) psp_log("vif: códigos por el camino largo, por cuadro:%s", b);
#ifdef __psp__
    void geo_log(void);
    geo_log();
#endif
    for (int i = 0; i < 24; i++) {
        if (!g_pst[i].calls) continue;
        if (g_pst[i].us >= 1200)   /* >= 0.01 ms por cuadro */
            psp_log("vu1 prog %03x: %u llamadas, %u instr, %.2f ms por cuadro, %u vértices (%.2f us c/u)", g_pst[i].pc,
                    g_pst[i].calls / 120, g_pst[i].instr / 120, g_pst[i].us / 120000.0,
                    g_pst[i].nv / 120, g_pst[i].nv ? (double)g_pst[i].us / g_pst[i].nv : 0.0);
        g_pst[i].calls = g_pst[i].instr = g_pst[i].us = g_pst[i].nv = 0;
    }
}

void psp_gs_reg(u32 reg, unsigned long long v);   /* gs_psp.c */
#include "vu1_native.inc"

#if __has_include("vu1_rec.inc")
#include "vu1_rec.inc"
#define VU1_REC 1
static int g_rec_ok = -1;   /* -1: hay que comparar el microcódigo cargado con el compilado */
#endif

void psp_vif1_feed(const u32 *p, u32 nw);
static u32 unpack_words(u32 code);
static int v_pending;
#ifdef __psp__
#include "geo.inc"          /* mallas estáticas dibujadas por el GE */
#endif

static void vu1_run_(u32 pc) {
    int branch = -1, end = 0;
    u32 start = pc, n0 = psp_vu1_instr;
    static u32 logged;
    psp_vu1_runs++;
    if (psp_gs_dumping || !g_native)
        vif_flush();
    if (psp_gs_dumping) {   /* cuadro volcado: memoria de datos al entrar a cada programa (una vez por programa) */
        static u32 seen[32];
        int k = 0;
        while (k < 32 && seen[k] && seen[k] != pc + 1)
            k++;
        static u32 n2c3;   /* del programa de tiras (0x2c3) se guardan varias llamadas: vu1kNN_2c3.bin */
        int extra_call = pc == 0x2c3 && (++n2c3 % 16) == 0 && n2c3 <= 160;
        if ((k < 32 && !seen[k]) || extra_call) {
            if (!extra_call) seen[k] = pc + 1;
            static const char hx[] = "0123456789abcdef";
            char name[24] = "vu1mem_000.bin";
            if (extra_call) {
                memcpy(name, "vu1k00_000.bin", 15);
                name[4] = '0' + (n2c3 / 16) / 10; name[5] = '0' + (n2c3 / 16) % 10;
            }
            name[7] = hx[(pc >> 8) & 15]; name[8] = hx[(pc >> 4) & 15]; name[9] = hx[pc & 15];
            /* datos (16 KB), luego top, itop, VF[32], VI[16] (u16), I y el microcódigo (16 KB) */
            static u32 extra[2 + 128 + 8 + 1 + 0x1000];
            extra[0] = top;
            extra[1] = itop;
            memcpy(&extra[2], vf, sizeof vf);
            memcpy(&extra[130], vi, sizeof vi);
            memcpy(&extra[138], &reg_i, 4);
            memcpy(&extra[139], g_micro, sizeof g_micro);
            psp_dump_file(name, psp_vu1_data, 0x4000, extra, sizeof extra);
        }
    }
#ifdef VU1_REC
    if (g_rec_ok < 0) {
        g_rec_ok = memcmp(g_micro, rec_micro, sizeof rec_micro) == 0;
        psp_log("vu1: recompilado %s", g_rec_ok ? "activo" : "apagado (el microcódigo cargado es otro)");
    }
#ifdef __psp__
    if (g_rec.on) geo_rec_run(pc);
#endif
    int nat = g_rec_ok && g_native && !psp_gs_dumping && vu1_native_run(pc);   /* programas en C (vu1_native.inc) */
#ifdef __psp__
    if (g_rec.on) geo_rec_after(pc, nat);
#endif
    if (nat) {
        g_def_direct += g_def_n;
        vif_drop();
        return;
    }
    if (g_def_n) vif_flush();
    g_vf_id++;
    psp_vu1_low = ~0u;
    if (g_rec_ok && vu1_rec_run(pc))
        return;
#endif
    if (g_def_n) vif_flush();
    g_vf_id++;
    psp_vu1_low = ~0u;
    data_reset();
    for (u32 guard = 0; guard < 2000000; guard++) {
        pc &= 0x7FF;
        u32 lo = g_micro[pc * 2], up = g_micro[pc * 2 + 1];
#ifdef VU1_TRACE
        vu1_trace(pc, lo, up);   /* solo en psp/tools/vu1_host.c */
#endif
        int pending = branch;
        branch = -1;
        data_stall(lo, up);
        q_sync();
        /* flags visibles para esta instrucción: los de hace 4 */
        u32 mac_now = mac, clip_now = clip;
        (void)mac_now; (void)clip_now;
        upper(up);
        int vf_w = -1;
        if (up & 0x80000000)
            reg_i = *(float *)&lo, vf_w = -1;
        else
            branch = lower(lo, pc, &vf_w);
        if (up_res.kind == 1 && up_res.reg != vf_w)
            write_vf(up_res.reg, up_res.dest, &up_res.v);
        else if (up_res.kind == 2)
            for (int i = 0; i < 4; i++)
                if (HAS(up_res.dest, i)) acc.u[i] = up_res.v.u[i];
        mac_hist[cyc & 3] = mac;
        clip_hist[cyc & 3] = clip;
        cyc++;
        psp_vu1_instr++;
        if (end) {
            tpc = pending >= 0 ? (u32)pending : pc + 1;   /* un salto con bit E deja ahí el MSCNT siguiente */
            if (psp_vu1_instr - n0 > 20000 && logged < 12) {
                logged++;
                psp_log("vu1: programa en %x corrió %u instrucciones (vi1..6: %d %d %d %d %d %d, top %x)", start,
                        psp_vu1_instr - n0, (short)vi[1], (short)vi[2], (short)vi[3], (short)vi[4], (short)vi[5],
                        (short)vi[6], top);
            }
            return;
        }
        if (up & 0x40000000) end = 1;               /* bit E: se ejecuta una más (el hueco) y termina */
        pc = pending >= 0 ? (u32)pending : pc + 1;
    }
    psp_log("vu1: programa sin fin desde %x", pc);
}

/* ------------------------------------------------------------------------------------------ */
/* VIF1                                                                                         */
/* ------------------------------------------------------------------------------------------ */
static u32 v_code;                 /* comando en curso */
static u32 v_need;                 /* palabras de datos que le faltan */
static u32 v_have;
static u32 v_stage[0x40000];       /* 1 MB para datos repartidos entre bloques */

static u32 unpack_words(u32 code) {
    u32 cmd = (code >> 24) & 0x7F, vn = (cmd >> 2) & 3, vlb = cmd & 3;
    u32 num = (code >> 16) & 0xFF;
    u32 n = num ? num : 256;
    if (wl > cl)
        n = cl * (n / wl) + (n % wl < cl ? n % wl : cl);
    u32 bits = (vn == 3 && vlb == 3) ? 16 : (32u >> vlb) * (vn + 1);
    return (n * bits + 31) / 32;
}

static u32 cmd_words(u32 code) {
    u32 cmd = (code >> 24) & 0x7F;
    if (cmd >= 0x60) return unpack_words(code);
    switch (cmd) {
    case 0x20: return 1;
    case 0x30: case 0x31: return 4;
    case 0x4A: return (((code >> 16) & 0xFF) ? ((code >> 16) & 0xFF) : 256) * 2;
    case 0x50: case 0x51: return ((code & 0xFFFF) ? (code & 0xFFFF) : 0x10000) * 4;
    default: return 0;
    }
}

static void do_unpack(u32 code, const u32 *data) {
    u32 cmd = (code >> 24) & 0x7F, vn = (cmd >> 2) & 3, vlb = cmd & 3, msk = cmd & 0x10;
    u32 imm = code & 0xFFFF, usn = imm & 0x4000;
    u32 num = (code >> 16) & 0xFF;
    u32 n = num ? num : 256;
    u32 addr = (imm & 0x3FF) + ((imm & 0x8000) ? tops : 0);
    u32 bitpos = 0;
    psp_vu1_low = ~0u;
    int v45 = (vn == 3 && vlb == 3);
    u32 csz = 32u >> vlb, comps = vn + 1;
    if (g_def_n) vif_flush();   /* camino poco usado: primero lo pendiente, en orden */
    if (!msk && cl == wl && mode == 0 && (addr & 0x3FF) + n <= 0x400) {   /* formatos comunes, sin sumas ni vuelta */
        u32 *dst = &psp_vu1_data[(addr & 0x3FF) * 4], *end = dst + n * 4;
        switch (cmd & 0xF) {
        case 0xC: memcpy(dst, data, n * 16); return;                                               /* V4-32 */
        case 0x8: for (; dst < end; dst += 4, data += 3) { dst[0] = data[0]; dst[1] = data[1]; dst[2] = data[2]; } return;
        case 0x4: for (; dst < end; dst += 4, data += 2) { dst[0] = data[0]; dst[1] = data[1]; } return;
        case 0x0: for (; dst < end; dst += 4, data++) dst[0] = dst[1] = dst[2] = dst[3] = data[0]; return;
        case 0xE:                                                                                  /* V4-8 */
            if (!usn) break;
            for (; dst < end; dst += 4, data++) {
                u32 c = data[0];
                dst[0] = c & 0xFF; dst[1] = (c >> 8) & 0xFF; dst[2] = (c >> 16) & 0xFF; dst[3] = c >> 24;
            }
            return;
        case 0xD: case 0x9: case 0x5:                                                               /* V4/V3/V2-16 */
            if (usn) break;
            for (const short *h = (const short *)data; dst < end; dst += 4, h += comps)
                for (u32 c = 0; c < comps; c++) dst[c] = (u32)(int)h[c];
            return;
        }
    }
    if (msk && cl == wl && mode == 0 && csz == 32 && (vn == 1 || vn == 2) && (addr & 0x3FF) + n <= 0x400 &&
        (wl == 1 || mask == (mask & 0xFF) * 0x01010101u)) {   /* V2/V3-32 con máscara: z o w salen de ROW o COL */
        u32 *dst = &psp_vu1_data[(addr & 0x3FF) * 4], *end = dst + n * 4;
        u32 m[4], k[4];
        for (int f = 0; f < 4; f++) {
            m[f] = (mask >> (f * 2)) & 3;
            k[f] = m[f] == 1 ? row[f] : col[0];
        }
        int same = wl == 1 || (m[0] != 2 && m[1] != 2 && m[2] != 2 && m[3] != 2);   /* COL cambia por fila */
        int c3 = m[3] == 1 || m[3] == 2, c2 = m[2] == 1 || m[2] == 2;
        if (same && !m[0] && !m[1] && vn == 2 && !m[2] && c3) {
            for (u32 w = k[3]; dst < end; dst += 4, data += 3) {
                dst[0] = data[0]; dst[1] = data[1]; dst[2] = data[2]; dst[3] = w;
            }
            return;
        }
        if (same && !m[0] && !m[1] && vn == 1 && c2) {
            u32 z = k[2], w = k[3];
            if (c3) for (; dst < end; dst += 4, data += 2) { dst[0] = data[0]; dst[1] = data[1]; dst[2] = z; dst[3] = w; }
            else for (; dst < end; dst += 4, data += 2) { dst[0] = data[0]; dst[1] = data[1]; dst[2] = z; }
            return;
        }
    }
    if (!msk && cl == wl && !v45) {   /* ruta rápida: sin máscara y escritura continua (lo normal) */
        for (u32 k = 0; k < n; k++) {
            u32 *dst = &psp_vu1_data[((addr + k) & 0x3FF) * 4];
            u32 v[4];
            if (csz == 32) {
                const u32 *src = data + k * comps;
                for (u32 c = 0; c < comps; c++) v[c] = src[c];
            } else if (csz == 16) {
                const u16 *src = (const u16 *)data + k * comps;
                for (u32 c = 0; c < comps; c++) v[c] = usn ? src[c] : (u32)(int)(short)src[c];
            } else {
                const unsigned char *src = (const unsigned char *)data + k * comps;
                for (u32 c = 0; c < comps; c++) v[c] = usn ? src[c] : (u32)(int)(signed char)src[c];
            }
            u32 nc = comps;
            if (comps == 1) { v[1] = v[2] = v[3] = v[0]; nc = 4; }
            if (mode == 1) {
                for (u32 f = 0; f < nc; f++) dst[f] = v[f] + row[f];
            } else if (mode == 2) {
                for (u32 f = 0; f < nc; f++) { row[f] += v[f]; dst[f] = row[f]; }
            } else {
                for (u32 f = 0; f < nc; f++) dst[f] = v[f];
            }
        }
        return;
    }
    for (u32 k = 0, w = 0; k < n; k++) {
        u32 cyc_pos = (wl > cl) ? k % wl : k % wl;
        int has_data = (wl > cl) ? (cyc_pos < cl) : 1;
        u32 qa;
        if (cl >= wl)
            qa = addr + (k / wl) * cl + (k % wl);
        else
            qa = addr + k;
        u32 *dst = &psp_vu1_data[(qa & 0x3FF) * 4];
        u32 val[4] = { 0, 0, 0, 0 };
        int have[4] = { 0, 0, 0, 0 };
        if (has_data) {
            if (v45) {
                u32 h = (data[bitpos >> 5] >> (bitpos & 31)) & 0xFFFF;
                bitpos += 16;
                val[0] = (h & 0x1F) << 3; val[1] = ((h >> 5) & 0x1F) << 3;
                val[2] = ((h >> 10) & 0x1F) << 3; val[3] = ((h >> 15) & 1) << 7;
                have[0] = have[1] = have[2] = have[3] = 1;
            } else {
                for (u32 c = 0; c < comps; c++) {
                    u32 raw;
                    if (csz == 32) raw = data[bitpos >> 5];
                    else {
                        raw = (data[bitpos >> 5] >> (bitpos & 31)) & ((1u << csz) - 1);
                        if (!usn && (raw & (1u << (csz - 1)))) raw |= ~((1u << csz) - 1);
                    }
                    bitpos += csz;
                    val[c] = raw;
                    have[c] = 1;
                }
                if (comps == 1) { val[1] = val[2] = val[3] = val[0]; have[1] = have[2] = have[3] = 1; }
            }
            w++;
        }
        u32 mrow = cyc_pos > 3 ? 3 : cyc_pos;
        for (int f = 0; f < 4; f++) {
            u32 m = msk ? (mask >> (mrow * 8 + f * 2)) & 3 : 0;
            if (!has_data && m == 0) m = 1;
            if (m == 3) continue;
            if (m == 1) { dst[f] = row[f]; continue; }
            if (m == 2) { dst[f] = col[mrow]; continue; }
            if (!have[f]) continue;
            u32 x = val[f];
            if (mode == 1) x += row[f];
            else if (mode == 2) { x += row[f]; row[f] = x; }
            dst[f] = x;
        }
        (void)w;
    }
}

static void exec_cmd(u32 code, const u32 *data) {
    u32 cmd = (code >> 24) & 0x7F, imm = code & 0xFFFF;
    if (cmd >= 0x60) {
        do_unpack(code, data);
        g_unp_calls++;
        return;
    }
    switch (cmd) {
    case 0x01: cl = imm & 0xFF; wl = (imm >> 8) & 0xFF; if (!wl) wl = 256; if (!cl) cl = 256; break;   /* STCYCL */
    case 0x02: ofst = imm & 0x3FF; dbf = 0; tops = base; break;                                      /* OFFSET */
    case 0x03: base = imm & 0x3FF; break;                                                             /* BASE */
    case 0x04: itops = imm & 0x3FF; break;                                                            /* ITOP */
    case 0x05: mode = imm & 3; break;                                                                 /* STMOD */
    case 0x14: case 0x15: case 0x17:                                                                  /* MSCAL/F, MSCNT */
        top = tops; itop = itops;
        dbf ^= 1;
        tops = dbf ? base + ofst : base;
        vu1_run(cmd == 0x17 ? tpc : imm);
        break;
    case 0x20: mask = data[0]; break;                                                                 /* STMASK */
    case 0x30: memcpy(row, data, 16); break;                                                          /* STROW */
    case 0x31: memcpy(col, data, 16); break;                                                          /* STCOL */
    case 0x4A: {                                                                                      /* MPG */
        u32 n = ((code >> 16) & 0xFF) ? ((code >> 16) & 0xFF) : 256;
        for (u32 k = 0; k < n * 2; k++) g_micro[((imm * 2) + k) & 0xFFF] = data[k];
#ifdef VU1_REC
        g_rec_ok = -1;
#endif
        break;
    }
    case 0x50: case 0x51:
#ifdef __psp__
        if (g_rec.on) geo_rec_gif(data, imm);
#endif
        psp_gif_run(data, (imm ? imm : 0x10000), 0); break;                        /* DIRECT */
    case 0x00: case 0x06: case 0x07: case 0x10: case 0x11: case 0x13: break;
    default: psp_vif_bad++; break;
    }
}


int psp_gif_ad(const u32 *p, u32 qw);   /* gs_psp.c */

/* Paquetes chicos de estado (unos 300 por cuadro): matrices con UNPACK V4-32, MSCAL que las carga y registros del GS, con
 * los códigos alineados a 16 bytes y NOP de relleno. Lo que traiga otra cosa sigue en psp_vif1_feed. 1: hecho. */
int psp_vif_small(const u32 *p, u32 qwc) {
    const u32 *end = p + qwc * 4;
    if (v_pending || cl != 1 || wl != 1 || mode) return 0;
    do {
        u32 code = p[3], cmd = code >> 24, n;
        if (p[0] | p[1] | p[2]) {
            if ((p[0] | p[1] | p[2]) != 0x13000000u) break;
        }
        if (cmd == 0x50 && (n = code & 0xFFFF) && n < (u32)(end - p) / 4) {   /* DIRECT */
            if ((p[4] & 0x7FFF) || (p[5] & 0x4000) || n > 1) {   /* con n = 1 es un tag vacío: solo cierra */
#ifdef __psp__
                if (psp_gs_dumping || g_rec.on) break;
#endif
                if (psp_prof_on || !psp_gif_ad(p + 4, n)) psp_gif_run(p + 4, n, 0);
            }
            p += 4 + n * 4;
        } else if (cmd == 0x6C && !(code & 0x8000) && (n = code >> 16 & 0xFF) && n < (u32)(end - p) / 4 && (code & 0x3FF) + n <= 0x400) {
            u32 *d = &psp_vu1_data[(code & 0x3FF) * 4], *e = d + n * 4;
            if (g_def_n && dbm_hit(code & 0x3FF, n)) vif_flush();
            u32 at = code & 0x3FF;
            for (p += 4; d < e; d += 4, p += 4, at++) {   /* las matrices: se nota si cambian de verdad */
                const u32 a = p[0], b = p[1], c = p[2], f = p[3];
                if ((d[0] ^ a) | (d[1] ^ b) | (d[2] ^ c) | (d[3] ^ f)) {
                    d[0] = a; d[1] = b; d[2] = c; d[3] = f;
                    if (at < 16) psp_vu1_low |= 1u << at;
                    else if (at == 122) psp_vu1_low |= 1u << 16;
                }
            }
            g_unp_calls++; psp_unpacks++;
        } else if (cmd == 0x14 && g_rec_ok == 1 && g_native) {   /* MSCAL */
            top = tops; itop = itops;
            dbf ^= 1;
            tops = dbf ? base + ofst : base;
            if (!nat_consts(code & 0xFFFF)) vu1_run(code & 0xFFFF);
            p += 4;
        } else if (!code || cmd == 0x13) {
            p += 4;
        } else
            break;
    } while (p < end);
    if (p < end) psp_vif1_feed(p, end - p);
    return 1;
}

/* Destello (programa 0x1b6): un paquete de 5 quadwords (h) con el centro, los ejes, los radios y los colores, y otro que no
 * cambia (p) con la figura y su MSCNT. Son un centenar por cuadro en las pistas de noche: se dibujan leyendo los dos paquetes,
 * sin pasar por la memoria de VU1. 0: no es eso. */
int psp_vif_star(const u32 *h, const u32 *p, u32 qwc) {
#ifdef __psp__
    const u32 n = p[1] & 0x7FFF;
    if ((p[0] & 0xFF00FFFF) != 0x6C00C006 || qwc != n + 2 || (p[0] >> 16 & 0xFF) != n + 1 || p[5 + n * 4] != 0x17000000 ||
        h[17] != 0x6E02C004 || tpc != 0x1b6 || v_pending || cl != 1 || wl != 1 || mode || !g_native || g_rec_ok != 1 ||
        g_def_n || psp_gs_dumping || g_rec.on || psp_prof_on == 1 || nat_setup() != 1)
        return 0;
    int was = psp_part(T_VU1);
    top = tops; itop = itops;
    dbf ^= 1;
    tops = dbf ? base + ofst : base;
    psp_vu1_runs++;
    native_star((const float *)(h + 1), h[18], h[19], p + 1, 1);
    psp_part(was);
    return 1;
#else
    return 0;
#endif
}

/* Palabras para VIF1 desde un bloque DMA (que empieza alineado a 16 bytes, salvo con TTE). */
void psp_vif1_feed(const u32 *p, u32 nw) {
    const u32 *end = p + nw;
    u32 nunp = 0;
    if (v_pending && p < end) {   /* solo puede quedar algo a medias al empezar un bloque */
        u32 take = v_need - v_have;
        if (take > (u32)(end - p)) take = end - p;
        if (v_have + take <= sizeof v_stage / 4)
            memcpy(&v_stage[v_have], p, take * 4);
        v_have += take;
        p += take;
        if (v_have == v_need) {
            v_pending = 0;
            if (v_need <= sizeof v_stage / 4) exec_cmd(v_code, v_stage);
        }
    }
#define VIF_STATE() (md = mask & 0xFF, plain = cl == 1 && wl == 1 && mode == 0)
    u32 md;
    int plain;
    VIF_STATE();
    while (p < end) {
        u32 code = *p++;
        if (plain && (code & 0x8000)) {   /* vértices (TOPS): se anotan, ver UNPACK diferidos */
            u32 op = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, kind, nw2;
            if (op == 0x78 && md == 0x40) { kind = D_V3; nw2 = num * 3; }
            else if (op == 0x74 && md == 0x50) { kind = D_V2; nw2 = num * 2; }
            else if (op == 0x6E && (code & 0x4000)) { kind = D_C8; nw2 = num; }
            else goto other;
            u32 addr = (code + tops) & 0x3FF;
            if (!num || addr + num > 0x400 || (u32)(end - p) < nw2 || g_def_n >= DEFER_MAX) goto other;
            if (dbm_hit(addr, num)) vif_flush();
            VDefer *r = &g_def[g_def_n++];
            r->key = addr | num << 10 | kind << 20;
            r->src = p; r->z = row[2]; r->w = row[3];
            dbm_set(addr, num);
            p += nw2;
            nunp++;
            continue;
        }
    other:;
        if (code == 0x20000000 && p < end) { mask = *p++; md = mask & 0xFF; continue; }
        u32 cmd = (code >> 24) & 0x7F;
        if (cmd >= 0x60 && wl <= cl) {   /* miles por cuadro: sin pasar por cmd_words ni exec_cmd */
            static const unsigned char bits[16] = { 32, 16, 8, 0, 64, 32, 16, 0, 96, 48, 24, 0, 128, 64, 32, 16 };
            u32 num = (code >> 16) & 0xFF, nw2;
            if (!num) num = 256;
            nw2 = (num * bits[cmd & 15] + 31) >> 5;
            if (nw2 && (u32)(end - p) >= nw2) {
                u32 imm = code & 0xFFFF, addr = (imm & 0x3FF) + ((imm & 0x8000) ? tops : 0);
                nunp++;
                if (cl == wl && mode == 0 && (addr & 0x3FF) + num <= 0x400) {
                    addr &= 0x3FF;
                    if (g_def_n && dbm_hit(addr, num)) vif_flush();
                    psp_vu1_low = ~0u;
                    u32 *dst = &psp_vu1_data[addr * 4], *e = dst + num * 4;
                    if (cmd == 0x78 && (mask & 0xFF) == 0x40 && wl == 1) {          /* V3-32, w de ROW */
                        u32 w = row[3];
                        for (; dst < e; dst += 4, p += 3) { dst[0] = p[0]; dst[1] = p[1]; dst[2] = p[2]; dst[3] = w; }
                        continue;
                    }
                    if (cmd == 0x74 && (mask & 0xFF) == 0x50 && wl == 1) {          /* V2-32, z y w de ROW */
                        u32 z = row[2], w = row[3];
                        for (; dst < e; dst += 4, p += 2) { dst[0] = p[0]; dst[1] = p[1]; dst[2] = z; dst[3] = w; }
                        continue;
                    }
                    if (cmd == 0x6E && (imm & 0x4000)) {                             /* V4-8 sin signo */
                        for (; dst < e; dst += 4) {
                            u32 c = *p++;
                            dst[0] = c & 0xFF; dst[1] = (c >> 8) & 0xFF; dst[2] = (c >> 16) & 0xFF; dst[3] = c >> 24;
                        }
                        continue;
                    }
                    if (cmd == 0x6C) {                                               /* V4-32 */
                        for (; dst < e; dst += 4, p += 4) { dst[0] = p[0]; dst[1] = p[1]; dst[2] = p[2]; dst[3] = p[3]; }
                        continue;
                    }
                }
                g_unp[(cmd & 0x1F) | (mode ? 0x20 : 0) | (cl != wl ? 0x40 : 0)] += num;
                g_mask_seen = mask << 8 | (wl & 0xFF);
                do_unpack(code, p);
                p += nw2;
                continue;
            }
        }
        /* cambios de estado que van antes de cada UNPACK: también son miles por cuadro */
        if (code == 0) continue;
        if (cmd == 0x01) { cl = code & 0xFF; wl = (code >> 8) & 0xFF; if (!wl) wl = 256; if (!cl) cl = 256; VIF_STATE(); continue; }
        if (cmd == 0x20 && p < end) { mask = *p++; VIF_STATE(); continue; }
        if (cmd == 0x30 && end - p >= 4) { row[0] = p[0]; row[1] = p[1]; row[2] = p[2]; row[3] = p[3]; p += 4; continue; }
        g_vif_slow[cmd]++;
        if (!(cmd >= 0x60 || cmd <= 0x07 || cmd == 0x10 || cmd == 0x11 || cmd == 0x13 || cmd == 0x14 ||
              cmd == 0x15 || cmd == 0x17 || cmd == 0x20 || cmd == 0x30 || cmd == 0x31 || cmd == 0x4A ||
              cmd == 0x50 || cmd == 0x51)) {
            psp_vif_bad++;
            g_unp_calls += nunp; psp_unpacks += nunp;
            return;   /* código desconocido: se descarta el resto del bloque */
        }
        u32 need = cmd_words(code);
        if (need == 0) { exec_cmd(code, 0); VIF_STATE(); continue; }
        if ((u32)(end - p) >= need) {
            exec_cmd(code, p);
            VIF_STATE();
            p += need;
        } else {
            v_code = code; v_need = need; v_have = 0; v_pending = 1;
        }
    }
    g_unp_calls += nunp; psp_unpacks += nunp;
}

/* ------------------------------------------------------------------------------------------ */
/* Reemplazos de funciones del juego                                                            */
/* ------------------------------------------------------------------------------------------ */
void psp_dma_chain(u32 tadr, int tte);   /* gs_psp.c */

/* Original: manda por DMA (VIF1, con TTE) la cadena con el microcódigo, que está en 0x001D8730. */
void vu1_upload_microcode(void) {
    psp_dma_chain(0x001D8730, 1);
    psp_log("vu1: microcódigo cargado");
}

/* Original: manda BASE 0x80 y OFFSET 0x1C0 a VIF1 (doble buffer de la memoria de VU1). */
void vu1_init_double_buffer(void) {
    base = 0x80;
    ofst = 0x1C0;
    dbf = 0;
    tops = base;
}
