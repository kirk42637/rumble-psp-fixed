/* Números de la PS2: su FPU no conoce infinito ni NaN (x/0 da el mayor número y la raíz usa el valor absoluto). build_game.py
 * cambia cada div.s y sqrt.s del juego por una versión con esos topes, que además anota aquí los divisores cero.
 *
 * Queda una vía: un producto que desborda. Si un cuerpo de la física termina con un número inválido se contagia todo, su celda
 * cae fuera del mapa y el juego lee cualquier cosa. Por eso, después de integrar, un cuerpo así vuelve a su última posición
 * buena, y la búsqueda de paredes no sale de la cuadrícula. */
#include "platform.h"
#include <string.h>
#include <stdio.h>

typedef unsigned int __attribute__((may_alias)) W32;
typedef float __attribute__((may_alias)) F32;

extern volatile unsigned int psp_frame;

struct { volatile unsigned int n, pc; } psp_dz;   /* divisiones entre cero: cuántas y dónde fue la última */

#define BAD(w) (((w) & 0x7F800000u) == 0x7F800000u)
static int bad(const W32 *p, int n) {
    unsigned int r = 0;
    while (n--) r |= BAD(*p++);
    return r;
}

static void dz_log(void) {
    static unsigned int seen[48], n_seen, last;
    unsigned int pc = psp_dz.pc;
    if (psp_dz.n == last) return;
    last = psp_dz.n;
    for (unsigned int i = 0; i < n_seen; i++) if (seen[i] == pc) return;
    if (n_seen == 48) return;
    seen[n_seen++] = pc;
    psp_log("finitos: división entre cero en pc=%08x (cuadro %u, van %u)", pc, psp_frame, last);
}

/* Última pose buena de cada cuerpo: giro y posición, 0xA0-0xDF. */
static struct { const void *body; W32 pose[16]; } g_good[64];

#ifdef NAN_PRUEBA
static void inject(W32 *b) {   /* NAN_PRUEBA=1 link_game.py: estropea la velocidad de un cuerpo cada tanto */
    static unsigned int n;
    if (++n % 500 == 0) { b[0x60 / 4] = 0x7FC00000u; b[0x64 / 4] = 0x7F800000u; }
    if (n % 1100 == 0) b[0xD0 / 4] = 0x7FC00000u;
}
#else
#define inject(b) ((void)0)
#endif

void __real_phys_body_integrate(float dt, void *obj);
void __wrap_phys_body_integrate(float dt, void *obj) {
    static unsigned int said;
    W32 *b = obj;
    int k = ((unsigned int)obj >> 4 ^ (unsigned int)obj >> 10) & 63;
    dz_log();
    inject(b);
    __real_phys_body_integrate(dt, obj);
    if (!bad(b, 0x114 / 4)) {
        g_good[k].body = obj;
        memcpy(g_good[k].pose, b + 0xA0 / 4, 64);
        return;
    }
    if (said++ < 40) {
        char at[80];
        int n = 0;
        at[0] = 0;
        for (int i = 0; i < 0x114 / 4 && n < 70; i++)
            if (BAD(b[i])) n += snprintf(at + n, sizeof at - n, " %x", i * 4);
        psp_log("finitos: cuerpo %08x con números inválidos en%s (cuadro %u), vuelve a su última posición; estado %08x, giro anterior "
                "%08x %08x %08x", (unsigned int)obj, at, psp_frame, b[0x144 / 4], b[0x20 / 4], b[0x24 / 4], b[0x28 / 4]);
    }
    if (g_good[k].body == obj)
        memcpy(b + 0xA0 / 4, g_good[k].pose, 64);
    for (int i = 0; i < 0x114 / 4; i++)
        if (BAD(b[i])) b[i] = 0;
}

/* La celda de cada punta tiene que estar en el mapa: el original no lo mira. */
extern unsigned int psp_gp_base;   /* el mapa: *(gp+0x7CC)+0xC */
static int off_grid(const float *p0, const float *p1, const char *who) {
    const unsigned char *g = *(const unsigned char **)(*(const unsigned int *)(psp_gp_base + 0x7CC) + 0xC);
    const float w = *(const unsigned short *)(g + 0x10), h = *(const unsigned short *)(g + 0x12);
    const float ox = *(const F32 *)(g + 0x20), oz = *(const F32 *)(g + 0x28);
    const float x0 = p0[0] - ox, z0 = p0[2] - oz, x1 = p1[0] - ox, z1 = p1[2] - oz;
    if (x0 >= 0 && x0 < w && z0 >= 0 && z0 < h && x1 >= 0 && x1 < w && z1 >= 0 && z1 < h)   /* con NaN da falso */
        return 0;
    static unsigned int said;
    if (said++ < 20)
        psp_log("finitos: pared (%s) buscada fuera del mapa: de %08x,%08x a %08x,%08x, mapa de %dx%d (cuadro %u)", who, ((const W32 *)p0)[0],
                ((const W32 *)p0)[2], ((const W32 *)p1)[0], ((const W32 *)p1)[2], (int)w, (int)h, psp_frame);
    return 1;
}
void *__real_track_raycast_walls(const float *p0, const float *p1, float *n);
void *__wrap_track_raycast_walls(const float *p0, const float *p1, float *n) {
    return off_grid(p0, p1, "auto") ? 0 : __real_track_raycast_walls(p0, p1, n);
}
int __real_track_grid_raycast_walls(const float *p0, const float *p1, void **hit, float *n);
int __wrap_track_grid_raycast_walls(const float *p0, const float *p1, void **hit, float *n) {
    return off_grid(p0, p1, "cámara") ? 0 : __real_track_grid_raycast_walls(p0, p1, hit, n);
}

/* La cámara sigue al auto: si le llega un número inválido se le queda para siempre. Vuelve a su última posición buena (+0x2F0). */
int __real_cam_resolve_world_collision(float up, void *cam, const float *target, int flag);
int __wrap_cam_resolve_world_collision(float up, void *cam, const float *target, int flag) {
    static struct { const void *cam; W32 pos[4]; } good[4];
    static unsigned int said, turn;
    W32 *pos = (W32 *)(*(unsigned int *)cam + 0x2F0);
    int k = 0;
    while (k < 4 && good[k].cam != cam) k++;
#ifdef NAN_PRUEBA
    static unsigned int n;
    if (++n % 400 == 0) pos[0] = 0x7FC00000u;
    if (n % 700 == 0) ((F32 *)pos)[2] = 5000.0f;
#endif
    for (int pass = 0; ; pass++) {
        if (bad(pos, 4)) {
            if (said++ < 20)
                psp_log("finitos: cámara con números inválidos %s: %08x %08x %08x, destino %08x %08x %08x (cuadro %u)", pass ? "al salir" : "al entrar",
                        pos[0], pos[1], pos[2], target ? ((const W32 *)target)[0] : 0, target ? ((const W32 *)target)[1] : 0,
                        target ? ((const W32 *)target)[2] : 0, psp_frame);
            if (k < 4) memcpy(pos, good[k].pos, 16);
            else if (target && !bad((const W32 *)target, 4)) memcpy(pos, target, 16);
            else memset(pos, 0, 16);
        }
        if (pass) break;
        flag = __real_cam_resolve_world_collision(up, cam, target, flag);
    }
    if (k == 4) k = turn++ & 3;
    good[k].cam = cam;
    memcpy(good[k].pos, pos, 16);
    return flag;
}
