/* Backend gráfico para PSP: recibe lo que el juego le mandaría al GS de la PS2 y lo dibuja con sceGu.
 *
 * El juego arma cada cuadro como una cadena DMA (tags CALL/REF/NEXT/RET/END) que en PS2 va por el canal VIF1.
 * Aquí gs_ot_kick recorre esa cadena en software:
 *   - códigos VIF: DIRECT/DIRECTHL llevan paquetes GIF (primitivas del GS); MSCAL arranca microcódigo de VU1
 *     (todavía no se emula: solo se cuenta);
 *   - paquetes GIF: PACKED, REGLIST e IMAGE; las escrituras de registros del GS actualizan un estado y cada vértice
 *     que dispara dibujo va a un lote de sceGu en coordenadas 2D.
 * Código propio del port. */
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspgu.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include "platform.h"
#include "gs_mem.h"
#include "snd_me.h"


extern unsigned char ps2_image[];
extern unsigned char psp_spr[];
extern unsigned int psp_gp_base;
void psp_vram_check(void);   /* main.c */
extern volatile unsigned int psp_frame;
extern volatile int psp_stage, psp_in_race;   /* main.c: muestras para cuelgues */

#define PS2_IMAGE_BASE 0x00100000u
#define PS2_IMAGE_END  0x0024B010u

/* ------------------------------------------------------------------------------------------ */
/* Pantalla                                                                                     */
/* ------------------------------------------------------------------------------------------ */
#define SCR_W 480
#define SCR_H 272
#define BUF_W 512

/* 384 KB de lista GU (los vértices van aparte). sceGuStart escribe sus primeras órdenes sin caché; el resto se escribe con
 * caché (list_cached): cada palabra suelta sin caché es un viaje a la memoria, y son miles por cuadro. */
static unsigned int __attribute__((aligned(64))) g_list[0x18000];
static int g_gu_ready;
extern struct { u32 *start, *current; int parent; } *gu_list;   /* la de sceGu: para escribir órdenes sin una llamada por cada una */

/* Llamar después de cada sceGuStart: la lista salta 256 bytes (una línea de caché nunca se escribe de las dos formas) y sigue con
 * caché. Lo escrito se baja a la memoria cada vez que se le avisa al GE hasta dónde puede leer. */
#define LIST_HEAD 64
static u32 *g_list_wb[2];   /* desde dónde falta bajar: los dos últimos avisos */
static void list_cached(u32 *list) {
    u32 *w = gu_list->current, *n = list + LIST_HEAD, a = (u32)n & 0x0FFFFFFF;
    if (w > (u32 *)((u32)list | 0x40000000) + LIST_HEAD - 2) return;   /* no pasa: sigue sin caché */
    w[0] = 0x10000000u | (a >> 8 & 0xF0000);
    w[1] = 0x08000000u | (a & 0xFFFFFF);
    gu_list->start = list;
    gu_list->current = g_list_wb[0] = g_list_wb[1] = n;
}
int __real_sceGeListUpdateStallAddr(int qid, void *stall);
#ifndef GE_SERIE
static const int g_ge_hold = 0;
#else
static int g_ge_hold;
#endif
/* Todos los avisos al GE pasan por aquí (link_game.py). sceGuGetMemory avisa antes de que se llene lo que reserva: por eso se
 * baja también el tramo anterior. */
int __wrap_sceGeListUpdateStallAddr(int qid, void *stall) {
    u32 *w = gu_list->current;
    if (!((u32)w & 0x40000000)) {
        if (w > g_list_wb[0]) sceKernelDcacheWritebackRange(g_list_wb[0], (u8 *)w - (u8 *)g_list_wb[0]);
        g_list_wb[0] = g_list_wb[1];
        g_list_wb[1] = w;
    }
    return g_ge_hold ? 0 : __real_sceGeListUpdateStallAddr(qid, stall ? (void *)((u32)stall | 0x40000000) : 0);
}

#ifdef GE_SERIE
/* GE_SERIE=1 link_game.py: el GE no arranca hasta cerrar la lista, así la CPU y el GE nunca trabajan a la vez. */
#define GE_HOLD(v) (g_ge_hold = (v))
#else
#define GE_HOLD(v) ((void)0)
#endif

/* Sombra dinámica: el juego dibuja la silueta del auto en un bit del alfa de una esquina del framebuffer (con FBMSK) y luego la lee como textura T8H. Aquí la silueta va a un buffer aparte de RT_W x RT_W, con el
 * stencil como alfa, y esa es la textura. */
#define RT_W 128
/* Cuadro de PS2: 512x224 (medio alto, un campo). La escala sale de aquí y no del SCISSOR, que el juego achica para
 * recortar textos. La silueta de la sombra sí toma el tamaño de su recorte. */
#define PS2_W 512
static int g_ps2_h = 224;   /* las pantallas de carga usan 448 líneas */
#define PS2_H g_ps2_h
#define RT_VRAM ((void *)(BUF_W * SCR_H * 10))   /* detrás de los dos cuadros y del Z */
static void *g_draw_buf;   /* framebuffer del cuadro en curso */
static int g_ge_rt;        /* el GE está puesto para dibujar la silueta */
int g_rt;                  /* los registros piden la silueta (vu1_native.inc lo mira antes de dibujar) */

static void present_init(void);   /* presenta.inc */
static void gu_init(void) {
    sceKernelDcacheWritebackInvalidateAll();   /* la lista GU se escribe sin caché: que no quede nada pendiente encima */
    sceGuInit();
    sceGuStart(GU_DIRECT, g_list);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, BUF_W);
    sceGuDispBuffer(SCR_W, SCR_H, (void *)(BUF_W * SCR_H * 4), BUF_W);
    sceGuDepthBuffer((void *)(BUF_W * SCR_H * 8), BUF_W);
    sceGuOffset(2048 - SCR_W / 2, 2048 - SCR_H / 2);
    sceGuViewport(2048, 2048, SCR_W, SCR_H);
    sceGuScissor(0, 0, SCR_W, SCR_H);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_CULL_FACE);
    sceGuShadeModel(GU_SMOOTH);
    /* modo 3D (psp_fx_begin3): Z invertido como en el GS, cerca = 65535 */
    sceGuDepthRange(65535, 0);
    sceGuEnable(GU_CLIP_PLANES);
    sceGuTexScale(1, 1);
    sceGuTexOffset(0, 0);
    {
        static ScePspFMatrix4 __attribute__((aligned(16))) id = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
        sceGuSetMatrix(GU_VIEW, &id);
        sceGuSetMatrix(GU_MODEL, &id);
    }
    sceGuFinish();
    sceGuSync(0, 0);
    sceDisplayWaitVblankStart();
    present_init();
    sceGuDisplay(GU_TRUE);
    g_gu_ready = 1;
}

/* ------------------------------------------------------------------------------------------ */
/* Estadísticas (para saber qué trae cada cuadro)                                              */
/* ------------------------------------------------------------------------------------------ */
#if defined(AUTO_TRACE) || defined(GS_COUNT)
#define GS_DIAG 1   /* estadísticas y trazas que cuestan por vértice o por registro */
#endif
static struct {
    u32 tags, direct_qw, gif_tags, image_qw, mscal, unpack, mpg, bad;
    u32 prims[8];
    u32 regs[0x64];    /* escrituras por registro del GS */
    u32 tme, ctxt2;    /* vértices con textura y con contexto 2 */
    u32 draws, projs, shadows;
    u32 list_restarts; /* veces que se vació la lista de sceGu a mitad de cuadro */
#ifdef GS_DIAG
    struct { u32 n, a0, abe, tme; float x0, x1, y0, y1; int rx0, rx1, ry0, ry1; u32 z0, z1; } cx[2];  /* por contexto */
#endif
    u32 mscal_addr[4];
} st;
static u32 g_frame;
#ifdef GS_COUNT   /* trabajo por cuadro, promedio de 60 */
static struct { u32 cut[8], sync, bind, dcalls, dbytes, stall, words, vtx, regs, frames; } cn;
#define CN(x, k) (cn.x += (k))
#else
#define CN(x, k) ((void)0)
#endif
enum { CUT_LOTE, CUT_TEX, CUT_PRUEBA, CUT_MEZCLA, CUT_RECORTE, CUT_PROY, CUT_SOMBRA };   /* por qué se corta un lote */
u32 psp_frame_count(void) { return g_frame; }
static u32 st_prev_ctx2;   /* cuadros con contexto 2 vistos (la carrera) */

/* ------------------------------------------------------------------------------------------ */
/* Estado del GS y lotes de vértices                                                            */
/* ------------------------------------------------------------------------------------------ */
#include "gs_fast.h"
int psp_prof_on;
u32 psp_nverts(void);
/* Los vértices se escriben una sola vez, en la reserva de donde los lee el GE. Se reutiliza en cada cuadro. */
#define VPOOL (20 * 1024)   /* las mallas estáticas no pasan por aquí (geo.inc); si se llena, se vacía a mitad de cuadro */
#define IPOOL (72 * 1024)
static Vtx __attribute__((aligned(64))) g_vpool[VPOOL];
#ifdef GU_CHECK
static void gu_check(int tri);
int tex_bad(const gs_tex_t *t);
extern u32 psp_vu1_pc;
#endif
static unsigned short __attribute__((aligned(64))) g_ipool[IPOOL];
Vtx *g_batch = g_vpool;
unsigned short *g_idx = g_ipool;   /* los triángulos van indexados: en las tiras cada vértice va una sola vez */
int g_batch_n, g_idx_n;
static int g_batch_prim = -1;   /* tipo GU del lote abierto */

/* Registros que el GS tiene por contexto (PRIM.CTXT elige 1 o 2). */
typedef struct {
    unsigned long long tex0;   /* TEX0 */
    u32 tex1, clamp;           /* TEX1, CLAMP */
    unsigned long long mip1;   /* MIPTBP1: niveles 1 a 3 */
    unsigned long long alpha;  /* ALPHA (FIX en los bits 32-39) */
    u32 test;                  /* TEST: prueba de alfa y de Z */
    u32 fbmsk;                 /* FRAME.FBMSK: bits del color que no se escriben */
    unsigned long long zbuf;   /* ZBUF: formato y máscara de Z */
    int ofx, ofy;              /* XYOFFSET, en 1/16 de píxel */
} GsCtx;

static struct {
    u32 prim;          /* tipo de PRIM + atributos efectivos (de PRIM o de PRMODE según PRMODECONT) */
    u32 prim_attr, prmode_attr, prmodecont;
    u32 rgba;          /* último RGBAQ (formato PS2: R en el byte bajo) */
    float s, t, q;
    float u, v;
    GsCtx c[2];
    int scax0, scay0, scax1, scay1;  /* SCISSOR_1: rectángulo visible, en píxeles de PS2 */
    Vtx q3[3];         /* cola de vértices para tiras y abanicos */
    int qn;
    u32 texa;          /* TEXA (TA0 | AEM<<15 | TA1<<16) */
    int tex_on;
    int tex_rt;                /* la textura es un framebuffer (efecto con el cuadro anterior): no se dibuja */
    const gs_tex_t *tex;
} gs = { .prmodecont = 1, .c = { { .ofx = 2048 << 4, .ofy = 2048 << 4 }, { .ofx = 2048 << 4, .ofy = 2048 << 4 } },
         .scax1 = PS2_W - 1, .scay1 = 223 };
#define CX (gs.c[(gs.prim >> 9) & 1])   /* contexto activo */

static u32 g_fx_gen = 1;  /* cambia cuando algo de lo que calcula psp_fx_begin cambia */
static int g_in_frame;   /* hay una lista de sceGu abierta */

/* Los registros del GS solo se anotan; state_sync, antes de cada dibujo, compara lo que piden con lo que el GE ya tiene
 * puesto y corta el lote solo si algo cambia de verdad. */
int g_dirty = 1;   /* 1: cualquier cosa; 2: solo la textura (geo_tex) */
typedef struct { unsigned long long tex0, mip; u32 texa, mode, gen; } TexKey;
static struct {
    unsigned long long scis;
    u32 blend, zt, at, mask;          /* prueba de Z, de alfa y máscara de color */
    int tme;                   /* GU_TEXTURE_2D */
    TexKey tk;                 /* textura puesta, y si se pudo poner */
    int tex_ok;
    u32 clut_id, tmode, tfunc, tfilt, twrap;
    float zk;                  /* escala de Z del lote abierto */
    u32 fx[4];                 /* de lo que depende GsFx */
} ge;
#define RT_WANT (CX.fbmsk == 0xBFFFFFFF)   /* solo el bit 6 del alfa: así marca el juego la silueta */

/* Volcado de un cuadro (gsdump.bin junto al EBOOT): registros (tipo 0: reg, valor) y vértices (tipo 1: prim, x, y,
 * z, rgba, u/s, v/t, q) para analizarlo en la PC con psp/tools/gsdump.py. */
static u32 *g_dump;
int psp_gs_dumping;   /* vu1.c vuelca su memoria mientras vale 1 */

/* Escribe un archivo de diagnóstico junto al EBOOT (dos bloques seguidos). */
void psp_dump_file(const char *name, const void *a, unsigned n, const void *b, unsigned m) {
    char path[300];
    snprintf(path, sizeof path, "%s/%s", g_dir, name);
    SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0)
        return;
    sceIoWrite(fd, a, n);
    if (m)
        sceIoWrite(fd, b, m);
    sceIoClose(fd);
}
static u32 g_dump_n, g_dump_max;
#define dump_rec(...) (__builtin_expect(g_dump != 0, 0) ? dump_rec_(__VA_ARGS__) : (void)0)
static void dump_rec_(u32 type, u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 g, u32 h) {
    if (!g_dump || g_dump_n + 9 > g_dump_max)
        return;
    u32 *w = g_dump + g_dump_n;
    w[0] = type; w[1] = a; w[2] = b; w[3] = c; w[4] = d; w[5] = e; w[6] = f; w[7] = g; w[8] = h;
    g_dump_n += 9;
}

static int g_batch_3d;             /* el lote abierto va en modo 3D */
static float g_za, g_zb;           /* Z = a + b / W del lote 3D */
static float g_proj_zz, g_proj_zw; /* lo que tiene puesto el GE; zw = 0: nada */
/* AFAIL = FB_ONLY: el píxel que no pasa la prueba de alfa pinta pero no escribe Z. El GE solo sabe descartar, así que se
 * dibuja dos veces: los que pasan, con Z, y el resto, sin Z. */
static int g_two_pass, g_af_fail, g_af_pass, g_af_ref;

/* Z de 24 (o 32, 16) bits del GS al Z de 16 bits. El plano cercano del juego está casi pegado a la cámara (W = 0.005 a
 * 0.007) y lo visible empieza en W = 0.1: todo cae en el 2 % más bajo del rango. Con 24 bits alcanza; quedándose solo con
 * los 16 de arriba, un auto entero ocupa 100 niveles y las capas pegadas (sombra, reflejo, piso) se pelean. Por eso se
 * multiplica por Z_GAIN: el plano cercano pasa a W = 0.08 en carrera (la cámara del parachoques ve el piso desde 0.105; con
 * 32 se le corta abajo) y a 0.12 en la selección de auto. Los vértices 2D más cercanos se topan en 65535. */
#define Z_GAIN 16
static float z_scale(void) {
    u32 zf = (CX.zbuf >> 24) & 0xF;
    return zf == 0 ? Z_GAIN / 65536.0f : zf == 1 ? Z_GAIN / 256.0f : 1.0f;
}

static void proj_apply(void) {
    float zk = ge.zk, zz = (32767.0f - zk * g_za) / 32768.0f, zw = -zk * g_zb / 32768.0f;
    if (zz == g_proj_zz && zw == g_proj_zw)
        return;
    g_proj_zz = zz; g_proj_zw = zw;
    ScePspFMatrix4 __attribute__((aligned(16))) m = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, zz, 1 }, { 0, 0, zw, 0 } };
    sceGuSetMatrix(GU_PROJECTION, &m);
    st.projs++;
}

/* Órdenes del GE escritas aquí mismo: lo mismo que sceGuEnable, sceGuDepthFunc, etc., sin llamar por cada una. */
#define GW(cmd, arg) (*w++ = (u32)(cmd) << 24 | ((u32)(arg) & 0xFFFFFF))
#define GL_OPEN u32 *w = gu_list->current
#define GL_CLOSE (gu_list->current = (void *)w)
enum { GE_TEXTURE = 0x1E, GE_BLEND = 0x21, GE_ATEST, GE_ZTEST, GE_ZMASK = 0xE7 };

static int g_geo_on;       /* el GE tiene puestas matrices y luces de una malla estática (geo.inc) */
void psp_geo_off(void);

/* Los dibujos se le entregan al GE en grupos: una sola escritura de caché y un solo aviso (syscall) por grupo. */
static Vtx *g_pend_v = g_vpool;             /* desde aquí falta escribir la caché */
static unsigned short *g_pend_i = g_ipool;
static int g_pend_n;

static void pend_write(void) {
    u32 nv = (u8 *)(g_batch + g_batch_n) - (u8 *)g_pend_v, ni = (u8 *)(g_idx + g_idx_n) - (u8 *)g_pend_i;
    if (nv + ni >= 16 * 1024) {             /* más que la caché entera */
        sceKernelDcacheWritebackAll();
        CN(dcalls, 1);
    } else {
        if (nv) sceKernelDcacheWritebackRange(g_pend_v, nv);
        if (ni) sceKernelDcacheWritebackRange(g_pend_i, ni);
        CN(dcalls, 2);
    }
    CN(dbytes, nv + ni);
    g_pend_n = 0;
}

/* Manda lo que hay, espera al GE y empieza la lista y las reservas de nuevo (el estado del GE se conserva). */
static void list_restart(void) {
    pend_write();
    GE_HOLD(0);
    CN(words, sceGuCheckList() / 4);
    sceGuFinish();
    psp_stage = 3;
    sceGuSync(0, 0);
    psp_stage = 2;
    sceGuStart(GU_DIRECT, g_list);
    list_cached((u32 *)g_list);
    if (g_ge_rt)   /* sceGuStart vuelve a poner la pantalla: a media silueta, el resto salía en su esquina */
        sceGuDrawBufferList(GU_PSM_8888, RT_VRAM, RT_W);
    GE_HOLD(1);
    g_batch = g_pend_v = g_vpool;
    g_idx = g_pend_i = g_ipool;
    st.list_restarts++;
}

extern int psp_geo_hide;   /* geo.inc */
void psp_geo_frame(void);
#include "presenta.inc"

/* gs_mem.c va a reutilizar la memoria de las texturas: el GE tiene que terminar con las que ya se dibujaron. */
void psp_ge_drain(void) {
    if (!g_in_frame)
        ge_wait_("texturas");
    else if (!g_batch_n)
        list_restart();
}

static void batch_flush(void) {
    if (g_batch_n == 0 || !g_in_frame)
        return;
    if (g_geo_on) {
        psp_geo_off();
        g_geo_on = 0;
    }
    const int fmt = GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF |
                    (g_batch_3d ? GU_TRANSFORM_3D : GU_TRANSFORM_2D);
    if (g_batch_3d)
        proj_apply();
    if (g_ge_rt)   /* un sprite limpia; los triángulos son la silueta */
        sceGuStencilFunc(GU_ALWAYS, g_batch_prim == GU_SPRITES ? 0 : 0xFF, 0xFF);
    int tri = g_batch_prim == GU_TRIANGLES;
    if (!tri || g_idx_n) {
        st.draws++;
#ifdef GU_CHECK
        gu_check(tri);
#endif
        int vt = tri ? fmt | GU_INDEX_16BIT : fmt, n = tri ? g_idx_n : g_batch_n;
        /* Marcador, textos y menús van pegados a la cámara y se pintan en orden (letra sobre su sombra): una sola pasada, sin
         * Z ni prueba de alfa. */
        int two = g_two_pass && !g_ge_rt;
        int flat = two && !g_batch_3d && g_batch[0].z >= 65535.0f && g_batch[g_batch_n - 1].z >= 65535.0f;
        if (flat) {
            sceGuDisable(GU_ALPHA_TEST);
            sceGuDepthMask(GU_TRUE);
            two = 0;
        }
        for (int pass = two; pass >= 0; pass--) {
            if (pass == 0 && (++g_pend_n >= 8 || (u8 *)(g_batch + g_batch_n) - (u8 *)g_pend_v >= 24 * 1024)) {
                pend_write();
                sceGuDrawArray(g_batch_prim, vt, n, tri ? g_idx : 0, g_batch);
                CN(stall, 1);
                g_pend_v = g_batch + g_batch_n;
                g_pend_i = g_idx + ((g_idx_n + 1) & ~1);
            } else {   /* lo mismo que sceGuDrawArray, sin avisar al GE todavía */
                sceGuSendCommandi(0x12, vt);
                if (tri) {
                    sceGuSendCommandi(0x10, ((u32)g_idx >> 8) & 0xF0000);
                    sceGuSendCommandi(0x02, (u32)g_idx);
                }
                sceGuSendCommandi(0x10, ((u32)g_batch >> 8) & 0xF0000);
                sceGuSendCommandi(0x01, (u32)g_batch);
                sceGuSendCommandi(0x04, g_batch_prim << 16 | n);
            }
            if (two) {   /* tras la primera, el estado de la segunda; tras la segunda, el normal */
                sceGuAlphaFunc(pass ? g_af_fail : g_af_pass, g_af_ref, 0xFF);
                sceGuDepthMask(pass ? GU_TRUE : GU_FALSE);
            }
        }
        if (flat) {
            sceGuEnable(GU_ALPHA_TEST);
            sceGuDepthMask(GU_FALSE);
        }
        g_batch += g_batch_n;
        g_idx += (g_idx_n + 1) & ~1;
    }
    g_batch_n = g_idx_n = 0;
    /* si no queda lugar en la lista o en las reservas, se manda lo que hay y se empieza de nuevo */
    if ((u32)sceGuCheckList() + 0x10000 > sizeof g_list || g_batch + BATCH_MAX > g_vpool + VPOOL ||
        g_idx + IDX_MAX > g_ipool + IPOOL)
        list_restart();
}

#ifdef GU_CHECK
/* GU_CHECK=1 link_game.py: antes de cada dibujo revisa lo que leerá el GE. PPSSPP no avisa de esto y en la consola un
 * dato inválido puede congelarla. */
static void gu_check(int tri) {
    static u32 said, worst;
    const char *why = 0;
    int k = 0;
    for (int i = 0; tri && i < g_idx_n && !why; i++)
        if (g_idx[i] >= g_batch_n) why = "índice fuera del lote", k = i;
    float big = 0;
    const u32 *w = (const u32 *)g_batch;
    for (int i = 0; i < g_batch_n && !why; i++, w += sizeof(Vtx) / 4)
        for (int j = 0; j < (int)sizeof(Vtx) / 4; j++) {
            if (j == 2) continue;   /* color */
            if ((w[j] & 0x7F800000) == 0x7F800000) { why = "vértice con NaN o infinito", k = i * 10 + j; break; }
            float a = __builtin_fabsf(((const float *)w)[j]);
            if (j > 2 && a > big) big = a;
        }
    if (big > worst * 2.0f + 1000) {
        worst = big;
        psp_log("gu_check: coordenada mayor %g (3D %d, prim %d)", big, g_batch_3d, g_batch_prim);
    }
    if (gs.tex_on && !why && tex_bad(gs.tex)) why = "textura fuera de la reserva";
    if (why && said++ < 40)
        psp_log("gu_check: %s [%d] cuadro %u, vu %03x, 3D %d, prim %d, %d vértices, %d índices", why, k, g_frame, psp_vu1_pc,
                g_batch_3d, g_batch_prim, g_batch_n, g_idx_n);
}
#endif

static void batch_need(int gu_prim, int n) {
    if (gu_prim != g_batch_prim || g_batch_3d || g_batch_n + n > BATCH_MAX || g_idx_n + n > IDX_MAX) {
        CN(cut[CUT_LOTE], g_batch_n != 0);
        batch_flush();
        g_batch_3d = 0;
        g_batch_prim = gu_prim;
    }
}

static void apply_blend(void) {
    if (g_ge_rt || !(gs.prim & (1 << 6))) {           /* ABE apagado */
        GL_OPEN;
        GW(GE_BLEND, 0);
        GL_CLOSE;
        return;
    }
    /* GS: (A - B) * C + D, con A, B, D en {Cs, Cd, 0} y C en {As, Ad, FIX}. Se pasa a coeficientes de Cs y de Cd
     * (k*C + uno) y de ahí a sceGuBlendFunc. 0x80 es 1.0 en alfa y en FIX. */
    u32 al = (u32)CX.alpha, fa = al & 3, fb = (al >> 2) & 3, fc = (al >> 4) & 3, fd = (al >> 6) & 3;
    u32 fix = (u32)(CX.alpha >> 32) & 0xFF;
    fix = fix >= 0x80 ? 0xFF : fix * 2;
    int ks = (fa == 0) - (fb == 0), os = (fd == 0);   /* Cs: ks*C + os */
    int kd = (fa == 1) - (fb == 1), od = (fd == 1);   /* Cd: kd*C + od */
    int cf = fc == 0 ? GU_SRC_ALPHA : fc == 1 ? GU_DST_ALPHA : GU_FIX;
    int cfi = fc == 0 ? GU_ONE_MINUS_SRC_ALPHA : fc == 1 ? GU_ONE_MINUS_DST_ALPHA : GU_FIX;
    u32 fixc = fix * 0x010101, fixi = (0xFF - fix) * 0x010101;
    int op = GU_ADD;
    if (ks < 0 && os == 0) { op = GU_REVERSE_SUBTRACT; ks = 1; }   /* Cd*... - Cs*C */
    else if (kd < 0 && od == 0) { op = GU_SUBTRACT; kd = 1; }      /* Cs*... - Cd*C */
    int sf, df;
    u32 sx = 0, dx = 0;
#define COEF(k, o, f, x)                                                     \
    if ((k) == 0) { f = GU_FIX; x = (o) ? 0xFFFFFF : 0; }                    \
    else if ((k) > 0 && !(o)) { f = cf; x = fixc; }                          \
    else if ((k) < 0 && (o)) { f = cfi; x = fixi; }                          \
    else { f = GU_FIX; x = 0xFFFFFF; }   /* 1 + C: se aproxima a 1 */
    COEF(ks, os, sf, sx)
    COEF(kd, od, df, dx)
#undef COEF
    GL_OPEN;
    GW(GE_BLEND, 1); GW(0xDF, op << 8 | df << 4 | sf); GW(0xE0, sx); GW(0xE1, dx);
    GL_CLOSE;
#ifdef GS_DIAG
    {   /* traza: cada ALPHA distinto, una vez */
        static unsigned long long seen[24];
        int k = 0;
        while (k < 24 && seen[k] && seen[k] != (CX.alpha | 1ull << 63))
            k++;
        if (k < 24 && !seen[k]) {
            seen[k] = CX.alpha | 1ull << 63;
            psp_log("gs: mezcla %llx -> op %d src %d dst %d fix %06x %06x", CX.alpha, op, sf, df, (unsigned)sx, (unsigned)dx);
        }
    }
#endif
}

/* SCISSOR de PS2 llevado a la pantalla de PSP. */
static void scissor_apply(void) {
    int x0 = gs.scax0 * SCR_W / PS2_W, y0 = gs.scay0 * SCR_H / PS2_H;
    int x1 = ((gs.scax1 + 1) * SCR_W + PS2_W - 1) / PS2_W, y1 = ((gs.scay1 + 1) * SCR_H + PS2_H - 1) / PS2_H;
    if (x1 > SCR_W) x1 = SCR_W;
    if (y1 > SCR_H) y1 = SCR_H;
    if (PS2_H == 448 && gs.scax0 == 0 && gs.scay0 == 0 && gs.scax1 >= PS2_W - 1 && gs.scay1 == 223)
        y1 = SCR_H;   /* gfx_clear_screen siempre pide 224 líneas: aquí es el cuadro entero, no su mitad de arriba */
    if (x0 >= x1 || y0 >= y1) { x0 = y0 = 0; x1 = y1 = 1; }
    sceGuScissor(x0, y0, x1 - x0, y1 - y0);
}

/* Entra o sale de la silueta de la sombra (buffer aparte). El resto del estado se vuelve a poner entero. */
static void rt_switch(int rt) {
    g_ge_rt = rt;
    ge.scis = ~0ull;
    ge.blend = ge.zt = ge.at = ~0u;
    ge.mask = ~CX.fbmsk;
    ge.tk.gen = 0;   /* la textura puede ser la silueta que se acaba de dibujar */
    if (rt) {
        st.shadows++;
        sceGuDrawBufferList(GU_PSM_8888, RT_VRAM, RT_W);
        sceGuOffset(2048 - RT_W / 2, 2048 - RT_W / 2);
        sceGuViewport(2048, 2048, RT_W, RT_W);
        sceGuScissor(0, 0, RT_W, RT_W);
        sceGuPixelMask(0);
        sceGuDisable(GU_DEPTH_TEST);
        sceGuDepthMask(GU_TRUE);
        sceGuDisable(GU_ALPHA_TEST);
        sceGuEnable(GU_STENCIL_TEST);
        sceGuStencilOp(GU_REPLACE, GU_REPLACE, GU_REPLACE);
    } else {
        sceGuDisable(GU_STENCIL_TEST);
        sceGuDrawBufferList(GU_PSM_8888, g_draw_buf, BUF_W);
        sceGuOffset(2048 - SCR_W / 2, 2048 - SCR_H / 2);
        sceGuViewport(2048, 2048, SCR_W, SCR_H);
    }
}

/* Prueba de Z (TEST y ZBUF). En el GS una z mayor está más cerca. */
static void apply_ztest(u32 k) {
    GL_OPEN;
    GW(GE_ZTEST, k & 1);                   /* ZTE */
    if (k & 1) {
        static const unsigned char zf[4] = { GU_NEVER, GU_ALWAYS, GU_GEQUAL, GU_GREATER };
        GW(0xDE, zf[(k >> 1) & 3]);
        GW(GE_ZMASK, k >> 3 & 1);          /* ZMSK: no escribe Z */
    }
    GL_CLOSE;
}

static void apply_atest(u32 t) {
    g_two_pass = t >> 12;
    GL_OPEN;
    GW(GE_ATEST, t != 0);
    if (t) {
        static const unsigned char af[8] = { GU_NEVER, GU_ALWAYS, GU_LESS, GU_LEQUAL, GU_EQUAL, GU_GEQUAL, GU_GREATER, GU_NOTEQUAL };
        u32 ref = (t >> 4) & 0xFF;
        ref = ref >= 0x80 ? 0xFF : ref * 2;
        if (g_two_pass && ref == 0xFF)
            ref = 0xF8;   /* opaco = 0x80; margen para el redondeo del GE al multiplicar textura y color */
        g_af_pass = af[(t >> 1) & 7];
        static const unsigned char no[8] = { GU_ALWAYS, GU_NEVER, GU_GEQUAL, GU_GREATER, GU_NOTEQUAL, GU_LESS, GU_LEQUAL, GU_EQUAL };
        g_af_fail = no[(t >> 1) & 7];
        g_af_ref = ref;
        GW(0xDB, 0xFF << 16 | ref << 8 | g_af_pass);
    }
    GL_CLOSE;
}

/* Z del GS a los 16 bits del buffer de PSP, según el formato de ZBUF. */
static float conv_z(u32 z) {
    u32 zf = (CX.zbuf >> 24) & 0xF;
    float r = zf == 0 ? (float)(int)(z >> 8) * (ge.zk * 256) : (float)(int)(z & (zf == 1 ? 0xFFFFFF : 0xFFFF)) * ge.zk;
    return r > 65535.0f ? 65535.0f : r;
}

/* PRIM efectivo: el tipo siempre de PRIM; los atributos (bits 3-10) de PRIM si PRMODECONT.AC = 1, si no de PRMODE. */
static void prim_update(void) {
    u32 np = (gs.prim & 7) | (gs.prmodecont & 1 ? gs.prim_attr : gs.prmode_attr);
    if (np != gs.prim) {
        if ((np ^ gs.prim) & (0x10 | 0x40 | 0x200))   /* TME, ABE, CTXT */
            g_dirty |= 1;
        gs.prim = np;
        g_rt = RT_WANT;
    }
}

static void set_prim(u32 v) {   /* el lote abierto sigue si los atributos no cambian (el tipo lo ve batch_need) */
    gs.prim = (gs.prim & ~7u) | (v & 7);
    gs.prim_attr = v & 0x7F8;
    gs.qn = 0;
    prim_update();
}

/* Tamaño de PS2 de la textura de TEX0 y cuánto se reduce para PSP (máximo 512). */
static void tex_dims(unsigned long long tex0, float *tw, float *th, int *shift) {
    u32 w = 1u << ((tex0 >> 26) & 0xF), h = 1u << ((tex0 >> 30) & 0xF);
    if (((tex0 >> 20) & 0x3F) == 0x1B)   /* la silueta de la sombra */
        w = h = RT_W;
    if (w > 1024) w = 1024;
    if (h > 1024) h = 1024;
    int sh = 0;
    while ((w >> sh) > 512 || (h >> sh) > 512)
        sh++;
    *tw = (float)(w >> sh);
    *th = (float)(h >> sh);
    *shift = sh;
}

/* MODULATE del GS: textura * color / 0x80, o sea el doble que en el GE. */
#ifndef GU_FRAGMENT_2X
#define GU_FRAGMENT_2X 21
#endif
static void tex_2x(void) {
    if (((CX.tex0 >> 35) & 3) != 1) sceGuEnable(GU_FRAGMENT_2X);
    else sceGuDisable(GU_FRAGMENT_2X);
}

/* Pone en el GE la textura de TEX0. */
static int tex_bind(u32 tpsm) {
    CN(bind, 1);
    if (tpsm == 0x1B) {
        static const gs_tex_t rt = { .w = RT_W, .h = RT_W };
        gs.tex = &rt;
        ge.tmode = ge.tfunc = ge.tfilt = ge.twrap = ~0u;
        sceGuTexMode(GU_PSM_8888, 0, 0, 0);
        sceGuTexImage(0, RT_W, RT_W, RT_W, (u8 *)sceGeEdramGetAddr() + (u32)RT_VRAM);
        tex_2x();
        sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuTexFlush();
        return 1;
    }
    /* MMIN 2-5 usa mipmaps; el GE elige el nivel por el tamaño en pantalla */
    u32 mmin = (CX.tex1 >> 6) & 7, mxl = mmin >= 2 ? (CX.tex1 >> 2) & 7 : 0;
    const gs_tex_t *x = gs_tex_get(CX.tex0, gs.texa, mxl, CX.mip1);
    if (!x)
        return 0;
    gs.tex = x;
    const u32 psm = !x->clut ? GU_PSM_8888 : x->clut_n == 16 ? GU_PSM_T4 : GU_PSM_T8;
    GL_OPEN;
    u32 k = psm << 8 | x->levels;
    if (k != ge.tmode) {
        ge.tmode = k;
        GW(0xC2, (x->levels - 1) << 16 | 1); GW(0xC3, psm);   /* todas van en el orden por bloques de la PSP (swizzle) */
        if (x->levels > 1) GW(0xC8, GU_TEXTURE_AUTO);
    }
    for (const u32 *c = x->cmd, *e = c + x->cmd_n; c < e;) *w++ = *c++;
    if (x->clut && ge.clut_id != x->clut_id) {   /* índices de 4 u 8 bits con paleta, tal cual */
        const u32 a = (u32)x->clut;
        ge.clut_id = x->clut_id;
        GW(0xC5, 0xFF << 8 | GU_PSM_8888);
        GW(0xB0, a);
        GW(0xB1, a >> 8 & 0x0F0000);
        GW(0xC4, x->clut_n / 8);
    }
    int lin = (CX.tex1 >> 5) & 1, fmin = lin ? GU_LINEAR : GU_NEAREST;
    if (x->levels > 1) {
        static const unsigned char mip[4] = { GU_NEAREST_MIPMAP_NEAREST, GU_NEAREST_MIPMAP_LINEAR, GU_LINEAR_MIPMAP_NEAREST,
                                              GU_LINEAR_MIPMAP_LINEAR };
        fmin = mip[(mmin - 2) & 3];
    }
    k = (lin ? GU_LINEAR : GU_NEAREST) << 8 | fmin;
    if (k != ge.tfilt) { ge.tfilt = k; GW(0xC6, k); }
    k = CX.clamp & 0xF;
    if (k != ge.twrap) {
        ge.twrap = k;
        GW(0xC7, (k >> 2 ? GU_CLAMP : GU_REPEAT) << 8 | (k & 3 ? GU_CLAMP : GU_REPEAT));
    }
    GW(0xCB, 0);   /* vacía la caché de textura */
    GL_CLOSE;
    k = (u32)(CX.tex0 >> 34) & 7;
    if (k != ge.tfunc) {
        ge.tfunc = k;
        tex_2x();
        sceGuTexFunc((k >> 1) == 1 ? GU_TFX_REPLACE : GU_TFX_MODULATE, k & 1 ? GU_TCC_RGBA : GU_TCC_RGB);
    }
#ifdef GS_DIAG
    {   /* traza: cada combinación de filtro y borde, una vez */
        static u32 seen[48][2];
        u32 t1 = CX.tex1 & 0xFFF, cl = CX.clamp & 0xF, key = t1 | cl << 12 | (CX.tex0 >> 20 & 0x3F) << 16 | 1u << 31;
        int k = 0;
        while (k < 48 && seen[k][0] && seen[k][0] != key) k++;
        if (k < 48 && !seen[k][0]) {
            seen[k][0] = key;
            psp_log("tex: modo tex1 %08x (mxl %u mag %u min %u) clamp %08x psm %02x %dx%d tbp %x", (unsigned)CX.tex1,
                    (unsigned)(t1 >> 2 & 7), (unsigned)(t1 >> 5 & 1), (unsigned)(t1 >> 6 & 7), (unsigned)CX.clamp,
                    (unsigned)(CX.tex0 >> 20 & 0x3F), gs.tex->w, gs.tex->h, (unsigned)CX.tex0 & 0x3FFF);
        }
    }
#endif
    return 1;
}

/* Lo que cada parte del estado pide, en una palabra (ver state_sync). */
#define KEY_BLEND(c) (((u32)(c)->alpha & 0xFF) | ((u32)((c)->alpha >> 32) & 0xFF) << 8 | 0x10000)
#define KEY_SCIS ((u32)(gs.scax0 | gs.scay0 << 16) | (unsigned long long)(gs.scax1 | gs.scay1 << 12 | (g_ps2_h == 448) << 24) << 32)
#define KEY_ZT(t, zmsk) ((t) & 0x10000 ? 1 | ((t) >> 16 & 6) | (zmsk) << 3 : 0)
#define KEY_AT(t, afail, zmsk) (!((t) & 1) || (afail) >= 2 ? 0 : (afail) == 0 ? (t) & 0xFFF : ((t) & 0x10000) && !(zmsk) ? ((t) & 0xFFF) | 0x1000 : 0)

/* Lleva al GE lo que piden los registros del GS. Solo dentro de un cuadro y con g_dirty puesto. */
static __attribute__((noinline)) void state_sync(void) {
    const GsCtx *c = &CX;
    int want = (gs.prim >> 4) & 1, rt = RT_WANT, tex = 0;
    u32 tbp = c->tex0 & 0x3FFF, tpsm = (c->tex0 >> 20) & 0x3F, t = c->test;
    g_dirty = 0;
    CN(sync, 1);
    /* Texturas leídas de los framebuffers (0x000 y 0x700) o del Z: el juego dibuja con el cuadro anterior (estela,
     * brillo). Aquí no se dibuja en la memoria del GS, así que ahí hay basura: esos dibujos se saltan. */
    gs.tex_rt = want && tbp < 0x1500 && tpsm <= 0x02;
    if (gs.tex_rt) {
        static int said;
        if (!said++)
            psp_log("gs: se salta un dibujo con textura de framebuffer (tbp %x psm %02x)", (unsigned)tbp, (unsigned)tpsm);
        g_dirty |= 1;   /* no se puso nada: se vuelve a mirar en el dibujo siguiente */
        return;
    }
    u32 blend = rt || !(gs.prim & 0x40) ? 0 : KEY_BLEND(c);
    unsigned long long scis = KEY_SCIS;
    /* AFAIL: 0 descarta el píxel; 1 (FB_ONLY) lo pinta sin escribir Z, en dos pasadas (bit 12 de at; ver g_two_pass) salvo que
     * no haya Z que escribir; 3 (RGB_ONLY) es la sombra, cuyo alfa nunca llega al umbral: nunca escribe Z. */
    u32 afail = t & 1 ? (t >> 12) & 3 : 0, zmsk = ((u32)(c->zbuf >> 32) & 1) | (afail == 3);
    u32 zt = KEY_ZT(t, zmsk), at = KEY_AT(t, afail, zmsk);
    TexKey tk;
    if (want) {
        u32 mxl = (c->tex1 >> 6 & 7) >= 2 ? c->tex1 >> 2 & 7 : 0;
        int ci = tpsm == 0x13 || tpsm == 0x14 || tpsm == 0x1B || tpsm == 0x24 || tpsm == 0x2C, col = ci ? c->tex0 >> 51 & 0xF : tpsm;
        tk.tex0 = c->tex0 & ((1ull << 61) - 1);
        tk.mip = mxl ? c->mip1 : 0;
        tk.texa = col ? gs.texa : 0;       /* con color de 32 bits no interviene */
        tk.mode = (c->tex1 >> 5 & 0xF) | mxl << 4 | (c->clamp & 0xF) << 8;
        tk.gen = gs_mem_gen;
        tex = tk.tex0 != ge.tk.tex0 || tk.mip != ge.tk.mip || tk.texa != ge.tk.texa || tk.mode != ge.tk.mode ||
              tk.gen != ge.tk.gen;
    }
    int cut = -1;
    if (rt != g_ge_rt) cut = CUT_SOMBRA;
    else if (tex || want != ge.tme) cut = CUT_TEX;
    else if (blend != ge.blend) cut = CUT_MEZCLA;
    else if (!rt && (zt != ge.zt || at != ge.at || c->fbmsk != ge.mask)) cut = CUT_PRUEBA;
    else if (!rt && scis != ge.scis) cut = CUT_RECORTE;
    if (cut >= 0) {
        CN(cut[cut], g_batch_n != 0);
        batch_flush();
        if (rt != g_ge_rt) {
            rt_switch(rt);
            tex = want;
        }
        if (blend != ge.blend) { ge.blend = blend; apply_blend(); }
        if (!rt) {
            if (zt != ge.zt) { ge.zt = zt; apply_ztest(zt); }
            if (at != ge.at) { ge.at = at; apply_atest(at); }
            if (c->fbmsk != ge.mask) { ge.mask = c->fbmsk; sceGuPixelMask(c->fbmsk); }   /* 1 = no escribir, como en el GS */
            if (scis != ge.scis) { ge.scis = scis; scissor_apply(); }
        }
        if (tex) {
            ge.tex_ok = tex_bind(tpsm);
            tk.gen = gs_mem_gen;   /* pudo cambiar al vaciarse la caché */
            ge.tk = tk;
        }
        int on = want && ge.tex_ok;
        if (on != gs.tex_on || ge.tme < 0) {
            GL_OPEN;
            GW(GE_TEXTURE, on);
            GL_CLOSE;
        }
        gs.tex_on = on;
        ge.tme = want;
    }
    u32 zf = (c->zbuf >> 24) & 0xF;
    if (z_scale() != ge.zk) {   /* el lote 3D abierto se proyecta con la escala con que se armó */
        batch_flush();
        ge.zk = z_scale();
    }
    u32 f0 = (c->ofx & 0xFFFF) | c->ofy << 16, f1 = zf | rt << 4 | want << 5 | gs.tex_on << 6 | (u32)g_ps2_h << 8,
        f2 = want ? ((u32)(c->tex0 >> 26) & 0xFF) | tpsm << 8 | ((u32)(c->tex0 >> 35) & 3) << 14 : 0,
        f3 = rt ? gs.scax1 | gs.scay1 << 16 : 0;
    if (f0 != ge.fx[0] || f1 != ge.fx[1] || f2 != ge.fx[2] || f3 != ge.fx[3]) {
        ge.fx[0] = f0; ge.fx[1] = f1; ge.fx[2] = f2; ge.fx[3] = f3;
        g_fx_gen++;
    }
}

static void batch_tri(void) {   /* el triángulo de gs.q3 al lote */
    memcpy(&g_batch[g_batch_n], gs.q3, 3 * sizeof(Vtx));
    for (int i = 0; i < 3; i++)
        g_idx[g_idx_n++] = g_batch_n++;
}

static int fx_begin(GsFx *fx, int nv, int ni, int n, int d3) {
    if (!g_in_frame)
        return 0;
    if (g_dirty)
        state_sync();
    int tme = (gs.prim >> 4) & 1;
    if (gs.tex_rt && tme)
        return 0;
    if (g_batch_prim != GU_TRIANGLES || g_batch_3d != d3 || g_batch_n + nv > BATCH_MAX || g_idx_n + ni > IDX_MAX) {
        CN(cut[CUT_LOTE], g_batch_n != 0);
        batch_flush();
        g_batch_3d = d3;
        g_batch_prim = GU_TRIANGLES;
    }
    st.prims[gs.prim & 7] += n;
    if (tme) st.tme += n;
    if ((gs.prim >> 9) & 1) st.ctxt2 += n;
    static GsFx lasts[2];   /* con la silueta de la sombra, 2D y 3D llevan escalas distintas */
    static u32 last_gens[2];
    if (last_gens[d3] == g_fx_gen) {
        if (fx->gen != g_fx_gen)
            *fx = lasts[d3];
        return 1;
    }
    fx->ax = (g_ge_rt && !d3 ? (float)RT_W : (float)SCR_W) / (g_ge_rt ? (float)(gs.scax1 + 1) : (float)PS2_W);
    fx->ay = (g_ge_rt && !d3 ? (float)RT_W : (float)SCR_H) / (g_ge_rt ? (float)(gs.scay1 + 1) : (float)PS2_H);
    fx->bx = -CX.ofx / 16.0f * fx->ax;
    fx->by = -CX.ofy / 16.0f * fx->ay;
    fx->zk = z_scale();
    fx->us = fx->vs = fx->us3 = fx->vs3 = 0;
    fx->mod = 0;
    if (tme) {
        int sh;
        tex_dims(CX.tex0, &fx->us, &fx->vs, &sh);
        fx->mod = ((CX.tex0 >> 35) & 3) != 1;
        if (gs.tex_on) {
            fx->us3 = fx->us / gs.tex->w;
            fx->vs3 = fx->vs / gs.tex->h;
        }
    }
    fx->gen = last_gens[d3] = g_fx_gen;
    lasts[d3] = *fx;
    return 1;
}

int psp_fx_begin(GsFx *fx, int nv, int ni, int n) { return fx_begin(fx, nv, ni, n, 0); }

int psp_fx_begin3(GsFx *fx, int nv, int ni, int n, float a, float b) {
    /* la misma cámara da el mismo a y b salvo redondeo: solo un cambio real corta el lote */
    if (fabsf(a - g_za) > fabsf(g_za) * 4e-6f || fabsf(b - g_zb) > fabsf(g_zb) * 4e-6f) {
        if (g_batch_3d) {
            CN(cut[CUT_PROY], g_batch_n != 0);
            batch_flush();
        }
        g_za = a;
        g_zb = b;
    }
    return fx_begin(fx, nv, ni, n, 1);
}

/* ---- Mallas estáticas (geo.inc) ---- */
/* Pantalla PSP = píxel de PS2 * a + b (x, y) y escala de Z, con el estado actual. */
void psp_geo_scale(float s[5]) {
    s[0] = (float)SCR_W / (g_rt ? (float)(gs.scax1 + 1) : (float)PS2_W);
    s[2] = (float)SCR_H / (g_rt ? (float)(gs.scay1 + 1) : (float)PS2_H);
    s[1] = -CX.ofx / 16.0f * s[0];
    s[3] = -CX.ofy / 16.0f * s[2];
    s[4] = z_scale();
}

/* Cambia con cualquier cosa de la que dependa psp_geo_scale. */
u32 psp_geo_sid(void) {
    static u32 k[3], id = 1;
    const GsCtx *c = &CX;
    u32 a = (c->ofx & 0xFFFF) | c->ofy << 16, b = g_rt ? 1u << 31 | gs.scax1 | gs.scay1 << 12 : 0, z = c->zbuf >> 24 & 0xF;
    if (a != k[0] || b != k[1] || z != k[2]) { k[0] = a; k[1] = b; k[2] = z; id++; }
    return id;
}

static void gs_reg(u32 reg, u64 v);
/* Registros del GS de un bloque: número y 64 bits cada uno. */
void psp_geo_regs(const u32 *o, u32 n) {
    for (; n--; o += 3) {
        const u64 v = o[1] | (u64)o[2] << 32;
        switch (o[0]) {
        case 0x06: if (gs.c[0].tex0 != v) { gs.c[0].tex0 = v; g_dirty |= 2; } break;
        case 0x34: if (gs.c[0].mip1 != v) { gs.c[0].mip1 = v; g_dirty |= 2; } break;
        case 0x08: if (gs.c[0].clamp != o[1]) { gs.c[0].clamp = o[1]; g_dirty |= 2; } break;
        default: gs_reg(o[0], v);
        }
    }
}

/* De un material al siguiente de la misma malla casi siempre cambia solo la textura: se compara y se pone sin revisar el
 * resto del estado. 0: no era eso (state_sync). */
static int geo_tex(GsFx *fx) {
    const GsCtx *c = &CX;
    const u32 tpsm = (u32)(c->tex0 >> 20) & 0x3F;
    if (!(gs.prim & 0x10) || ge.tme != 1 || !ge.tex_ok || g_ge_rt || g_rt || tpsm == 0x1B || ((c->tex0 & 0x3FFF) < 0x1500 && tpsm <= 2))
        return 0;
    if (g_dirty & 1) {   /* algo más se escribió: ¿pide algo distinto? */
        const u32 t = c->test, afail = t & 1 ? t >> 12 & 3 : 0, zmsk = ((u32)(c->zbuf >> 32) & 1) | (afail == 3);
        if ((gs.prim & 0x40 ? KEY_BLEND(c) : 0) != ge.blend || KEY_ZT(t, zmsk) != ge.zt || KEY_AT(t, afail, zmsk) != ge.at ||
            c->fbmsk != ge.mask || KEY_SCIS != ge.scis || ((c->ofx & 0xFFFF) | c->ofy << 16) != ge.fx[0] ||
            (((u32)c->zbuf >> 24 & 0xF) | 1 << 5 | gs.tex_on << 6 | (u32)g_ps2_h << 8) != ge.fx[1])
            return 0;
    }
    const u32 mxl = (c->tex1 >> 6 & 7) >= 2 ? c->tex1 >> 2 & 7 : 0;
    const int ci = tpsm == 0x13 || tpsm == 0x14 || tpsm == 0x24 || tpsm == 0x2C, col = ci ? c->tex0 >> 51 & 0xF : tpsm;
    TexKey tk;
    tk.tex0 = c->tex0 & ((1ull << 61) - 1);
    tk.mip = mxl ? c->mip1 : 0;
    tk.texa = col ? gs.texa : 0;
    tk.mode = (c->tex1 >> 5 & 0xF) | mxl << 4 | (c->clamp & 0xF) << 8;
    tk.gen = gs_mem_gen;
    if (tk.tex0 != ge.tk.tex0 || tk.mip != ge.tk.mip || tk.texa != ge.tk.texa || tk.mode != ge.tk.mode || tk.gen != ge.tk.gen) {
        if (!tex_bind(tpsm)) return 0;   /* state_sync lo vuelve a intentar */
        tk.gen = gs_mem_gen;
        ge.tk = tk;
        const u32 f2 = ((u32)(c->tex0 >> 26) & 0xFF) | tpsm << 8 | ((u32)(c->tex0 >> 35) & 3) << 14;
        if (f2 != ge.fx[2]) { ge.fx[2] = f2; g_fx_gen++; }
        fx->mod = ((u32)(c->tex0 >> 35) & 3) != 1;
        fx->us3 = fx->vs3 = 1;   /* fx->us y gs.tex->w son el mismo tamaño */
        fx->gen = 0;
    }
    g_dirty = 0;
    return 1;
}

/* Deja el GE listo (textura, proyección, lote anterior dibujado) para que geo.inc escriba órdenes en la lista. 0: no se dibuja;
 * 2: solo cambió la textura. */
int psp_geo_begin(GsFx *fx, float a, float b) {
    if (g_geo_on && !g_batch_n && a == g_za && b == g_zb && (u32)sceGuCheckList() + 0x18000 <= sizeof g_list &&
        g_in_frame && geo_tex(fx))
        return 2;
    if (!psp_fx_begin3(fx, 0, 0, 0, a, b))
        return 0;
    batch_flush();
    g_batch_3d = 1;
    g_batch_prim = GU_TRIANGLES;
    if ((u32)sceGuCheckList() + 0x18000 > sizeof g_list)
        list_restart();
    proj_apply();
    if (g_ge_rt)
        sceGuStencilFunc(GU_ALWAYS, 0xFF, 0xFF);
    st.draws++;
    g_geo_on = 1;
    return 1;
}

/* ¿Cabe en la lista del GE un lote recortado entero? */
int psp_geo_room(void) { return (u32)sceGuCheckList() + 0x18000 < sizeof g_list; }

/* Después de psp_geo_begin: proyección identidad para una malla con W constante. */
void psp_geo_ortho(void) {
    static const ScePspFMatrix4 __attribute__((aligned(16))) id = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
    sceGuSetMatrix(GU_PROJECTION, &id);
    g_proj_zz = 2;   /* que proj_apply la vuelva a poner */
    st.projs++;
}

/* Cada varios bloques se avisa al GE que ya puede dibujar lo escrito, para que no espere al final del cuadro. */
void psp_geo_kick(void) {
    extern int ge_list_executed[2];
    static int n;
    if (++n < 8)
        return;
    n = 0;
    pend_write();
    g_pend_v = g_batch + g_batch_n;
    g_pend_i = g_idx + g_idx_n;
    sceGeListUpdateStallAddr(ge_list_executed[0], gu_list->current);
}

/* Prueba de alfa en dos pasadas (ver g_two_pass): órdenes del GE para la normal y la de los que no pasan. */
int psp_geo_two(u32 af[2]) {
    if (!g_two_pass || g_ge_rt)
        return 0;
    af[0] = 0xDB000000u | 0xFF << 16 | g_af_ref << 8 | g_af_pass;
    af[1] = 0xDB000000u | 0xFF << 16 | g_af_ref << 8 | g_af_fail;
    return 1;
}

/* 1 si la textura actual duplica el color (MODULATE), como fx->mod. */
int psp_geo_mod(void) { return ((gs.prim >> 4) & 1) && ((CX.tex0 >> 35) & 3) != 1; }

u32 psp_nverts(void) { return st.prims[3] + st.prims[4] + st.prims[5] + st.prims[6]; }

/* Tira o lista de triángulos en un paquete PACKED con [ST,] RGBAQ, XYZF2 (lo que manda casi todo el microcódigo). */
static void fast_tris(const u32 *p, u32 n, int st_on, int list) {
    static GsFx fx;
    if (!psp_fx_begin(&fx, n, n * 3, n))
        return;
    float ax = fx.ax / 16, ay = fx.ay / 16;
    int b0 = g_batch_n, ni = g_idx_n, step = st_on ? 12 : 8;
    Vtx *o = &g_batch[b0];
    for (u32 i = 0, k = 0; i < n; i++, p += step, o++) {
        const u32 *c = p;
        if (st_on) {
            const float *f = (const float *)p;
            float q = f[2] != 0 ? 1.0f / f[2] : 0;
            o->u = f[0] * q * fx.us;
            o->v = f[1] * q * fx.vs;
            c += 4;
        } else {
            o->u = o->v = 0;
        }
        o->color = fx_color((c[0] & 0xFF) | (c[1] & 0xFF) << 8 | (c[2] & 0xFF) << 16 | c[3] << 24, fx.mod);
        o->x = (float)(int)(c[4] & 0xFFFF) * ax + fx.bx;
        o->y = (float)(int)(c[5] & 0xFFFF) * ay + fx.by;
        float z = (float)(int)((c[6] >> 4) & 0xFFFFFF) * fx.zk;
        o->z = z > 65535.0f ? 65535.0f : z;
        if (++k >= 3) {
            if (!(c[7] & 0x8000)) {
                g_idx[ni] = b0 + i - 2; g_idx[ni + 1] = b0 + i - 1; g_idx[ni + 2] = b0 + i;
                ni += 3;
            }
            if (list) k = 0;
        }
    }
    g_batch_n = b0 + n;
    g_idx_n = ni;
    p -= step;   /* estado que queda, por si el paquete siguiente sigue sin PRIM nuevo */
    if (st_on) {
        gs.s = ((const float *)p)[0]; gs.t = ((const float *)p)[1]; gs.q = ((const float *)p)[2];
        p += 4;
    }
    gs.rgba = (p[0] & 0xFF) | (p[1] & 0xFF) << 8 | (p[2] & 0xFF) << 16 | p[3] << 24;
    gs.qn = 0;
    for (u32 i = n > 3 ? n - 3 : 0; !list && i < n; i++)
        gs.q3[gs.qn++] = g_batch[b0 + i];
}

/* Estado para vertex() y los sprites, calculado una vez por cambio. */
static struct { u32 gen; float sx, sy, us, vs, uvk; int ofx, ofy, mod, zf; } vf;
static void vf_load(void) {
    vf.gen = g_fx_gen;
    vf.sx = (g_ge_rt ? (float)RT_W : (float)SCR_W) / (g_ge_rt ? (float)(gs.scax1 + 1) : (float)PS2_W) / 16;
    vf.sy = (g_ge_rt ? (float)RT_W : (float)SCR_H) / (g_ge_rt ? (float)(gs.scay1 + 1) : (float)PS2_H) / 16;
    vf.ofx = CX.ofx;
    vf.ofy = CX.ofy;
    int sh;
    tex_dims(CX.tex0, &vf.us, &vf.vs, &sh);
    vf.uvk = 1.0f / (float)(1 << sh);
    vf.mod = (gs.prim & 0x10) && ((CX.tex0 >> 35) & 3) != 1;   /* MODULATE del GS: 0x80 = 1.0, se duplica el color */
}

/* Sprites en REGLIST con RGBAQ, UV, XYZF2, UV, XYZF2: los textos y casi todo el HUD. */
/* Un sprite ancho con textura va en franjas de 32 píxeles: el GE lo pinta por filas, y una fila de 512 texeles de 32 bits
 * (el fondo de los menús) no entra en su caché de textura. */
#define SPRITE_COL 32
static inline int sprite_wide(const Vtx *a, const Vtx *b) { return b->x - a->x > 2 * SPRITE_COL && b->y - a->y > 4; }
static void sprite_cols(Vtx a, Vtx b) {
    float du = (b.u - a.u) / (b.x - a.x), x0 = a.x, u0 = a.u, x1 = a.x < 0 ? 0 : a.x, end = b.x;
    x1 = (float)(((int)x1 / SPRITE_COL + 1) * SPRITE_COL);
    for (;; x1 += SPRITE_COL) {
        if (x1 > end || x1 >= 480) x1 = end;   /* lo que sale de la pantalla no se parte */
        batch_need(GU_SPRITES, 2);
        Vtx *o = &g_batch[g_batch_n];
        g_batch_n += 2;
        o[0] = a; o[1] = b;
        o[0].x = x0; o[0].u = u0;
        o[1].x = x1; o[1].u = u0 = a.u + (x1 - a.x) * du;
        if (x1 >= end) return;
        x0 = x1;
    }
}

static void fast_sprites(const u32 *d, u32 n) {
    if (g_dirty)
        state_sync();
    const u32 *l = d + (n - 1) * 10;
    if (!gs.tex_rt || !(gs.prim & 0x10)) {
        if (vf.gen != g_fx_gen)
            vf_load();
        int tme = (gs.prim >> 4) & 1;
        float uk = tme ? vf.uvk / 16 : 0;
        st.prims[6] += n * 2;
        if (tme) st.tme += n * 2;
        if ((gs.prim >> 9) & 1) st.ctxt2 += n * 2;
        while (n) {
            batch_need(GU_SPRITES, 2);
            u32 m = (BATCH_MAX - g_batch_n) / 2, i;
            int wide = 0;
            if (m > n) m = n;
            Vtx *o = &g_batch[g_batch_n];
            for (i = 0; i < m && !wide; i++, d += 10, o += 2) {
                u32 c = fx_color(d[0], vf.mod);
                for (int k = 0; k < 2; k++) {
                    u32 uv = d[2 + k * 4], xy = d[4 + k * 4];
                    o[k].u = (float)(int)(uv & 0x3FFF) * uk;
                    o[k].v = (float)(int)(uv >> 16 & 0x3FFF) * uk;
                    o[k].color = c;
                    o[k].x = (float)((int)(xy & 0xFFFF) - vf.ofx) * vf.sx;
                    o[k].y = (float)((int)(xy >> 16) - vf.ofy) * vf.sy;
                    o[k].z = conv_z(d[5 + k * 4] & 0xFFFFFF);
                }
                wide = tme && sprite_wide(o, o + 1);
            }
            g_batch_n += (i - wide) * 2;
            n -= i;
            if (wide)
                sprite_cols(o[-2], o[-1]);
        }
    }
    gs.rgba = l[0];
    gs.q = *(const float *)&l[1];
    gs.u = (l[6] & 0x3FFF) / 16.0f;
    gs.v = (l[6] >> 16 & 0x3FFF) / 16.0f;
}

/* Un vértice: kick = 1 si el registro dispara dibujo (XYZ2/XYZF2). */
static void vertex(u32 xraw, u32 yraw, u32 z, int kick) {
    if (!g_in_frame)
        return;
    if (g_dirty)
        state_sync();
    if (gs.tex_rt && (gs.prim & 0x10))
        return;
    CN(vtx, 1);
    if (__builtin_expect(g_dump != 0, 0)) {
        union { float f; u32 u; } us = { gs.prim & 0x100 ? gs.u : gs.s }, vt = { gs.prim & 0x100 ? gs.v : gs.t },
                                  qq = { gs.q };
        dump_rec(1, gs.prim | (u32)kick << 16, xraw, yraw, z, gs.rgba, us.u, vt.u, qq.u);
    }
    if (vf.gen != g_fx_gen)
        vf_load();
    Vtx v;
    v.x = (float)((int)xraw - vf.ofx) * vf.sx;
    v.y = (float)((int)yraw - vf.ofy) * vf.sy;
    v.z = conv_z(z);
    v.color = fx_color(gs.rgba, vf.mod);
    v.u = v.v = 0;
    if (gs.prim & 0x10) {
        if (gs.prim & (1 << 8)) {          /* FST: UV en texeles de PS2 */
            v.u = gs.u * vf.uvk;
            v.v = gs.v * vf.uvk;
        } else if (gs.q != 0) {            /* STQ: coordenadas normalizadas */
            v.u = gs.s / gs.q * vf.us;
            v.v = gs.t / gs.q * vf.vs;
        }
    }
    int type = gs.prim & 7;
    st.prims[type]++;
    st.tme += (gs.prim >> 4) & 1;
    st.ctxt2 += (gs.prim >> 9) & 1;
#ifdef GS_DIAG
    {
        __typeof__(st.cx[0]) *k = &st.cx[(gs.prim >> 9) & 1];
        if (k->n++ == 0) {
            k->x0 = k->x1 = v.x; k->y0 = k->y1 = v.y; k->rx0 = k->rx1 = xraw; k->ry0 = k->ry1 = yraw; k->z0 = k->z1 = z;
        }
        if (v.x < k->x0) k->x0 = v.x; if (v.x > k->x1) k->x1 = v.x;
        if (v.y < k->y0) k->y0 = v.y; if (v.y > k->y1) k->y1 = v.y;
        if ((int)xraw < k->rx0) k->rx0 = xraw; if ((int)xraw > k->rx1) k->rx1 = xraw;
        if ((int)yraw < k->ry0) k->ry0 = yraw; if ((int)yraw > k->ry1) k->ry1 = yraw;
        if (z < k->z0) k->z0 = z; if (z > k->z1) k->z1 = z;
        k->a0 += (v.color >> 24) == 0;
        k->abe += (gs.prim >> 6) & 1;
        k->tme += (gs.prim >> 4) & 1;
    }
#endif
    if (gs.qn < 3)
        gs.q3[gs.qn++] = v;
    else {
        gs.q3[0] = gs.q3[1];
        gs.q3[1] = gs.q3[2];
        gs.q3[2] = v;
    }
    if (!kick)
        return;
#ifdef AUTO_TRACE
    if (type >= 3 && type <= 5 && gs.qn == 3) {   /* triángulos gigantes ("láseres"): quién los manda */
        extern u32 psp_vu1_pc;
        const Vtx *a = gs.q3;
        float x0 = a[0].x, x1 = x0, y0 = a[0].y, y1 = y0;
        for (int i = 1; i < 3; i++) {
            if (a[i].x < x0) x0 = a[i].x; if (a[i].x > x1) x1 = a[i].x;
            if (a[i].y < y0) y0 = a[i].y; if (a[i].y > y1) y1 = a[i].y;
        }
        static struct { u32 pc, n; } big[24];
        float ar = (a[1].x - a[0].x) * (a[2].y - a[0].y) - (a[2].x - a[0].x) * (a[1].y - a[0].y);
        float ln = (x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0);
        if (ar < 0) ar = -ar;
        if (psp_vu1_pc != 0x2c3 && ln > 200 * 200 && ar < ln * 0.12f && ar > 100 && x1 > 0 && y1 > 0 && x0 < 480 && y0 < 272)
            for (int i = 0; i < 24; i++) {
                if (big[i].n && big[i].pc != psp_vu1_pc) continue;
                big[i].pc = psp_vu1_pc;
                if (++big[i].n <= 6 || big[i].n % 500 == 0)
                    psp_log("gigante f%u prog %x n %u prim %x: (%.0f %.0f %.0f) (%.0f %.0f %.0f) (%.0f %.0f %.0f) c %08x mezcla %llx tbp %x",
                            g_frame, psp_vu1_pc, big[i].n, gs.prim, a[0].x, a[0].y, a[0].z, a[1].x, a[1].y, a[1].z,
                            a[2].x, a[2].y, a[2].z, a[2].color,
                            (unsigned long long)CX.alpha, (u32)CX.tex0 & 0x3FFF);
                break;
            }
    }
#endif
    switch (type) {
    case 0:   /* punto */
        batch_need(GU_POINTS, 1);
        g_batch[g_batch_n++] = v;
        gs.qn = 0;
        break;
    case 1:   /* línea */
        if (gs.qn == 2) {
            batch_need(GU_LINES, 2);
            g_batch[g_batch_n++] = gs.q3[0];
            g_batch[g_batch_n++] = gs.q3[1];
            gs.qn = 0;
        }
        break;
    case 2:   /* tira de líneas */
        if (gs.qn >= 2) {
            batch_need(GU_LINES, 2);
            g_batch[g_batch_n++] = gs.q3[gs.qn - 2];
            g_batch[g_batch_n++] = gs.q3[gs.qn - 1];
        }
        break;
    case 3:   /* triángulo */
        if (gs.qn == 3) {
            batch_need(GU_TRIANGLES, 3);
            batch_tri();
            gs.qn = 0;
        }
        break;
    case 4:   /* tira de triángulos */
        if (gs.qn == 3) {
            batch_need(GU_TRIANGLES, 3);
            batch_tri();
        }
        break;
    case 5:   /* abanico: el primero queda fijo */
        if (gs.qn == 3) {
            batch_need(GU_TRIANGLES, 3);
            batch_tri();
            gs.q3[1] = gs.q3[2];
            gs.qn = 2;
        }
        break;
    case 6:   /* sprite: dos esquinas */
        if (gs.qn == 2 && (gs.prim & 0x10) && sprite_wide(&gs.q3[0], &gs.q3[1])) {
            sprite_cols(gs.q3[0], gs.q3[1]);
            gs.qn = 0;
        } else if (gs.qn == 2) {
            batch_need(GU_SPRITES, 2);
            g_batch[g_batch_n++] = gs.q3[0];
            g_batch[g_batch_n++] = gs.q3[1];
            gs.qn = 0;
        }
        break;
    default:
        gs.qn = 0;
        break;
    }
}

static void gs_reg(u32 reg, u64 v);
/* Para los programas de VU1 escritos en C (vu1_native.inc): escriben registros del GS directo. */
void psp_gs_reg(u32 reg, unsigned long long v) { gs_reg(reg, v); }

/* Escritura de un registro del GS (dirección de registro A+D y valor de 64 bits). */
static void gs_reg(u32 reg, u64 v) {
    dump_rec(0, reg, (u32)v, (u32)(v >> 32), 0, 0, 0, 0, 0);
    CN(regs, 1);
#ifdef GS_DIAG
    if (reg < 0x64)
        st.regs[reg]++;
#endif
    switch (reg) {
    case 0x00: set_prim((u32)v); break;                                   /* PRIM */
    case 0x01: gs.rgba = (u32)v; gs.q = *(float *)((u32 *)&v + 1); break;  /* RGBAQ */
    case 0x02: gs.s = *(float *)&v; gs.t = *((float *)&v + 1); break;      /* ST */
    case 0x03: gs.u = (v & 0x3FFF) / 16.0f; gs.v = ((v >> 16) & 0x3FFF) / 16.0f; break; /* UV */
    case 0x04: case 0x0C:                                                  /* XYZF2 / XYZF3 */
        vertex(v & 0xFFFF, (v >> 16) & 0xFFFF, (u32)(v >> 32) & 0xFFFFFF, reg == 0x04);
        break;
    case 0x05: case 0x0D:                                                  /* XYZ2 / XYZ3 */
        vertex(v & 0xFFFF, (v >> 16) & 0xFFFF, (u32)(v >> 32), reg == 0x05);
        break;
    case 0x06: case 0x07: if (gs.c[reg - 0x06].tex0 != v) { gs.c[reg - 0x06].tex0 = v; g_dirty |= 2; } break;                /* TEX0_1/2 */
    case 0x08: case 0x09: if (gs.c[reg - 0x08].clamp != (u32)v) { gs.c[reg - 0x08].clamp = (u32)v; g_dirty |= 2; } break;          /* CLAMP_1/2 */
    case 0x14: case 0x15: if (gs.c[reg - 0x14].tex1 != (u32)v) { gs.c[reg - 0x14].tex1 = (u32)v; g_dirty |= 2; } break;           /* TEX1_1/2 */
    case 0x34: case 0x35: if (gs.c[reg - 0x34].mip1 != v) { gs.c[reg - 0x34].mip1 = v; g_dirty |= 2; } break;   /* MIPTBP1_1/2 */
    case 0x18: case 0x19:
        gs.c[reg - 0x18].ofx = v & 0xFFFF;
        gs.c[reg - 0x18].ofy = (v >> 32) & 0xFFFF;
        g_dirty |= 1;
        /* El centro del cuadro está en 2048: el origen dice si es de 224 o de 448 líneas. El recorte no sirve para esto:
         * la pantalla de título recorta a 224 con el cuadro en 448 (ver scissor_apply). */
        if (!RT_WANT && reg == 0x18) {
            if (gs.c[0].ofy >> 4 == 2048 - 112) g_ps2_h = 224;
            else if (gs.c[0].ofy >> 4 == 2048 - 224) g_ps2_h = 448;
        }
        break;
    case 0x1A: gs.prmodecont = (u32)v & 1; prim_update(); break;                             /* PRMODECONT */
    case 0x1B: gs.prmode_attr = (u32)v & 0x7F8; prim_update(); break;                       /* PRMODE */
    case 0x3B: {
        u32 ta = (v & 0xFF) | (v & 0x8000) | ((u32)(v >> 32) & 0xFF) << 16;
        if (ta != gs.texa) { gs.texa = ta; g_dirty |= 2; }
        break; } /* TEXA */
    case 0x50: case 0x51: case 0x52: case 0x53: gs_mem_reg(reg, v); g_dirty |= 1; break;  /* transferencias */
    case 0x47: case 0x48: if (gs.c[reg - 0x47].test == (u32)v) break; gs.c[reg - 0x47].test = (u32)v; g_dirty |= 1; break;   /* TEST_1/2 */
    case 0x4C: case 0x4D: if (gs.c[reg - 0x4C].fbmsk == (u32)(v >> 32)) break; gs.c[reg - 0x4C].fbmsk = (u32)(v >> 32); g_rt = RT_WANT; g_dirty |= 1; break; /* FRAME_1/2 */
    case 0x4E: case 0x4F: if (gs.c[reg - 0x4E].zbuf == v) break; gs.c[reg - 0x4E].zbuf = v; g_dirty |= 1; break;       /* ZBUF_1/2 */
    case 0x40:                                                             /* SCISSOR_1 */
        if (((v >> 16) & 0x7FF) > 0) {
            gs.scax0 = v & 0x7FF;
            gs.scay0 = (v >> 32) & 0x7FF;
            gs.scax1 = (v >> 16) & 0x7FF;
            gs.scay1 = (v >> 48) & 0x7FF;
#ifdef GS_DIAG
            {   /* cada recorte distinto, una vez */
                static u64 seen[24];
                static int ns;
                int i = 0;
                while (i < ns && seen[i] != v) i++;
                if (i == ns && ns < 24) {
                    seen[ns++] = v;
                    psp_log("recorte: %d,%d a %d,%d (cuadro %u, silueta %d)", gs.scax0, gs.scay0, gs.scax1, gs.scay1, g_frame, g_ge_rt);
                }
            }
#endif
            g_dirty |= 1;
        }
        break;
    case 0x42: case 0x43: if (gs.c[reg - 0x42].alpha == v) break; gs.c[reg - 0x42].alpha = v; g_dirty |= 1; break;   /* ALPHA_1/2 */
    default: break;
    }
}

/* Registro PACKED (descriptor de 4 bits) con su quadword de datos. */
static void gif_packed(u32 desc, const u32 *q) {
    u64 lo = q[0] | (u64)q[1] << 32;
    switch (desc) {
    case 0x0: set_prim(q[0]); break;
    case 0x1: gs.rgba = (q[0] & 0xFF) | (q[1] & 0xFF) << 8 | (q[2] & 0xFF) << 16 | (q[3] & 0xFF) << 24; break;
    case 0x2: gs.s = *(const float *)&q[0]; gs.t = *(const float *)&q[1]; gs.q = *(const float *)&q[2]; break;
    case 0x3: gs.u = (q[0] & 0x3FFF) / 16.0f; gs.v = (q[1] & 0x3FFF) / 16.0f; break;
    case 0x4: vertex(q[0] & 0xFFFF, q[1] & 0xFFFF, (q[2] >> 4) & 0xFFFFFF, !(q[3] & 0x8000)); break; /* XYZF2 */
    case 0x5: vertex(q[0] & 0xFFFF, q[1] & 0xFFFF, q[2], !(q[3] & 0x8000)); break;                  /* XYZ2 */
    case 0xC: vertex(q[0] & 0xFFFF, q[1] & 0xFFFF, (q[2] >> 4) & 0xFFFFFF, 0); break;
    case 0xD: vertex(q[0] & 0xFFFF, q[1] & 0xFFFF, q[2], 0); break;
    case 0x6: case 0x7: case 0x8: case 0x9: gs_reg(desc, lo); break;                                /* TEX0, CLAMP */
    case 0xE: gs_reg(q[2] & 0xFF, lo); break;                                                        /* A+D */
    case 0xF: break;                                                                                 /* NOP */
    default: gs_reg(desc, lo); break;
    }
}

/* Paquetes GIF en `qw` quadwords. Con stop_at_eop (XGKICK de VU1) termina en el tag con EOP. Fuera de un cuadro
 * (sin lista de sceGu) solo cuentan las transferencias y los registros de estado. */
/* Perfil por cuadro, en microsegundos del reloj de PSP: 0 lógica del juego, 1 cadena DMA completa, 2 VU1 (sin
 * GIF), 3 GIF y GS, 4 texturas, 5 espera de la GPU, 6 vblank. Se anota el promedio cada 120 cuadros. */
u32 psp_prof[8];
static u32 g_logic_us;
/* Reparto de la cadena (un cuadro de cada PROF_EVERY): todo su tiempo cae en alguna de las partes. */
static struct { u32 last, us[T_N], reads, frames, words; int cur; } g_part;
int psp_part_(int k) {
    u32 t = sceKernelGetSystemTimeLow();
    int was = g_part.cur;
    g_part.us[was] += t - g_part.last;
    g_part.last = t;
    g_part.cur = k;
    g_part.reads++;
    return was;
}
static void part_log(void) {
    if (!g_part.frames) return;
    u32 t = sceKernelGetSystemTimeLow();
    for (int i = 0; i < 31; i++) sceKernelGetSystemTimeLow();
    t = sceKernelGetSystemTimeLow() - t;
#define P(k) (g_part.us[k] / 1000.0 / g_part.frames)
    psp_log("partes: ms de la cadena: tags %.1f, vif %.1f, vu1 %.1f, gif %.1f, mallas nuevas %.1f | mallas: cajas y órdenes %.1f, "
            "estado %.1f, recorte %.1f, reflejo %.1f | %u lecturas del reloj a %.2f us, lista del GE %u palabras",
            P(T_WALK), P(T_VIF), P(T_VU1), P(T_GIF), P(T_FEED), P(T_DRAW), P(T_BEGIN), P(T_CUT), P(T_ENV),
            g_part.reads / g_part.frames, t / 32.0, g_part.words / g_part.frames);
#undef P
    memset(&g_part, 0, sizeof g_part);
}
static u32 g_chain_on;   /* la cadena solo en los cuadros con reloj fino, para restarle sus partes */
static void psp_gif_run_(const u32 *p, u32 qw, int stop_at_eop);
/* Paquete de un solo tag A+D sin PRIM: 7 de cada 10. 0: no lo es. */
int psp_gif_ad(const u32 *p, u32 qw) {
    u32 n = p[0] & 0x7FFF;
    if ((p[1] & 0xFC004000u) != 0x10000000u || (p[2] & 0xF) != 0xE || n + 1 != qw)
        return 0;
    st.direct_qw += qw;
    st.gif_tags++;
    for (p += 4; n--; p += 4)
        gs_reg(p[2] & 0xFF, p[0] | (u64)p[1] << 32);
    return 1;
}
static int g_gif_depth;
void psp_gif_run(const u32 *p, u32 qw, int stop_at_eop) {
    if (g_gif_depth++) {   /* anidado: ya se cuenta afuera */
        psp_gif_run_(p, qw, stop_at_eop);
        g_gif_depth--;
        return;
    }
    if (psp_prof_on == 2) {
        int was = psp_part(T_GIF);
        psp_gif_run_(p, qw, stop_at_eop);
        psp_part(was);
    } else if (psp_prof_on) {
        u32 t = sceKernelGetSystemTimeLow();
        psp_gif_run_(p, qw, stop_at_eop);
        psp_prof[3] += (sceKernelGetSystemTimeLow() - t) * PROF_EVERY;
    } else {
        psp_gif_run_(p, qw, stop_at_eop);
    }
    g_gif_depth--;
}

/* Cuadrados sueltos en REGLIST: 4 veces RGBAQ, UV y posición, los dos primeros vértices sin dibujar (XYZF3). Son el fondo
 * que ondula en la selección de auto: más de 900 por cuadro, 12 registros cada uno. */
static void fast_quads(const u32 *d, u32 n) {
    if (g_dirty)
        state_sync();
    const u32 *l = d + (n - 1) * 24 + 18;
    if (!gs.tex_rt || !(gs.prim & 0x10)) {
        if (vf.gen != g_fx_gen)
            vf_load();
        int tme = (gs.prim >> 4) & 1;
        const float uk = tme ? vf.uvk / 16 : 0;
        st.prims[4] += n * 4;
        if (tme) st.tme += n * 4;
        if ((gs.prim >> 9) & 1) st.ctxt2 += n * 4;
        while (n) {
            batch_need(GU_TRIANGLES, 4);
            u32 m = (BATCH_MAX - g_batch_n) / 4, mi = (IDX_MAX - g_idx_n) / 6;
            if (m > mi) m = mi;
            if (!m) { batch_flush(); continue; }
            if (m > n) m = n;
            Vtx *o = &g_batch[g_batch_n];
            unsigned short *ix = &g_idx[g_idx_n];
            u32 b = g_batch_n, raw = 0, col = fx_color(0, vf.mod), zr = 0;
            float z = conv_z(0);
            for (u32 i = 0; i < m; i++, b += 4, ix += 6) {
                for (int k = 0; k < 4; k++, d += 6, o++) {
                    u32 uv = d[2], xy = d[4];
                    if (d[0] != raw) { raw = d[0]; col = fx_color(raw, vf.mod); }
                    o->u = (float)(int)(uv & 0x3FFF) * uk;
                    o->v = (float)(int)(uv >> 16 & 0x3FFF) * uk;
                    o->color = col;
                    o->x = (float)((int)(xy & 0xFFFF) - vf.ofx) * vf.sx;
                    o->y = (float)((int)(xy >> 16) - vf.ofy) * vf.sy;
                    if (d[5] != zr) { zr = d[5]; z = conv_z(zr & 0xFFFFFF); }
                    o->z = z;
                }
                ix[0] = b; ix[1] = b + 1; ix[2] = b + 2; ix[3] = b + 1; ix[4] = b + 2; ix[5] = b + 3;
            }
            g_batch_n = b;
            g_idx_n = ix - g_idx;
            n -= m;
            memcpy(gs.q3, o - 3, 3 * sizeof(Vtx));   /* la tira sigue abierta */
            gs.qn = 3;
        }
    }
    gs.rgba = l[0];
    gs.q = *(const float *)&l[1];
    gs.u = (l[2] & 0x3FFF) / 16.0f;
    gs.v = (l[2] >> 16 & 0x3FFF) / 16.0f;
}

static void psp_gif_run_(const u32 *p, u32 qw, int stop_at_eop) {
    const u32 *end = p + qw * 4;
    st.direct_qw += stop_at_eop ? 0 : qw;
    while (p < end) {
        u64 tag = p[0] | (u64)p[1] << 32;
        u64 regs = p[2] | (u64)p[3] << 32;
        u32 nloop = tag & 0x7FFF;
        u32 eop = (tag >> 15) & 1;
        u32 flg = (tag >> 58) & 3;
        u32 nreg = (tag >> 60) & 0xF;
        if (nreg == 0)
            nreg = 16;
        p += 4;
        st.gif_tags++;
        if (tag & (1ull << 46))
            set_prim((tag >> 47) & 0x7FF);
        u32 ty = gs.prim & 7;
        /* lista de triángulos: el paquete puede empezar o terminar a mitad de uno; esos vértices van por el camino normal */
        u32 head = ty == 3 && gs.qn ? 3 - gs.qn : 0, body = nloop > head ? nloop - head : 0;
        if (ty == 3) body -= body % 3;
        if (flg == 0 && nreg == 1 && (regs & 0xF) == 0xE) {   /* A+D */
            for (u32 i = 0; i < nloop && p < end; i++, p += 4)
                gs_reg(p[2] & 0xFF, p[0] | (u64)p[1] << 32);
        } else
#ifndef AUTO_TRACE
        if (flg == 0 && ((nreg == 3 && (regs & 0xFFF) == 0x412 && !(gs.prim & 0x100)) ||
                         (nreg == 2 && (regs & 0xFF) == 0x41 && !(gs.prim & 0x10))) &&
            (ty == 3 || (ty == 4 && gs.qn == 0)) && !g_dump && body && nloop <= BATCH_MAX && p + nloop * nreg * 4 <= end) {
            const u32 *pe = p + nloop * nreg * 4;
            for (u32 r = 0; r < head * nreg; r++, p += 4)
                gif_packed((regs >> (r % nreg * 4)) & 0xF, p);
            fast_tris(p, body, nreg == 3, ty == 3);
            p += body * nreg * 4;
            for (u32 r = 0; p < pe; r++, p += 4)
                gif_packed((regs >> (r % nreg * 4)) & 0xF, p);
        } else if (flg == 1 && nreg == 5 && (regs & 0xFFFFF) == 0x43431 && (gs.prim & 0x107) == 0x106 && gs.qn == 0 &&
                   !g_dump && g_in_frame && nloop && p + ((nloop * 5 + 1) / 2) * 4 <= end) {
            fast_sprites(p, nloop);
            p += ((nloop * 5 + 1) / 2) * 4;
        } else if (flg == 1 && nreg == 12 && (regs & 0xFFFFFFFFFFFFull) == 0x431431C31C31ull && (gs.prim & 0x107) == 0x104 &&
                   !g_dump && g_in_frame && nloop && p + nloop * 24 <= end) {
            fast_quads(p, nloop);
            p += nloop * 24;
        } else
#endif
        if (flg == 0) {                     /* PACKED */
            for (u32 i = 0; i < nloop && p < end; i++)
                for (u32 r = 0; r < nreg && p < end; r++, p += 4)
                    gif_packed((regs >> (r * 4)) & 0xF, p);
        } else if (flg == 1) {              /* REGLIST: valores de 64 bits seguidos */
            u32 n = nloop * nreg;
            const u32 *d = p;
            for (u32 i = 0; i < n && d < end; i++, d += 2) {
                u32 desc = (regs >> ((i % nreg) * 4)) & 0xF;
                u64 v = d[0] | (u64)d[1] << 32;
                if (desc == 0xE || desc == 0xF)
                    continue;
                gs_reg(desc, v);
            }
            p += ((n + 1) / 2) * 4;
        } else {                            /* IMAGE: datos hacia la memoria del GS */
            st.image_qw += nloop;
            gs_mem_image(p, nloop);
            g_dirty |= 1;   /* puede ser la textura en uso */
            p += nloop * 4;
        }
        if (eop && stop_at_eop)
            break;
    }
}

/* ------------------------------------------------------------------------------------------ */
/* Cadena DMA hacia VIF1 (vu1.c ejecuta los códigos VIF)                                        */
/* ------------------------------------------------------------------------------------------ */
void psp_vif1_feed(const u32 *p, u32 nw);
int psp_geo_feed(const u32 *p, u32 qwc);
extern u32 psp_vu1_runs, psp_vu1_instr, psp_vu1_kicks, psp_vif_bad;

/* Traduce una dirección de un tag DMA a un puntero de PSP. */
static const u32 *dma_ptr_(u32 addr);
static inline const u32 *dma_ptr(u32 addr) {
    if (addr - 0x08800000u < 0x03800000u && !(addr & 3)) return (const u32 *)addr;   /* casi todas */
    return dma_ptr_(addr);
}
static __attribute__((noinline)) const u32 *dma_ptr_(u32 addr) {
    if (addr & 0x80000000u)                 /* SPR */
        return (const u32 *)(psp_spr + (addr & 0x3FF0));
    if (addr >= PS2_IMAGE_BASE && addr < PS2_IMAGE_END)
        return (const u32 *)(ps2_image + (addr - PS2_IMAGE_BASE));
    if (!addr)
        return 0;
    addr &= 0x0FFFFFFCu;   /* quita alias sin caché de PS2; una palabra sin alinear también es excepción */
    if (addr < 0x08800000u || addr >= 0x0C000000u) {   /* en la PSP real leer aquí es una excepción */
        static int said;
        if (said++ < 8)
            psp_log("dma: dirección fuera de la memoria %08x (cuadro %u)", (unsigned)addr, (unsigned)g_frame);
        return 0;
    }
    return (const u32 *)addr;
}

#define GS_OT_MGR() (*(u32 **)(ps2_image + (0x001E9AB4 - PS2_IMAGE_BASE)))

int psp_vif_small(const u32 *p, u32 qwc);   /* vu1.c */
int psp_vif_star(const u32 *h, const u32 *p, u32 qwc);
static const u32 *g_star;   /* primera mitad de un destello, en espera de la figura (ver psp_vif_star) */

/* Bloque de datos de un tag; con TTE, las dos palabras altas del tag van antes, como códigos VIF. */
static inline void feed(const u32 *t, const u32 *data, u32 qwc, int tte) {
    if (tte)
        psp_vif1_feed(t + 2, 2);
    if (!qwc) return;   /* la mitad de los tags solo enlazan */
    if (g_star) {
        const u32 *h = g_star;
        g_star = 0;
        if (!tte && data && psp_vif_star(h, data, qwc)) return;
        psp_vif1_feed(h, 20);
    }
    if (qwc == 5 && data && !tte && data[0] == 0x6C04C000) { g_star = data; return; }
    /* lo que está en la reserva de la lista de dibujo del juego cambia en cada cuadro */
    if (data && qwc && !tte && (u32)data - GS_OT_MGR()[0] >= 0x3C9B20 && psp_geo_feed(data, qwc)) {   /* malla estática ya convertida */
        GEO_T(T_WALK);
        return;
    }
    if (data) {
        GEO_T(T_VIF);
        if (tte || qwc > 40 || !psp_vif_small(data, qwc))
            psp_vif1_feed(data, qwc * 4);
        GEO_T(T_WALK);
    }
}

int psp_can_hide(void) { return g_par && !g_two && g_ps2_h != 448; }

void psp_dma_chain(u32 tadr, int tte) {
    const u32 *stack[4];
    int sp = 0;
    const u32 *t = dma_ptr(tadr);
    for (int guard = 0; t && guard < 200000; guard++) {
        u32 w0, addr;
        /* 8 de cada 10 tags son huecos de la lista de orden: NEXT vacíos que llevan al siguiente */
        while ((w0 = t[0], addr = t[1], w0 == 0x20000000u) && !tte && addr - 0x08800000u < 0x03800000u && !(addr & 3) && guard++ < 200000)
            t = (const u32 *)addr;
        u32 qwc = w0 & 0xFFFF, id = (w0 >> 28) & 7;
        const u32 *data = t + 4;
        st.tags++;
        switch (id) {
        case 0: feed(t, dma_ptr(addr), qwc, tte); goto out;                   /* REFE */
        case 1: feed(t, data, qwc, tte); t = data + qwc * 4; break;           /* CNT */
        case 2: feed(t, data, qwc, tte); t = dma_ptr(addr); break;            /* NEXT */
        case 3: case 4: feed(t, dma_ptr(addr), qwc, tte); t += 4; break;      /* REF / REFS */
        case 5:                                                               /* CALL */
            feed(t, data, qwc, tte);
            if (sp < 4)
                stack[sp++] = data + qwc * 4;
            t = dma_ptr(addr);
            break;
        case 6:                                                               /* RET */
            feed(t, data, qwc, tte);
            t = sp > 0 ? stack[--sp] : 0;
            break;
        default:                                                              /* END */
            feed(t, data, qwc, tte);
            goto out;
        }
    }
out:
    if (g_star) { psp_vif1_feed(g_star, 20); g_star = 0; }
}

/* ------------------------------------------------------------------------------------------ */
/* Reemplazos de funciones del juego                                                            */
/* ------------------------------------------------------------------------------------------ */

/* Original: arranca el DMA de VIF1 sobre los tags del cuadro. Aquí se recorre y se dibuja. */
void gs_ot_finalize_frame(void);
extern volatile int psp_stage, psp_in_race;   /* main.c: muestras para cuelgues */

/* Contador de FPS: en la esquina de la pantalla (L + R + SELECT lo oculta) y en el log cada 5 segundos. */
int psp_fps_show = 1;
static int g_fps10;   /* FPS del último medio segundo, por 10 */

static void fps_count(u32 now, u32 work, int race) {
    static u32 t_half, n_half, t_log, n_log, worst, sum;
    n_half++;
    n_log++;
    sum += work;
    if (work > worst) worst = work;
    if (now - t_half >= 500000) {
        g_fps10 = (int)((unsigned long long)n_half * 10000000 / (now - t_half));
        t_half = now;
        n_half = 0;
    }
    if (now - t_log >= 5000000) {
        if (t_log)
            psp_log("fps: %.1f (%s), trabajo medio %.1f ms, peor %.1f ms", n_log * 1e6 / (now - t_log),
                    race ? "carrera" : "menú", sum / 1000.0 / n_log, worst / 1000.0);
        t_log = now;
        n_log = worst = sum = 0;
    }
}

static void fps_rect(int x, int y, int w, int h, u32 c) {
    typedef struct { u32 c; short x, y, z, pad; } V;
    V *v = (V *)sceGuGetMemory(2 * sizeof(V));
    v[0] = (V){ c, x, y, 0, 0 };
    v[1] = (V){ c, x + w, y + h, 0, 0 };
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
}

/* Al final del cuadro, con el lote ya cerrado. Cambia estado del GE: el cuadro siguiente lo pone todo de nuevo. */
static void fps_draw(void) {
    static const u16 dig[10] = { 0x7B6F, 0x2492, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF };   /* 3x5 */
    if (!psp_fps_show || !g_fps10)
        return;
    sceGuScissor(0, 0, SCR_W, SCR_H);
    sceGuPixelMask(0);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_ALPHA_TEST);
    sceGuDisable(GU_STENCIL_TEST);
    sceGuDepthMask(GU_TRUE);
    int v = g_fps10 > 999 ? 999 : g_fps10, d[3] = { v / 100, v / 10 % 10, v % 10 }, x = 4;
    fps_rect(2, 2, 31, 14, 0xFF000000);
    for (int k = 0; k < 3; k++, x += 8) {
        if (k == 2) {   /* punto decimal */
            fps_rect(x, 12, 2, 2, 0xFF00FFFF);
            x += 4;
        }
        for (int i = 0; i < 15 && !(k == 0 && !d[0]); i++)
            if (dig[d[k]] >> (14 - i) & 1)
                fps_rect(x + i % 3 * 2, 4 + i / 3 * 2, 2, 2, 0xFF00FFFF);
    }
}

void gs_ot_kick(void) {
    static u32 t_end;
    u32 t0 = sceKernelGetSystemTimeLow();
    g_logic_us = t_end ? t0 - t_end : 0;
    psp_prof[0] += g_logic_us;
    gs_ot_finalize_frame();
    if (!g_gu_ready)
        gu_init();
    u32 *mgr = GS_OT_MGR();
    u32 kick = mgr[1] + (u32)mgr[5] * 0x50;
    u32 tw = sceKernelGetSystemTimeLow();
    ge_wait_("cuadro nuevo");   /* desde aquí la lista, los lotes y las texturas se pueden escribir */
    if (g_par && g_frame) {
        rev_holes();
        extern void psp_capture(unsigned int buf);   /* captura.c */
        psp_capture((u32)g_draw_buf);
    }
    tw = sceKernelGetSystemTimeLow() - tw;
    psp_prof[5] += tw;
    const u8 scene = *(u8 *)(psp_gp_base + 0xAF4);
    psp_vram_check();
    snd_me_frame(scene == 4);
    extern void psp_inner_check(void);   /* interna.c */
    psp_inner_check();
    gs_mem_frame(scene == 4 || scene == 13);   /* 13: resultados, encima de la carrera */
    memset(&st, 0, sizeof st);
    sceGuStart(GU_DIRECT, g_list);
    list_cached((u32 *)g_list);
    present_begin();
    psp_geo_frame();
    GE_HOLD(1);
    /* solo la profundidad: la PS2 no borra el color y las pantallas de carga dibujan el fondo una vez y luego la barra */
    sceGuScissor(0, 0, SCR_W, SCR_H);
    sceGuClearDepth(0);
    sceGuClear(GU_DEPTH_BUFFER_BIT);
    sceGuDisable(GU_TEXTURE_2D);
    g_batch = g_pend_v = g_vpool;
    g_idx = g_pend_i = g_ipool;
    g_batch_n = g_idx_n = g_pend_n = 0;
    g_batch_prim = -1;
    g_batch_3d = 0;
    g_proj_zw = 0;
    gs.tex_on = gs.tex_rt = 0;
    memset(&ge, 0xFF, sizeof ge);   /* el estado del GE se pone todo de nuevo */
    g_dirty |= 1;
    g_fx_gen++;
    psp_prof_on = g_frame % PROF_EVERY == 0 ? 1 : g_frame % PROF_EVERY == PROF_EVERY / 2 ? 2 : 0;
#ifdef AUTO_TRACE   /* el volcado frena ese cuadro casi medio segundo: solo en la versión con traza */
    static int dumped;
    if (!dumped && st_prev_ctx2 > 3) {   /* tercer cuadro de la carrera */
        g_dump_max = 1 << 19;            /* 2 MB */
        g_dump = (u32 *)malloc(g_dump_max * 4);
        g_dump_n = 0;
        dumped = 1;
        psp_gs_dumping = 1;
    }
#endif
    u32 runs0 = psp_vu1_runs, instr0 = psp_vu1_instr, kicks0 = psp_vu1_kicks;
    g_in_frame = 1;
    g_ge_rt = 0;
    u32 t1 = sceKernelGetSystemTimeLow();
    psp_stage = 2;
    extern u32 psp_vu1_low;
    psp_vu1_low = ~0u;   /* la lógica pudo escribir en la memoria de VU1 */
    if (psp_prof_on == 2) { g_part.last = t1; g_part.cur = T_WALK; g_part.frames++; }
    psp_dma_chain(kick, 0);
    batch_flush();
    if (g_geo_on) {
        psp_geo_off();
        g_geo_on = 0;
    }
    if (g_ge_rt) {   /* el cuadro terminó con la silueta abierta: se vuelve al framebuffer */
        gs.c[0].fbmsk = gs.c[1].fbmsk = 0;
        g_rt = 0;
        rt_switch(0);
        g_dirty |= 1;
    }
    pend_write();
    g_in_frame = 0;
    fps_draw();
    if (psp_prof_on == 2) { psp_part(T_WALK); g_part.words += sceGuCheckList() / 4; }
    GE_HOLD(0);
    CN(words, sceGuCheckList() / 4);
    int race = st.ctxt2 != 0;
    /* En carrera, 30 cuadros por segundo parejos: dos refrescos por cuadro. El juego avanza por tiempo real, con tope de
     * 33 ms por paso. Un cuadro que ya se pasó se muestra sin esperar otro refresco. */
    slow_frame(t_end, race);
    if (g_par) present_queue(race);
    else sceGuFinish();
    u32 t2 = sceKernelGetSystemTimeLow();
    psp_prof[1] += t2 - t1;
    if (psp_prof_on == 1) g_chain_on += (t2 - t1) * PROF_EVERY;
    if (!g_par) {
        psp_stage = 3;
        sceGuSync(0, 0);
        tw = sceKernelGetSystemTimeLow() - t2;
        psp_prof[5] += tw;
    }
    u32 t3 = sceKernelGetSystemTimeLow();
    psp_stage = 4;
    psp_in_race = race;
    if (g_par) {
        present_pace();
    } else {
        extern void psp_capture(unsigned int buf);
        psp_capture((u32)g_draw_buf);
        present_wait(race);
    }
    fps_count(sceKernelGetSystemTimeLow(), g_logic_us + tw + (t2 - t1), race);
    psp_stage = 1;
    t_end = sceKernelGetSystemTimeLow();
    psp_prof[6] += t_end - t3;
    {   /* cuadros de carrera que se pasan de 33 ms, con el desglose de ese cuadro (los números no son promedios) */
        extern u32 psp_unpacks;
        static u32 n, late, late_n, worst, unp0, tex0, dec0;
        u32 logic = t1 - t0 - (g_par ? tw : 0) + g_logic_us, work = logic + tw + (t2 - t1);
        u32 tex = psp_prof[4] - tex0, dec = gs_mem_stats.decoded - dec0;
        if (st.ctxt2) {
            static u32 t_first;
            if (n++ == 0) t_first = t0;
            if (work > worst) worst = work;
            if (work > 33000) {
                late++;
                if (late_n++ < 60)
                    psp_log("lento: cuadro %u %.1f ms: lógica %.1f, cadena %.1f (texturas %.1f), gpu %.1f | programas %u, "
                            "microcódigo %u instr, unpack %u, vértices %u, decodificadas %u, invalidadas %u, dibujos %u, proyecciones %u, sombras %u",
                            g_frame + 1, work / 1000.0, logic / 1000.0, (t2 - t1) / 1000.0, tex / 1000.0, tw / 1000.0,
                            psp_vu1_runs - runs0, psp_vu1_instr - instr0, psp_unpacks - unp0,
                            st.prims[3] + st.prims[4] + st.prims[5] + st.prims[6], dec, gs_mem_stats.invalidated, st.draws, st.projs, st.shadows);
            }
            if (n == 300) {
                static u32 sf[4], clk0;
                u32 clk = *(u32 *)(ps2_image + (0x001F22B8 - PS2_IMAGE_BASE));   /* reloj de la carrera, 1200 por segundo */
                psp_log("ritmo: 300 cuadros de carrera a %.1f FPS, %u pasaron de 33 ms, el peor %.1f ms | en pantalla 2 refrescos: %u, "
                        "3: %u, 4: %u, más: %u | guardias del GE %u (%.1f ms) | "
                        "el reloj de la carrera va al %.1f %% del real",
                        299e6 / (double)(t0 - t_first), late, worst / 1000.0, g_shown_for[0] - sf[0], g_shown_for[1] - sf[1],
                        g_shown_for[2] - sf[2], g_shown_for[3] - sf[3], g_guard_hits, g_guard_us / 1000.0,
                        (clk - clk0) / 12.0 / ((double)(t0 - t_first) / 1e6 * 300 / 299));
                clk0 = clk;
                for (int i = 0; i < 4; i++) sf[i] = g_shown_for[i];
                n = late = worst = 0;
            }
        }
        unp0 = psp_unpacks;
        tex0 = (g_frame + 1) % 120 == 0 ? 0 : psp_prof[4];
        dec0 = gs_mem_stats.decoded;
    }
    if ((g_frame + 1) % 120 == 0) {
        void vu1_prof_log(void);
        vu1_prof_log();
        part_log();
        extern void psp_hw_log(void);
        psp_hw_log();
        static u32 instr_prev;
        u32 ins = psp_vu1_instr - instr_prev;
        instr_prev = psp_vu1_instr;
        psp_log("perfil: cuadro %u, ms por cuadro: lógica %.1f, cadena %.1f (vu1 %.1f, gif/gs %.1f, texturas %.1f, vif y resto %.1f), "
                "gpu %.1f, vblank %.1f | vu1 %u instr/cuadro, %.0f ns/instr", g_frame + 1, psp_prof[0] / 120000.0,
                psp_prof[1] / 120000.0, psp_prof[2] / 120000.0, psp_prof[3] / 120000.0, psp_prof[4] / 120000.0, ((int)g_chain_on - (int)(psp_prof[2] + psp_prof[3])) / 120000.0,
                psp_prof[5] / 120000.0, psp_prof[6] / 120000.0, ins / 120,
                ins ? psp_prof[2] * 1000.0 / ins : 0.0);
        memset(psp_prof, 0, sizeof psp_prof);
        g_chain_on = 0;
    }
#ifdef GS_COUNT
    if (++cn.frames == 60) {
#define F(x) (cn.x / 60)
        static u32 o[2];
        psp_log("cuenta: f%u carrera %d dibujos %u, cortes: lote %u tex %u prueba %u mezcla %u recorte %u proy %u sombra %u | "
                "sync %u bind %u clut miradas %u nuevas %u | dcache %u llamadas %u bytes | avisos %u | GE %u palabras | regs %u vertex() %u",
                g_frame, psp_in_race, st.draws, F(cut[0]), F(cut[1]), F(cut[2]), F(cut[3]), F(cut[4]), F(cut[5]), F(cut[6]),
                F(sync), F(bind), (gs_mem_stats.clut_scan - o[0]) / 60, (gs_mem_stats.clut_new - o[1]) / 60, F(dcalls),
                F(dbytes), F(stall), F(words), F(regs), F(vtx));
        o[0] = gs_mem_stats.clut_scan; o[1] = gs_mem_stats.clut_new;
        memset(&cn, 0, sizeof cn);
    }
#endif
    if (g_dump) {
        char path[300];
        snprintf(path, sizeof path, "%s/gsdump.bin", g_dir);
        SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
        if (fd >= 0) {
            sceIoWrite(fd, g_dump, g_dump_n * 4);
            sceIoClose(fd);
        }
        psp_log("gs: volcado del cuadro %u en gsdump.bin (%u registros)", g_frame + 1, g_dump_n / 9);
        free(g_dump);
        g_dump = 0;
        psp_gs_dumping = 0;
    }
    if (st.ctxt2)
        st_prev_ctx2++;
    g_frame++;
    psp_frame = g_frame;
#ifdef PGO_GEN
    extern void psp_pgo_frame(unsigned int);
    psp_pgo_frame(g_frame);
#endif
    static u32 vu_logged;
    static u32 ctx2_logged;
    int log_now = g_frame <= 3 || g_frame % 300 == 0 || (st.ctxt2 && ctx2_logged < 3 && (ctx2_logged++, 1)) ||
                  (psp_vu1_instr != instr0 && vu_logged < 4 && (vu_logged++, 1));
    if (log_now)
        psp_log("vu1: cuadro %u programas %u, instrucciones %u, xgkick %u, vif raros %u", g_frame,
                psp_vu1_runs - runs0, psp_vu1_instr - instr0, psp_vu1_kicks - kicks0, psp_vif_bad);
    if (log_now)
        psp_log("gs: cuadro %u tags %u direct %u qw, gif %u, imagen %u qw | prims pt %u ln %u ls %u tri %u ts %u fan %u spr %u | tijera %dx%d",
                g_frame, st.tags, st.direct_qw, st.gif_tags, st.image_qw, st.prims[0], st.prims[1],
                st.prims[2], st.prims[3], st.prims[4], st.prims[5], st.prims[6], gs.scax1 + 1, gs.scay1 + 1);
    if (log_now) {
        char pu[160], pd[160];
        int a = 0, b = 0;
        for (int i = 0; i < 64; i++) {
            if (gs_mem_stats.psm_upload[i] && a < 140)
                a += snprintf(pu + a, sizeof pu - a, " %02x:%u", i, gs_mem_stats.psm_upload[i]);
            if (gs_mem_stats.psm_draw[i] && b < 140)
                b += snprintf(pd + b, sizeof pd - b, " %02x:%u", i, gs_mem_stats.psm_draw[i]);
        }
        pu[a] = pd[b] = 0;
#ifdef GS_DIAG
        char rg[300];
        int c = 0;
        for (int i = 0; i < 0x64 && c < 280; i++)
            if (st.regs[i])
                c += snprintf(rg + c, sizeof rg - c, " %02x:%u", i, st.regs[i]);
        rg[c] = 0;
        for (int k = 0; k < 2; k++)
            if (st.cx[k].n)
                psp_log("gs: cuadro %u contexto %d: %u vértices (alfa 0: %u, mezcla %u, textura %u) psp x %.0f..%.0f "
                        "y %.0f..%.0f | crudo x %d..%d y %d..%d z %u..%u | xyoffset %d,%d tijera %dx%d",
                        g_frame, k + 1, st.cx[k].n, st.cx[k].a0, st.cx[k].abe, st.cx[k].tme, st.cx[k].x0, st.cx[k].x1,
                        st.cx[k].y0, st.cx[k].y1, st.cx[k].rx0, st.cx[k].rx1, st.cx[k].ry0, st.cx[k].ry1, st.cx[k].z0,
                        st.cx[k].z1, gs.c[k].ofx, gs.c[k].ofy, gs.scax1 + 1, gs.scay1 + 1);
        psp_log("gs: cuadro %u registros%s | vértices con textura %u, contexto 2 %u, lista reiniciada %u",
                g_frame, rg, st.tme, st.ctxt2, st.list_restarts);
#endif
        psp_log("tex: cuadro %u subidas %u (%u KB, copias %u, lecturas %u) usos %u decodificadas %u invalidadas %u "
                "reinicios %u | formatos subidos%s | dibujados%s", g_frame, gs_mem_stats.uploads,
                gs_mem_stats.image_bytes >> 10, gs_mem_stats.local_copies, gs_mem_stats.stores, gs_mem_stats.binds,
                gs_mem_stats.decoded, gs_mem_stats.invalidated, gs_mem_stats.pool_resets, pu, pd);
        u32 po[6];
        gs_mem_pools(po);
        psp_log("texmem: video %u/%u KB, RAM %u/%u KB | pedidas en video %u, en RAM %u", po[0], po[1], po[2], po[3], po[4], po[5]);
    }
    /* en PS2 el handler de fin de DMA baja esta bandera */
    *(u32 *)(ps2_image + (0x001F08D0 - PS2_IMAGE_BASE)) = 0;
}

/* Original: puntero sin caché (| 0x30000000) al siguiente quadword libre del buffer de paquetes. */
u32 gs_payload_cursor(void) {
    u32 *mgr = GS_OT_MGR();
    return mgr[7] + ((u32)mgr[8] << 4);
}

/* Original: copia por DMA desde la scratchpad al buffer de paquetes. */
u32 gs_payload_copy(u32 src, int qwc) {
    u32 *mgr = GS_OT_MGR();
    u32 dst = mgr[7] + ((u32)mgr[8] << 4);
    memcpy((void *)dst, (const void *)src, (u32)qwc << 4);
    mgr[8] += qwc;
    return dst;
}
