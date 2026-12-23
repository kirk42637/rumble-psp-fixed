/* Reemplazos de funciones de la decomp para PSP.
 * Cada función definida aquí sustituye a la del mismo nombre: build_game.py no compila ese archivo
 * de la decomp y link_game.py no le genera stub. Solo código propio, escrito para el port. */
#include "platform.h"

/* Original: devuelve 0x1500 y no escribe sus salidas; game_mode_init usaba lo que hubiera en la pila
 * para iniciar los dos allocators de texturas. En PSP se les da todo el rango de páginas. */
int gs_get_vram_layout(int *out_base, int *out_end) {
    if (out_base)
        *out_base = 0;
    if (out_end)
        *out_end = 0x3FFF;
    return 0x1500;
}

/* ---------------------------------------------------------------------------------------------
 * Lector de CD: reemplaza las llamadas sceCd* de la PS2 leyendo una imagen ISO 9660 (sectores
 * de 2048 bytes) en <carpeta del EBOOT>/disc.iso. engine/platform/cdrom y engine/stream se compilan
 * tal cual encima de esto. sceCdRead deja la lectura a un hilo aparte, como el lector de la PS2: el juego sigue mientras
 * llegan los datos. El aviso de "lectura terminada", que en PS2 llega por interrupción, se entrega en el siguiente
 * sceCdSync o sceGsSyncV (una vez por cuadro) en que ya terminó.
 * --------------------------------------------------------------------------------------------- */
#include <pspiofilemgr.h>
#include <pspdisplay.h>
#include <pspthreadman.h>
#include <pspsysmem.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

typedef struct {            /* sceCdlFILE */
    unsigned int lsn;
    unsigned int size;
    char name[16];
    unsigned char date[8];
} CdFile;

static SceUID g_iso = -1;
static void (*g_cd_cb)(int);
static int g_cd_pending;
unsigned int psp_cd_reads;   /* lo muestra el vigía */

static int iso_open(void) {
    if (g_iso >= 0)
        return 0;
    char path[300];
    snprintf(path, sizeof path, "%s/disc.iso", g_dir);
    g_iso = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (g_iso < 0) {
        psp_log("cd: no se pudo abrir %s (0x%08x)", path, g_iso);
        return -1;
    }
    psp_log("cd: imagen %s abierta", path);
    return 0;
}

static int iso_read_now(unsigned int lsn, void *dst, unsigned int bytes) {
    int n = -1;
    for (int k = 0; k < 5 && n < 0; k++) {   /* si la consola durmió, el archivo quedó cerrado: se abre otra vez */
        if (k)
            sceKernelDelayThread(200000);
        if (iso_open() < 0)
            continue;
        if (sceIoLseek(g_iso, (SceOff)lsn * 2048, PSP_SEEK_SET) >= 0)
            n = sceIoRead(g_iso, dst, bytes);
        if (n < 0) {
            psp_log("cd: falló la lectura del sector %u (%08x)", lsn, n);
            sceIoClose(g_iso);
            g_iso = -1;
        }
    }
    if (n < (int)bytes && n >= 0)
        memset((char *)dst + n, 0, bytes - n);   /* más allá del final: ceros, como un sector vacío */
    return n < 0 ? -1 : 0;
}

/* Hilo lector. Una lectura a la vez; g_rd_busy baja al final. Va por encima del juego (0x20): casi todo su tiempo es
 * espera de la Memory Stick. Con PERFIL_A lee en el momento, para que dos corridas sean iguales. */
static SceUID g_rd_go = -1, g_rd_end = -1;
static volatile int g_rd_busy, g_rd_err;
static struct { unsigned int lsn, bytes; void *dst; } g_rd;

static int read_thread(SceSize args, void *argp) {
    (void)args; (void)argp;
    for (;;) {
        sceKernelWaitSema(g_rd_go, 1, NULL);
        g_rd_err = iso_read_now(g_rd.lsn, g_rd.dst, g_rd.bytes);
        g_rd_busy = 0;
        sceKernelSignalSema(g_rd_end, 1);
    }
    return 0;
}

static void read_wait(void) {   /* espera a que termine la lectura en curso, con 5 s de tope */
    SceUInt us = 5000000;
    while (g_rd_busy)
        if (sceKernelWaitSema(g_rd_end, 1, &us) < 0) {
            psp_log("cd: la lectura del sector %u no termina", g_rd.lsn);
            break;
        }
}

void psp_ge_guard(const void *p, unsigned int bytes);   /* presenta.inc */
static int read_start(unsigned int lsn, void *dst, unsigned int bytes) {
    psp_ge_guard(dst, bytes);   /* que el GE no esté leyendo lo que había ahí */
#ifdef PERFIL_A
    return -1;
#endif
    static int state;
    if (!state) {
        g_rd_go = sceKernelCreateSema("lector", 0, 0, 1, NULL);
        g_rd_end = sceKernelCreateSema("leido", 0, 0, 1, NULL);
        SceUID t = sceKernelCreateThread("lector", read_thread, 0x1C, 0x2000, PSP_THREAD_ATTR_USER, NULL);
        state = g_rd_go >= 0 && g_rd_end >= 0 && t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0 ? 1 : -1;
    }
    /* La Memory Stick escribe la RAM sin pasar por la caché: si el destino comparte una línea con otros datos, el juego
     * podría pisarla mientras tanto. */
    if (state < 0 || (((unsigned int)dst | bytes) & 63)) {
        static int said;
        if (!said++)
            psp_log("cd: lectura en el momento (hilo %d, destino %p, %u bytes)", state, dst, bytes);
        return -1;
    }
    while (sceKernelPollSema(g_rd_end, 1) >= 0) {}
    g_rd.lsn = lsn;
    g_rd.dst = dst;
    g_rd.bytes = bytes;
    g_rd_busy = 1;
    sceKernelSignalSema(g_rd_go, 1);
    return 0;
}

static int iso_read(unsigned int lsn, void *dst, unsigned int bytes) {
    read_wait();
    return iso_read_now(lsn, dst, bytes);
}

/* Busca un nombre en un directorio ISO 9660. Devuelve 1 y llena lsn/size/is_dir si lo encuentra. */
static int iso_find(unsigned int dir_lsn, unsigned int dir_size, const char *name, int len,
                    unsigned int *lsn, unsigned int *size, int *is_dir) {
    static unsigned char sec[2048];
    for (unsigned int off = 0; off < dir_size; off += 2048) {
        if (iso_read(dir_lsn + off / 2048, sec, 2048) < 0)
            return 0;
        for (unsigned int p = 0; p < 2048 && sec[p] != 0; p += sec[p]) {
            const unsigned char *r = sec + p;
            int nlen = r[32];
            const char *rn = (const char *)r + 33;
            int cmp = nlen;
            for (int i = 0; i < nlen; i++)
                if (rn[i] == ';') { cmp = i; break; }
            if (cmp == len) {
                int ok = 1;
                for (int i = 0; i < len && ok; i++)
                    ok = toupper((unsigned char)rn[i]) == toupper((unsigned char)name[i]);
                if (ok) {
                    *lsn = r[2] | r[3] << 8 | r[4] << 16 | (unsigned int)r[5] << 24;
                    *size = r[10] | r[11] << 8 | r[12] << 16 | (unsigned int)r[13] << 24;
                    *is_dir = (r[25] & 2) != 0;
                    return 1;
                }
            }
        }
    }
    return 0;
}

int sceCdSearchFile(CdFile *out, const char *path) {
    static unsigned char pvd[2048];
    if (iso_read(16, pvd, 2048) < 0)
        return 0;
    const unsigned char *root = pvd + 156;
    unsigned int lsn = root[2] | root[3] << 8 | root[4] << 16 | (unsigned int)root[5] << 24;
    unsigned int size = root[10] | root[11] << 8 | root[12] << 16 | (unsigned int)root[13] << 24;
    int is_dir = 1;
    const char *p = path;
    while (*p) {
        while (*p == '\\' || *p == '/')
            p++;
        const char *e = p;
        while (*e && *e != '\\' && *e != '/' && *e != ';')
            e++;
        if (e == p)
            break;
        if (!is_dir || !iso_find(lsn, size, p, (int)(e - p), &lsn, &size, &is_dir)) {
            psp_log("cd: no está %s", path);
            return 0;
        }
        if (*e == ';')
            break;
        p = e;
    }
    memset(out, 0, sizeof *out);
    out->lsn = lsn;
    out->size = size;
    psp_log("cd: %s -> sector %u, %u bytes", path, lsn, size);
    return 1;
}

static void cd_flush(void);
int sceCdRead(unsigned int lsn, unsigned int sectors, void *buf, void *mode) {
    (void)mode;
    if (iso_open() < 0)
        return 0;
    read_wait();
    if (g_cd_pending) {   /* el aviso de la anterior va primero */
        cd_flush();
        read_wait();
    }
    g_rd_err = 0;
    if (read_start(lsn, buf, sectors * 2048) < 0 && iso_read_now(lsn, buf, sectors * 2048) < 0)
        return 0;
    g_cd_pending = 1;
    psp_cd_reads++;
    return 1;
}

static void cd_flush(void) {
    if (g_cd_pending && !g_rd_busy) {
        g_cd_pending = 0;
        if (g_cd_cb)
            g_cd_cb(1);   /* SCECdFuncRead */
    }
}

int sceCdSync(int mode) {   /* 0: espera a que termine; 1: solo pregunta */
    if (!mode)
        read_wait();
    cd_flush();
    return g_cd_pending;
}

int sceCdCallback(void (*fn)(int)) {
    g_cd_cb = fn;
    return 0;
}

int sceCdInit(int mode) { (void)mode; return iso_open() == 0; }
int sceCdDiskReady(int mode) { (void)mode; return 2; }   /* SCECdComplete */
int sceCdGetDiskType(void) { return 0x14; }              /* SCECdPS2DVD */
int sceCdGetError(void) { return g_rd_err ? 1 : 0; }
int sceCdMmode(int media) { (void)media; return 1; }
int sceCdInitEeCB(int prio, void *stack, int size) { (void)prio; (void)stack; (void)size; return 0; }
int sceFsReset(void) { return 0; }

/* Una vez por cuadro: entrega la lectura pendiente. El vblank lo espera gs_ot_kick (gs_psp.c). */
int sceGsSyncV(int mode) {
    (void)mode;
    cd_flush();
    return 0;
}

/* ---------------------------------------------------------------------------------------------
 * Audio: las funciones de la decomp corren tal cual sobre snd_psp.c. Aquí solo va la lectura del módulo desde la ISO
 * (sin pasar por sceCdRead, que avisaría al cargador del juego).
 * --------------------------------------------------------------------------------------------- */
int psp_iso_load(const char *path, void *dst, unsigned int max) {
    CdFile f;
    if (!sceCdSearchFile(&f, path) || f.size > max || iso_read(f.lsn, dst, f.size) < 0)
        return -1;
    return f.size;
}

/* D_STAT de la PS2 (0x1000E010): los bucles que esperan el fin de un DMA leen esto. */
volatile unsigned int psp_hw_dmac_stat = 0x3FF;

/* Scratchpad de la PS2: 16 KB de memoria rápida en 0x70000000. En PSP es un buffer normal. */
unsigned char psp_spr[0x4000] __attribute__((aligned(64)));

/* Canal 8 del DMA (scratchpad -> memoria): build_game.py cambia los registros por estas variables. */
volatile unsigned int psp_spr_CHCR, psp_spr_MADR, psp_spr_QWC, psp_spr_SADR, psp_spr_CTRL, psp_spr_STAT = 0x100;
void psp_spr_dma(void) {
    memcpy((void *)psp_spr_MADR, (const void *)psp_spr_SADR, psp_spr_QWC << 4);
    psp_spr_STAT = 0x100;
}

/* Lo que en la PS2 vacía la caché o espera al GS: aquí no hay nada que hacer, y como stubs costaban una vuelta de más
 * (FlushCache, 35 veces por cuadro). */
void FlushCache(int op) { (void)op; }
int sceGsSyncPath(int mode, unsigned short timeout) {   /* al empezar el cuadro: buen momento para el aviso del disco */
    (void)mode; (void)timeout;
    cd_flush();
    return 0;
}
void sceGsSetHalfOffset(void *draw, short x, short y, short half) { (void)draw; (void)x; (void)y; (void)half; }
void sceGsSetHalfOffset2(void *draw, short x, short y, short half) { (void)draw; (void)x; (void)y; (void)half; }
int sceGsSwapDBuffDc(void *db, int id) { (void)db; (void)id; return 0; }

/* ---------------------------------------------------------------------------------------------
 * Ayudas de la libc/libgcc de la PS2 que la decomp llama por nombre.
 * --------------------------------------------------------------------------------------------- */
float libm_fabsf(float x) { return x < 0 ? -x : x; }
unsigned int fptoui(float x) { return x <= 0 ? 0u : (unsigned int)x; }
void free(void *);
void libc_free(void *p) { free(p); }

extern unsigned int psp_gp_base;

/* Cierre del lote de spr_vif_pack_color_strip (entrada 2 de la tabla en 0x001ED910, sin nombre en el mapa de la
 * decomp): si el paquete tiene datos, marca EOP en su última etiqueta GIF. */
/* ps2 0x001C1560 */
void spr_vif_color_strip_end(void) {
    unsigned char *ctx = *(unsigned char **)(psp_gp_base - 0x3DA0);
    if (*(unsigned int *)(ctx + 0x14) || *(unsigned int *)(ctx + 0x18))
        (*(unsigned char **)(ctx + 0x2C))[1] |= 0x80;
}

/* Callback de vértices de fx_mesh_grid (código de PS2 en 0x001C0440, sin nombre en el mapa de la decomp): pasa dos
 * ángulos a una dirección en la esfera con la tabla de senos del juego (gp+0x954, 16384 pasos por vuelta) y la
 * escala por `scale`. Mismo orden de argumentos que el original en EABI: f12, f13, f14, a0. */
/* ps2 0x001C0440 */
void fx_mesh_grid_sphere_vertex(float yaw, float pitch, float scale, float *out) {
    const float k = 2607.5945f;   /* 16384 / (2 pi) */
    const float *lut = *(const float **)(psp_gp_base + 0x954);
    if (pitch == 0.0f) {
        out[0] = 0.0f; out[1] = 1.0f; out[2] = 0.0f;
    } else {
        int i = (int)(k * pitch);
        float s = lut[i & 0x3FFF], c = lut[(i + 4096) & 0x3FFF];
        if (yaw == 0.0f) {
            out[0] = 0.0f; out[1] = c; out[2] = s;
        } else {
            int j = (int)(k * yaw);
            out[0] = s * lut[j & 0x3FFF];
            out[1] = c;
            out[2] = s * lut[(j + 4096) & 0x3FFF];
        }
    }
    out[0] *= scale; out[1] *= scale; out[2] *= scale;
    out[3] = 1.0f;
}

/* Actualización de la cámara montada en un auto (código de PS2 en 0x0015A5F0, sin decompilar; es el callback que
 * cam_rig_mount_create guarda en rig+0x20). Pasado a C desde el desensamblado: ajusta el montaje activo con la
 * tabla del auto, arma la matriz de la cámara = matriz del auto * matriz del montaje (el `vcallms 0` de VU0), resuelve
 * choques con el mundo y copia el objetivo. Las tablas por jugador están en gp+0x5B4/0x5B8/0x5BC (20 bytes cada una). */
extern int cam_resolve_world_collision(float k, void *rig, void *target, int flag);
extern void cam_orbit_select_slot_2(int player);

#define RF(p, off) (*(float *)((unsigned char *)(p) + (off)))
#define RW(p, off) (*(unsigned int *)((unsigned char *)(p) + (off)))
#define RP(p, off) (*(unsigned char **)((unsigned char *)(p) + (off)))

/* ps2 0x0015A5F0 */
void func_0015A5F0(unsigned char *rig, int player) {   /* cam_rig_mount_update */
    unsigned char *gp = (unsigned char *)psp_gp_base;
    int idx = (int)RW(rig, 64);
    unsigned char *carm = RP(gp, 1464 + idx * 20);
    if (RW(rig, 0) == 0 || carm == 0) {
        memset(rig + 48, 0, 16);
        return;
    }
    if (RW(rig, 320) & 1) {
        unsigned char *info = RP(gp, 1460 + idx * 20);
        if (RW(info, 28) & 0x01000000) {
            unsigned char *tbl = RP(info, 20);
            int slot = (int)RW(rig, 316);
            int k = (int)RW(rig, 304 + slot * 4);
            float v = RF(info, 448 + k * 4);
            float f22 = RF(tbl, k * 16 + 16) < 0.0f ? -v : v;
            RF(rig, slot * 64 + 224) = f22 + (RF(rig, 144 + slot * 16) + RF(tbl, k * 16 + 16));
            RF(rig, slot * 64 + 232) = RF(rig, 152 + slot * 16) + RF(tbl, k * 16 + 24);
            RF(rig, slot * 64 + 228) = RF(rig, 148 + slot * 16) + RF(tbl, k * 16 + 20);
        }
    }
    {   /* destino = carm * montaje, por columnas (vf9..12 = vf5..8 * vf1..4) */
        int slot = (int)RW(rig, 316);
        const float *a = (const float *)(rig + slot * 64 + 176);
        const float *m = (const float *)carm;
        float *d = (float *)(RP(rig, 0) + 704);
        float t[16];
        for (int c = 0; c < 4; c++)
            for (int i = 0; i < 4; i++)
                t[c * 4 + i] = m[i] * a[c * 4] + m[4 + i] * a[c * 4 + 1] + m[8 + i] * a[c * 4 + 2] +
                               m[12 + i] * a[c * 4 + 3];
        memcpy(d, t, sizeof t);
    }
    if (cam_resolve_world_collision(0.09375f, rig, carm + 48, 1))
        cam_orbit_select_slot_2(player);
    unsigned char *p = RP(RP(rig, 0), 1492);
    if (p && RW(p, 240))
        cam_orbit_select_slot_2(player);
    else if (RW(RP(gp, 1460 + idx * 20), 28) & 0x20000000)
        cam_orbit_select_slot_2(player);
    if (RF(rig, 16) != 0.0f || RF(rig, 24) != 0.0f) {
        unsigned char *info = RP(gp, 1460 + idx * 20);
        float f = 0.0f;
        if (RW(info, 28) & 0x10000000) {
            f = RF(RP(info, 12), 340) / 15.7696f;   /* 0x417C503C */
            if (!(f <= 1.0f))
                f = 1.0f;
        }
        RF(rig, 20) = RF(rig, 16) * f;
        RF(rig, 28) = RF(rig, 24) * f;
    }
    memcpy(rig + 48, RP(gp, 1468 + idx * 20), 16);
}

/* Final de render_obj_init (código de PS2 en 0x00168170, sin decompilar): si el objeto tiene modelo y las banderas
 * 0x11, le asigna un objeto de sombra y copia la posición y el radio (x1.3). */
extern unsigned char *shadow_obj_alloc(void);
void func_00168170(unsigned char *obj) {
    if (1)   /* pendiente: falta comprobar la sombra de los objetos de la pista (los que no son autos) */
        return;
    unsigned char *src = RP(obj, 112);
    if (!src || (RW(obj, 120) & 0x11) != 0x11)
        return;
    unsigned char *sh = shadow_obj_alloc();
    RP(obj, 124) = sh;
    if (!sh)
        return;
    float r = RF(src, 96);
    memcpy(sh + 9648, src + 64, 16);
    RF(sh, 9680) = r;
    sh[9688] = 0;
    RF(sh, 9684) = 1.3f * r;
    for (int i = 0; i < 4; i++)
        RF(sh, 9664 + i * 4) = RF(sh, 9648 + i * 4) * 1.3f;
}

/* Un bucle dio otras 16384 vueltas (PSP_SPIN_N en ps2types.h; n es su cuenta, que empieza en cada entrada al bucle). Si en
 * 2 s de reloj el cuadro no avanzó, el bucle espera algo que no va a llegar: se anota y se corta (devuelve 0). Desde ahí
 * ese bucle solo espera 20 ms cada vez, hasta que termine solo: si no, cada cuadro costaría 2 s. */
extern volatile unsigned int psp_frame;
extern int psp_snd_on;   /* snd_psp.c */
unsigned int psp_spin_slow(const char *fn, int line, unsigned int n) {
    static struct { const char *fn; int line; unsigned int t0, frame, cuts, last; } s[8], *p;
    static unsigned int said, next;
    unsigned int now = sceKernelGetSystemTimeLow();
    int i = 0;
    cd_flush();   /* si espera una lectura del disco, en la PS2 el aviso llegaba por interrupción en pleno bucle */
    while (i < 8 && (s[i].fn != fn || s[i].line != line))
        i++;
    if (i == 8) {
        do   /* se recicla uno que no se haya cortado */
            i = next++ & 7;
        while (s[i].cuts && next % 9);
        p = &s[i];
        p->fn = fn;
        p->line = line;
        p->cuts = 0;
        n = 16384;
    }
    p = &s[i];
    if (n == 16384 || p->frame != psp_frame) {
        if (p->cuts && psp_frame - p->last > 2)   /* desde el corte hubo cuadros en que terminó solo */
            p->cuts = 0;
        p->t0 = now;
        p->frame = psp_frame;
        return n;
    }
    if (now - p->t0 < (p->cuts ? 20000u : 2000000u))
        return n;
    p->cuts++;
    p->last = psp_frame;
    if (said++ < 12)
        psp_log("[espera] %s:%d no termina (cuadro %u, %u vueltas): se corta", fn, line, psp_frame, n);
    if (p->cuts == 3 && psp_snd_on && !strncmp(fn, "audio_", 6)) {
        psp_log("[espera] el sonido no responde: el juego sigue mudo");
        psp_snd_on = 0;
    }
    return 0;
}

/* Banco de registros de VU0 compartido por las funciones de la decomp (ver psp_vu0_lq en ps2types.h). */
unsigned int psp_vu0_vf[32][4];

#ifdef AUTO_TRACE
#include "trace_car.inc"
#endif

/* ---------------------------------------------------------------------------------------------
 * Imágenes "ipum" (fondos, pantallas de carga, miniaturas): en PS2 las decodifica el IPU por DMA.
 * --------------------------------------------------------------------------------------------- */
#include <pspthreadman.h>
#include <pspsysmem.h>
#include "ipu.h"
#include "gs_mem.h"
typedef struct {
    unsigned int vram;          /* bloque en la memoria del GS */
    unsigned int flags, width, height;
    int tbw, log2_w, log2_h;    /* ancho de buffer en 64 píxeles y tamaño de textura */
    float u_scale, v_scale;     /* parte de la textura que ocupa la imagen */
} IpuImage;
void *heap_alloc(unsigned size, unsigned heap, unsigned align);
void heap_free(void *p);
unsigned int gs_vram_alloc(void *heap, int blocks);
void psp_gs_reg(unsigned reg, unsigned long long v);
void adapta_image(void *src, unsigned size, unsigned *px, unsigned w, unsigned h);

void ipu_img_init(void) {}
void ipu_img_shutdown(void) {}
void gs_vram_free(void *heap, int block);
void ipu_image_free(IpuImage *im) {
    if (!im)
        return;
    gs_vram_free((void *)(psp_gp_base - 0x1490), im->vram);
    heap_free(im);
}
/* Miniaturas ya decodificadas: al cambiar de auto o de pista el juego vuelve a pedir casi las mismas. Se reconocen por el
 * contenido (los recursos se mueven y se recargan). La memoria se pide con la primera y se suelta con cada fondo de pantalla
 * completa, así en carrera no ocupa nada. */
#ifndef MINI_N
#define MINI_N 8
#endif
#define MINI_PX (128 * 80)
static struct { unsigned size, sum, wh, use; } g_mini[MINI_N];
static unsigned *g_mini_px;
static int g_mini_id = -1;
static unsigned g_mini_t;
static unsigned mini_sum(const unsigned char *s, unsigned n) {
    unsigned h = n;
    for (; (unsigned)s & 3 && n; n--) h = (h ^ *s++) * 0x01000193u;
    for (; n >= 4; n -= 4, s += 4) h = ((h ^ *(const unsigned __attribute__((may_alias)) *)s) * 0x9E3779B1u) ^ h >> 15;
    for (; n; n--) h = (h ^ *s++) * 0x01000193u;
    return h;
}
static void mini_drop(void) {
    if (g_mini_id >= 0)
        sceKernelFreePartitionMemory(g_mini_id);
    g_mini_id = -1;
    g_mini_px = 0;
    memset(g_mini, 0, sizeof g_mini);
}
/* Lugar de la imagen: *hit dice si ya está. NULL si no se guarda. */
static unsigned *mini_find(const unsigned char *src, unsigned size, unsigned w, unsigned h, int *hit) {
    *hit = 0;
    if (w * h > MINI_PX || size > 0x10000) {
        if (w * h >= 512 * 448)
            mini_drop();
        return 0;
    }
    if (!g_mini_px) {
        if (sceKernelMaxFreeMemSize() < MINI_N * MINI_PX * 4 + 64 * 1024)
            return 0;
        g_mini_id = sceKernelAllocPartitionMemory(2, "miniaturas", PSP_SMEM_High, MINI_N * MINI_PX * 4 + 64, 0);
        if (g_mini_id < 0)
            return 0;
        g_mini_px = (unsigned *)(((unsigned)sceKernelGetBlockHeadAddr(g_mini_id) + 63) & ~63u);
    }
    unsigned sum = mini_sum(src, size), wh = w << 16 | h;
    int k = 0;
    for (int i = 0; i < MINI_N; i++) {
        if (g_mini[i].wh == wh && g_mini[i].size == size && g_mini[i].sum == sum) {
            k = i;
            *hit = 1;
            break;
        }
        if (g_mini[i].use < g_mini[k].use)
            k = i;
    }
    g_mini[k].size = size; g_mini[k].sum = sum; g_mini[k].wh = wh; g_mini[k].use = ++g_mini_t;
    return g_mini_px + k * MINI_PX;
}
void *ipu_decode_image(unsigned char *src, unsigned size) {
    if (!src)
        return 0;
    unsigned w = src[8] | src[9] << 8, h = src[10] | src[11] << 8, t0 = sceKernelGetSystemTimeLow();
    IpuImage *im = heap_alloc(sizeof *im, 2, 0x10);
    int hit = 0, n = w * h / 256;
    unsigned *mini = im ? mini_find(src, size, w, h, &hit) : 0;
    unsigned *px = mini ? mini : heap_alloc(w * h * 4, 1, 0x40);
    if (!im || !px) {
        psp_log("ipu: sin memoria para %ux%u", w, h);
        if (px) heap_free(px);
        if (im) heap_free(im);
        return 0;
    }
    if (!hit) {
#ifdef IPU_REVISA   /* la VFPU contra la versión en C */
        extern int ipu_lento;
        unsigned *ref = heap_alloc(w * h * 4, 1, 0x40), dif = 0, max = 0, tr = sceKernelGetSystemTimeLow();
        if (ref) {
            memset(ref, 0, w * h * 4);
            ipu_lento = 1;
            ipu_decode(src, size, ref, w, h);
            ipu_lento = 0;
        }
        tr = sceKernelGetSystemTimeLow() - tr;
        t0 = sceKernelGetSystemTimeLow();
#endif
        memset(px, 0, w * h * 4);
        n = ipu_decode(src, size, px, w, h);
#ifdef IPU_REVISA
        for (unsigned i = 0; ref && i < w * h * 4; i++) {
            int e = ((unsigned char *)px)[i] - ((unsigned char *)ref)[i];
            e = e < 0 ? -e : e;
            dif += e != 0;
            max = (unsigned)e > max ? (unsigned)e : max;
        }
        psp_log("ipu: revisa %ux%u: %u de %u valores distintos, el mayor por %u; en C %u us", w, h, dif, w * h * 4, max, tr);
        if (ref) heap_free(ref);
#endif
        adapta_image(src, size, px, w, h);   /* adapta.c: dibujos de la PSP */
    }
    unsigned t1 = sceKernelGetSystemTimeLow();
    im->flags = 0;
    im->width = w;
    im->height = h;
    for (im->log2_w = 0; 1u << im->log2_w < w; im->log2_w++) {}
    for (im->log2_h = 0; 1u << im->log2_h < h; im->log2_h++) {}
    im->tbw = ((1 << im->log2_w) + 63) >> 6;
    im->vram = gs_vram_alloc((void *)(psp_gp_base - 0x1490), (4 << (im->log2_w + im->log2_h)) >> 8);
    im->u_scale = (float)w / (float)(1 << im->log2_w);
    im->v_scale = (float)h / (float)(1 << im->log2_h);
    psp_gs_reg(0x50, (unsigned long long)(im->vram & 0x3FFF) << 32 | (unsigned long long)im->tbw << 48);
    psp_gs_reg(0x51, 0);
    psp_gs_reg(0x52, w | (unsigned long long)h << 32);
    psp_gs_reg(0x53, 0);
    gs_mem_image(px, w * h / 4);
    if (!mini)
        heap_free(px);
    psp_log("ipu: %s%ux%u opciones %02x, %d de %u macrobloques, bloque %x, %u + %u us", hit ? "guardada " : "", w, h, src[16], n, w * h / 256, im->vram,
            t1 - t0, (unsigned)sceKernelGetSystemTimeLow() - t1);
    return im;
}

/* El reloj de un poder tiene 12 gajos y dos arreglos de pila de 24 puntos. Con un poder recién sumado la cuenta puede dar 13 y el
 * original escribe fuera: en la PSP pisa los registros guardados y se cierra. */
void __real_hud_dial_draw_segments(void *dial, int count);
void __wrap_hud_dial_draw_segments(void *dial, int count) {
    static unsigned int said;
    if (count > 12 || count < 0) {
        const unsigned char *d = dial;
        if (said++ < 5)
            psp_log("reloj de poder con %d gajos: estado %d, dura %.4f, fase %.6f, desde %.4f, va %.4f", count, d[0x610], *(const float *)(d + 0x614),
                    *(const float *)(d + 0x618), *(const float *)(d + 0x61C), *(const float *)(d + 0x620));
        count = count < 0 ? 0 : 12;
    }
    __real_hud_dial_draw_segments(dial, count);
}
