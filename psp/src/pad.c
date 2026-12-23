/* Mando: reemplaza la capa engine/platform/pad del juego (libpad de la PS2) con los botones de la PSP.
 *
 * El juego busca cada función con una máscara de botones de PS2 que saca de la configuración elegida (1, 2 o 3). Aquí se
 * lee qué botón de la PSP cumple cada función en esa configuración y se entrega la máscara que el juego espera.
 *
 *   PSP                    configuración 1   2             3
 *   L                      poder 1           acrobacias    poder 1
 *   R                      acrobacias        poder 1       poder 2
 *   Triángulo              poder 2           poder 2       acrobacias
 *   X / Cuadrado           acelerar / frenar y retroceder
 *   Círculo                freno de mano
 *   stick, izq. y der.     dirección
 *   arriba                 toque: cambiar cámara; mantenido: bocina
 *   abajo                  mirar atrás (con un poder, lo suelta hacia atrás)
 *   Select / Start         reponer el auto / pausa
 *
 * Acrobacias: en el aire, mantener su botón y dar una dirección con el stick o la cruceta (con Cuadrado cambia el giro).
 * En los menús y en la pausa los botones van directo: L y R son L1 y R1 y el stick mueve el cursor.
 * Las pantallas que dibujan el control (adapta.c y psp/tools/pantallas.py) siguen esta tabla: cambiarlas juntas. */
#include "platform.h"
#include <pspctrl.h>
#include <pspthreadman.h>
#include <string.h>

enum { P_L1 = 4, P_R1 = 8, P_UP = 0x1000, P_RIGHT = 0x2000, P_DOWN = 0x4000, P_LEFT = 0x8000 };

static unsigned int g_buttons;
extern unsigned int psp_gp_base;
extern unsigned char ps2_image[];
#define HORN_US 250000   /* arriba: más que esto es bocina */
static int g_race;   /* solo la carrera lee el stick: mientras lo pida, estamos en carrera */
static unsigned char __attribute__((aligned(4))) g_analog[28];   /* derecho x, y; izquierdo x, y; presión */

#ifdef PAD_SCRIPT   /* solo para pruebas: guion con líneas "cuadro botones(hex, PSP) x y"; vale hasta la siguiente */
#include <stdio.h>
unsigned int psp_frame_count(void);   /* gs_psp.c */
void frontend_cheat_unlock_all(void);
void race_on_car_finish(unsigned char *car);
static void script(SceCtrlData *c) {
    static struct { unsigned int f, b, x, y; } s[256];
    static int n = -1, at = -1;
    if (n < 0) {
        n = 0;
        FILE *f = fopen("mando.txt", "r");
        while (f && n < 256 && fscanf(f, "%u %x %u %u", &s[n].f, &s[n].b, &s[n].x, &s[n].y) == 4)
            n++;
        if (f)
            fclose(f);
        psp_log("mando: guion de %d pasos", n);
    }
    int i = at;
    while (i + 1 < n && s[i + 1].f <= psp_frame_count())
        i++;
    if (i != at) {
        at = i;
        psp_log("mando: cuadro %u, carrera %d, botones %04x stick %u,%u", psp_frame_count(), g_race, s[i].b, s[i].x,
                s[i].y);
        if (s[i].b & 0x2000000)   /* abre todos los autos, pistas y copas, como el código secreto del juego */
            frontend_cheat_unlock_all();
        if (s[i].b & 0x8000000) {   /* la cámara y el marcador siguen al auto x (los manejados por la máquina recorren la pista) */
            unsigned int *e = (unsigned int *)(psp_gp_base + 0x5B0), n = *(int *)(psp_gp_base + 0xB80);
            if (s[i].x < n) {
                unsigned int car = *(unsigned int *)(psp_gp_base + 0xB90 + s[i].x * 4), a = *(unsigned int *)(car + 0xA8);
                unsigned int m = *(unsigned int *)(a + 12);
                e[0] = car; e[1] = a; e[2] = m + 0xA0; e[3] = m + 0x60; e[4] = m + 0x80;
            }
            s[i].x = 128;
        }
        if (s[i].b & 0x10000000 && g_race)   /* el jugador llega a la meta: para ver resultados y repetición */
            race_on_car_finish(*(unsigned char **)(psp_gp_base + 0xBB0));
        if (s[i].b & 0x4000000) {   /* memoria del juego: x = dirección de PS2 (decimal), y = palabras */
            const unsigned int *w = (const unsigned int *)(ps2_image + (s[i].x - 0x100000));
            for (unsigned int k = 0; k < s[i].y; k += 4)
                psp_log("mem %06x: %08x %08x %08x %08x", s[i].x + k * 4, w[k], w[k + 1], w[k + 2], w[k + 3]);
            s[i].x = s[i].y = 128;
        }
    }
    if (i >= 0) {
        c->Buttons = s[i].b;
        c->Lx = s[i].x;
        c->Ly = s[i].y;
    }
}
#endif

/* Funciones de la configuración del jugador 1, en el orden de la tabla del juego (13 máscaras en gp+0x1110). */
enum { F_HORN, F_LEFT, F_RIGHT, F_GAS, F_HAND, F_BRAKE, F_RESET, F_POWER1, F_POWER2, F_REAR, F_STUNT, F_CAMERA, F_PAUSE };

static unsigned int race_buttons(unsigned int p) {
    static const unsigned char act[3][3] = {   /* L, R, Triángulo */
        { F_POWER1, F_STUNT, F_POWER2 }, { F_STUNT, F_POWER1, F_POWER2 }, { F_POWER1, F_POWER2, F_STUNT } };
    static unsigned int t0;
    static int held, tap;   /* held: 1 = arriba pulsado, 2 = ya sonó la bocina; tap: lecturas que falta entregar la cámara */
    const unsigned int *m = (const unsigned int *)(psp_gp_base + 0x1110);
    int cfg = ps2_image[0x0022A044 - 0x00100000];
    const unsigned char *a = act[cfg < 3 ? cfg : 0];
    unsigned int b = 0, now = sceKernelGetSystemTimeLow();
    if (p & PSP_CTRL_LTRIGGER) b |= m[a[0]];
    if (p & PSP_CTRL_RTRIGGER) b |= m[a[1]];
    if (p & PSP_CTRL_TRIANGLE) b |= m[a[2]];
    if (p & PSP_CTRL_CROSS) b |= m[F_GAS];
    if (p & PSP_CTRL_SQUARE) b |= m[F_BRAKE];
    if (p & PSP_CTRL_CIRCLE) b |= m[F_HAND];
    if (p & PSP_CTRL_SELECT) b |= m[F_RESET];
    if (p & PSP_CTRL_START) b |= m[F_PAUSE];
    if (p & PSP_CTRL_LEFT) b |= m[F_LEFT];
    if (p & PSP_CTRL_RIGHT) b |= m[F_RIGHT];
    if (b & m[F_STUNT]) {   /* arriba y abajo son dirección de la acrobacia */
        b |= (p & (PSP_CTRL_UP | PSP_CTRL_DOWN)) << 8;
        held = tap = 0;
        return b;
    }
    if (p & PSP_CTRL_DOWN) b |= m[F_REAR];
    if (p & PSP_CTRL_UP) {
        if (!held)
            t0 = now, held = 1;
        if (now - t0 >= HORN_US) {
            b |= m[F_HORN];
            held = 2;
        }
    } else {
        if (held == 1)
            tap = 2;
        held = 0;
        if (tap > 0) {
            tap--;
            b |= m[F_CAMERA];
        }
    }
    return b;
}

int pad_init(int unused) {
    (void)unused;
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    memset(g_analog, 0x80, 4);
    return 0;
}

void pad_poll_all(void) {
    SceCtrlData c;
    if (sceCtrlPeekBufferPositive(&c, 1) < 1)
        return;
#ifdef PAD_SCRIPT
    script(&c);
#endif
#ifdef AUTOPILOTO
    {
        void psp_piloto_pad(SceCtrlData *c);
        psp_piloto_pad(&c);
    }
#endif
    unsigned int p = c.Buttons, b = 0;
    {   /* L + R + SELECT: muestra u oculta los FPS */
        extern int psp_fps_show;
        static int held;
        int combo = (p & (PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SELECT)) ==
                    (PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SELECT);
        if (combo && !held)
            psp_fps_show ^= 1;
        held = combo;
        extern int psp_photo;   /* L + SELECT: foto (captura.c) */
        static int held_photo;
        int ph = (p & (PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SELECT)) == (PSP_CTRL_LTRIGGER | PSP_CTRL_SELECT);
        if (ph && !held_photo)
            psp_photo = 1;
        held_photo = ph;
        if (ph)
            p &= ~(PSP_CTRL_LTRIGGER | PSP_CTRL_SELECT);
        if (combo)
            p &= ~(PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SELECT);
    }
    int race = g_race > 0 && *(signed char *)(psp_gp_base + 0xA55) < 0 &&   /* >= 0: jugador que puso la pausa */
               *(unsigned char *)(psp_gp_base + 0xAF4) != 13;   /* 13: menú de resultados, encima de la carrera */
    if (g_race > 0)
        g_race--;
    g_analog[0] = g_analog[1] = 0x80;
    g_analog[2] = c.Lx;
    g_analog[3] = c.Ly;
    static unsigned int stale = ~0u;   /* lo que ya venía apretado de la pausa no cuenta en carrera hasta soltarlo */
    stale = race ? stale & p : ~0u;
    if (race) {
        b = race_buttons(p & ~(stale & (PSP_CTRL_TRIANGLE | PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_UP)));
    } else {
        b |= (p & (PSP_CTRL_TRIANGLE | PSP_CTRL_CIRCLE | PSP_CTRL_CROSS | PSP_CTRL_SQUARE)) >> 8;
        b |= (p & (PSP_CTRL_SELECT | PSP_CTRL_START | PSP_CTRL_UP | PSP_CTRL_RIGHT | PSP_CTRL_DOWN | PSP_CTRL_LEFT)) << 8;
        b |= ((p & PSP_CTRL_LTRIGGER) ? P_L1 : 0) | ((p & PSP_CTRL_RTRIGGER) ? P_R1 : 0);
        if (c.Lx < 0x40) b |= P_LEFT;   /* el stick hace de cruceta */
        else if (c.Lx > 0xC0) b |= P_RIGHT;
        if (c.Ly < 0x40) b |= P_UP;
        else if (c.Ly > 0xC0) b |= P_DOWN;
    }
#ifdef PAD_SCRIPT
    if (race && b != g_buttons)
        psp_log("mando: configuración %d, el juego recibe %04x", ps2_image[0x0022A044 - 0x00100000] + 1, b);
#endif
    g_buttons = b;
}

/* Un solo mando, sin vibración. Tipo 3 = DualShock sin botones de presión. */
unsigned int pad_get_buttons(int port) { return port == 0 ? g_buttons : 0; }
int pad_get_type(int port) { return port == 0 ? 3 : 0; }
void *pad_get_analog_data(int port) {
    if (port != 0)
        return 0;
    g_race = 2;
    return g_analog;
}
int scePadGetState(int port, int slot) { (void)slot; return port == 0 ? 6 : 0; }   /* 6 = estable, 0 = sin mando */
int pad_has_vibration(int port) { (void)port; return 0; }
void pad_set_vibration_enabled(int port, int on) { (void)port; (void)on; }
void pad_set_small_motor(int port, int on) { (void)port; (void)on; }
void pad_set_large_motor(int port, int speed) { (void)port; (void)speed; }
void pad_stop_all_vibration(void) {}
