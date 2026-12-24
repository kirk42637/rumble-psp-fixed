/* Prueba en PC del sonido: corre el AUDIO.IRX del disco con un intérprete MIPS I sobre psp/src/snd_irx.c y snd_spu.c,
 * hace de EE (cola de trabajos y comandos) y guarda lo que suena en WAV.
 *
 *   gcc -O2 -DSND_HOST -I psp/src psp/tools/snd_host.c psp/src/snd_irx.c psp/src/snd_spu.c \
 *       psp/src/snd_me.c psp/src/snd_me_core.c -o snd_host -lm
 *   ./snd_host disc.iso ARCHIVO.TRK salida.wav segundos [guion]
 *
 *   ./snd_host disc.iso sonido.rec salida.wav segundos   repite una grabación del port (SND_DUMP=1, ver snd_psp.c)
 *
 * Para buscar fallos del módulo con una grabación: SND_ESTIRA=2 (juego el doble de lento), SND_PRESION=30 (roba voces antes
 * de tiempo, como con las 48 ocupadas), SND_BAJAS=1 (anota los accesos a direcciones bajas y sigue, como el IOP) y
 * SND_ATRAPA=1 (los trata como la caja negra de la PSP). Con -DSND_ORIGINAL el módulo va sin arreglos.
 *
 * SND_PISTA=N cambia el ajuste de reverberación de la grabación por el de la pista N (0 a 15) y SND_ZONA=N el de la zona
 * (0 aire libre, 1 a 3 túneles y cañones); SND_REG=1 lista qué registros del SPU2 escribió el módulo y con qué valores.
 *
 * Guion (cadena): m música, v locución, b carga los bancos, sN efecto 2D N, eN efecto 3D N que pasa de izquierda a
 * derecha, uN efecto de menú N, r modo carrera, c motor de un auto acelerando, wN espera N ms, l lista los bancos. */
#include "snd_irx.h"
#include "snd_spu.h"
#include "snd_me.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;

unsigned char *snd_arena;
#define ARENA 0x2000000u
#define IMAGE (SND_BASE + 0x00020000u)
#define POOL (SND_BASE + 0x00100000u)
#define EEBUF (SND_BASE + 0x00300000u)
#define HEAP (SND_BASE + 0x00400000u)
#define STACK (SND_BASE + 0x00FFF000u)
#define END_PC 0xFFFFFFF0u
#define M32(a) (*(u32 *)SND_P(a))
#define M16(a) (*(u16 *)SND_P(a))
#define M8(a) (*(u8 *)SND_P(a))

void psp_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
}

/* ---- Intérprete ---- */
static u32 g_sp = STACK, g_now_us;
static volatile int g_asleep;
static unsigned long long g_insn;
static int g_load_delay;   /* lecturas en la ranura de carga: el R3000 vería el valor viejo y la PSP el nuevo */

unsigned long long snd_usec(void) { return g_now_us; }
int snd_self(void) { return 1; }
void snd_sleep(void) { g_asleep = 1; }
void snd_flush_code(void) {}
void snd_patch_import(unsigned int stub, int id) {
    M32(stub) = 0x03E00008;
    M32(stub + 4) = 0xFC000000 | id;   /* instrucción inventada: atender la función importada */
}

/* Acceso fuera de la memoria: dice dónde y quién llamó. Con SND_BAJAS=1 sigue, como en el IOP, donde la dirección 0 es
 * RAM normal; así salen todos los sitios en una sola corrida. */
static int bad(u32 ea, u32 pc, const u32 *r) {
    static u32 seen[32];
    int i = 0;
    while (i < 32 && seen[i] && seen[i] != pc)
        i++;
    if (i < 32 && !seen[i]) {
        seen[i] = pc;
        printf("acceso malo %08x en %05x, ra %05x, llamadores:", ea, pc - IMAGE, r[31] - IMAGE);
        for (u32 a = r[29], k = 0; k < 40; k++, a += 4)
            if (M32(a) > IMAGE && M32(a) < IMAGE + 0xEF40)
                printf(" %05x", M32(a) - IMAGE);
        printf(" (%.1f s, %d voces)\n", (g_now_us - 1000000) / 1e6, spu_active());
    }
    if (getenv("SND_BAJAS"))
        return ea < 0x1000;
    if (snd_trap_on && getenv("SND_ATRAPA")) {   /* como la caja negra de la PSP */
        snd_irx_fault(pc, r[31], ea, r[2], SND_P(r[29]), 48);
        g_sp = STACK;
        longjmp(snd_trap_buf, 1);
    }
    return 0;
}

/* Registro de llamadas a libsd: tipo (1 parámetro, 2 máscara, 3 dirección, 4 atributo), registro, núcleo y valor. */
static void reg_call(int id, const u32 *a) {
    static struct { u32 key, v, n, t0, t1; } h[4096];
    static u32 nh;
    if (!a) {
        for (u32 i = 0; i < nh; i++)
            printf("registro %u:%02x núcleo %u valor %08x: %u veces, de %.2f a %.2f s\n", h[i].key >> 9, h[i].key >> 1 & 255,
                   h[i].key & 1, h[i].v, h[i].n, (h[i].t0 - 1000000) / 1e6, (h[i].t1 - 1000000) / 1e6);
        return;
    }
    u32 n = id == IMP_BATCH ? a[2] : 1;
    for (u32 k = 0; k < n; k++) {
        u32 kind = 0, e = a[0], v = a[1];
        switch (id) {
        case IMP_SETPARAM: kind = 1; break;
        case IMP_SETSWITCH: kind = 2; break;
        case IMP_SETADDR: kind = 3; break;
        case IMP_COREATTR: kind = 4; e <<= 8; e |= e >> 8 & 1; break;
        case IMP_BATCH: kind = M32(a[0] + k * 8) & 7; e = M32(a[0] + k * 8) >> 16; v = M32(a[0] + k * 8 + 4); break;
        case IMP_REVERB:
            printf("reverberación: %.2f s, núcleo %u, modo %u, retardo %u, realimentación %u\n", (g_now_us - 1000000) / 1e6, a[0],
                   M32(a[1] + 4), M32(a[1] + 12), M32(a[1] + 16));
            return;
        default: return;
        }
        u32 r = e >> 8 & 255, i = 0, key = kind << 9 | r << 1 | (e & 1);
        if ((kind == 1 && r < 8) || (kind == 2 && r >= 0x15 && r <= 0x17) || (kind == 3 && r >= 0x20))
            v = 0;      /* de cada voz: solo cuántas veces */
        while (i < nh && (h[i].key != key || h[i].v != v))
            i++;
        if (i == 4096)
            return;
        if (i == nh) {
            h[nh].key = key;
            h[nh].v = v;
            h[nh++].t0 = g_now_us;
        }
        h[i].n++;
        h[i].t1 = g_now_us;
    }
}

static u32 run(u32 fn, u32 a0, u32 a1, int sleeps) {
    u32 r[32] = { 0 }, hi = 0, lo = 0, pc = fn, npc = fn + 4, save = g_sp;
    int ld = 0;
    r[29] = g_sp -= 0x100;
    r[31] = END_PC;
    r[4] = a0;
    r[5] = a1;
    for (;;) {
        if (pc == END_PC)
            break;
        if (pc < IMAGE || pc >= IMAGE + SND_IRX_MEM) {
            printf("PC fuera del módulo: %08x\n", pc);
            exit(1);
        }
        u32 i = M32(pc), s = i >> 21 & 31, t = i >> 16 & 31, d = i >> 11 & 31, sh = i >> 6 & 31;
        int im = (short)i;
        u32 next = npc + 4, ea = r[s] + im, op = i >> 26;
        g_insn++;
        if (ld && (s == (u32)ld || (t == (u32)ld && (op == 0 || op == 4 || op == 5 || op >= 0x28))) && op != 2 && op != 3 && op != 15 && op != 0x3F)
            if (g_load_delay++ < 5)
                printf("ranura de carga en %05x\n", pc - IMAGE);
        ld = 0;
#define MEMCHK(al) if (ea < SND_BASE || ea >= SND_BASE + ARENA - 4 || (ea & ((al) - 1))) { if (!bad(ea, pc, r)) exit(1); ea = SND_BASE; }
        switch (op) {
        case 0:
            switch (i & 63) {
            case 0: r[d] = r[t] << sh; break;
            case 2: r[d] = r[t] >> sh; break;
            case 3: r[d] = (int)r[t] >> sh; break;
            case 4: r[d] = r[t] << (r[s] & 31); break;
            case 6: r[d] = r[t] >> (r[s] & 31); break;
            case 7: r[d] = (int)r[t] >> (r[s] & 31); break;
            case 8: next = r[s]; break;
            case 9: next = r[s]; r[d] = pc + 8; break;
            case 10: if (!r[t]) r[d] = r[s]; break;   /* movz: solo la usan los arreglos */
            case 13: printf("break en %05x\n", pc - IMAGE); exit(1);
            case 16: r[d] = hi; break;
            case 17: hi = r[s]; break;
            case 18: r[d] = lo; break;
            case 19: lo = r[s]; break;
            case 24: { long long v = (long long)(int)r[s] * (int)r[t]; lo = v; hi = v >> 32; break; }
            case 25: { unsigned long long v = (unsigned long long)r[s] * r[t]; lo = v; hi = v >> 32; break; }
            case 26: if (r[t] && !(r[t] == ~0u && r[s] == 0x80000000)) { lo = (int)r[s] / (int)r[t]; hi = (int)r[s] % (int)r[t]; } break;
            case 27: if (r[t]) { lo = r[s] / r[t]; hi = r[s] % r[t]; } break;
            case 32: case 33: r[d] = r[s] + r[t]; break;
            case 34: case 35: r[d] = r[s] - r[t]; break;
            case 36: r[d] = r[s] & r[t]; break;
            case 37: r[d] = r[s] | r[t]; break;
            case 38: r[d] = r[s] ^ r[t]; break;
            case 39: r[d] = ~(r[s] | r[t]); break;
            case 42: r[d] = (int)r[s] < (int)r[t]; break;
            case 43: r[d] = r[s] < r[t]; break;
            default: printf("instrucción %08x en %05x\n", i, pc - IMAGE); exit(1);
            }
            break;
        case 1: {
            int take = t & 1 ? (int)r[s] >= 0 : (int)r[s] < 0;
            if (t & 16) r[31] = pc + 8;
            if (take) next = npc + (im << 2);
            break;
        }
        case 3: r[31] = pc + 8; /* sigue */
        case 2: next = (npc & 0xF0000000) | (i & 0x3FFFFFF) << 2; break;
        case 4: if (r[s] == r[t]) next = npc + (im << 2); break;
        case 5: if (r[s] != r[t]) next = npc + (im << 2); break;
        case 6: if ((int)r[s] <= 0) next = npc + (im << 2); break;
        case 7: if ((int)r[s] > 0) next = npc + (im << 2); break;
        case 8: case 9: r[t] = r[s] + im; break;
        case 10: r[t] = (int)r[s] < im; break;
        case 11: r[t] = r[s] < (u32)im; break;
        case 12: r[t] = r[s] & (u16)i; break;
        case 13: r[t] = r[s] | (u16)i; break;
        case 14: r[t] = r[s] ^ (u16)i; break;
        case 15: r[t] = i << 16; break;
        case 32: MEMCHK(1); r[t] = (int)(signed char)M8(ea); ld = t; break;
        case 33: MEMCHK(2); r[t] = (int)(short)M16(ea); ld = t; break;
        case 35: MEMCHK(4); r[t] = M32(ea); ld = t; break;
        case 36: MEMCHK(1); r[t] = M8(ea); ld = t; break;
        case 37: MEMCHK(2); r[t] = M16(ea); ld = t; break;
        case 40: MEMCHK(1); M8(ea) = r[t]; break;
        case 41: MEMCHK(2); M16(ea) = r[t]; break;
        case 43: MEMCHK(4); M32(ea) = r[t]; break;
        case 0x3F: {
            u32 a[6] = { r[4], r[5], r[6], r[7], M32(r[29] + 16), M32(r[29] + 20) };
            u32 old = g_sp;
            g_sp = r[29] - 0x40;
            if (getenv("SND_REG"))
                reg_call(i & 0xFFFF, a);
            r[2] = snd_import(i & 0xFFFF, a);
            if (getenv("SND_TRACE") && (i & 0xFFFF) >= IMP_SETPARAM)
                printf("[%u us] sd %d: %x %x %x %x %x -> %x (desde %05x)\n", g_now_us, i & 0xFFFF, a[0], a[1], a[2], a[3], a[4], r[2], r[31] - IMAGE);
            g_sp = old;
            if (g_asleep) {
                if (!sleeps) { printf("SleepThread fuera de lugar\n"); exit(1); }
                g_asleep = 0;
                g_sp = save;
                return 0;
            }
            break;
        }
        default: printf("instrucción %08x en %05x\n", i, pc - IMAGE); exit(1);
        }
        r[0] = 0;
        pc = npc;
        npc = next;
    }
    g_sp = save;
    return r[2];
}
unsigned int snd_call(unsigned int fn, unsigned int a0, unsigned int a1) { return run(fn, a0, a1, 0); }
void snd_run(unsigned int fn) { run(fn, 0, 0, 1); }

/* ---- El lado del EE ---- */
static u32 g_heap = HEAP;
static u32 ee_alloc(u32 n) { u32 a = (g_heap + 63) & ~63u; g_heap = a + n; if (g_heap > HEAP + 0xB00000) exit(printf("sin memoria\n")); return a; }

static u32 q_pkt, q_ack, q_back, iop_base, iop_size;
static int music_n, music_w, vagb_n, vagb_w, voz_n, voz_w, q_slot, g_done5, g_accepted;
static int k_type[10];
static int g_stats[16];

/* Como audio_iop_sif_handler: la respuesta del cuadro queda guardada y se confirma en poll(). */
static u32 g_reply;
static int g_replay;
void snd_ee_packet(unsigned int pkt) {
    if (g_replay) {   /* se confirma como el juego: el tipo 6 al momento y la respuesta del cuadro antes del siguiente */
        if (M8(pkt + 0x1C) == 2) {
            memcpy(SND_P(q_ack), SND_P(pkt), 0x40);
            M8(q_ack + 0x1C) = 3;
            if (M8(pkt + 0x1D) == 6) snd_irx_send(q_ack);
            else {
                u32 b = M32(pkt + 0x20);
                g_done5++;
                for (u32 i = 0, n = M32(b); i < n; i++) g_stats[M8(b + 0x40 + i * 0x40) & 15]++;
                g_reply = 1;
            }
        }
        return;
    }
    u32 slot = M8(pkt + 0x1E), kind = M8(pkt + 0x1D);
    if (M8(pkt + 0x1C) == 3) { g_accepted++; M8(q_pkt + slot * 0x40 + 0x1C) = 0; return; }
    if (kind != 5) { printf("  aviso del IOP tipo %u arg %u\n", kind, M8(pkt + 0x1F)); exit(1); }
    if (g_reply) { printf("respuesta pisada\n"); exit(1); }
    memcpy(SND_P(q_ack), SND_P(pkt), 0x40);
    g_reply = M32(pkt + 0x20);
}

static void poll(void) {
    u32 b = g_reply;
    if (!b) { printf("sin respuesta del cuadro\n"); exit(1); }
    g_done5++;
    for (u32 i = 0, n = M32(b); i < n; i++) {
        u32 op = M8(b + 0x40 + i * 0x40);
        g_stats[op & 15]++;
        if (op == 6 && music_n) music_n--;
        if (op == 7) music_n = music_w = 0;
        if (op == 8 && vagb_n) vagb_n--;
        if (op == 12 && voz_n) voz_n--;
        if (op == 13) voz_n = voz_w = 0;
    }
    g_reply = 0;
    M8(q_ack + 0x1C) = 3;
    snd_irx_send(q_ack);
}

static void submit(int kind, u32 src, u32 size, int sub) {
    u32 p = q_pkt + q_slot * 0x40, dst = 0, al = (size + 63) & ~63u;
    if (size)
        switch (k_type[kind]) {
        case 4: dst = iop_base + iop_size - 0x66000 + voz_w * 0x6000; voz_w = (voz_w + 1) % 3; voz_n++; break;
        case 3: dst = iop_base + iop_size - 0x54000 + vagb_w * 0x6000; vagb_w = (vagb_w + 1) % 4; vagb_n++; break;
        case 2: dst = iop_base + iop_size - 0x3C000 + music_w * 0x6000; music_w = (music_w + 1) % 10; music_n++; break;
        case 1: q_back += al; dst = iop_base + iop_size - 0x66000 - q_back; break;
        default: dst = iop_base;
        }
    memset(SND_P(p), 0, 0x40);
    M32(p + 0x10) = src; M32(p + 0x14) = size; M8(p + 0x1C) = 2; M8(p + 0x1D) = kind; M8(p + 0x1E) = q_slot;
    M8(p + 0x1F) = sub; M32(p + 0x20) = dst;
    q_slot = (q_slot + 1) & 7;
    if (size)
        memcpy(SND_P(dst), SND_P(src), al);
    int before = g_accepted;
    snd_irx_send(p);
    if (g_accepted == before && g_done5)
        printf("  trabajo tipo %d sin aceptar\n", kind);
}

static u32 cmdbuf;
static u8 g_vols[16] = { 0, 1, 0, 0x4B, 0, 0x38, 0, 0x40, 0x4B, 0, 0x40 };
static u32 cmd(int op) {
    u32 n = M32(cmdbuf)++, c = cmdbuf + 0x40 + n * 0x40;
    memset(SND_P(c), 0, 0x40);
    M8(c) = op;
    return c;
}
static void flush(void) {
    static int first = 1;
    if (!first) poll();
    memcpy(SND_P(cmdbuf + 4), g_vols, 16);
    submit(5, cmdbuf, 0xCC0, 0);
    if (first) poll();   /* audio_init envía antes de leer la respuesta del arranque */
    first = 0;
    memset(SND_P(cmdbuf), 0, 0xCC0);
}

/* ---- Disco ---- */
static FILE *iso;
static u32 le(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static u8 *iso_file(const char *want, u32 *size) {
    u8 pvd[2048];
    fseek(iso, 16 * 2048, SEEK_SET);
    fread(pvd, 1, 2048, iso);
    u32 lsn = le(pvd + 158), len = le(pvd + 166);
    char path[200];
    strcpy(path, want);
    for (char *t = strtok(path, "/"); t; t = strtok(0, "/")) {
        u8 *d = malloc(len);
        fseek(iso, (long)lsn * 2048, SEEK_SET);
        fread(d, 1, len, iso);
        int ok = 0;
        for (u32 i = 0; i < len && !ok;) {
            if (!d[i]) { i = (i / 2048 + 1) * 2048; continue; }
            int n = d[i + 32];
            if ((int)strlen(t) <= n && !strncmp((char *)d + i + 33, t, strlen(t)) && (d[i + 33 + strlen(t)] == ';' || (int)strlen(t) == n)) {
                lsn = le(d + i + 2); len = le(d + i + 10); ok = 1;
            }
            i += d[i];
        }
        free(d);
        if (!ok) exit(printf("no está %s\n", want));
    }
    u8 *b = malloc(len + 65536);
    memset(b + len, 0, 65536);
    fseek(iso, (long)lsn * 2048, SEEK_SET);
    *size = fread(b, 1, len, iso);
    return b;
}

/* Compresión de los recursos: etiquetas de 2 bytes en big endian con copias, repeticiones y literales. */
static void unpack(const u8 *s, u8 *d, u32 n) {
    u8 *end = d + n;
    while (d < end) {
        u32 t = s[0] << 8 | s[1], k = t >> 12 & 7, c;
        s += 2;
        if ((t & 0x8800) == 0x8800) {
            if (!k)
                for (c = t & 0x7FF; c; c--) *d++ = *s++;
            else {
                u8 v = d[-(int)(k | (t >> 5 & 0x38))];
                for (c = (t & 0xFF) + 3; c; c--) *d++ = v;
            }
        } else {
            const u8 *m = d - (t & 0xFFF);
            c = k + 3;
            if (k == 7) c += *s++;
            if (t & 0x8000)
                for (m += 2; c; c--) *d++ = *m--;
            else
                for (; c; c--) *d++ = *m++;
        }
    }
}

typedef struct { u32 tag, id, node, size; } Res;
static Res res[64];
static int nres, nmus, nvoz;
static u32 mus[256], voz[256];
#define TAG(a, b, c, d) ((u32)(a) << 24 | (b) << 16 | (c) << 8 | (d))

static void scan(const u8 *b, u32 size) {
    Res *cur = 0;
    u32 got = 0;
    for (u32 blk = 0; blk + 0x6000 <= size; blk += 0x6000)
        for (u32 c = 0; c < 0x6000;) {
            const u8 *p = b + blk + c;
            u32 tag = le(p), n = le(p + 4);
            if (tag == TAG('F', 'I', 'L', 'L') || !n || n > 0x6000 - c) break;
            if ((tag == TAG('V', 'A', 'G', 'M') && nmus < 60) || (tag == TAG('V', 'A', 'G', 'B') && nvoz < 40)) {
                u32 a = ee_alloc(n);
                memcpy(SND_P(a), p, n);
                if (tag == TAG('V', 'A', 'G', 'M')) mus[nmus++] = a; else voz[nvoz++] = a;
            } else if (tag == TAG('S', 'H', 'O', 'C')) {
                u32 sub = le(p + 16);
                if (sub == TAG('S', 'H', 'D', 'R')) {
                    u32 t = le(p + 0x18), sz = le(p + 0x20);
                    cur = 0;
                    if ((t >> 24) == 'C' && nres < 64 && (t == TAG('C', 's', 'h', 'd') || t == TAG('C', 'v', 'k', 'h') || t == TAG('C', 'v', 'k', 'b') || t == TAG('C', 'e', 'n', 'g'))) {
                        cur = &res[nres++];
                        cur->tag = t; cur->id = le(p + 0x1C); cur->size = sz;
                        cur->node = ee_alloc(sz + 0x100);
                        M32(cur->node) = cur->node + 0x40;
                        M32(cur->node + 0x1C) = t; M32(cur->node + 0x20) = cur->id; M32(cur->node + 0x24) = sz;
                        got = 0;
                    }
                } else if (cur && sub == TAG('S', 'D', 'A', 'T')) {
                    u32 k = n - 0x14;
                    if (k > cur->size - got) k = cur->size - got;
                    memcpy(SND_P(cur->node + 0x40 + got), p + 0x14, k);
                    got += k;
                } else if (cur && sub == TAG('R', 'd', 'a', 't')) {
                    unpack(p + 0x18, SND_P(cur->node + 0x40 + got), le(p + 0x14));
                    got += le(p + 0x14);
                }
            }
            c += n;
        }
}

static u32 wrap(u32 src, u32 size, u32 tag, u32 slot) {
    u32 a = ee_alloc(size + 0x80);
    memcpy(SND_P(a + 0x40), SND_P(src), size);
    M32(a) = a + 0x40; M32(a + 0x1C) = tag; M32(a + 0x20) = slot; M32(a + 0x24) = size;
    return a;
}

/* ---- Salida ---- */
static short *pcm;
static u32 npcm, maxpcm;
static int peak_act;
/* Un bloque, como el hilo de sonido de la PSP. SND_ME=1: con el mezclador del Media Engine (psp/src/snd_me.c). */
static void mix_block(short *lo, short *out) {
    int irq = -1;
    if (getenv("SND_ME")) {
        snd_me_frame(1);
        irq = snd_me_block(out, 256);
    }
    if (irq < 0) {
        irq = spu_mix(lo, 256);
        spu_up2(lo, out, 256);
    }
    if (irq)
        snd_irx_spu_irq();
    snd_irx_tick();
}
static void frame(int ms) {   /* un cuadro del juego: mezcla ms y manda los comandos */
    u32 n = SND_OUT_RATE * ms / 1000 / 512 + 1;
    while (n--) {
        if (npcm + 512 > maxpcm) return;
        static short lo[512];
        mix_block(lo, pcm + 2 * npcm);
        static u32 kon;
        if (getenv("SND_VOICES") && kon != spu_kon_count)
            for (int i = 0; i < 48; i++)
                if (spu_v[i].state && spu_v[i].nax < spu_v[i].ssa + 0x200)
                    printf("  %.2f s voz %d: %d Hz, vol %d/%d, desde %05x\n", npcm / (double)SND_OUT_RATE, i, spu_v[i].pitch * 48000 / 4096,
                           spu_v[i].voll, spu_v[i].volr, spu_v[i].ssa);
        kon = spu_kon_count;
        int a = spu_active();
        if (a > peak_act) peak_act = a;
        npcm += 512;
        g_now_us += 512ull * 1000000 / SND_OUT_RATE;
    }
    flush();
}

/* SND_SOLO=a,b: solo las voces a..b (la música va en la 24 y la 25). */
static void solo(void) {
    static int a = -1, b;
    const char *e = getenv("SND_SOLO");
    if (!e) return;
    if (a < 0) sscanf(e, "%d,%d", &a, &b);
    for (int i = 0; i < 48; i++)
        if (i < a || i > b) spu_v[i].voll = spu_v[i].volr = 0;
}

extern unsigned int spu_work[8];
static u32 work0;   /* SND_DESDE=N: la cuenta de trabajo empieza en el segundo N */

static void mix_to(u32 t_us) {
    while (npcm * 1000000ull / SND_OUT_RATE < t_us && npcm + 512 <= maxpcm) {
        static short lo[512];
        g_now_us = 1000000 + npcm * 1000000ull / SND_OUT_RATE;
        solo();
        if (getenv("SND_DESDE") && !work0 && npcm >= (u32)atoi(getenv("SND_DESDE")) * SND_OUT_RATE) {
            work0 = npcm;
            memset(spu_work, 0, sizeof spu_work);
        }
        mix_block(lo, pcm + 2 * npcm);
        int a = spu_active();
        if (a > peak_act) peak_act = a;
        npcm += 512;
    }
}

/* Grabación: cabecera de 16 bytes y, por paquete, hora (us), tamaño, paquete de 0x40 y datos. */
static void replay(FILE *f) {
    u32 h[4], r[2], t0 = 0;
    float slow = getenv("SND_ESTIRA") ? atof(getenv("SND_ESTIRA")) : 1;
    if (getenv("SND_PRESION"))   /* el módulo roba voces cuando le quedan menos de 5 libres: con un número mayor, siempre */
        M16(IMAGE + 0xD828) = atoi(getenv("SND_PRESION"));
    fread(h, 1, 16, f);
    for (int k = 0; fread(r, 1, 8, f) == 8; k++) {
        u8 k40[0x40];
        fread(k40, 1, 0x40, f);
        u32 p = q_pkt + (k40[0x1E] & 7) * 0x40;
        if (!k) t0 = r[0];
        mix_to((r[0] - t0) * slow);
        if (npcm + 512 > maxpcm) break;
        memcpy(SND_P(p), k40, 0x40);
        if (r[1]) {
            u32 d = M32(p + 0x20) - h[1] + iop_base;
            fread(SND_P(d), 1, r[1], f);
            if (k40[0x1C] == 2 && k40[0x1D] == 5) {
                for (int c = 0; c < (int)M32(d) && getenv("SND_PISTA"); c++)
                    if (M8(d + 0x40 + c * 0x40) == 0x10 && M8(d + 0x41 + c * 0x40) != 7) {     /* 0x10: prepara la carrera; 7: menús */
                        M8(d + 0x41 + c * 0x40) = atoi(getenv("SND_PISTA")) / 2;
                        M8(d + 0x42 + c * 0x40) = atoi(getenv("SND_PISTA")) % 2;
                    }
                for (int c = 0; c < 2 && getenv("SND_ZONA"); c++)
                    M8(d + 0xC7C + c * 0x40) = atoi(getenv("SND_ZONA"));
            }
            M32(p + 0x20) = d;
        }
        if (k40[0x1C] == 3) continue;
        if (k40[0x1D] == 5 && g_reply) {
            g_reply = 0;
            snd_irx_send(q_ack);
        }
        snd_irx_send(p);
    }
}

int main(int argc, char **argv) {
    if (argc < 5) return printf("uso: snd_host disc.iso ARCHIVO salida.wav segundos [guion]\n");
    snd_arena = calloc(1, ARENA);
    iso = fopen(argv[1], "rb");
    if (!iso) return printf("no abre %s\n", argv[1]);
    static u8 *spuram;
    spuram = calloc(1, SPU_RAM_SIZE);
    spu_init(spuram);
    if (!getenv("SND_NOCACHE")) spu_cache(malloc(SND_CACHE_SIZE), SND_CACHE_SIZE);
    u32 n;
    u8 *f = iso_file("MODULES/AUDIO.IRX", &n);
    printf("IRX: %d\n", snd_irx_load(f, n, IMAGE, POOL, SND_POOL_SIZE));
    q_pkt = ee_alloc(0x200); q_ack = ee_alloc(0x200); cmdbuf = ee_alloc(0xCC0);
    static const u8 types[10] = { 1, 0, 1, 2, 3, 0, 0, 4 };   /* se reemplaza con la tabla del ELF si se indica */
    for (int i = 0; i < 10; i++) k_type[i] = types[i];
    FILE *rec = fopen(argv[2], "rb");
    snd_sreg_iop[30] = EEBUF; snd_sreg_iop[31] = 0x2800;
    g_now_us = 1000000;
    printf("arranque: %d\n", snd_irx_boot());
    iop_base = snd_sreg_ee[30]; iop_size = snd_sreg_ee[31];
    printf("memoria del IOP: %08x + %x\n", iop_base, iop_size);
    maxpcm = SND_OUT_RATE * atoi(argv[4]);
    pcm = calloc(maxpcm + 1024, 4);
    if (rec) {
        g_replay = 1;
        replay(rec);
        goto fin;
    }
    flush();
    f = iso_file(argv[2], &n);
    scan(f, n);
    printf("%s: %d bloques de música, %d de voz, %d recursos\n", argv[2], nmus, nvoz, nres);
    const char *s;
    s = argc > 5 ? argv[5] : "m";
    int imus = -1, ivoz = -1, race = 0, car = 0, t3d = -1, id3d = 0;
    float rpm = 0;
    while (*s || npcm + 2048 < maxpcm) {
        int wait = 33;
        if (*s) {
            char c = *s++;
            int v = strtol(s, (char **)&s, 10);
            if (c == 'm') {
                submit(6, 0, 0, 0); submit(6, 0, 0, 2);
                for (imus = 0; imus < 2 && imus < nmus; imus++) submit(3, mus[imus], M32(mus[imus] + 4), 0);
                cmd(1);
            } else if (c == 'v') {
                submit(4, voz[0], M32(voz[0] + 4), 0);
                for (ivoz = 1; ivoz < 2 && ivoz < nvoz; ivoz++) submit(4, voz[ivoz], M32(voz[ivoz] + 4), 0);
                M32(cmd(0x17) + 4) = 1;
                cmd(0x18);
            } else if (c == 'b' || c == 'l') {
                for (int i = 0; i < nres; i++) {
                    char tg[5] = { res[i].tag >> 24, res[i].tag >> 16, res[i].tag >> 8, res[i].tag };
                    printf("  %s id %x, %u bytes\n", tg, res[i].id, res[i].size);
                    if (c == 'l') continue;
                    u32 al = (0x40 + res[i].size + 63) & ~63u, d = res[i].node + 0x40;
                    if (tg[1] == 's') submit(2, res[i].node, al, 0);
                    else if (tg[3] == 'h') submit(0, res[i].node, al, 0);
                    else if (tg[3] == 'b') submit(1, res[i].node, al, 0);
                    else {
                        static int slot = 2;
                        u32 o = M32(d + 8), h = M32(d + 12), k = M32(d + 16);
                        submit(0, wrap(d + o, h, TAG('C', 'v', 'k', 'h'), slot), (h + 0x7F) & ~63u, 0);
                        submit(1, wrap(d + o + h, k, TAG('C', 'v', 'k', 'b'), slot), (k + 0x7F) & ~63u, 0);
                        slot++;
                    }
                }
                if (c == 'b') {   /* tabla de número de efecto a definición que arma el módulo */
                    printf("  efectos definidos:");
                    for (int i = 0; i < 384; i++) if (M8(IMAGE + 0x12860 + i) != 0xFF) printf(" %d", i);
                    puts("");
                }
            } else if (c == 's') { u32 k = cmd(0x13); M16(k + 2) = v; M8(k + 1) = 0xFF; M32(k + 4) = ~0u; }
            else if (c == 'u') { u32 k = cmd(0x21); M8(k + 1) = 1; M16(k + 2) = v; M8(k + 4) = 0xFF; }
            else if (c == 'e') { t3d = 0; id3d = v; }
            else if (c == 'r') {
                u32 k = cmd(0x10);
                M8(k + 1) = 7; M8(k + 2) = 1; M8(k + 3) = 1; M8(k + 4) = 1; M8(k + 6) = v > 0 ? v : 1; M8(k + 7) = 0;
                race = 1;
            } else if (c == 'c') { cmd(4); car = 1; }   /* 4: arranca la carrera */
            else if (c == 'w') wait = v;
        }
        for (int t = 0; t < wait; t += 33) {
            if (race) {   /* cámara en el origen mirando a -Z */
                u32 l = cmdbuf + 0xC40;
                memset(SND_P(l), 0, 0x40);
                M32(l + 0x18) = M32(l + 0x28) = M32(l + 0x38) = 0x10000;
                M8(l + 0x3D) = 1;
            }
            if (t3d >= 0 && t3d < 60) {
                if (t3d == 0) {
                    u32 k = cmd(3);
                    M16(k + 2) = id3d; M32(k + 4) = 1;
                    M32(k + 8) = (u32)(-20 * 4096); M32(k + 16) = (u32)(-5 * 4096);
                    M32(k + 20) = 1 << 16; M32(k + 24) = 1 << 16;
                }
                t3d++;
            }
            if (car) {
                u32 k = cmdbuf + 0xA40;
                M8(cmdbuf + 0x14) = 1;
                memset(SND_P(k), 0, 0x40);
                rpm += 0.01f;
                float x = rpm > 1 ? 1 : rpm;
                M8(k) = 1; M8(k + 1) = 1; M8(k + 2) = 2; M8(k + 3) = 1;
                M32(k + 0x14) = (int)((1000 + 6000 * x) / 60 * 256);
                M16(k + 0x10) = (int)(x * 40 * 16);
                M8(k + 0x21) = 0xFF; M8(k + 0x22) = car == 1; M32(k + 0x0C) = (u32)(-3 * 4096); M8(k + 0x3D) = 0xFF;
                M32(k + 0x30) = 1000 * 256 / 60; M32(k + 0x34) = 7000 * 256 / 60;
                car = 2;
            }
            if (imus >= 0 && music_n < 9 && imus < nmus) { submit(3, mus[imus], M32(mus[imus] + 4), 0); imus++; }
            if (ivoz > 0 && vagb_n < 3 && ivoz < nvoz) { submit(4, voz[ivoz], M32(voz[ivoz] + 4), 0); ivoz++; }
            frame(33);
            if (npcm + 2048 >= maxpcm) break;
        }
        if (npcm + 2048 >= maxpcm) break;
    }
fin:
    if (getenv("SND_REG"))
        reg_call(0, 0);
    printf("instrucciones del IRX: %llu (%.0f por segundo de audio), ranuras de carga: %d, sin atender: %d\n", g_insn,
           g_insn / ((double)npcm / SND_OUT_RATE), g_load_delay, snd_irx_unknown);
    printf("cuadros propios: %u; ", snd_irx_ticks);
    printf("cuadros contestados: %d; voces a la vez (máx.): %d, key-on: %u; avisos del módulo:", g_done5, peak_act, spu_kon_count);
    for (int i = 0; i < 16; i++) if (g_stats[i]) printf(" %d x%d", i, g_stats[i]);
    double bl = (npcm - work0) / 512;
    printf("\npor bloque de 256 muestras a %d Hz: mudas %.0f, directas %.0f, lineales %.0f, campana %.0f (estéreo %.0f); bloques decodificados %.1f, "
           "copiados %.1f", SND_RATE, spu_work[0] / bl, spu_work[1] / bl, spu_work[2] / bl, spu_work[3] / bl, spu_work[4] / bl, spu_work[5] / bl, spu_work[6] / bl);
    double e[2] = { 0, 0 };
    int pk = 0, sat = 0, jump = 0;
    for (u32 i = 0; i < 2 * npcm; i++) {
        int a = pcm[i];
        e[i & 1] += (double)a * a;
        if (abs(a) > pk) pk = abs(a);
        sat += abs(a) >= 32767;
        if (i > 1 && abs(a - pcm[i - 2]) > jump) jump = abs(a - pcm[i - 2]);
    }
    printf("\nnivel RMS %.0f / %.0f, pico %d, saturadas %d, salto máximo %d\n", sqrt(e[0] / npcm), sqrt(e[1] / npcm), pk, sat, jump);
    for (int i = 0; i < 48; i++)
        if (spu_v[i].state) printf("  voz %d: %d Hz, vol %d/%d, env %d, desde %05x\n", i, spu_v[i].pitch * 48000 / 4096, spu_v[i].voll, spu_v[i].volr, spu_v[i].env, spu_v[i].ssa);
    FILE *w = fopen(argv[3], "wb");
    u32 h[11] = { 0x46464952, 36 + npcm * 4, 0x45564157, 0x20746D66, 16, 0x00020001, SND_OUT_RATE, SND_OUT_RATE * 4, 0x00100004, 0x61746164, npcm * 4 };
    fwrite(h, 1, 44, w);
    fwrite(pcm, 4, npcm, w);
    fclose(w);
    return 0;
}
