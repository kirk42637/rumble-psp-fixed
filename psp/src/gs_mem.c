/* Memoria local del GS (4 MB) y texturas para PSP.
 *
 * El juego sube texturas y CLUT a la memoria del GS (sceGsExecLoadImage o paquetes GIF IMAGE) y luego dibuja con
 * TEX0 apuntando ahí. Aquí se emula esa memoria con el mismo orden de páginas, bloques y columnas del GS para cada
 * formato, porque el juego puede subir con un formato y leer con otro. Al dibujar, gs_tex_get decodifica la región
 * de TEX0 (con su CLUT) a una textura RGBA de PSP y la guarda en una caché; una escritura que pisa esa región la
 * invalida.
 * Código propio del port. */
#include <pspkernel.h>
#include <string.h>
#include "platform.h"
#include "gs_mem.h"
#include "gs_fast.h"

/* u8/u16/u32/u64/s16/s32 vienen de psptypes.h */

static u32 __attribute__((aligned(64))) g_vram[1 << 20];   /* 4 MB: 16.384 bloques de 256 bytes */

/* ------------------------------------------------------------------------------------------ */
/* Orden de bloques dentro de una página y de píxeles dentro de un bloque                       */
/* ------------------------------------------------------------------------------------------ */
static const u8 bt32[4][8] = {
    { 0, 1, 4, 5, 16, 17, 20, 21 }, { 2, 3, 6, 7, 18, 19, 22, 23 },
    { 8, 9, 12, 13, 24, 25, 28, 29 }, { 10, 11, 14, 15, 26, 27, 30, 31 } };
static const u8 bt16[8][4] = {
    { 0, 2, 8, 10 }, { 1, 3, 9, 11 }, { 4, 6, 12, 14 }, { 5, 7, 13, 15 },
    { 16, 18, 24, 26 }, { 17, 19, 25, 27 }, { 20, 22, 28, 30 }, { 21, 23, 29, 31 } };
static const u8 bt16s[8][4] = {
    { 0, 2, 16, 18 }, { 1, 3, 17, 19 }, { 8, 10, 24, 26 }, { 9, 11, 25, 27 },
    { 4, 6, 20, 22 }, { 5, 7, 21, 23 }, { 12, 14, 28, 30 }, { 13, 15, 29, 31 } };
static const u8 ct32[8][8] = {
    { 0, 1, 4, 5, 8, 9, 12, 13 }, { 2, 3, 6, 7, 10, 11, 14, 15 },
    { 16, 17, 20, 21, 24, 25, 28, 29 }, { 18, 19, 22, 23, 26, 27, 30, 31 },
    { 32, 33, 36, 37, 40, 41, 44, 45 }, { 34, 35, 38, 39, 42, 43, 46, 47 },
    { 48, 49, 52, 53, 56, 57, 60, 61 }, { 50, 51, 54, 55, 58, 59, 62, 63 } };
static const u8 ct16[8][16] = {
    { 0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27 },
    { 4, 6, 12, 14, 20, 22, 28, 30, 5, 7, 13, 15, 21, 23, 29, 31 },
    { 32, 34, 40, 42, 48, 50, 56, 58, 33, 35, 41, 43, 49, 51, 57, 59 },
    { 36, 38, 44, 46, 52, 54, 60, 62, 37, 39, 45, 47, 53, 55, 61, 63 },
    { 64, 66, 72, 74, 80, 82, 88, 90, 65, 67, 73, 75, 81, 83, 89, 91 },
    { 68, 70, 76, 78, 84, 86, 92, 94, 69, 71, 77, 79, 85, 87, 93, 95 },
    { 96, 98, 104, 106, 112, 114, 120, 122, 97, 99, 105, 107, 113, 115, 121, 123 },
    { 100, 102, 108, 110, 116, 118, 124, 126, 101, 103, 109, 111, 117, 119, 125, 127 } };
static const u8 ct8_lo[8][16] = {   /* filas 8-15: las mismas + 128 */
    { 0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54 },
    { 8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62 },
    { 33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23 },
    { 41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31 },
    { 96, 100, 112, 116, 64, 68, 80, 84, 98, 102, 114, 118, 66, 70, 82, 86 },
    { 104, 108, 120, 124, 72, 76, 88, 92, 106, 110, 122, 126, 74, 78, 90, 94 },
    { 65, 69, 81, 85, 97, 101, 113, 117, 67, 71, 83, 87, 99, 103, 115, 119 },
    { 73, 77, 89, 93, 105, 109, 121, 125, 75, 79, 91, 95, 107, 111, 123, 127 } };
static const u8 ct4_lo[8][32] = {   /* filas 8-15: las mismas + 256 */
    { 0, 8, 32, 40, 64, 72, 96, 104, 2, 10, 34, 42, 66, 74, 98, 106,
      4, 12, 36, 44, 68, 76, 100, 108, 6, 14, 38, 46, 70, 78, 102, 110 },
    { 16, 24, 48, 56, 80, 88, 112, 120, 18, 26, 50, 58, 82, 90, 114, 122,
      20, 28, 52, 60, 84, 92, 116, 124, 22, 30, 54, 62, 86, 94, 118, 126 },
    { 65, 73, 97, 105, 1, 9, 33, 41, 67, 75, 99, 107, 3, 11, 35, 43,
      69, 77, 101, 109, 5, 13, 37, 45, 71, 79, 103, 111, 7, 15, 39, 47 },
    { 81, 89, 113, 121, 17, 25, 49, 57, 83, 91, 115, 123, 19, 27, 51, 59,
      85, 93, 117, 125, 21, 29, 53, 61, 87, 95, 119, 127, 23, 31, 55, 63 },
    { 192, 200, 224, 232, 128, 136, 160, 168, 194, 202, 226, 234, 130, 138, 162, 170,
      196, 204, 228, 236, 132, 140, 164, 172, 198, 206, 230, 238, 134, 142, 166, 174 },
    { 208, 216, 240, 248, 144, 152, 176, 184, 210, 218, 242, 250, 146, 154, 178, 186,
      212, 220, 244, 252, 148, 156, 180, 188, 214, 222, 246, 254, 150, 158, 182, 190 },
    { 129, 137, 161, 169, 193, 201, 225, 233, 131, 139, 163, 171, 195, 203, 227, 235,
      133, 141, 165, 173, 197, 205, 229, 237, 135, 143, 167, 175, 199, 207, 231, 239 },
    { 145, 153, 177, 185, 209, 217, 241, 249, 147, 155, 179, 187, 211, 219, 243, 251,
      149, 157, 181, 189, 213, 221, 245, 253, 151, 159, 183, 191, 215, 223, 247, 255 } };

#define BLK(b) (((u32)(b)) & 0x3FFF)

/* Dirección de palabra (32 bits) para formatos de 32 bits (CT32, CT24, T8H, T4HL/HH, Z32). */
static inline u32 a32(u32 bp, u32 bw, u32 x, u32 y) {
    u32 page = (y >> 5) * bw + (x >> 6);
    return BLK(bp + page * 32 + bt32[(y >> 3) & 3][(x >> 3) & 7]) * 64 + ct32[y & 7][x & 7];
}
/* Dirección de media palabra (16 bits). */
static inline u32 a16(u32 bp, u32 bw, u32 x, u32 y, int s) {
    u32 page = (y >> 6) * bw + (x >> 6);
    u32 b = s ? bt16s[(y >> 3) & 7][(x >> 4) & 3] : bt16[(y >> 3) & 7][(x >> 4) & 3];
    return BLK(bp + page * 32 + b) * 128 + ct16[y & 7][x & 15];
}
/* Dirección de byte (T8). */
static inline u32 a8(u32 bp, u32 bw, u32 x, u32 y) {
    u32 pw = bw >> 1 ? bw >> 1 : 1;
    u32 page = (y >> 6) * pw + (x >> 7);
    return BLK(bp + page * 32 + bt32[(y >> 4) & 3][(x >> 4) & 7]) * 256 + ct8_lo[y & 7][x & 15] + ((y & 8) << 4);
}
/* Dirección de nibble (T4). */
static inline u32 a4(u32 bp, u32 bw, u32 x, u32 y) {
    u32 pw = bw >> 1 ? bw >> 1 : 1;
    u32 page = (y >> 7) * pw + (x >> 7);
    return BLK(bp + page * 32 + bt16[(y >> 4) & 7][(x >> 5) & 3]) * 512 + ct4_lo[y & 7][x & 31] + ((y & 8) << 5);
}

#define V16 ((u16 *)g_vram)
#define V8 ((u8 *)g_vram)

static u32 read_px(u32 psm, u32 bp, u32 bw, u32 x, u32 y) {
    switch (psm) {
    case 0x00: case 0x01: case 0x30: case 0x31: return g_vram[a32(bp, bw, x, y)];
    case 0x02: case 0x32: return V16[a16(bp, bw, x, y, 0)];
    case 0x0A: case 0x3A: return V16[a16(bp, bw, x, y, 1)];
    case 0x13: return V8[a8(bp, bw, x, y)];
    case 0x14: { u32 n = a4(bp, bw, x, y); return (V8[n >> 1] >> ((n & 1) * 4)) & 0xF; }
    case 0x1B: return g_vram[a32(bp, bw, x, y)] >> 24;
    case 0x24: return (g_vram[a32(bp, bw, x, y)] >> 24) & 0xF;
    case 0x2C: return g_vram[a32(bp, bw, x, y)] >> 28;
    default: return 0;
    }
}

static void write_px(u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 c) {
    u32 *w;
    switch (psm) {
    case 0x00: case 0x30: g_vram[a32(bp, bw, x, y)] = c; break;
    case 0x01: case 0x31: w = &g_vram[a32(bp, bw, x, y)]; *w = (*w & 0xFF000000) | (c & 0xFFFFFF); break;
    case 0x02: case 0x32: V16[a16(bp, bw, x, y, 0)] = c; break;
    case 0x0A: case 0x3A: V16[a16(bp, bw, x, y, 1)] = c; break;
    case 0x13: V8[a8(bp, bw, x, y)] = c; break;
    case 0x14: {
        u32 n = a4(bp, bw, x, y);
        u8 *b = &V8[n >> 1];
        *b = (n & 1) ? (*b & 0x0F) | (c << 4) : (*b & 0xF0) | (c & 0xF);
        break;
    }
    case 0x1B: w = &g_vram[a32(bp, bw, x, y)]; *w = (*w & 0x00FFFFFF) | (c << 24); break;
    case 0x24: w = &g_vram[a32(bp, bw, x, y)]; *w = (*w & 0xF0FFFFFF) | ((c & 0xF) << 24); break;
    case 0x2C: w = &g_vram[a32(bp, bw, x, y)]; *w = (*w & 0x0FFFFFFF) | ((c & 0xF) << 28); break;
    default: break;
    }
}

/* Bits por píxel de cada formato (para recorrer los datos de una transferencia). */
static u32 psm_bpp(u32 psm) {
    switch (psm) {
    case 0x00: case 0x30: return 32;
    case 0x01: case 0x31: return 24;
    case 0x02: case 0x0A: case 0x32: case 0x3A: return 16;
    case 0x13: case 0x1B: return 8;
    case 0x14: case 0x24: case 0x2C: return 4;
    default: return 32;
    }
}

/* Tamaño de página en píxeles (ancho, alto) de cada formato. */
static void psm_page(u32 psm, u32 *pw, u32 *ph) {
    switch (psm_bpp(psm)) {
    case 16: *pw = 64; *ph = 64; break;
    case 8: *pw = 128; *ph = 64; break;
    case 4: *pw = (psm == 0x14) ? 128 : 64; *ph = (psm == 0x14) ? 128 : 32; break;
    default: *pw = 64; *ph = 32; break;
    }
    if (psm == 0x1B) { *pw = 64; *ph = 32; }
}

/* Rango de bloques [b0, b1) que toca una región (aproximado por páginas completas). */
static void region_blocks(u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 w, u32 h, u32 *b0, u32 *b1) {
    u32 pw, ph;
    psm_page(psm, &pw, &ph);
    u32 bwp = (bw * 64) / pw;
    if (bwp == 0)
        bwp = 1;
    u32 py0 = y / ph, py1 = (y + h + ph - 1) / ph;
    u32 px1 = (x + w + pw - 1) / pw;
    *b0 = bp + py0 * bwp * 32;
    *b1 = bp + ((py1 - 1) * bwp + (px1 > bwp ? px1 : bwp)) * 32;
}

/* ------------------------------------------------------------------------------------------ */
/* Caché de texturas decodificadas                                                              */
/* ------------------------------------------------------------------------------------------ */
#define POOL_WORDS (3 * 1024 * 1024 / 4)
static u32 __attribute__((aligned(64))) g_pool[POOL_WORDS];
static u32 g_pool_used;
/* Antes de esa reserva se llena la memoria de video que sobra: 80 KB detrás del tercer buffer y, si la consola abre los 4 MB
 * (PSP-2000 en adelante, psp/vram), también los 2 de arriba. Lo que el GE lee de ahí no pasa por el bus de la CPU. */
#define VPOOL ((u32 *)(0x04000000u + GS_VRAM_FREE))
static u32 g_vpool_words = (0x200000 - GS_VRAM_FREE) / 4, g_vpool_used;
static u32 g_bind_v, g_bind_r;   /* texturas pedidas que estaban en video y en RAM (un cuadro de cada PROF_EVERY) */

typedef struct {
    u64 key;           /* TEX0 sin TCC/TFX/CLD */
    u32 texa;
    u32 b0, b1;        /* bloques de la textura */
    u32 c0, c1;        /* bloques de la CLUT */
    u32 *data;
    u16 w, h, stride, shift;
    u32 used;          /* último cuadro que la usó */
    u8 indexed;        /* 1: índices de 8 bits; la paleta va aparte */
} TexEnt;

/* Paletas convertidas a RGBA de PSP, aparte de los índices: una textura con varias paletas se decodifica una vez.
 * Anillo de 128; la GPU copia la paleta al dibujar, así que no se reutiliza una entrada dentro del mismo cuadro
 * salvo con más de 128 paletas distintas. */
#define CLUT_MAX 128
typedef struct {
    u32 id;
    u32 __attribute__((aligned(64))) col[256];
} ClutEnt;
static ClutEnt g_clut[CLUT_MAX];
/* Lo que se compara al buscar va junto y aparte de los colores: recorrerlo todo son 32 líneas de caché, no 128. */
static struct { u32 cbp, mode, texa, valid; } g_clut_key[CLUT_MAX];   /* mode: cpsm | n << 4 | base << 16 */
static u8 g_clut_hint[256];
static u32 g_clut_next;
u32 gs_mem_gen = 1;
#define TEX_MAX 1024   /* cada nivel de mipmap es una entrada */
static TexEnt g_tex[TEX_MAX];
static int g_tex_n;
static u16 g_tex_hint[1024];   /* dónde estaba la última textura con ese hash (evita recorrer la lista) */

gs_mem_stats_t gs_mem_stats;

static void invalidate(u32 b0, u32 b1) {
    int hit = 0;
    for (int i = 0; i < CLUT_MAX; i++)
        if (g_clut_key[i].valid && b0 < g_clut_key[i].cbp + 4 && g_clut_key[i].cbp < b1)
            g_clut_key[i].valid = 0, hit = 1;
    for (int i = 0; i < g_tex_n; i++) {
        TexEnt *e = &g_tex[i];
        if (!e->data)
            continue;
        if ((b0 < e->b1 && e->b0 < b1) || (e->c1 && b0 < e->c1 && e->c0 < b1)) {
            e->data = 0;
            e->key = ~0ull;
            gs_mem_stats.invalidated++;
            hit = 1;
        }
    }
    gs_mem_gen += hit;
}

void psp_ge_drain(void);   /* gs_psp.c */
static void cache_reset(void) {
    psp_ge_drain();   /* el GE puede estar leyendo lo que se va a pisar */
    gs_mem_gen++;
    g_tex_n = 0;
    g_pool_used = g_vpool_used = 0;
    gs_mem_stats.pool_resets++;
}

/* Al empezar un cuadro, con el GE ya detenido. ready: la escena terminó de cargar; se vacía todo para que las texturas que se
 * usan ahora, y no las de la pantalla anterior, ocupen la memoria de video. */
void gs_mem_frame(int ready) {
    static int was = 1, vram = -1;
    extern int psp_vram_4mb;   /* main.c; cambia al volver de reposo */
    if (vram != psp_vram_4mb) {
        vram = psp_vram_4mb;
        g_vpool_words = ((vram & 1 ? 0x400000 : 0x200000) - GS_VRAM_FREE) / 4;
        cache_reset();
    } else if (ready && !was && g_tex_n)
        cache_reset();
    was = ready;
}
void gs_mem_pools(u32 *o) {
    o[0] = g_vpool_used / 256; o[1] = g_vpool_words / 256; o[2] = g_pool_used / 256; o[3] = POOL_WORDS / 256;
    o[4] = g_bind_v; o[5] = g_bind_r;
    g_bind_v = g_bind_r = 0;
}

/* Color de la CLUT para el índice i (CSM1: 16x16 con los bloques de 8 intercambiados; T4 usa CSA). */
static inline u32 clut_entry(u32 cbp, u32 cpsm, u32 i) {
    u32 j = (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
    u32 x = j & 15, y = j >> 4;
    if (cpsm == 0x00 || cpsm == 0x01)
        return g_vram[a32(cbp, 1, x, y)];
    return V16[a16(cbp, 1, x, y, cpsm == 0x0A)];
}

/* PS2 (alfa 0x80 = 1.0) a RGBA de PSP. */
static inline u32 col32(u32 c) {
    u32 a = c >> 24;
    a = a >= 0x80 ? 0xFF : a * 2;
    return (c & 0xFFFFFF) | (a << 24);
}
static inline u32 col16(u32 c, u32 texa) {
    u32 r = (c & 0x1F) << 3, g = ((c >> 5) & 0x1F) << 3, b = ((c >> 10) & 0x1F) << 3;
    u32 a = (c & 0x8000) ? (texa >> 16) & 0xFF : (texa & 0xFF);   /* texa: TA0 | AEM<<15 | TA1<<16 */
    if ((texa & 0x8000) && !(c & 0x7FFF))   /* AEM */
        a = 0;
    a = a >= 0x80 ? 0xFF : a * 2;
    return r | g << 8 | b << 16 | a << 24;
}

static int gs_tex_get_(u64 tex0, u32 texa, gs_tex_t *out);

static int tex_get_slow(u64 tex0, u32 texa, u32 mxl, u64 miptbp1, gs_tex_t *out) {
    int r = 0;
    for (int again = 0; again < 2; again++) {
        u32 resets = gs_mem_stats.pool_resets;
        r = gs_tex_get_(tex0, texa, out);
        out->levels = 1;
        for (u32 l = 1; r && !out->shift && l <= mxl && l < GS_MIPS; l++) {
            u32 tw = (tex0 >> 26) & 0xF, th = (tex0 >> 30) & 0xF, m = (u32)(miptbp1 >> ((l - 1) * 20)) & 0xFFFFF;
            if (tw < l || th < l || !(m & 0x3FFF))
                break;
            gs_tex_t lv;
            if (!gs_tex_get_((tex0 & ~0x3FFFFFFFFull) | m | (tex0 & 0x3F00000) | (u64)(tw - l) << 26 |
                             (u64)(th - l) << 30, texa, &lv))
                break;
            out->mip[l - 1] = lv.data;
            out->mip_stride[l - 1] = lv.stride;
            out->levels++;
        }
        if (resets == gs_mem_stats.pool_resets)   /* si la caché se vació a la mitad, lo ya buscado no sirve */
            break;
    }
    return r;
}

/* Texturas ya resueltas (niveles y paleta incluidos), por TEX0 y MIPTBP1: en carrera son unas 200 por cuadro y casi
 * siempre las mismas. Vale mientras no cambie gs_mem_gen. */
#define BIND_MAX 512
static struct { u64 tex0, mip; u32 texa, mxl, gen; gs_tex_t t; u32 cmd[GS_MIPS * 3]; } g_bind[BIND_MAX] __attribute__((aligned(64)));

const gs_tex_t *gs_tex_get(u64 tex0, u32 texa, u32 mxl, u64 miptbp1) {
    extern u32 psp_prof[8];
    u32 t = psp_prof_on == 1 ? sceKernelGetSystemTimeLow() : 0, k = 0;
    tex0 &= ((1ull << 61) - 1) & ~(7ull << 34);   /* sin CLD, TCC ni TFX */
    if (!mxl) miptbp1 = 0;
    u32 h = (u32)tex0 ^ (u32)(tex0 >> 37) * 5 ^ (u32)(tex0 >> 56) << 3;
    h = (h ^ h >> 9 ^ h >> 20) % BIND_MAX;
    __typeof__(g_bind[0]) *b = &g_bind[h];
    int r = 1;
#define BIND_HIT(b) ((b)->gen == gs_mem_gen && (b)->tex0 == tex0 && (b)->mip == miptbp1 && (b)->texa == texa && (b)->mxl == mxl)
    int hit = BIND_HIT(b);
    if (!hit && b->gen == gs_mem_gen) {   /* ocupado por otra: con 200 texturas chocan unas 50, así que cada una tiene dos lugares */
        __typeof__(g_bind[0]) *o = &g_bind[h ^ 1];
        static u32 turn;
        hit = BIND_HIT(o);
        if (hit || o->gen != gs_mem_gen || (++turn & 1)) b = o;
    }
    if (hit) {
        gs_mem_stats.binds++;
        k = PROF_EVERY;
    } else {   /* las búsquedas largas y las decodificaciones se cronometran siempre */
        if (!t) t = sceKernelGetSystemTimeLow();
        b->gen = 0;
        gs_tex_t *out = &b->t;
        r = tex_get_slow(tex0, texa, mxl, miptbp1, out);
        if (r) {
            b->tex0 = tex0; b->mip = miptbp1; b->texa = texa; b->mxl = mxl; b->gen = gs_mem_gen;
            u32 *w = b->cmd;
            for (int l = 0; l < out->levels; l++) {
                u32 a = (u32)(l ? out->mip[l - 1] : out->data), st = l ? out->mip_stride[l - 1] : out->stride;
                *w++ = (0xA0u + l) << 24 | (a & 0xFFFFFF);
                *w++ = (0xA8u + l) << 24 | (a >> 8 & 0x0F0000) | st;
                *w++ = (0xB8u + l) << 24 | (31 - __builtin_clz(out->h >> l | 1)) << 8 | (31 - __builtin_clz(out->w >> l | 1));
            }
            out->cmd = b->cmd;
            out->cmd_n = w - b->cmd;
        }
        k = 1;
    }
    if (t) psp_prof[4] += (sceKernelGetSystemTimeLow() - t) * k;
    if (psp_prof_on == 1 && r) *((u32)b->t.data < 0x08000000u ? &g_bind_v : &g_bind_r) += 1;
    return r ? &b->t : 0;
}

static const ClutEnt *clut_get(u32 cbp, u32 cpsm, u32 base, u32 n, u32 texa) {
    if (cpsm == 0x00 || cpsm == 0x01)
        texa = 0;   /* solo importa con colores de 16 bits */
    u32 mode = cpsm | n << 4 | base << 16, h = (cbp ^ cbp >> 8 ^ base >> 1) & 255;
    for (int j = -1; j < CLUT_MAX; j++) {
        int i = j < 0 ? g_clut_hint[h] : j;
        gs_mem_stats.clut_scan++;
        if (g_clut_key[i].cbp == cbp && g_clut_key[i].mode == mode && g_clut_key[i].texa == texa && g_clut_key[i].valid) {
            g_clut_hint[h] = i;
            return &g_clut[i];
        }
    }
    u32 k = g_clut_next++ % CLUT_MAX;
    ClutEnt *c = &g_clut[k];
    if (g_clut_key[k].valid)
        gs_mem_gen++;   /* se pisa una paleta que puede estar en g_bind */
    g_clut_key[k].cbp = cbp; g_clut_key[k].mode = mode; g_clut_key[k].texa = texa; g_clut_key[k].valid = 1;
    g_clut_hint[h] = k;
    c->id = ++gs_mem_stats.clut_new;
    for (u32 i = 0; i < n; i++) {
        u32 v = clut_entry(cbp, cpsm, (base + i) & 0xFF);
        c->col[i] = (cpsm == 0x00 || cpsm == 0x01) ? col32(v) : col16(v, texa);
    }
    sceKernelDcacheWritebackRange(c->col, n * 4);
    return c;
}

/* Lugar de un píxel en una textura por bloques de 16 bytes x 8 filas (sb: bytes por fila; x en bytes). */
#define SWZ(x, y, sb) (((y) & ~7u) * (sb) + ((x) & ~15u) * 8 + ((y) & 7) * 16 + ((x) & 15))

/* Cuatro palabras de VRAM con un byte de cada píxel de un tramo -> cuatro tramos (r0..r3: byte 0, 1, 2 y 3 de cada una). */
#define TRANSPOSE4(a, b, c, d, r0, r1, r2, r3) do { \
        const u32 m_ = 0x00FF00FF, e0 = ((a) & m_) | ((b) & m_) << 8, o0 = ((a) >> 8 & m_) | ((b) & ~m_), \
                  e1 = ((c) & m_) | ((d) & m_) << 8, o1 = ((c) >> 8 & m_) | ((d) & ~m_); \
        r0 = (e0 & 0xFFFF) | e1 << 16; r2 = e0 >> 16 | (e1 & 0xFFFF0000); \
        r1 = (o0 & 0xFFFF) | o1 << 16; r3 = o0 >> 16 | (o1 & 0xFFFF0000); \
    } while (0)

/* Medio bloque de T8 (16x8) o de T4 (32x8): 128 bytes de VRAM a un bloque de textura de la PSP, de a palabras. Es la misma
 * tabla ct8_lo / ct4_lo: en cada columna de 4 filas, las palabras 0, 1, 4, 5 y 8, 9, 12, 13 (más 2 para las filas impares)
 * tienen un píxel por byte (o por nibble) de dos filas, y las mitades se cruzan en la fila de abajo y en la segunda columna. */
static void half_t8(u32 *o, const u32 *b) {
    for (int col = 0; col < 2; col++, b += 16, o += 16)
        for (int odd = 0; odd < 2; odd++) {
            const u32 *w = b + odd * 2;
            u32 *r = o + odd * 4, p0, p1, p2, p3;
            const int x = col, y = col ^ 1;   /* dónde cae la primera mitad en la fila de arriba y en la de abajo */
            TRANSPOSE4(w[0], w[1], w[4], w[5], p0, p1, p2, p3);
            r[x] = p0; r[x + 2] = p2; r[8 + y] = p1; r[8 + y + 2] = p3;
            TRANSPOSE4(w[8], w[9], w[12], w[13], p0, p1, p2, p3);
            r[y] = p0; r[y + 2] = p2; r[8 + x] = p1; r[8 + x + 2] = p3;
        }
}
static void half_t4(u32 *o, const u32 *b) {
    const u32 m = 0x0F0F0F0F;
    for (int col = 0; col < 2; col++, b += 16, o += 16)
        for (int odd = 0; odd < 2; odd++) {
            const u32 *w = b + odd * 2;
            u32 *r = o + odd * 4;
            u32 w0 = w[0], w1 = w[1], w2 = w[4], w3 = w[5], w4 = w[8], w5 = w[9], w6 = w[12], w7 = w[13];
            u32 p = (w0 & m) | (w1 & m) << 4, q = (w2 & m) | (w3 & m) << 4, s = (w4 & m) | (w5 & m) << 4, t = (w6 & m) | (w7 & m) << 4;
            if (col) TRANSPOSE4(s, t, p, q, r[0], r[1], r[2], r[3]);
            else TRANSPOSE4(p, q, s, t, r[0], r[1], r[2], r[3]);
            p = (w0 >> 4 & m) | (w1 & ~m); q = (w2 >> 4 & m) | (w3 & ~m); s = (w4 >> 4 & m) | (w5 & ~m); t = (w6 >> 4 & m) | (w7 & ~m);
            if (col) TRANSPOSE4(p, q, s, t, r[8], r[9], r[10], r[11]);
            else TRANSPOSE4(s, t, p, q, r[8], r[9], r[10], r[11]);
        }
}

static int gs_tex_get_(u64 tex0, u32 texa, gs_tex_t *out) {
    u32 tbp = tex0 & 0x3FFF, tbw = (tex0 >> 14) & 0x3F, psm = (tex0 >> 20) & 0x3F;
    u32 tw = 1u << ((tex0 >> 26) & 0xF), th = 1u << ((tex0 >> 30) & 0xF);
    u32 cbp = (tex0 >> 37) & 0x3FFF, cpsm = (tex0 >> 51) & 0xF, csa = (tex0 >> 56) & 0x1F;
    int indexed = psm == 0x13 || psm == 0x14 || psm == 0x1B || psm == 0x24 || psm == 0x2C;
    u64 key = tex0 & ~((1ull << 34) | (3ull << 35) | (7ull << 61));
    u32 texa_clut = texa;
    if (indexed) {
        key = tex0 & ((1ull << 34) - 1);   /* los índices no dependen de la paleta */
        texa = 0;
    } else {
        key &= (1ull << 34) - 1;
    }
    const ClutEnt *ce = 0;
    u32 clut_n = 0;
    if (indexed) {
        clut_n = (psm == 0x13 || psm == 0x1B) ? 256 : 16;
        ce = clut_get(cbp, cpsm, clut_n == 256 ? 0 : csa * 16, clut_n, texa_clut);
    }
    out->clut = ce ? ce->col : 0;
    out->clut_id = ce ? ce->id : 0;
    out->clut_n = clut_n;
    if (tw > 1024) tw = 1024;
    if (th > 1024) th = 1024;
    gs_mem_stats.binds++;
    u32 hash = ((u32)key ^ (u32)(key >> 14) ^ (u32)(key >> 29)) & 1023;
    for (int j = -1; j < g_tex_n; j++) {
        int i = j < 0 ? g_tex_hint[hash] : j;
        if (i >= g_tex_n)
            continue;
        TexEnt *e = &g_tex[i];
        if (e->data && e->key == key && e->texa == texa && e->indexed == indexed) {
            out->data = e->data; out->w = e->w; out->h = e->h; out->stride = e->stride; out->shift = e->shift;
            g_tex_hint[hash] = i;
            return 1;
        }
    }
    /* decodificar */
    u32 shift = 0;
    while ((tw >> shift) > 512 || (th >> shift) > 512)
        shift++;
    u32 w = tw >> shift, h = th >> shift, stride = w < 4 ? 4 : w;
    int t4 = clut_n == 16;
    if (indexed && stride < (t4 ? 32 : 16))
        stride = t4 ? 32 : 16;   /* un bloque: 16 bytes */
    u32 sb = !indexed ? stride * 4 : t4 ? stride / 2 : stride;   /* bytes por fila; el alto, en bloques de 8 filas */
    u32 need = (sb * ((h + 7) & ~7u) / 4 + 15) & ~15u;
    static u32 logged, logged_race;
    extern volatile unsigned int psp_frame;
    int race = psp_frame > 1700 && logged_race < 150;
    logged_race += race;
    if (logged < 40 || race || g_tex_n < 0 || g_tex_n > TEX_MAX || g_pool_used > POOL_WORDS) {
        logged++;
        psp_log("tex: nueva #%d psm %02x tbp %x tbw %u %ux%u (psp %ux%u) cbp %x cpsm %x | caché %d, pool %u/%u",
                g_tex_n, psm, tbp, tbw, tw, th, w, h, cbp, cpsm, g_tex_n, g_pool_used, POOL_WORDS);
    }
    if (g_tex_n >= TEX_MAX || (g_vpool_used + need > g_vpool_words && g_pool_used + need > POOL_WORDS))
        cache_reset();
    if (need > POOL_WORDS)
        return 0;
    g_tex_hint[hash] = g_tex_n;
    TexEnt *e = &g_tex[g_tex_n++];
    if (g_vpool_used + need <= g_vpool_words) {
        e->data = VPOOL + g_vpool_used;
        g_vpool_used += need;
    } else {
        e->data = &g_pool[g_pool_used];
        g_pool_used += need;
    }
    e->key = key; e->texa = texa;
    e->w = w; e->h = h; e->stride = stride; e->shift = shift; e->indexed = indexed;
    region_blocks(psm, tbp, tbw ? tbw : 1, 0, 0, tw, th, &e->b0, &e->b1);
    e->c0 = e->c1 = 0;
    u32 bw = tbw ? tbw : 1;
    u32 *d = e->data;
    if (indexed) {
        u8 *d8 = (u8 *)d;
        if ((psm == 0x1B || psm == 0x24 || psm == 0x2C) && !shift && !(w & 7)) {   /* en los bits altos de una de 32: de a 8 píxeles */
            u32 sh = psm == 0x2C ? 28 : 24;
            for (u32 y = 0; y < h; y++) {
                const u8 *t = ct32[y & 7];
                for (u32 x = 0; x < w; x += 8) {
                    const u32 *b = &g_vram[a32(tbp, bw, x, y) - t[0]];
                    u8 *o = &d8[SWZ(t4 ? x / 2 : x, y, sb)];
                    if (t4)
                        for (u32 i = 0; i < 8; i += 2) o[i >> 1] = (b[t[i]] >> sh & 15) | (b[t[i + 1]] >> sh & 15) << 4;
                    else
                        for (u32 i = 0; i < 8; i++) o[i] = b[t[i]] >> sh;
                }
            }
        } else if ((psm == 0x13 || psm == 0x14) && !shift && !(h & 7) && !(w & (psm == 0x13 ? 15 : 31))) {   /* casi todas */
            const u32 run = psm == 0x13 ? 16 : 32;
            u32 *o = d;
            for (u32 y = 0; y < h; y += 8)
                for (u32 x = 0; x < w; x += run, o += 32) {
                    if (psm == 0x13) half_t8(o, &g_vram[a8(tbp, bw, x, y) >> 2]);
                    else half_t4(o, &g_vram[a4(tbp, bw, x, y) >> 3]);
                }
        } else if ((psm == 0x13 || psm == 0x14) && !shift) {   /* por tramos: dentro de un bloque solo cambia la tabla */
            u32 run = psm == 0x13 ? 16 : 32;
            for (u32 y = 0; y < h; y++) {
                const u8 *t = psm == 0x13 ? ct8_lo[y & 7] : ct4_lo[y & 7];
                for (u32 x = 0; x < w; x += run) {   /* un tramo son 16 bytes de la textura de PSP */
                    u8 *o = &d8[SWZ(t4 ? x / 2 : x, y, sb)];
                    u32 k = w - x < run ? w - x : run;
                    if (psm == 0x13) {
                        const u8 *b = &V8[a8(tbp, bw, x, y) - t[0]];
                        for (u32 i = 0; i < k; i++) o[i] = b[t[i]];
                    } else {
                        const u8 *b = &V8[(a4(tbp, bw, x, y) - t[0]) >> 1];   /* un bloque empieza en byte entero */
                        for (u32 i = 0; i < k; i += 2)
                            o[i >> 1] = ((b[t[i] >> 1] >> ((t[i] & 1) * 4)) & 0xF) |
                                        ((b[t[i + 1] >> 1] >> ((t[i + 1] & 1) * 4)) & 0xF) << 4;
                    }
                }
            }
#ifdef AUTO_TRACE
            u32 bad = 0;
            for (u32 y = 0; y < h; y++)
                for (u32 x = 0; x < w; x++) {
                    u32 v = d8[SWZ(t4 ? x / 2 : x, y, sb)];
                    if (t4) v = v >> ((x & 1) * 4) & 0xF;
                    bad += v != (u8)read_px(psm, tbp, bw, x, y);
                }
            static u32 okc[2];
            if (bad || okc[psm & 1]++ == 20)
                psp_log("tex: tramos psm %02x %ux%u, %u píxeles distintos", psm, w, h, bad);
#endif
        } else
        for (u32 y = 0; y < h; y++)
            for (u32 x = 0; x < w; x++) {
                u32 v = read_px(psm, tbp, bw, x << shift, y << shift);
                if (t4) {
                    u8 *o = &d8[SWZ(x / 2, y, sb)];
                    *o = x & 1 ? (*o & 0x0F) | v << 4 : (*o & 0xF0) | v;
                } else {
                    d8[SWZ(x, y, sb)] = v;
                }
            }
#ifdef IPU_REVISA
        static u32 rn[64], rb;
        for (u32 i = 0; i < w * h; i++) {
            u32 x = i % w, y = i / w, v = d8[SWZ(t4 ? x / 2 : x, y, sb)];
            rb += (t4 ? v >> ((x & 1) * 4) & 15 : v) != (read_px(psm, tbp, bw, x << shift, y << shift) & (t4 ? 15 : 255));
        }
        if ((++rn[psm & 63] & (rn[psm & 63] - 1)) == 0 || rb)
            psp_log("textura: psm %02x %ux%u, %u píxeles distintos en total (van %u)", psm, w, h, rb, rn[psm & 63]);
#endif
        sceKernelDcacheWritebackRange(d, need * 4);
        gs_mem_stats.decoded++;
        gs_mem_stats.psm_draw[psm & 0x3F]++;
        out->data = d; out->w = w; out->h = h; out->stride = stride; out->shift = shift;
        return 1;
    }
    if (psm == 0x00 && !shift && !((w | h) & 7)) {   /* imágenes de ipu.c: de a cuatro píxeles, que van seguidos en el destino */
        for (u32 y = 0; y < h; y++)
            for (u32 x = 0; x < w; x += 8) {
                const u32 *b = &g_vram[a32(tbp, bw, x, y & ~7u)];
                const u8 *t = ct32[y & 7];
                u32 *o = &d[SWZ(x * 4, y, sb) / 4], *q = &d[SWZ(x * 4 + 16, y, sb) / 4];
                for (u32 i = 0; i < 4; i++) {
                    o[i] = col32(b[t[i]]);
                    q[i] = col32(b[t[i + 4]]);
                }
            }
    } else
    for (u32 y = 0; y < h; y++) {
        u32 sy = y << shift;
        for (u32 x = 0; x < w; x++) {
            u32 sx = x << shift;
            u32 c = read_px(psm, tbp, bw, sx, sy);
            switch (psm) {
            case 0x00: c = col32(c); break;
            case 0x01: c = (c & 0xFFFFFF) | (((texa & 0xFF) >= 0x80 ? 0xFF : (texa & 0xFF) * 2) << 24); break;
            case 0x02: case 0x0A: c = col16(c, texa); break;
            default: c = col32(c); break;
            }
            d[SWZ(x * 4, y, sb) / 4] = c;
        }
    }
    sceKernelDcacheWritebackRange(d, need * 4);
    gs_mem_stats.decoded++;
    gs_mem_stats.psm_draw[psm & 0x3F]++;
    out->data = d; out->w = w; out->h = h; out->stride = stride; out->shift = shift;
    return 1;
}

/* ------------------------------------------------------------------------------------------ */
/* Transferencias (BITBLTBUF, TRXPOS, TRXREG, TRXDIR)                                           */
/* ------------------------------------------------------------------------------------------ */
static struct {
    u64 bitblt, pos, reg;
    u32 x, y;
    int active;        /* 1: host -> local en curso */
    u32 carry[3];      /* restos de píxeles de 24 bits entre quadwords */
} trx;

void gs_mem_reg(u32 reg, u64 v) {
    switch (reg) {
    case 0x50: trx.bitblt = v; break;
    case 0x51: trx.pos = v; break;
    case 0x52: trx.reg = v; break;
    case 0x53: {
        u32 dir = v & 3;
        trx.x = trx.y = 0;
        trx.active = dir == 0;
        u32 dbp = (trx.bitblt >> 32) & 0x3FFF, dbw = (trx.bitblt >> 48) & 0x3F, dpsm = (trx.bitblt >> 56) & 0x3F;
        u32 dx = (trx.pos >> 32) & 0x7FF, dy = (trx.pos >> 48) & 0x7FF;
        u32 w = trx.reg & 0xFFF, h = (trx.reg >> 32) & 0xFFF;
        u32 b0, b1;
        if (dir == 0 || dir == 2) {
            region_blocks(dpsm, dbp, dbw ? dbw : 1, dx, dy, w, h, &b0, &b1);
            invalidate(b0, b1);
            gs_mem_stats.uploads++;
            gs_mem_stats.psm_upload[dpsm & 0x3F]++;
        }
        if (dir == 2) {   /* local -> local */
            u32 sbp = trx.bitblt & 0x3FFF, sbw = (trx.bitblt >> 16) & 0x3F, spsm = (trx.bitblt >> 24) & 0x3F;
            u32 sx = trx.pos & 0x7FF, sy = (trx.pos >> 16) & 0x7FF;
            for (u32 y = 0; y < h; y++)
                for (u32 x = 0; x < w; x++)
                    write_px(dpsm, dbp, dbw ? dbw : 1, dx + x, dy + y,
                             read_px(spsm, sbp, sbw ? sbw : 1, sx + x, sy + y));
            gs_mem_stats.local_copies++;
        }
        break;
    }
    default: break;
    }
}

/* Subida de una imagen entera por bloques: 32 bits, 8 y 4. Píxel a píxel, las texturas de un auto costaban 50 ms al cambiarlo
 * en la selección. 0: no está alineada y va por el camino general. */
static int image_blocks(u32 psm, u32 bp, u32 bw, u32 dx, u32 dy, u32 w, u32 h, const u8 *p) {
    if (psm == 0x00) {
        if (((dx | dy | w | h) & 7) || ((u32)p & 3))
            return 0;
        const u32 *s = (const u32 *)p;
        for (u32 y = 0; y < h; y += 8, s += w * 8)
            for (u32 x = 0; x < w; x += 8) {
                u32 *d = &g_vram[a32(bp, bw, dx + x, dy + y)];
                for (u32 r = 0; r < 8; r += 2, d += 16) {
                    const u32 *a = s + x + r * w, *b = a + w;
                    for (u32 i = 0; i < 8; i += 2) {
                        u32 p0 = a[i], p1 = a[i + 1], q0 = b[i], q1 = b[i + 1];
                        d[i * 2] = p0; d[i * 2 + 1] = p1; d[i * 2 + 2] = q0; d[i * 2 + 3] = q1;
                    }
                }
            }
        return 1;
    }
    if (psm == 0x13) {
        if ((dx | w) & 15)
            return 0;
        for (u32 y = 0; y < h; y++) {
            const u8 *t = ct8_lo[(dy + y) & 7];
            for (u32 x = 0; x < w; x += 16, p += 16) {
                u8 *d = &V8[a8(bp, bw, dx + x, dy + y) - t[0]];
                for (u32 i = 0; i < 16; i += 4) {
                    d[t[i]] = p[i]; d[t[i + 1]] = p[i + 1]; d[t[i + 2]] = p[i + 2]; d[t[i + 3]] = p[i + 3];
                }
            }
        }
        return 1;
    }
    if (psm == 0x14) {
        if (((dx | w) & 31) || ((dy | h) & 15))
            return 0;
        static u8 src[128][2];   /* de dónde sale cada medio byte de las 8 primeras filas de un bloque: fila * 32 + x */
        static int ready;
        if (!ready) {
            for (u32 y = 0; y < 8; y++)
                for (u32 x = 0; x < 32; x++)
                    src[ct4_lo[y][x] >> 1][ct4_lo[y][x] & 1] = y << 5 | x;
            ready = 1;
        }
        u32 pitch = w / 2;
        for (u32 y = 0; y < h; y += 8, p += pitch * 8)
            for (u32 x = 0; x < w; x += 32) {
                u8 *d = &V8[a4(bp, bw, dx + x, dy + y) >> 1];
                const u8 *r[8];
                for (u32 i = 0; i < 8; i++) r[i] = p + x / 2 + i * pitch;
                for (u32 i = 0; i < 128; i++) {
                    u32 a = src[i][0], b = src[i][1];
                    d[i] = (r[a >> 5][(a & 31) >> 1] >> ((a & 1) * 4) & 15) | (r[b >> 5][(b & 31) >> 1] >> ((b & 1) * 4)) << 4;
                }
            }
        return 1;
    }
    if (psm == 0x24 || psm == 0x2C) {   /* 4 bits en los altos de una de 32 */
        if ((dx | w) & 7)
            return 0;
        u32 sh = psm == 0x24 ? 24 : 28, keep = ~(15u << sh);
        for (u32 y = 0; y < h; y++) {
            const u8 *t = ct32[(dy + y) & 7];
            for (u32 x = 0; x < w; x += 8, p += 4) {
                u32 *d = &g_vram[a32(bp, bw, dx + x, dy + y) - t[0]];
                for (u32 i = 0; i < 8; i += 2) {
                    u32 c = p[i >> 1], *a = &d[t[i]], *b = &d[t[i + 1]];
                    *a = (*a & keep) | (c & 15) << sh;
                    *b = (*b & keep) | (c >> 4) << sh;
                }
            }
        }
        return 1;
    }
    return 0;
}
static int image_fast(u32 psm, u32 bp, u32 bw, u32 dx, u32 dy, u32 w, u32 h, const u8 *p) {
    int ok = image_blocks(psm, bp, bw, dx, dy, w, h, p);
#ifdef IPU_REVISA   /* lee de vuelta cada píxel */
    static u32 n[64], slow;
    u32 bad = 0, bpp = psm_bpp(psm);
    for (u32 i = 0; ok && i < w * h; i++) {
        u32 v = bpp == 32 ? ((const u32 *)p)[i] : bpp == 8 ? p[i] : p[i >> 1] >> ((i & 1) * 4) & 15;
        bad += v != read_px(psm, bp, bw, dx + i % w, dy + i / w);
    }
    n[psm & 63] += ok;
    if (bad || (ok && (n[psm & 63] & (n[psm & 63] - 1)) == 0) || (!ok && w * h > 1024 && slow++ < 40))
        psp_log("subida: psm %02x %ux%u en %u,%u: %s, %u píxeles distintos (van %u)", psm, w, h, dx, dy, ok ? "por bloques" : "general", bad, n[psm & 63]);
#endif
    return ok;
}

/* Datos de un paquete IMAGE (host -> local): `qw` quadwords seguidos. */
void gs_mem_image(const void *src, u32 qw) {
    if (!trx.active)
        return;
    u32 dbp = (trx.bitblt >> 32) & 0x3FFF, dbw = (trx.bitblt >> 48) & 0x3F, dpsm = (trx.bitblt >> 56) & 0x3F;
    u32 dx = (trx.pos >> 32) & 0x7FF, dy = (trx.pos >> 48) & 0x7FF;
    u32 w = trx.reg & 0xFFF, h = (trx.reg >> 32) & 0xFFF;
    if (!dbw)
        dbw = 1;
    u32 bpp = psm_bpp(dpsm);
    const u8 *p = (const u8 *)src;
    u32 nbytes = qw * 16;
    gs_mem_stats.image_bytes += nbytes;
    u32 x = trx.x, y = trx.y;
    if (!(x | y) && nbytes * 8 >= w * h * bpp && image_fast(dpsm, dbp, dbw, dx, dy, w, h, p)) {
        trx.active = 0;
        return;
    }
    if (bpp == 4) {
        for (u32 i = 0; i < nbytes * 2 && y < h; i++) {
            u32 c = (p[i >> 1] >> ((i & 1) * 4)) & 0xF;
            write_px(dpsm, dbp, dbw, dx + x, dy + y, c);
            if (++x == w) { x = 0; y++; }
        }
    } else {
        u32 step = bpp / 8;
        for (u32 i = 0; i + step <= nbytes && y < h; i += step) {
            u32 c = p[i];
            if (step > 1) c |= p[i + 1] << 8;
            if (step > 2) c |= p[i + 2] << 16;
            if (step > 3) c |= (u32)p[i + 3] << 24;
            write_px(dpsm, dbp, dbw, dx + x, dy + y, c);
            if (++x == w) { x = 0; y++; }
        }
    }
    trx.x = x;
    trx.y = y;
    if (y >= h)
        trx.active = 0;
}

/* ------------------------------------------------------------------------------------------ */
/* libgraph: sceGsSetDefLoadImage / sceGsExecLoadImage / StoreImage                             */
/* ------------------------------------------------------------------------------------------ */
extern unsigned char ps2_image[];
static const void *host_ptr(u32 a) {
    if (a >= 0x00100000u && a < 0x02000000u)   /* dirección de PS2 sin traducir */
        return ps2_image + (a - 0x00100000u);
    return (const void *)a;
}

/* Arma el paquete GIF del original: tag A+D con BITBLTBUF/TRXPOS/TRXREG/TRXDIR y tag IMAGE. */
static int set_def_image(u64 *pk, int dir, s32 bp, s32 bw, s32 psm, s32 x, s32 y, s32 w, s32 h) {
    u32 bits = psm_bpp(psm & 0x3F);
    u32 qw = ((u32)(s16)w * (u32)(s16)h * bits) / 128;
    pk[0] = 0x1000000000000004ull;
    pk[1] = 0xE;
    if (dir == 0) {
        pk[2] = ((u64)(bp & 0x3FFF) << 32) | ((u64)(bw & 0x3F) << 48) | ((u64)(psm & 0x3F) << 56);
        pk[4] = ((u64)(x & 0x7FF) << 32) | ((u64)(y & 0x7FF) << 48);
    } else {
        pk[2] = (u64)(bp & 0x3FFF) | ((u64)(bw & 0x3F) << 16) | ((u64)(psm & 0x3F) << 24);
        pk[4] = (u64)(x & 0x7FF) | ((u64)(y & 0x7FF) << 16);
    }
    pk[3] = 0x50;
    pk[5] = 0x51;
    pk[6] = (u64)(w & 0xFFF) | ((u64)(h & 0xFFF) << 32);
    pk[7] = 0x52;
    pk[8] = dir;
    pk[9] = 0x53;
    pk[10] = 0x0800000000008000ull | (qw & 0x7FFF);
    pk[11] = 0;
    return 6;
}

int sceGsSetDefLoadImage(u64 *pk, int dbp, int dbw, int psm, int x, int y, int w, int h) {
    return set_def_image(pk, 0, (s16)dbp, (s16)dbw, (s16)psm, (s16)x, (s16)y, (s16)w, (s16)h);
}

int sceGsSetDefStoreImage(u64 *pk, int sbp, int sbw, int psm, int x, int y, int w, int h) {
    return set_def_image(pk, 1, (s16)sbp, (s16)sbw, (s16)psm, (s16)x, (s16)y, (s16)w, (s16)h);
}

int sceGsExecLoadImage(u64 *pk, const void *data) {
    pk = (u64 *)host_ptr((u32)pk);
    for (int i = 0; i < 4; i++)
        gs_mem_reg(pk[3 + i * 2] & 0xFF, pk[2 + i * 2]);
    gs_mem_image(host_ptr((u32)data), pk[10] & 0x7FFF);
    return 0;
}

int sceGsExecStoreImage(u64 *pk, void *dst) {
    pk = (u64 *)host_ptr((u32)pk);
    u64 bitblt = pk[2], pos = pk[4], reg = pk[6];
    u32 sbp = bitblt & 0x3FFF, sbw = (bitblt >> 16) & 0x3F, psm = (bitblt >> 24) & 0x3F;
    u32 sx = pos & 0x7FF, sy = (pos >> 16) & 0x7FF, w = reg & 0xFFF, h = (reg >> 32) & 0xFFF;
    u32 bpp = psm_bpp(psm);
    u8 *d = (u8 *)host_ptr((u32)dst);
    if (gs_mem_stats.stores < 4)
        psp_log("gs: StoreImage pk %08x dst %08x -> %08x: sbp %x sbw %u psm %02x (%u,%u) %ux%u = %u bytes",
                (u32)pk, (u32)dst, (u32)d, sbp, sbw, psm, sx, sy, w, h, w * h * bpp / 8);
    u32 nib = 0;
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++) {
            u32 c = read_px(psm, sbp, sbw ? sbw : 1, sx + x, sy + y);
            if (bpp == 4) {
                d[nib >> 1] = (nib & 1) ? (d[nib >> 1] & 0x0F) | (c << 4) : (d[nib >> 1] & 0xF0) | c;
                nib++;
            } else {
                for (u32 b = 0; b < bpp / 8; b++)
                    *d++ = c >> (b * 8);
            }
        }
    gs_mem_stats.stores++;
    return 0;
}

#ifdef GU_CHECK
/* La textura debe caer entera dentro de la reserva, y la paleta dentro de la suya. */
int tex_bad(const gs_tex_t *t) {
    const int v = (u32)t->data < 0x08000000u;
    const u32 *b = v ? VPOOL : g_pool, *e = b + (v ? g_vpool_words : POOL_WORDS);
    if (t->data == 0) return 0;   /* silueta de la sombra */
    if (t->data < b || (u8 *)t->data + (u32)t->stride * 4 / (!t->clut ? 1 : t->clut_n == 16 ? 8 : 4) * ((t->h + 7) & ~7) > (u8 *)e || ((u32)t->data & 15)) return 1;
    for (int l = 1; l < t->levels; l++)
        if (!t->mip[l - 1] || ((u32)t->mip[l - 1] & 15) || !t->mip_stride[l - 1]) return 2;
    return t->clut && ((u8 *)t->clut < (u8 *)g_clut || (u8 *)t->clut >= (u8 *)(g_clut + CLUT_MAX) || ((u32)t->clut & 15));
}
#endif
