/* Corre el intérprete de VU1 (psp/src/vu1.c) en la PC con un volcado vu1mem_XXX.bin del port.
 *
 *   gcc -O1 -g -I psp/src -o vu1_host psp/tools/vu1_host.c -lm
 *   ./vu1_host vu1mem_1b2.bin [pc] [-t]
 *
 * Imprime cada XGKICK con sus primeros registros GIF (posiciones de los vértices). Con -t traza las instrucciones que
 * escriben VF y VI. Con -u compara los programas en C leyendo de la memoria de VU1 contra los mismos datos llegando por
 * UNPACK (partidos en tiras al azar, como los manda el juego), y el microcódigo contra UNPACK diferidos. Sirve para ver dónde el microcódigo da un resultado distinto del esperado sin abrir PPSSPP.
 * Con -i corre el intérprete y no el recompilado (junto a -a imprime todos los vértices).
 * Código propio del port. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

unsigned int psp_vu1_data[0x1000];
int psp_gs_dumping;
char g_dir[256];
static int g_kicks;

void psp_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
}
void psp_dump_file(const char *n, const void *a, unsigned k, const void *b, unsigned m) {}
void psp_dma_chain(unsigned int tadr, int tte) {}
unsigned int psp_prof[8];
static int g_nat_print;
void psp_gs_reg(unsigned int reg, unsigned long long v) {   /* salida de vu1_native.inc (modo -n) */
    if (!g_nat_print)
        return;
    if (reg == 0x04)
        printf("   nat xyz: x %.2f y %.2f z %llu\n", (v & 0xFFFF) / 16.0, ((v >> 16) & 0xFFFF) / 16.0, (v >> 32) & 0xFFFFFF);
    else if (reg == 0x00)
        printf("   nat prim %llx\n", v);
}
unsigned int sceKernelGetSystemTimeLow(void) { return 0; }
#include "../src/gs_fast.h"
unsigned int psp_nverts(void) { return 0; }
int psp_part_(int k) { return k; }
static Vtx batch_mem[BATCH_MAX];
static unsigned short idx_mem[IDX_MAX];
Vtx *g_batch = batch_mem;
unsigned short *g_idx = idx_mem;
int g_batch_n, g_idx_n, psp_prof_on;
static int g_ge_done;
static int fx_begin(GsFx *fx, int nv, int ni) {   /* escala 1: coordenadas crudas del GS en píxeles */
    if (g_batch_n + nv > BATCH_MAX || g_idx_n + ni > IDX_MAX) return 0;
    *fx = (GsFx){ .ax = 1, .ay = 1, .zk = 1, .us = 1, .vs = 1, .us3 = 1, .vs3 = 1, .gen = 1 };
    return 1;
}
static int g_ge_2d;   /* lo pendiente ya está en pantalla */
static void ge_project(void);
int psp_fx_begin(GsFx *fx, int nv, int ni, int n) { ge_project(); g_ge_2d = 1; return fx_begin(fx, nv, ni); }
/* Modo 3D: aquí se hace lo que haría el GE (dividir por W), para comparar con el microcódigo en píxeles del GS. */
int g_rt;
static float g_ge_a, g_ge_b;
static void ge_project(void) {
    for (; g_ge_done < g_batch_n; g_ge_done++) {
        Vtx *v = &g_batch[g_ge_done];
        if (g_ge_2d) continue;
        float w = v->z;
        v->x = SCR_HW + SCR_HW * v->x / w;
        v->y = SCR_HH - SCR_HH * v->y / w;
        v->z = g_ge_a + g_ge_b / w;
    }
}
int psp_fx_begin3(GsFx *fx, int nv, int ni, int n, float a, float b) {
    ge_project();
    g_ge_a = a; g_ge_b = b; g_ge_2d = 0;
    return fx_begin(fx, nv, ni);
}

static unsigned g_gif_hash;
static int g_quiet, g_all;
void psp_gif_run(const unsigned int *p, unsigned int qw, int stop) {
    for (unsigned k = 0; k < qw * 4 && k < 4096; k++)   /* huella de lo que sale (modo -c) */
        g_gif_hash = g_gif_hash * 31 + p[k];
    if (g_quiet || (g_kicks++ >= 6 && !g_all))
        return;
    for (int t = 0; t < 8; t++) {
        unsigned long long tag = p[0] | (unsigned long long)p[1] << 32;
        unsigned long long regs = p[2] | (unsigned long long)p[3] << 32;
        unsigned nloop = tag & 0x7FFF, flg = (tag >> 58) & 3, nreg = (tag >> 60) & 0xF, eop = (tag >> 15) & 1;
        if (!nreg)
            nreg = 16;
        printf("XGKICK #%d tag %d: nloop %u flg %u nreg %u pre %llu prim %03llx regs %016llx eop %u\n", g_kicks, t, nloop,
               flg, nreg, (tag >> 46) & 1, (tag >> 47) & 0x7FF, regs, eop);
        const unsigned int *q = p + 4;
        if (flg == 0) {
            for (unsigned i = 0; i < nloop; i++)
                for (unsigned r = 0; r < nreg; r++, q += 4) {
                    unsigned d = (regs >> (r * 4)) & 0xF;
                    if (i < 3 || (d == 0xE && i < 8) || (g_all && (d <= 2 || d == 4 || d == 5))) {
                        printf("   [%u] reg %x: %08x %08x %08x %08x", i, d, q[0], q[1], q[2], q[3]);
                        if (d == 4 || d == 5)
                            printf("  -> x %.2f y %.2f z %u", (q[0] & 0xFFFF) / 16.0, (q[1] & 0xFFFF) / 16.0, q[2]);
                        putchar('\n');
                    }
                }
        } else if (flg == 1) {
            q += ((nloop * nreg + 1) / 2) * 4;
        } else {
            q += nloop * 4;
        }
        p = q;
        if (eop)
            break;
    }
}

#define VU1_TRACE
static int g_trace, g_compare;
static void vu1_trace(unsigned pc, unsigned lo, unsigned up);
#include "../src/vu1.c"

/* Antes de cada instrucción: muestra qué registros cambió la anterior. */
static void vu1_trace(unsigned pc, unsigned lo, unsigned up) {
    static V4 pvf[32];
    static unsigned short pvi[16];
    static unsigned ppc = ~0u, lines;
    if (!g_trace || lines > 400)
        return;
    if (ppc != ~0u) {
        for (int r = 1; r < 32; r++)
            if (memcmp(&pvf[r], &vf[r], 16))
                printf("        vf%-2d = %g %g %g %g\n", r, vf[r].f[0], vf[r].f[1], vf[r].f[2], vf[r].f[3]), lines++;
        for (int r = 1; r < 16; r++)
            if (pvi[r] != vi[r])
                printf("        vi%-2d = %d\n", r, (short)vi[r]), lines++;
    }
    printf("%03x  %08x %08x  Q %g\n", pc, up, lo, reg_q);
    lines++;
    memcpy(pvf, vf, sizeof vf);
    memcpy(pvi, vi, sizeof vi);
    ppc = pc;
}

/* -u: arma los códigos VIF que dejarían en la memoria los vértices del volcado. */
static unsigned pkt[0x8000];
static u32 pkt_n;
static void put(u32 v) { pkt[pkt_n++] = v; }
static void put_block(u32 addr, u32 n, int kind) {   /* addr relativa a TOPS */
    const u32 *d = &psp_vu1_data[(top + addr) * 4];
    static const u32 cmd[3] = { 0x7800, 0x7400, 0x6E00 };
    if (kind < 2) { put(0x20000000); put(kind ? 0x50505050 : 0x40404040); }
    put(cmd[kind] << 16 | n << 16 | 0xC000 | addr);
    for (u32 i = 0; i < n; i++, d += 4) {
        if (kind == 2) put((d[0] & 255) | (d[1] & 255) << 8 | (d[2] & 255) << 16 | d[3] << 24);
        else for (int j = 0; j < 3 - kind; j++) put(d[j]);
    }
}
static int build_packet(unsigned pc, int seed) {
    static const signed char kinds[][4] = { { 0, 1, 2, 3 }, { 0, 0, 1, 3 }, { 0, 0, 3, 3 } };
    const signed char *kd = pc == 0x167 ? kinds[2] : pc == 0x080 || pc == 0x108 ? kinds[1] : kinds[0];
    int nb = kd[2] == 3 ? 2 : 3;
    const u32 *h = &psp_vu1_data[top * 4];
    u32 lots = h[0] & 0xFFFF, a = 1 + (h[1] & 0xFFFF);
    srand(seed);
    pkt_n = 0;
    put(0x01000101);
    put(0x30000000); put(0); put(0); put(0x3F800000); put(0x3F800000);
    static u32 clean[0x1000];
    memcpy(clean, psp_vu1_data, sizeof clean);
    for (u32 l = 0; l < (lots ? lots : 1); l++) {
        u32 n = psp_vu1_data[(top + a) * 4] & 0x7FFF;
        if (!n || top + a + 1 + n * nb > 0x400) return 0;
        for (u32 k = 0; k < n;) {
            u32 m = seed == 1 ? n : 3 + rand() % 16;
            if (m > n - k) m = n - k;
            for (int b = 0; b < nb; b++) {
                put_block(a + 1 + b * n + k, m, kd[b]);
                if (seed == 5 && rand() % 4 == 0) put_block(a + 1 + b * n + k, m, kd[b]);   /* repetido: choca */
                memset(&clean[(top + a + 1 + b * n + k) * 4], 0x55, m * 16);
            }
            k += m;
        }
        a += 1 + n * nb;
    }
    put(0x14000000 | pc);
    memcpy(psp_vu1_data, clean, sizeof clean);   /* los vértices solo están en el paquete */
    return 1;
}
static int test_unpack(unsigned pc) {
    static u32 mem0[0x1000];
    static V4 vf0[32];
    static u16 vi0[16];
    static Vtx b0[BATCH_MAX];
    static unsigned short i0[IDX_MAX];
    int bn = 0, in = 0, bad = 0;
    u32 t0 = top;
    memcpy(mem0, psp_vu1_data, sizeof mem0); memcpy(vf0, vf, sizeof vf); memcpy(vi0, vi, sizeof vi);
    g_quiet = 1;
    for (int nat = 1; nat >= 0; nat--) {
        unsigned h0 = 0;
        for (int seed = 0; seed <= 5; seed++) {
            memcpy(psp_vu1_data, mem0, sizeof mem0); memcpy(vf, vf0, sizeof vf); memcpy(vi, vi0, sizeof vi);
            acc = (V4){0}; reg_q = reg_p = 0; q_busy = p_busy = 0; mac = clip = 0; cyc = 0;
            memset(mac_hist, 0, sizeof mac_hist); memset(clip_hist, 0, sizeof clip_hist);
            g_batch_n = g_idx_n = g_ge_done = 0; g_gif_hash = 0; g_native = nat; g_def_direct = g_def_copied = 0;
            memset(batch_mem, 0, sizeof batch_mem);
            top = tops = t0;
            if (!seed) vu1_run(pc);
            else {
                if (!build_packet(pc, seed)) { printf("-u: sin lotes\n"); return 0; }
                psp_vif1_feed(pkt, pkt_n);
            }
            if (!seed) { bn = g_batch_n; in = g_idx_n; h0 = g_gif_hash; memcpy(b0, batch_mem, sizeof b0); memcpy(i0, idx_mem, sizeof i0); }
            else if (bn != g_batch_n || in != g_idx_n || h0 != g_gif_hash || memcmp(b0, batch_mem, bn * sizeof(Vtx)) ||
                     memcmp(i0, idx_mem, in * 2)) { printf("-u: DISTINTO nativo %d semilla %d\n", nat, seed); bad = 1; }
            if (seed == 2) printf("-u: nativo %d, vértices %d índices %d, gif %08x, directos %u copiados %u\n", nat, g_batch_n, g_idx_n, g_gif_hash, g_def_direct, g_def_copied);
        }
    }
    printf("-u: %s\n", bad ? "MAL" : "BIEN");
    return bad;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "uso: vu1_host vu1mem_XXX.bin [pc]\n");
        return 1;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 1;
    static unsigned int extra[2 + 128 + 8 + 1 + 0x1000];
    fread(psp_vu1_data, 1, 0x4000, f);
    size_t n = fread(extra, 1, sizeof extra, f);
    fclose(f);
    top = extra[0];
    itop = extra[1];
    if (n >= sizeof extra) {
        memcpy(vf, &extra[2], sizeof vf);
        vf[0].f[0] = vf[0].f[1] = vf[0].f[2] = 0, vf[0].f[3] = 1;   /* volcados viejos tenían vf0 en cero */
        memcpy(vi, &extra[130], sizeof vi);
        memcpy(&reg_i, &extra[138], 4);
        memcpy(g_micro, &extra[139], sizeof g_micro);
    }
    unsigned pc = 0, unp = 0;
    const char *u = strrchr(argv[1], '_');
    if (u)
        pc = strtoul(u + 1, 0, 16);
    for (int a = 2; a < argc; a++) {
        if (!strcmp(argv[a], "-t"))
            g_trace = 1;
        else if (!strcmp(argv[a], "-n"))
            g_nat_print = 1;
        else if (!strcmp(argv[a], "-i"))
            g_rec_ok = 0;   /* intérprete, aunque esté el recompilado */
        else if (!strcmp(argv[a], "-a"))
            g_all = 1;
        else if (!strcmp(argv[a], "-c"))
            g_compare = 1;
        else if (!strcmp(argv[a], "-u"))
            unp = 1;
        else
            pc = strtoul(argv[a], 0, 16);
    }
    if (unp) return test_unpack(pc);
    g_native = g_nat_print;   /* -n: corre el programa en C en vez del microcódigo (si lo hay) */
    printf("pc %x top %x itop %x vi1..6 %d %d %d %d %d %d\n", pc, top, itop, vi[1], vi[2], vi[3], vi[4], vi[5], vi[6]);
#ifdef VU1_REC
    if (g_compare) {   /* -c: recompilado contra intérprete desde el mismo estado */
        static unsigned mem0[0x1000];
        static V4 vf0[32];
        static unsigned short vi0[16];
        memcpy(mem0, psp_vu1_data, sizeof mem0); memcpy(vf0, vf, sizeof vf); memcpy(vi0, vi, sizeof vi);
        g_quiet = 1;
        g_rec_ok = 1; g_gif_hash = 0; cyc = 0; psp_vu1_instr = 0;
        vu1_run(pc);
        unsigned h1 = g_gif_hash, n1 = psp_vu1_instr;
        static unsigned mem1[0x1000];
        static V4 vf1[32];
        static unsigned short vi1[16];
        memcpy(mem1, psp_vu1_data, sizeof mem1); memcpy(vf1, vf, sizeof vf); memcpy(vi1, vi, sizeof vi);
        memcpy(psp_vu1_data, mem0, sizeof mem0); memcpy(vf, vf0, sizeof vf); memcpy(vi, vi0, sizeof vi);
        acc = (V4){0}; reg_q = reg_p = 0; q_busy = p_busy = 0; mac = clip = 0;
        memset(mac_hist, 0, sizeof mac_hist); memset(clip_hist, 0, sizeof clip_hist);
        g_rec_ok = 0; g_gif_hash = 0; cyc = 0; psp_vu1_instr = 0;
        vu1_run(pc);
        int bad = 0;
        if (memcmp(mem1, psp_vu1_data, sizeof mem1)) { printf("DISTINTA memoria\n"); bad = 1; }
        for (int r = 0; r < 32; r++)
            if (memcmp(&vf1[r], &vf[r], 16)) { printf("DISTINTO vf%d\n", r); bad = 1; }
        for (int r = 0; r < 16; r++)
            if (vi1[r] != vi[r]) { printf("DISTINTO vi%d %d %d\n", r, vi1[r], vi[r]); bad = 1; }
        printf("gif %08x %08x, instrucciones %u %u -> %s\n", h1, g_gif_hash, n1, psp_vu1_instr,
               !bad && h1 == g_gif_hash ? "IGUAL" : "DISTINTO");
        return 0;
    }
#endif
    vu1_run(pc);
    printf("instrucciones %u, xgkick %u\n", psp_vu1_instr, psp_vu1_kicks);
    ge_project();
    for (int i = 0; i + 2 < g_idx_n; i += 3) {   /* triángulos del programa en C (modo -n) */
        printf("tri");
        for (int k = 0; k < 3; k++) {
            const Vtx *v = &g_batch[g_idx[i + k]];
            printf(" %.3f %.3f %.0f %g %g %u", v->x, v->y, v->z, v->u, v->v, v->color & 0xFFFFFF);
        }
        putchar('\n');
    }
    return 0;
}
