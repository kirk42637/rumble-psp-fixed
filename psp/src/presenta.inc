/* Fin de cuadro: GE en paralelo y presentación. gs_psp.c lo incluye después de gu_init.
 *
 * La CPU no espera al GE al cerrar el cuadro: sigue con la lógica del siguiente mientras el GE termina, y lo espera
 * (ge_wait) recién al empezar a armar otra lista. Por eso la lista, los lotes de vértices y las paletas no necesitan
 * copia doble: solo se escriben con el GE parado. Lo que el GE lee en su sitio mientras corre la lógica:
 *   - lista, vértices e índices de los lotes: se reinician después de ge_wait;
 *   - texturas y paletas decodificadas (gs_mem.c): solo se escriben al dibujar. Subir una imagen toca la memoria emulada
 *     del GS, que el GE no lee; vaciar la caché pasa por psp_ge_drain;
 *   - mallas convertidas (geo.inc), que viven en los recursos del juego: la lógica no las escribe, pero puede liberar o
 *     cargar algo encima. geo.inc marca sus páginas (psp_ge_use) y heap_free, sceCdRead y los reinicios del heap preguntan
 *     (psp_ge_guard): si el GE las puede estar leyendo, se lo espera ahí;
 *   - silueta de la sombra y Z: solo los toca el GE;
 *   - el cuadro terminado (capturas): se copia después de ge_wait.
 *
 * Tres buffers en la VRAM. Cada cuadro cerrado entra a una cola; el GE avisa por interrupción cuando lo terminó y la
 * interrupción de vblank lo muestra si el anterior ya cumplió sus refrescos (2 en carrera, 1 en menús). La CPU puede ir un
 * cuadro adelante: así uno pesado no se nota si los vecinos son livianos.
 *
 * GE_ESPERA=1 link_game.py vuelve al modo anterior (la CPU espera al GE y al vblank, dos buffers). GE_REVISA=1 anota en el
 * log si algo que el GE podía estar leyendo cambió durante la lógica. */
#include <pspintrman.h>
#include <pspdisplay.h>
#include <pspge.h>

#ifdef GE_ESPERA
static int g_par;
#else
static int g_par = 1;
#endif
#define FB_BYTES (BUF_W * SCR_H * 4)
static const u32 g_fb[3] = { 0, FB_BYTES, BUF_W * SCR_H * 10 + RT_W * RT_W * 4 };   /* el tercero, detrás de la silueta: quedan 80 KB */
static u8 g_fb_hist[3] = { 1, 0, 2 };   /* del usado más recientemente al más viejo */
static int g_two;                       /* pantalla de carga: el juego pinta el fondo una vez y cuenta con dos buffers */

static struct { volatile u8 buf, min, ready; } g_q[4];
static volatile u32 g_qw, g_qr;         /* cuadros puestos en la cola y mostrados */
static volatile u32 g_vb, g_vb_shown;
static volatile u32 g_shown_for[4];     /* cuadros de carrera que duraron 2 (o menos), 3, 4 y más refrescos */
static int g_ge_busy;                   /* el GE puede seguir con el cuadro anterior */
static int g_vb_on;
static u32 g_guard_hits, g_guard_us;

static void ge_finish_int(int id) {     /* interrupción del GE; id 1: fin de cuadro, 0: vaciado a mitad de cuadro */
    if (id == 1 && g_qw != g_qr)
        g_q[(g_qw - 1) & 3].ready = 1;
}

static void vblank_int(int sub, void *arg) {
    u32 v = ++g_vb, r = g_qr;
    if (r == g_qw || !g_q[r & 3].ready || v - g_vb_shown < g_q[r & 3].min)
        return;
    void *p = (void *)(0x04000000u + g_fb[g_q[r & 3].buf]);
    if (sceDisplaySetFrameBuf(p, BUF_W, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_IMMEDIATE) < 0)
        sceDisplaySetFrameBuf(p, BUF_W, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_NEXTFRAME);
    if (g_q[r & 3].min == 2) {
        u32 d = v - g_vb_shown;
        g_shown_for[d <= 2 ? 0 : d == 3 ? 1 : d == 4 ? 2 : 3]++;
    }
    g_vb_shown = v;
    g_qr = r + 1;
}

static void present_init(void) {
    memset((void *)0x44000000, 0, 0x200000);   /* nada de lo que dejó la consola en la VRAM llega a la pantalla */
    if (!g_par)
        return;
    sceGuSetCallback(GU_CALLBACK_FINISH, ge_finish_int);
    int r = sceKernelRegisterSubIntrHandler(PSP_VBLANK_INT, 0, vblank_int, 0);
    if (r >= 0)
        r = sceKernelEnableSubIntr(PSP_VBLANK_INT, 0);
    g_vb_on = r >= 0;
    if (!g_vb_on) {
        psp_log("presentación: sin interrupción de vblank (%08x), se vuelve al modo con espera", (unsigned)r);
        g_par = 0;
    }
}

/* Al salir del juego: que la interrupción no apunte a memoria liberada. */
void psp_present_off(void) {
    if (g_vb_on) {
        g_vb_on = 0;
        sceKernelDisableSubIntr(PSP_VBLANK_INT, 0);
        sceKernelReleaseSubIntrHandler(PSP_VBLANK_INT, 0);
    }
}

/* ---- Lo que el GE lee en la memoria del juego ---- */
#define GE_PG 12                                        /* páginas de 4 KB */
#define GE_PAGES (0x04000000u >> GE_PG)
static u32 g_ge_pages[GE_PAGES / 32];
#ifdef GE_REVISA
static struct { const u32 *p; u32 n, sum; } g_rev[4096];
static u32 g_rev_n, g_rev_tex, g_rev_clut, g_rev_bad, g_rev_frames;
static u32 rev_sum(const u32 *p, u32 n) {
    u32 h = 0x811C9DC5u;
    while (n--) h = (h ^ *p++) * 0x01000193u;
    return h;
}
static void rev_add(const void *p, u32 bytes) {
    if (g_rev_n < 4096 && bytes) {
        g_rev[g_rev_n].p = p;
        g_rev[g_rev_n++].n = bytes / 4;
    }
}
static void rev_close(void) {   /* cuadro cerrado */
    for (u32 i = 0; i < g_rev_n; i++) g_rev[i].sum = rev_sum(g_rev[i].p, g_rev[i].n);
    g_rev_tex = gs_mem_stats.decoded;
    g_rev_clut = gs_mem_stats.clut_new;
}
static void rev_check(const char *who) {   /* antes de esperar al GE */
    for (u32 i = 0; i < g_rev_n; i++)
        if (rev_sum(g_rev[i].p, g_rev[i].n) != g_rev[i].sum && g_rev_bad++ < 40)
            psp_log("revisa: %08x (%u bytes) cambió mientras el GE podía leerlo (cuadro %u, %s)", (u32)g_rev[i].p,
                    g_rev[i].n * 4, g_frame, who);
    if ((g_rev_tex != gs_mem_stats.decoded || g_rev_clut != gs_mem_stats.clut_new) && g_rev_bad++ < 40)
        psp_log("revisa: textura o paleta nueva fuera del dibujo (cuadro %u, %s)", g_frame, who);
    if (++g_rev_frames % 1200 == 0)
        psp_log("revisa: %u cuadros, %u bloques en el último, %u cambios", g_rev_frames, g_rev_n, g_rev_bad);
    g_rev_n = 0;
}
#else
#define rev_add(p, n) ((void)0)
#define rev_close() ((void)0)
#define rev_check(w) ((void)0)
#endif

/* geo.inc: el GE va a leer este bloque en su sitio. */
void psp_ge_use(const void *p, u32 bytes) {
    u32 a = ((u32)p & 0x03FFFFFF) >> GE_PG, b = (((u32)p & 0x03FFFFFF) + bytes - 1) >> GE_PG;
    for (; a <= b && a < GE_PAGES; a++) g_ge_pages[a >> 5] |= 1u << (a & 31);
    rev_add(p, bytes);
}

#ifdef GE_REVISA
/* Con tres buffers, el que se dibuja trae lo de hace tres cuadros: se pinta de fucsia al empezar y, al terminar, se cuentan
 * los píxeles que el juego no tapó. */
static int g_rev_fill;
static void rev_fill(void) {
    g_rev_fill = !g_two;
    if (g_two) return;
    sceGuScissor(0, 0, SCR_W, SCR_H);
    sceGuClearColor(0x00FF00FF);
    sceGuClear(GU_COLOR_BUFFER_BIT);
}
static void rev_holes(void) {
    const volatile u32 *v = (const volatile u32 *)(0x44000000u + (u32)g_draw_buf);
    u32 n = 0;
    static u32 said, last;
    if (!g_rev_fill || !st.draws) return;
    for (int y = 0; y < SCR_H; y += 4)
        for (int x = 0; x < SCR_W; x += 4) n += (v[y * BUF_W + x] & 0xFFFFFF) == 0xFF00FF;
    if (n && (n != last || g_frame % 60 == 0) && said++ < 200)
        psp_log("revisa: el cuadro %u no tapó %u de 8160 píxeles mirados (carrera %d)", g_frame, n, psp_in_race);
    last = n;
}
#else
#define rev_fill() ((void)0)
#define rev_holes() ((void)0)
#endif

/* Espera a que el GE termine el cuadro anterior. */
static void ge_wait_(const char *who) {
    if (!g_ge_busy)
        return;
    rev_check(who);
    sceGuSync(0, 0);
    g_ge_busy = 0;
    if (g_qw != g_qr)
        g_q[(g_qw - 1) & 3].ready = 1;   /* por si el aviso no llegó */
}

/* Alguien va a escribir (o liberar) esta memoria: si el GE la puede estar leyendo, se lo espera. bytes 0: toda. */
void psp_ge_guard(const void *p, u32 bytes) {
    if (!g_ge_busy)
        return;
    if (bytes) {
        u32 a = ((u32)p & 0x03FFFFFF) >> GE_PG, b = (((u32)p & 0x03FFFFFF) + bytes - 1) >> GE_PG;
        while (a <= b && a < GE_PAGES && !(g_ge_pages[a >> 5] >> (a & 31) & 1)) a++;
        if (a > b || a >= GE_PAGES)
            return;
    }
    u32 t = sceKernelGetSystemTimeLow();
    ge_wait_("guardia");
    g_guard_hits++;
    g_guard_us += sceKernelGetSystemTimeLow() - t;
}

/* heap_free, heap_reset_ranges y heap_release_arena del juego pasan por aquí (link_game.py, --wrap). */
void __real_heap_free(u32 p);
void __wrap_heap_free(u32 p) {
    if (g_ge_busy && p - 0x08800000u < 0x03800000u && !(p & 3)) {
        const u32 *h = (const u32 *)p - 2;   /* justo antes del bloque: dónde empieza y cuánto mide */
        if (h[0] <= p && p - h[0] < 0x1000 && h[1] < 0x02000000u)
            psp_ge_guard((const void *)h[0], h[1]);
        else   /* no salió de la arena */
            psp_ge_guard((const void *)p, 0);
    }
    __real_heap_free(p);
}
/* Vacían de una vez una zona del heap (cambio de modo). */
u32 __real_heap_reset_ranges(u32 a, u32 b, u32 c, u32 d);
u32 __wrap_heap_reset_ranges(u32 a, u32 b, u32 c, u32 d) {
    psp_ge_guard(0, 0);
    return __real_heap_reset_ranges(a, b, c, d);
}
u32 __real_heap_release_arena(u32 a, u32 b, u32 c, u32 d);
u32 __wrap_heap_release_arena(u32 a, u32 b, u32 c, u32 d) {
    psp_ge_guard(0, 0);
    return __real_heap_release_arena(a, b, c, d);
}

/* Buffer donde se dibuja el cuadro que empieza. */
static void present_begin(void) {
    int i = !g_par || g_two ? 1 : 2, b = g_fb_hist[i];   /* con dos buffers, el de hace dos cuadros: conserva su fondo */
    if (i == 2) g_fb_hist[2] = g_fb_hist[1];
    g_fb_hist[1] = g_fb_hist[0];
    g_fb_hist[0] = b;
    g_draw_buf = (void *)g_fb[b];
    sceGuDrawBuffer(GU_PSM_8888, g_draw_buf, BUF_W);
    memset(g_ge_pages, 0, sizeof g_ge_pages);
    rev_fill();
}

#ifdef CUADRO_LENTO   /* CUADRO_LENTO=20,45 link_game.py: en carrera, un cuadro de 20 ms y otro de 45, para probar el ritmo */
static void slow_frame(u32 t_end, int race) {
    static const int us[2] = { CUADRO_LENTO };
    while (race && sceKernelGetSystemTimeLow() - t_end < (u32)us[g_frame & 1] * 1000) {}
}
#else
#define slow_frame(t, race) ((void)0)
#endif

/* Cierra la lista y deja el cuadro en la cola. */
static void present_queue(int race) {
    if ((!st.draws || psp_geo_hide) && !g_two) {   /* no hay nada que mostrar: sigue en pantalla el anterior, y este buffer vuelve a su lugar */
        u8 b = g_fb_hist[0];
        g_fb_hist[0] = g_fb_hist[1];
        g_fb_hist[1] = g_fb_hist[2];
        g_fb_hist[2] = b;
        g_draw_buf = (void *)g_fb[g_fb_hist[0]];
        sceGuFinish();
        sceGuSync(0, 0);
        if (!psp_geo_hide) sceDisplayWaitVblankStart();
        return;
    }
    __typeof__(g_q[0]) *q = &g_q[g_qw & 3];
    q->buf = g_fb_hist[0];
    q->min = race ? 2 : 1;
    q->ready = 0;
    g_qw++;
    rev_close();
    g_ge_busy = 1;
    sceGuFinishId(1);
}

/* Frena a la CPU si ya va un cuadro adelante de la pantalla. Con dos buffers, hasta que el cuadro se vea. */
static void present_pace(void) {
    g_two = g_ps2_h == 448;
    for (int n = 0; g_qw - g_qr > (g_two ? 0u : 1u); n++) {
        if (n == 120) {   /* dos segundos sin avanzar: la interrupción no llega */
            psp_log("presentación: la cola no avanza (cuadro %u), se vuelve al modo con espera", g_frame);
            ge_wait_("cola");
            psp_present_off();
            sceDisplaySetFrameBuf((void *)(0x04000000u + g_fb[g_fb_hist[0]]), BUF_W, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_NEXTFRAME);
            g_qr = g_qw;
            g_par = 0;
            break;
        }
        sceDisplayWaitVblankStart();
    }
}

/* Modo anterior: el GE ya terminó; se espera el refresco y se cambia de buffer. */
static void present_wait(int race) {
    static unsigned int shown;
    if (race) {
        while (sceDisplayGetVcount() - shown < 2)
            sceDisplayWaitVblankStart();
    } else {
        sceDisplayWaitVblankStart();
    }
    shown = sceDisplayGetVcount();
    sceDisplaySetFrameBuf((void *)(0x04000000u + g_fb[g_fb_hist[0]]), BUF_W, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_NEXTFRAME);
}
