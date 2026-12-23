/* SOLO pruebas (AUTOPILOTO=1 link_game.py): la IA del juego conduce el auto del jugador y los menús se recorren solos.
 *
 * piloto.txt, junto al EBOOT: "opciones modo segundos guion pista pista ...". Opciones, en hexadecimal: 1 = conduce la IA,
 * 2 = menús solos, 4 = abre autos, pistas y copas, 8 = usa los poderes, 10 a 70 = de 1 a 7 pasos de juego de más por cuadro
 * (para recorrer rápido), 80 = rompe los objetos de la pista uno por uno.
 * 100 = cada 2 s un empujón al azar (con giro) al auto y a los rivales, para maltratar la física; 200 = mucho más fuerte.
 * Modo: opción de la pantalla de modos (0 = primera). Segundos: a los cuántos de carrera se llega a la meta a la fuerza
 * (0 = carrera completa). Pistas: circuito * 2 + variante; las carreras las toman en orden y al acabar la lista vuelven al
 * principio (sin pistas, la que diga el menú).
 * Guion: qué hacer, una letra cada vez, y al acabar siempre f: c, r, x = pausar a los 10 s de carrera y continuar, reiniciar o
 * salir; f, R, V = llegar a la meta y salir, reiniciar o ver la repetición. "-" si no hay.
 *
 * La IA se arma sobre el auto con sus propias funciones: por un momento el auto lleva el estado de un rival (+0x158) y es el
 * único de la lista. */
#include "platform.h"
#include <pspctrl.h>
#include <pspsysmem.h>
#include <string.h>
#include <stdio.h>

typedef unsigned int __attribute__((may_alias)) W32;
typedef float __attribute__((may_alias)) F32;
typedef unsigned char U8;

extern unsigned int psp_gp_base;
extern unsigned char ps2_image[];
extern volatile unsigned int psp_frame;
#define GP(o) (*(W32 *)(psp_gp_base + (o)))
#define AT(a) (ps2_image + ((a) - 0x00100000))
#define W(p, o) (*(W32 *)((U8 *)(p) + (o)))
#define F(p, o) (*(F32 *)((U8 *)(p) + (o)))

void ai_car_init_state(void *car, unsigned int arg);
void ai_update_path_lookahead(void *car);
void ai_update_car_steering(void *car, unsigned int dt);
void ai_update_car_throttle_steer(int dt);
void race_on_car_finish(U8 *car);
void frontend_cheat_unlock_all(void);
void heap_free(void *p);

static char g_steps[64];
static int g_step;
static int g_opt = -1, g_mode, g_secs, g_track[32], g_tracks, g_next, g_races;

static void config(void) {
    g_opt = 0;
    FILE *f = fopen("piloto.txt", "r");
    if (!f) return;
    if (fscanf(f, "%x %d %d %63s", (unsigned *)&g_opt, &g_mode, &g_secs, g_steps) != 4) g_opt = 0;
    while (g_tracks < 32 && fscanf(f, "%d", &g_track[g_tracks]) == 1) g_tracks++;
    fclose(f);
    if (g_steps[0] == '-') g_steps[0] = 0;
    psp_log("piloto: opciones %x, modo %d, %d s, guion %s, %d pistas", g_opt, g_mode, g_secs, g_steps, g_tracks);
}

/* La parte del auto no se repite: ya es del jugador. */
static int g_init;
void __real_car_actor_init(void *car, void *arg);
void __wrap_car_actor_init(void *car, void *arg) { if (!g_init) __real_car_actor_init(car, arg); }

/* Paredes de largo cero: su normal no existe y es una división entre cero en el choque. */
static void walls(void) {
    const U8 *g = (const U8 *)W(GP(0x7CC), 0xC), *v = (const U8 *)W(g, 0x40), *e = (const U8 *)W(g, 0x4C);
    const int w = *(const unsigned short *)(g + 0x10), h = *(const unsigned short *)(g + 0x12);
    int n = 0, zero = 0;
    for (int c = 0; c < w * h; c++) {
        const U8 *q = (const U8 *)W(g, 0x50 + c * 4);
        for (int k = 0; q && k < q[1]; k++) {
            const unsigned short *s = (const unsigned short *)(e + ((const unsigned short *)(q + 2))[q[0] + k] * 8);
            const U8 *a = v + s[0] * 16, *b = v + s[1] * 16;
            const float x = F(a, 0) - F(b, 0), z = F(a, 8) - F(b, 8);
            n++;
            if (x * x + z * z < 1e-9f && zero++ < 20) psp_log("piloto: pared de largo cero en %f %f %f, celda %d,%d", F(a, 0), F(a, 4), F(a, 8), c % w, c / w);
        }
    }
    psp_log("piloto: %d paredes, %d de largo cero, mapa %dx%d", n, zero, w, h);
}

static U8 __attribute__((aligned(16))) g_ai[0xA0];
static unsigned int g_sub;   /* el +0x158 del jugador mientras conduce la IA */

static void drive(U8 *car, int dt) {
    static U8 *who;
    static unsigned int clock;
    W32 *head = &GP(0x1178);
    const unsigned int old = *head, sub = W(car, 0x158), next = W(car, 0x15C), now = GP(0xBC8);
    if (who != car || now < clock) {   /* carrera nueva */
        g_init = 1;
        ai_car_init_state(car, 0);
        g_init = 0;
        memcpy(g_ai, (void *)W(car, 0x158), sizeof g_ai);
        heap_free((void *)W(car, 0x158));
        walls();
        psp_log("piloto: la IA toma el auto %08x (cuadro %u)", (unsigned)car, psp_frame);
    }
    who = car;
    clock = now;
    *head = (unsigned)car;
    W(car, 0x15C) = 0;
    g_sub = sub;
    W(car, 0x158) = (unsigned)g_ai;
    if (W(car, 0x10C) == 0) {
        ai_update_path_lookahead(car);
        ai_update_car_steering(car, dt);
    }
    ai_update_car_throttle_steer(dt);
    *head = old;
    W(car, 0x15C) = next;
    W(car, 0x158) = sub;
    U8 *c = (U8 *)W(car, 0xEC);   /* pedales y volante, como race_update_cars con los rivales */
    const int gear = g_ai[0x38];
    c[0x34] = 1 | (gear == 2 ? 2 : gear == 1 ? 4 : gear == 0 ? 8 : 0);
    F(c, gear ? 0x3C : 0x40) = F(g_ai, 0x34);
    F(c, 0x38) = F(g_ai, 0x2C) / F(c, 0x4C);
}

/* Choca el siguiente objeto rompible con el auto y le quita la vida, para que salten sus pedazos. */
void *actor_list_head(void);
unsigned int actor_prop_dispatch(unsigned int event, U8 *obj, unsigned int a, unsigned int b);
static void smash(U8 *car) {
    static unsigned int n;
    for (U8 *a = actor_list_head(); a; a = (U8 *)W(a, 0xA0)) {
        if (a[0xC6] != 2 || (int)W(a, 0xFC) < 0 || W(a, 0xF0) >> 31 || *(short *)(a + 0xC4) < 0) continue;
        n++;
        psp_log("piloto: rompe %u, tipo %d en %.1f %.1f %.1f", n, W(a, 0xFC), F(a, 0x40), F(a, 0x44), F(a, 0x48));
        actor_prop_dispatch(8, a, (unsigned)car, 0);
        W(a, 0xD4) &= ~4;
        *(short *)(a + 0xC4) = -1;
        return;
    }
}

static unsigned int g_shoves;
static float rnd(void) {   /* -1 a 1 */
    static unsigned int s = 12345;
    s = s * 1103515245u + 12345u;
    return (int)(s >> 8 & 0xFFFF) / 32768.0f - 1.0f;
}
static void shove(void) {
    for (int k = 0; k < (int)GP(0xB80); k++) {
        U8 *car = (U8 *)W(psp_gp_base + 0xB90, k * 4), *b = car && W(car, 0xA8) ? (U8 *)W(W(car, 0xA8), 0xC) : 0;
        if (!b || (k + g_shoves) & 1) continue;
        const float m = (g_opt & 0x200 ? 5.0f : 1.2f) + 0.6f * rnd();
        F(b, 0x60) *= m;
        F(b, 0x64) += 1.5f + 1.5f * rnd();
        F(b, 0x68) *= m;
        F(b, 0x80) += 6.0f * rnd();
        F(b, 0x84) += 6.0f * rnd();
        F(b, 0x88) += 6.0f * rnd();
    }
    g_shoves++;
}

void __real_race_update_player_car(U8 *car, int dt);
void __wrap_race_update_player_car(U8 *car, int dt) {
    __real_race_update_player_car(car, dt);
    if (!(g_opt & 1)) return;
    const unsigned int now = GP(0xBC8), id = *(U8 *)W(car, 0x158);
    drive(car, dt);
    if (g_opt & 8 && W(car, 0x10C) == 0 && now > 0xE10)   /* un toque de cada poder cada 4 s */
        for (int k = 0; k < 2; k++)
            if ((now + k * 2400) / 4800 != (now + k * 2400 - dt) / 4800)
                W(W(car, 0x158), 0xC) |= GP(0x112C + id * 0x34 + k * 4);
    if (g_opt & 0x80 && now > 0xE10 && now / 300 != (now - dt) / 300) smash(car);
    if (g_opt & 0x100 && now > 0xE10 && now / 2400 != (now - dt) / 2400) shove();
    static unsigned int last;
    if (now / 6000 != last) {   /* 1200 por segundo */
        last = now / 6000;
        psp_log("piloto: t %u s, vuelta %d de %d, puesto %d, en %.1f %.1f %.1f, velocidad %.1f, llegó %u", now / 1200, *(short *)(car + 0xF2),
                (int)W(GP(0xAD0), 0xC), (signed char)car[0xF0] + 1, F(car, 0x40), F(car, 0x44), F(car, 0x48), F(car, 0xD8), W(car, 0x10C));
    }
    if (g_secs && now > 0xE10 + (unsigned)g_secs * 1200 && W(car, 0x10C) == 0)
        race_on_car_finish(car);
}

void __real_frontend_build_race_roster(int demo);
void __wrap_frontend_build_race_roster(int demo) {
    if (g_opt < 0) config();
    U8 *t = AT(0x002288B0);
    if (!demo && g_tracks && !*AT(0x00228887)) {
        const int k = g_track[g_next++ % g_tracks];
        t[0] = k >> 1;
        t[1] = k & 1;
    }
    __real_frontend_build_race_roster(demo);
    psp_log("piloto: carrera %d, pista %d (circuito %d, variante %d) \"%.40s\", modo %d, copa %d, acrobacias %d, demo %d, memoria libre %d KB",
            ++g_races, t[0] * 2 + t[1], t[0], t[1], (const char *)(psp_gp_base + 0x12C0), *AT(0x0022871B), *AT(0x00228887),
            *AT(0x00228888), demo, (int)sceKernelTotalFreeMemSize() / 1024);
}

/* Reponer el auto borra sus poderes y el número de jugador sale de +0x158: ahí tiene que estar el estado de verdad. */
void __real_car_powerup_reset_all(U8 *car);
void __wrap_car_powerup_reset_all(U8 *car) {
    const unsigned int sub = W(car, 0x158);
    if (sub == (unsigned)g_ai) W(car, 0x158) = g_sub;
    __real_car_powerup_reset_all(car);
    W(car, 0x158) = sub;
}

static int g_in_race;
void __real_game_run_race_mode(void);
void __wrap_game_run_race_mode(void) {
    g_in_race = 1;
    __real_game_run_race_mode();
    g_in_race = 0;
}

void __real_race_sim_update_frame(void);
void __wrap_race_sim_update_frame(void) {
    for (int k = g_opt >> 4 & 7; k > 0; k--) {
        if (*(U8 *)(psp_gp_base + 0xAF4) != 4 || *(signed char *)(psp_gp_base + 0xA55) >= 0 || W(GP(0xAD0), 0x2C)) break;
        __real_race_sim_update_frame();
        GP(0xBC8) += GP(0xBC4);
    }
    __real_race_sim_update_frame();
}

/* Memoria del juego: libre en total y el mayor hueco. */
static void arena(void) {
    static unsigned int low = ~0u;
    const W32 *r = (const W32 *)GP(-0x2750);
    const int n = (int)GP(-0x2754);
    unsigned int sum = 0, big = 0;
    if (!r || n < 3 || n > 4000) return;
    for (int i = 1; i + 1 <= n; i += 2) {
        const unsigned int k = r[i + 1] - r[i];
        sum += k;
        if (k > big) big = k;
    }
    if (big < low) low = big;
    psp_log("piloto: arena libre %u KB, hueco mayor %u KB (mínimo %u), huecos %d, sistema %d KB", sum / 1024, big / 1024, low / 1024,
            n / 2, (int)sceKernelTotalFreeMemSize() / 1024);
}

static int step(void) { return g_steps[g_step] ? g_steps[g_step] : 'f'; }
static void step_done(void) {
    psp_log("piloto: hecho %c (cuadro %u)", step(), psp_frame);
    if (g_steps[g_step]) g_step++;
}

/* Menú con pregunta (0 = sin preguntar, 1 = no, 2 = sí): botón que acerca a confirmar la opción que se quiere. */
static unsigned int choose(int want, int sel, int ask) {
    if (sel != want) return PSP_CTRL_UP;   /* abajo no llega a la primera opción de los resultados: es así en el juego */
    if (ask == 1) return PSP_CTRL_RIGHT;
    if (ask == 2) step_done();
    return PSP_CTRL_CROSS;
}

static unsigned int race_pad(int stage) {
    const signed char *g = (const signed char *)psp_gp_base;
    const int s = step(), cup = *AT(0x00228887);
    if (stage != 13 && W(GP(0xAD0), 0x2C)) return 0;   /* repetición: que termine sola */
    if (stage == 13) return choose(s == 'R' ? 0 : s == 'V' ? 1 : 2, g[0xA41], g[0xA40]);
    if (stage != 4) return 0;
    if (g[0xA55] >= 0) {   /* en pausa */
        if (s == 'c') {
            step_done();
            return PSP_CTRL_START;
        }
        return choose(s == 'r' ? 3 : cup ? 3 : 4, g[0xA53], g[0xA52]);
    }
    if ((s == 'c' || s == 'r' || s == 'x') && GP(0xBC8) > 0xE10 + 12000) return PSP_CTRL_START;
    return 0;
}

/* Botones de los menús. En carrera solo toca algo al terminar. */
void psp_piloto_pad(SceCtrlData *c) {
    static unsigned int n, prev, unlocked, held;
    if (g_opt < 0) config();
    n++;
    if (n % 600 == 0) arena();
    const U8 *m = (const U8 *)GP(0x120C);
    const int stage = *(U8 *)(psp_gp_base + 0xAF4);
    const int st = g_in_race || !m ? -stage : *(const short *)m;
    if (st != (int)prev) {
        psp_log("piloto: pantalla %d (cuadro %u)", st, psp_frame);
        prev = st;
        arena();
    }
    if (g_opt & 4 && st == 100 && !unlocked) {
        unlocked = 1;
        frontend_cheat_unlock_all();
    }
    if (!(g_opt & 2)) return;
    if (n % 40 >= 4) {
        held = 0;
        return;
    }
    if (g_in_race) {
        if (n % 40 == 0) held = race_pad(stage);
        c->Buttons |= held;
        return;
    }
    if (st == 200 && m[8] != g_mode) c->Buttons |= m[8] < g_mode ? PSP_CTRL_DOWN : PSP_CTRL_UP;
    else c->Buttons |= PSP_CTRL_CROSS;
}
