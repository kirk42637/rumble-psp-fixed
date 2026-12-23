/* Funciones del juego que la decomp no tiene: solo se usan como puntero, así que no aparecen en su mapa.
 * Escritas para el port a partir de lo que hace el ELF original. Los desplazamientos son los de sus estructuras. */
#include "platform.h"

typedef unsigned char B;
#define P(p, o) (*(B **)((B *)(p) + (o)))
#define F(p, o) (*(float *)((B *)(p) + (o)))
#define S(p, o) (*(int *)((B *)(p) + (o)))

extern unsigned int psp_gp_base;
void scene_queue_object(B *obj, int lod);
int phys_obj_update(float dt, B *obj);
int actor_timebonus_init(B *obj, B *src, int op);
int actor_timebonus_on_collect(B *obj, B *other);
void actor_timebonus_update(B *obj, int dt);
int actor_base_dispatch(unsigned int cmd, void *obj, void *a2, int a3);

static void q(void *d, const void *s) {   /* 16 bytes */
    typedef unsigned int __attribute__((may_alias)) W;
    W *a = d;
    const W *b = s;
    a[0] = b[0]; a[1] = b[1]; a[2] = b[2]; a[3] = b[3];
}

static void mul4(float *o, const float *m, const float *v) {   /* matriz por columnas */
    float r[4];
    for (int i = 0; i < 4; i++)
        r[i] = m[i] * v[0] + m[4 + i] * v[1] + m[8 + i] * v[2] + m[12 + i] * v[3];
    q(o, r);
}

/* Copia la matriz del cuerpo físico al modelo. */
/* ps2 0x0014A590 */
void func_0014A590(float dt, B *o, void *sub) {
    B *mesh = P(P(o, 20), 0), *body = P(o, 12), *col = P(o, 16);
    int i; (void)dt; (void)sub;
    for (i = 0; i < 64; i += 16) q(mesh + i, body + 160 + i);
    mul4((float *)(mesh + 64), (const float *)mesh, (const float *)(P(mesh, 112) + 80));
    q(mesh + 80, col + 288);
    F(mesh, 96) = F(col, 120);
}

/* Dibuja un objeto físico (conos, cajas). */
/* ps2 0x0014A580 */
void func_0014A580(B *sub, int flags) { (void)flags; scene_queue_object(P(sub, 0), -1); }

/* Dibujo de un objeto lanzado por un poder. */
/* ps2 0x00147140 */
void func_00147140(B *sub, int flags) { func_0014A580(sub, flags); }

/* Paso físico de un objeto lanzado: descuenta su tiempo de vida. */
/* ps2 0x001470F0 */
void func_001470F0(float dt, B *o) {
    B *t = P(o, 48);
    if (t && F(t, 16) > 0.0f) { F(t, 16) -= dt; if (F(t, 16) < 0.0f) F(t, 16) = 0.0f; }
    phys_obj_update(dt, o);
}

/* Actor de bono de tiempo (clase 11): reparte sus mensajes. */
/* ps2 0x001817D0 */
int func_001817D0(unsigned int cmd, B *o, B *a2, int a3) {
    switch (cmd & 0xFF) {
    case 1: return 272;
    case 2: return actor_timebonus_init(o, a2, a3);
    case 10: return 0;
    case 3: if (S(o, 236) > 0) return 0; break;
    case 7: return S(o, 236) <= 0 && (a2[198] == 1 || a2[198] == 7);
    case 8: if (S(o, 236) > 0 || !actor_timebonus_on_collect(o, a2)) return 0; /* sigue */
    case 6:
        if (S(o, 236) > 0) {
            if ((S(o, 236) -= (int)a2) > 0) return 0;
            *(short *)(o + 204) = *(short *)(o + 242);
        }
        actor_timebonus_update(o, (int)a2);
        break;
    }
    return actor_base_dispatch(cmd, o, a2, a3);
}

/* Cámara fija: entrega su matriz. */
/* ps2 0x001585A0 */
int D_001585A0(B *rig, int slot, float *out) {
    B *e; int i; (void)slot;
    if (!S(rig, 0) || !(e = P((B *)psp_gp_base + 1464 + S(rig, 64) * 20, 0))) return 0;
    for (i = 0; i < 12; i++) out[i] = F(e, i * 4);
    for (i = 0; i < 4; i++) out[12 + i] = F(e, 48 + i * 4) + F(e, 16 + i * 4) * 0.03125f + F(e, 32 + i * 4) * 0.0625f;
    return 1;
}

/* Pieza giratoria del auto: avanza un cuarto de vuelta cada 1/8 de segundo. */
/* ps2 0x0013F280 */
void func_0013F280(float dt, B *car, B *m) {
    B *b = P(car, 12); float *n = (float *)(b + 176), *a = (float *)(b + 192), *r1 = (float *)(m + 64), *r2 = (float *)(m + 80); int i, k;
    F(m, 16) -= dt;
    if (F(m, 16) < 0.0f) { F(m, 16) = 0.125f; if (++S(m, 20) >= 4) S(m, 20) = 0; }
    q(m + 48, b + 160); k = S(m, 20);
    for (i = 0; i < 4; i++) {
        if (k == 0) { r1[i] = n[i]; r2[i] = a[i]; }
        else if (k == 1) { r1[i] = a[i]; r2[i] = -n[i]; }
        else if (k == 2) { r1[i] = -n[i]; r2[i] = -a[i]; }
        else { r1[i] = -a[i]; r2[i] = n[i]; }
    }
    mul4((float *)(m + 96), (const float *)(b + 160), (const float *)(m + 32));
}

/* Volumen de un canal del módulo de audio (orden 10). Es lo que mueven las barras de sonido y la entrada de la música. */
void *audio_cmd_alloc(unsigned int op);
/* ps2 0x001AC3F0 */
void func_001AC3F0(int channel, unsigned int vol) {
    B *c = audio_cmd_alloc(10);
    if (c) { c[1] = channel; c[2] = vol; }
}

/* Placa del auto: al cargar el modelo, la textura 0x1420 del banco 0 se cambia por la que lleva el texto de la placa. */
/* ps2 0x001CB780 */
int func_001CB780(void *node, unsigned int bank, unsigned int key, int *ctx, unsigned long long *tex0,
                  unsigned long long *miptbp1, unsigned long long *clamp) {
    (void)node;
    if (bank || key != 0x1420) return 0;
    B *t = P((B *)psp_gp_base - 0x3C50, 0);
    const int *e = (const int *)(t + S(t, 0x60) * 0x30);   /* bloque, paleta, formato, ancho, log2 de los lados */
    *ctx = 1;
    *tex0 = (unsigned)(e[0] & 0x3FFF) | (unsigned)e[3] << 14 | (unsigned)e[2] << 20 | (unsigned)e[4] << 26 |
            (unsigned long long)(unsigned)e[5] << 30 | 4ull << 32 | (unsigned long long)(unsigned)e[1] << 37 | 1ull << 61;
    *miptbp1 = 0;
    *clamp = 5;
    return 1;
}

/* Estado de un lote de partículas cuadradas: textura (16 bytes que en PS2 van en un registro; aquí llega su puntero, NULL
 * sin textura) y mezcla según mode. Agrega los paquetes A+D ya armados del juego al lote abierto. */
/* ps2 0x00156830 */
void psp_call_00156830(const void *tex, unsigned int mode) {
    B *gp = (B *)psp_gp_base, *d = P(gp, 0x490);
    const unsigned int *t = tex;
    int i = S(gp, 0x3B4) >> 2, on = t && (t[0] | t[1] | t[2] | t[3]);
    q(d + 16 * i++, gp + (on ? 0x440 : 0x430));
    if (on) q(d + 16 * i++, t);
    gp[0x3B8] = on;
    mode &= 0xFF;
    q(d + 16 * i++, gp + (mode == 2 ? 0x410 : mode == 3 ? 0x400 : 0x420));
    q(d + 16 * i++, gp + (mode == 2 || mode == 3 ? 0x3C0 : 0x3D0));
    S(gp, 0x3B4) = i << 2;
}
