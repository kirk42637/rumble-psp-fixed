/* Versiones para PSP de las funciones de la lógica que más pesan en carrera (medidas con psp/tools/perfil.py). Hacen lo mismo que
 * las originales, escritas de nuevo: menos accesos a memoria, sin 64 bits y con copias de 16 bytes en la VFPU.
 * Usan C500 a C730 de la VFPU como temporales (ver math_vfpu.c). Los desplazamientos son los de sus estructuras. */
#include <string.h>
#include "platform.h"
unsigned int sceKernelGetSystemTimeLow(void);

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int __attribute__((may_alias)) u32;
typedef float __attribute__((may_alias)) f32;

extern unsigned char *psp_gp_base_p __asm__("psp_gp_base");
extern unsigned int psp_vu0_vf[32][4];
#define U(p, o) (*(u32 *)((u8 *)(p) + (o)))
#define I(p, o) (*(int *)((u8 *)(p) + (o)))
#define F(p, o) (*(f32 *)((u8 *)(p) + (o)))
#define P(p, o) (*(u8 **)((u8 *)(p) + (o)))
#define GP(o) P(psp_gp_base_p, o)
#define COLD __attribute__((noinline, cold))
#define FAST static inline __attribute__((always_inline))

static inline float sqrt_s(float x) { __asm__("sqrt.s %0, %0" : "+f"(x)); return x; }
static inline float abs_s(float x) { __asm__("abs.s %0, %0" : "+f"(x)); return x; }
#define FMAX 3.40282347e+38f
#define FMIN 1.17549435e-38f

/* Copia de 16 bytes; con `al` las dos direcciones están alineadas a 16. */
FAST void q16(void *d, const void *s, int al) {
    if (al) {
        __asm__ volatile("lv.q C700, %1\n sv.q C700, %0" : "=m"(*(struct { u32 w[4]; } *)d) : "m"(*(const struct { u32 w[4]; } *)s));
    } else {
        const u32 *a = s;
        u32 *b = d, w0 = a[0], w1 = a[1], w2 = a[2], w3 = a[3];
        b[0] = w0; b[1] = w1; b[2] = w2; b[3] = w3;
    }
}

/* ---------------------------------------------------------------------------------------------
 * Lista de dibujo ordenada (el gestor está en gp-0x7C3C): cada paquete entra como un nodo de 32 bytes, una etiqueta REF y
 * otra NEXT, enganchado en el punto de inserción que dejó gs_ot_select_bin.
 * --------------------------------------------------------------------------------------------- */
#define OT GP(-0x7C3C)
#define OT_LAYER 0x2B150

FAST void ot_add(u8 *mgr, unsigned src, unsigned qwc) {
    u8 *layer = P(mgr, 8);
    u32 *n = (u32 *)P(layer, 0x2B144);
    u32 *link = (u32 *)P(layer, 0x2B114), *flag = (u32 *)P(layer, 0x2B118);
    u32 *t = (u32 *)*link + (*flag == 1 ? 4 : 0);
    P(layer, 0x2B144) = (u8 *)(n + 8);
    n[0] = qwc | 0x30000000u;
    n[1] = src;
    n[2] = n[3] = 0;
    n[4] = t[0]; n[5] = t[1]; n[6] = t[2]; n[7] = t[3];
    t[0] = 0x20000000u;
    t[1] = (unsigned)n;
    t[2] = t[3] = 0;
    *link = (unsigned)n;
    *flag = 1;
}
void gs_ot_add_ref(unsigned src, unsigned qwc) { ot_add(OT, src, qwc); }

/* El original copia el paquete al buffer del cuadro. Casi todos salen del buffer del renderizador (gp-0x7B50: base en
 * +0x570, 160000 bytes por cuadro), que avanza después de cada uno y no se reescribe hasta el cuadro siguiente:
 * esos van por referencia, sin copiar. */
void gs_ot_add_copy(unsigned src, unsigned qwc) {
    u8 *mgr = OT, *rs = GP(-0x7B50);
    if (src - U(rs, 0x570) >= 320000u) {
        unsigned dst = U(mgr, 0x1C) + (U(mgr, 0x20) << 4);
        if (src == dst) {
            /* textos: ya se armaron en su lugar (texto.c) */
        } else if (!((src | dst) & 15))
            for (unsigned i = 0; i < qwc; i++)
                q16((u8 *)dst + i * 16, (u8 *)src + i * 16, 1);
        else
            memcpy((void *)dst, (const void *)src, qwc << 4);
        U(mgr, 0x20) += qwc;
        src = dst;
    }
#ifdef PERFIL_A   /* comprobación: nadie vuelve a escribir un paquete ya entregado */
    else {
        extern volatile unsigned int psp_frame;
        static unsigned end, frame, said;
        if (frame == psp_frame && src < end && said++ < 20)
            psp_log("paquete repetido: %08x < %08x (llamador %p)", src, end, __builtin_return_address(0));
        frame = psp_frame;
        end = src + qwc * 16;
    }
#endif
    ot_add(mgr, src, qwc);
}

void gs_ot_select_layer(int layer) {
    u8 *m = OT;
    I(m, 0xC) = layer;
    P(m, 8) = P(m, 0) + (I(m, 0x10) + layer + I(m, 0x14) * 4) * OT_LAYER;
}

/* Punto de inserción: 2 al final, 1 al principio, 0 según la profundidad (1022 casillas). */
FAST void ot_bin(u8 *m) {
    u8 *l = P(m, 8);
    int mode = m[0x24];
    if (mode == 2) {
        P(l, 0x2B114) = l + 0x2B12C;
        P(l, 0x2B118) = l + 0x2B130;
    } else if (mode == 1) {
        P(l, 0x2B114) = l + 0x2B124;
        P(l, 0x2B118) = l + 0x2B128;
    } else if (mode == 0) {
        int type = I(l, 0x2B110), idx = 0;
        float lo = F(l, 0x2B134), hi = F(l, 0x2B138), z = F(m, 0x28);
        if (type == 4) {   /* 1/z entre los dos extremos: lo que solo depende de ellos se guarda */
            static float s_lo, s_hi, mid, k, a, b;
            if (lo != s_lo || hi != s_hi) {
                s_lo = lo;
                s_hi = hi;
                mid = (hi + lo) / 2.0f;
                k = 1.0f / (hi - lo);
                a = 1.0f / ((lo - mid) * k + 0.51f);
                b = 1021.0f / (1.0f / ((hi - mid) * k + 0.51f) - a);
            }
            idx = 0x3FD - (int)((1.0f / ((z - mid) * k + 0.51f) - a) * b);
        } else if (type == 2)
            idx = (int)((hi - z) / (hi - lo) * 1022.0f);
        else if (type == 1)
            idx = (int)((z - lo) / (hi - lo) * 1022.0f);
        else if (type == 0)
            idx = 0x3FD;
        idx = (idx < 0 ? 0 : idx > 0x3FD ? 0x3FD : idx) + 1;
        int mn = I(l, 0x2B13C), mx = I(l, 0x2B140);
        if (mn == -1 || idx < mn) I(l, 0x2B13C) = idx;
        if (mx == -1 || idx > mx) I(l, 0x2B140) = idx;
        P(l, 0x2B11C) = l + 0x27100 + idx * 16;
        U(l, 0x2B120) = 0;
        P(l, 0x2B114) = l + 0x2B11C;
        P(l, 0x2B118) = l + 0x2B120;
    }
}
void gs_ot_select_bin(void) { ot_bin(OT); }
void gs_ot_set_mode(unsigned char mode, float depth) {
    u8 *m = OT;
    m[0x24] = mode;
    F(m, 0x28) = depth;
    ot_bin(m);
}

/* ---------------------------------------------------------------------------------------------
 * Estado del renderizador (gp-0x7B50) -> paquete: constantes de VU1 y registros del GS con cambios. Las marcas son 64 bits en
 * +0x600 (aquí, dos palabras); cada constante lleva una cabecera con su código VIF y antes de la primera va un FLUSHA.
 * --------------------------------------------------------------------------------------------- */
FAST void flush_state(u8 *c, const int al) {
    unsigned lo = U(c, 0x600), hi = U(c, 0x604), h0 = U(c, 0x4C0), h1 = U(c, 0x4C4), h2 = U(c, 0x4C8), word = U(c, 0x4CC);
    u32 *d = (u32 *)(P(c, 0x574) + (U(c, 0x608) << 4));
    int init = 0;
#define HEAD(w) (word = (w), d[0] = h0, d[1] = h1, d[2] = h2, d[3] = word)
#define FLUSHA() do { if (!init) { HEAD(0x13000000u); d += 4; init = 1; } } while (0)
#define VEC(k, off) q16(d + (k), c + (off), al)
#define ONE(w, off) do { FLUSHA(); HEAD(w); VEC(4, off); d += 8; } while (0)
    if (lo & 0xFF) {
        const u8 *g = c;
        const u32 *addr = (const u32 *)(psp_gp_base_p - 0x7C30);
        for (unsigned f = lo & 0xFF; f; f >>= 1, g += 0x50, addr++) {
            if (!(f & 1))
                continue;
            FLUSHA();
            if (g[0x40]) {
                HEAD(*addr << 2 | 0x6C040000u);
                q16(d + 4, g, al);
                q16(d + 8, g + 16, al);
                q16(d + 12, g + 32, al);
                q16(d + 16, g + 48, al);
                d += 20;
            }
        }
    }
    if ((lo & 0x60000000) || (hi & 0x7E)) {
        unsigned a = (unsigned)GP(-0x7C14) << 2;
        if (lo & 0x20000000) ONE((a + 1) | 0x6C010000u, 0x4E0);
        if (lo & 0x40000000) ONE(a | 0x6C010000u, 0x4F0);
        if (hi & 0x02) ONE(0x6C01007Eu, 0x500);
        if (hi & 0x04) ONE(0x6C01007Eu, 0x510);
        if (hi & 0x08) ONE(0x6C010077u, 0x520);
        if (hi & 0x10) {
            FLUSHA();
            HEAD(0x6C020078u);
            VEC(4, 0x530);
            VEC(8, 0x540);
            d += 12;
        }
        if (hi & 0x20) ONE(0x6C010077u, 0x550);
        if (hi & 0x40) ONE(0x6C010078u, 0x560);
    }
    if (lo & 0x80000300u) {   /* cambio de programa de VU1: MSCAL con la dirección de la tabla */
        const u8 *t = psp_gp_base_p - 0x7C10 + (I(c, 0x588) << 4) + (I(c, 0x58C) << 3);
        HEAD(U(t, lo & 0x80000000u ? 0 : 4) >> 3 | 0x14000000u);
        init = 1;
        d += 4;
    }
    if (lo & 0x800) {
        FLUSHA();
        HEAD(0x6C0C000Cu);
        d += 4;
        for (int i = 0; i < 12; i++, d += 4)
            VEC(0, 0x400 + i * 16);
    }
    if (lo & 0x08000000) ONE(0x6C01007Au, 0x4D0);
    if ((lo & ~0x00200000u) || hi || (U(c, 0x330) | U(c, 0x334) | U(c, 0x3F0) | U(c, 0x3F4))) {
        if (!init) {
            HEAD(0x13000000u);
            d += 4;
        }
        u32 *tag = d;
        d += 8;
        if (lo & 0x00020000) { VEC(0, 0x5A0); VEC(4, 0x590); d += 8; }                    /* PRMODECONT, PRMODE */
        if (hi & 0x80) { VEC(0, 0x5A0); d += 4; }
        if (lo & 0x00080000) { VEC(0, 0x5B0); d += 4; }                                   /* TEXA */
        if (lo & 0x10000000) { VEC(0, 0x5C0); VEC(4, 0x5E0); VEC(8, 0x5F0); VEC(12, 0x5D0); d += 16; }   /* transferencia */
        for (u8 *b = c + 0x280; b < c + 0x400; b += 0xC0) {   /* los dos contextos: marcas en +0xB0 */
            unsigned m = U(b, 0xB0), mh = U(b, 0xB4);
            if (!(m | mh))
                continue;
#define REG(bit, off) if (m & (bit)) { q16(d, b + (off), al); d += 4; }
            REG(0x00040000, 0x00)
            REG(0x00000400, 0x10)
            REG(0x00001000, 0x20)
            if (mh & 1) { q16(d, b + 0x30, al); d += 4; }
            REG(0x02000000, 0x40)
            REG(0x00400000, 0x50)
            REG(0x00800000, 0x60)
            REG(0x01000000, 0x70)
            REG(0x00004000, 0xA0)
            if (m & 0x00010000) {   /* textura; con clamp y miptbp1 según el modo */
                int mode = I(b, 0xB8);
                if (mode >= 1 && mode <= 4) {
                    q16(d, b + 0x90, al);
                    d += 4;
                    if (mode != 4) { q16(d, b + 0x70, al); d += 4; }
                    if (mode == 1) { q16(d, b + 0x80, al); d += 4; }
                }
            }
            U(b, 0xB0) = U(b, 0xB4) = 0;
        }
        unsigned n = (unsigned)(d - tag - 8) >> 2;
        word = (n + 1) | 0x50000000u;
        tag[0] = h0; tag[1] = h1; tag[2] = h2; tag[3] = word;
        tag[4] = n | 0x8000; tag[5] = 0x10000000; tag[6] = 0xE; tag[7] = 0;
    }
    U(c, 0x4CC) = word;
    U(c, 0x608) = (unsigned)((u8 *)d - P(c, 0x574)) >> 4;
    U(c, 0x600) = U(c, 0x604) = 0;
}
static COLD void flush_slow(u8 *c) { flush_state(c, 0); }
void render_flush_dirty_state(void) {
    u8 *c = GP(-0x7B50);
    if (__builtin_expect(((unsigned)c | (unsigned)P(c, 0x574)) & 15, 0))
        flush_slow(c);
    else
        flush_state(c, 1);
}

/* ---------------------------------------------------------------------------------------------
 * Suelo de la pista: grilla de celdas con listas de cuadriláteros (16 bytes: 4 vértices, tipo, marcas) sobre una tabla de
 * vértices de 16 bytes. El mapa está en *(gp+0x7CC)+0xC.
 * --------------------------------------------------------------------------------------------- */
typedef const f32 *V;
#define VERT(t, i) ((V)((const u8 *)(t) + ((unsigned)(i) << 4)))

/* ¿Está pos (x, z) dentro del cuadrilátero? 0 no, 1 en el triángulo 0-1-3, 2 en el 1-2-3. */
FAST int in_quad(const u16 *q, const u8 *t, float px, float pz) {
    V a = VERT(t, q[0]), b = VERT(t, q[1]), c = VERT(t, q[2]), d = VERT(t, q[3]);
    float bx = b[0], bz = b[2], dx = d[0], dz = d[2];
#define SIDE(x0, z0, x1, z1) (((x1) - (x0)) * (pz - (z0)) - (px - (x0)) * ((z1) - (z0)))   /* > 0: afuera */
    if (SIDE(bx, bz, dx, dz) > 0.0f) {
        if (c == d)
            return 0;
        float cx = c[0], cz = c[2];
        return SIDE(bx, bz, cx, cz) > 0.0f || SIDE(cx, cz, dx, dz) > 0.0f ? 0 : 2;
    }
    float ax = a[0], az = a[2];
    return SIDE(ax, az, bx, bz) > 0.0f || SIDE(dx, dz, ax, az) > 0.0f ? 0 : 1;
}
int track_point_in_quad(const u16 *q, const u8 *t, V pos) { return in_quad(q, t, pos[0], pos[2]); }

/* Altura del plano del triángulo en pos y, si n no es nulo, su normal sin normalizar. */
FAST float tri_height(V a, V b, V c, float px, float pz, f32 *n) {
    float ax = a[0], ay = a[1], az = a[2];
    float x1 = b[0] - ax, y1 = b[1] - ay, z1 = b[2] - az, x2 = c[0] - ax, y2 = c[1] - ay, z2 = c[2] - az;
    float dx = px - ax, dz = pz - az;
    float ny = z1 * x2 - z2 * x1, h = (x2 * dz - dx * z2) * y1 + (dx * z1 - x1 * dz) * y2;
    if (n) {
        n[0] = y1 * z2 - y2 * z1;
        n[1] = ny;
        n[2] = x1 * y2 - x2 * y1;
    }
    if (abs_s(ny) < FMIN)   /* triángulo vertical */
        return h == 0.0f ? ay : (h < 0.0f) != (ny < 0.0f) ? -FMAX : FMAX;
    return ay + h / ny;
}
float track_tri_height_normal(V a, V b, V c, V pos, f32 *n) {
    if (n)
        *(u32 *)&n[3] = psp_vu0_vf[14][3];
    return tri_height(a, b, c, pos[0], pos[2], n);
}

static float ground_hit(const u16 *q, const u8 *t, int side, float px, float pz, f32 *n) {
    float h = tri_height(VERT(t, q[side - 1]), VERT(t, q[side]), VERT(t, q[3]), px, pz, n);
    if (n) {
        float s = n[0] * n[0] + n[1] * n[1] + n[2] * n[2], k = s < FMIN ? FMAX : 1.0f / sqrt_s(s);
        n[0] *= k; n[1] *= k; n[2] *= k; n[3] = 0.0f;
    }
    return h;
}

/* Altura del suelo bajo pos. *last guarda el último cuadrilátero, que se prueba primero. Donde hay dos pisos (marca 1) se
 * elige el de arriba si está cerca del de abajo o si pos ya está a su altura. */
float track_query_ground(const u16 **last, V pos, f32 *n) {
    const u8 *w = P(GP(0x7CC), 0xC), *t = P(w, 0x40);
    float px = pos[0], pz = pos[2], py = pos[1];
    int s;
    if (last) {
        const u16 *q = *last;
        if (q && !(q[7] & 1) && (s = in_quad(q, t, px, pz)))
            return ground_hit(q, t, s, px, pz, n);
    }
    int gx = (int)(px - F(w, 0x20)), gz = (int)(pz - F(w, 0x28)), gw = *(const u16 *)(w + 0x10);
    if (gx >= 0 && gx < gw && gz >= 0 && gz < *(const u16 *)(w + 0x12)) {
        const u8 *cell = P(w, 0x50 + (gx + gw * gz) * 4), *polys = P(w, 0x48);
        const u16 *up = 0, *down = 0, *hit = 0;
        float hup = 65536.0f, hdown = -65536.0f;
        int sup = 0, sdown = 0, sh = 0;
        if (cell) {
            const u16 *id = (const u16 *)(cell + 2);
            for (int k = cell[0]; k > 0; k--, id++) {
                const u16 *q = (const u16 *)(polys + ((unsigned)*id << 4));
                if (!(s = in_quad(q, t, px, pz)))
                    continue;
                if (!(q[7] & 1)) {
                    hit = q;
                    sh = s;
                    break;
                }
                float h = tri_height(VERT(t, q[s - 1]), VERT(t, q[s]), VERT(t, q[3]), px, pz, 0);
                if (h <= py) {
                    if (h > hdown) { hdown = h; down = q; sdown = s; }
                } else if (h < hup) { hup = h; up = q; sup = s; }
            }
            if (!hit) {
                if (up && (!down || hup - hdown < 0.75f || hup - 0.125f < py)) { hit = up; sh = sup; }
                else { hit = down; sh = sdown; }
            }
            if (hit) {
                if (last) *last = hit;
                return ground_hit(hit, t, sh, px, pz, n);
            }
        }
    }
    if (n) { n[0] = 0.0f; n[1] = 1.0f; n[2] = 0.0f; n[3] = 0.0f; }
    if (last) *last = 0;
    return -65536.0f;
}

/* Esfera contra el tronco de visión de la cámara (coordenadas de cámara): 1 afuera, 0 adentro, 2 cruza un lado, 3 cruza
 * el plano cercano. `set` elige uno de los tres juegos de planos. */
int frustum_test_sphere(V p, const u8 *cam, unsigned set, float r) {
    float z = p[2], near = F(cam, 0x4AC);
    if (!(z + r <= 2048.0f) || z + r < near)
        return 1;
    V k = (V)(cam + 0x4C0 + ((set & 0xFF) < 3 ? (set & 0xFF) * 16 : 0));
    float a = p[0] * k[1], b = z * k[0], c = p[1] * k[3], d = z * k[2];   /* adentro: |a| < b y |c| < d */
    a = abs_s(a) - b;
    c = abs_s(c) - d;
    if (!(a < r) || !(c < r))
        return 1;
    if (z - r <= near)
        return 3;
    return a >= -r || c >= -r ? 2 : 0;
}

/* Ángulos a matriz (tabla de senos en gp+0x954, 16384 pasos por vuelta). */
void math_euler_to_matrix(float rx, float ry, float rz, f32 *o) {
    V t = (V)GP(0x954);
    const float k = 2607.5945f;
    int ix = (int)(k * rx), iy = (int)(k * ry), iz = (int)(k * rz);
    float sx = t[ix & 0x3FFF], cx = t[(ix + 0x1000) & 0x3FFF], sy = t[iy & 0x3FFF], cy = t[(iy + 0x1000) & 0x3FFF];
    float sz = t[iz & 0x3FFF], cz = t[(iz + 0x1000) & 0x3FFF], xs = sx * sy, zs = cx * sy;
    o[0] = cx * cz + xs * sz; o[1] = cy * sz; o[2] = zs * sz - sx * cz; o[3] = 0.0f;
    o[4] = xs * cz - cx * sz; o[5] = cy * cz; o[6] = zs * cz + sx * sz; o[7] = 0.0f;
    o[8] = sx * cy; o[9] = -sy; o[10] = cx * cy; o[11] = 0.0f;
}

void psp_mat4_mul(float *d, const float *b, const float *a);   /* math_vfpu.c */
/* Matriz del modelo: actualiza las cinco matrices compuestas de la cámara (+0x000 a +0x100, desde las de +0x140) y la guarda en
 * +0x3C0. Con m nulo, las cinco son las de la cámara sola. */
void camera_set_model_matrix(u8 *cam, V m) {
    static const float id[16] __attribute__((aligned(16))) = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (!cam)
        cam = GP(0x3B0);
    if (!m) {
        for (int i = 0; i < 0x140; i += 16)
            q16(cam + i, cam + 0x140 + i, 1);
        for (int i = 0; i < 64; i += 16)
            q16(cam + 0x3C0 + i, (const u8 *)id + i, 1);
        return;
    }
    if ((unsigned)cam & 15) {   /* no debería pasar */
        float t[16];
        memcpy(t, m, sizeof t);
        for (int i = 0; i < 0x140; i += 64)
            psp_mat4_mul((f32 *)(cam + i), (V)(cam + 0x140 + i), t);
        memcpy(cam + 0x3C0, t, sizeof t);
        return;
    }
    if ((unsigned)m & 15)
        __asm__ volatile("lv.s S700, 0(%0)\n lv.s S701, 4(%0)\n lv.s S702, 8(%0)\n lv.s S703, 12(%0)\n"
                         "lv.s S710, 16(%0)\n lv.s S711, 20(%0)\n lv.s S712, 24(%0)\n lv.s S713, 28(%0)\n"
                         "lv.s S720, 32(%0)\n lv.s S721, 36(%0)\n lv.s S722, 40(%0)\n lv.s S723, 44(%0)\n"
                         "lv.s S730, 48(%0)\n lv.s S731, 52(%0)\n lv.s S732, 56(%0)\n lv.s S733, 60(%0)\n" : : "r"(m) : "memory");
    else
        __asm__ volatile("lv.q C700, 0(%0)\n lv.q C710, 16(%0)\n lv.q C720, 32(%0)\n lv.q C730, 48(%0)\n" : : "r"(m) : "memory");
    for (u8 *c = cam; c < cam + 0x140; c += 64)
        __asm__ volatile("lv.q C600, 0x140(%0)\n lv.q C610, 0x150(%0)\n lv.q C620, 0x160(%0)\n lv.q C630, 0x170(%0)\n"
                         "vmmul.q M500, M600, M700\n"
                         "sv.q C500, 0(%0)\n sv.q C510, 16(%0)\n sv.q C520, 32(%0)\n sv.q C530, 48(%0)\n" : : "r"(c) : "memory");
    __asm__ volatile("sv.q C700, 0x3C0(%0)\n sv.q C710, 0x3D0(%0)\n sv.q C720, 0x3E0(%0)\n sv.q C730, 0x3F0(%0)\n" : : "r"(cam) : "memory");
}

/* ---------------------------------------------------------------------------------------------
 * Sombra de los autos: junta los cuadriláteros de la pista bajo el auto, con sus coordenadas de textura, en el buffer del contexto
 * (gp-0x4610: puntero +0x484, máximo +0x488, cuántos +0x48C). Descarta los que caen fuera de la sombra por un mismo lado.
 * --------------------------------------------------------------------------------------------- */
int track_grid_query_cells(void **out, float r, int max, V pos);
int shadow_cull_sphere(float r, void *view, V pos, f32 *center, f32 *alpha, u8 *res);

/* El piso de la selección de auto es plano y son cientos de cuadriláteros chicos: la sombra tomaba 206, tres veces por cuadro. Si
 * los de la zona son planos y la cubren entera, basta uno del tamaño de la sombra. Se comprueba una vez por
 * zona, con una rejilla de puntos (hay dos capas casi a la misma altura: el suelo y el aro), y el resultado sirve mientras la pista sea la misma. */
static struct {
    const u8 *world, *verts, *polys;
    const u16 *quad;        /* un cuadrilátero de muestra y la copia de su primer vértice: avisan si cambió la pista */
    u32 vert[4];
    float x0, x1, z0, z1, y, sign;
    unsigned int retry;
    int ok;
} g_flat;
extern volatile unsigned int psp_frame;

/* Marca en una rejilla de 32x32 los puntos de la zona que tapa un cuadrilátero; devuelve su área con signo. */
static float flat_cover(V *q, float x0, float z0, float step, unsigned *grid) {
    float s = 0.0f;
    for (int i = 0; i < 4; i++) s += q[i][0] * q[(i + 1) & 3][2] - q[(i + 1) & 3][0] * q[i][2];
    float sg = s < 0.0f ? -1.0f : 1.0f;
    /* Solo los puntos de su caja, con uno de margen: probar los 1024 con cada uno costaba 70 ms al cambiar de auto. */
    float lx = FMAX, hx = -FMAX, lz = FMAX, hz = -FMAX, inv = 1.0f / step;
    for (int i = 0; i < 4; i++) {
        lx = q[i][0] < lx ? q[i][0] : lx; hx = q[i][0] > hx ? q[i][0] : hx;
        lz = q[i][2] < lz ? q[i][2] : lz; hz = q[i][2] > hz ? q[i][2] : hz;
    }
#define CELL(v, o) ((v) <= (o) ? 0 : (v) >= (o) + 31.0f * step ? 31 : (int)(((v) - (o)) * inv))
    int xa = CELL(lx, x0) - 1, xb = CELL(hx, x0) + 2, za = CELL(lz, z0) - 1, zb = CELL(hz, z0) + 2;
    xa = xa < 0 ? 0 : xa; xb = xb > 31 ? 31 : xb; za = za < 0 ? 0 : za; zb = zb > 31 ? 31 : zb;
    for (int zi = za; zi <= zb; zi++)
        for (int xi = xa; xi <= xb; xi++) {
            float x = x0 + step * (float)xi, z = z0 + step * (float)zi;
            int in = 1;
            for (int i = 0; i < 4 && in; i++) {
                V a = q[i], b = q[(i + 1) & 3];
                in = sg * ((b[0] - a[0]) * (z - a[2]) - (b[2] - a[2]) * (x - a[0])) >= -1e-6f;
            }
            grid[zi] |= (unsigned)in << xi;
        }
    return s;
}

static COLD void flat_build(const u8 *polys, const u8 *verts, float r, V pos) {
    void *cells[64];
    unsigned t0 = sceKernelGetSystemTimeLow();
    g_flat.ok = 0;
    g_flat.retry = psp_frame + 60;
    r *= 1.15f;
    if (!(r < 1.0f))   /* con más radio podrían ser más de 20 celdas */
        return;
    float x0 = pos[0] - r, x1 = pos[0] + r, z0 = pos[2] - r, z1 = pos[2] + r, lo = FMAX, hi = -FMAX, sum = 0.0f, step = 2.0f * r / 31.0f;
    unsigned grid[32] = {0};
    int n = track_grid_query_cells(cells, r, 0x14, pos), dup = 0, mix = 0;
    const u16 *first = 0;
    for (int i = 0; i < n; i++) {
        const u16 *id = (const u16 *)((u8 *)cells[i] + 2);
        for (int j = ((u8 *)cells[i])[0]; j > 0; j--, id++) {
            u16 *q = (u16 *)(polys + ((unsigned)*id << 4));
            if (q[7] & 0x8000)
                continue;
            q[7] |= 0x8000;
            V v[4] = {VERT(verts, q[0]), VERT(verts, q[1]), VERT(verts, q[2]), VERT(verts, q[3])};
            int out = 0;
            for (int e = 0; e < 4; e++) {
                int c = 0;
                for (int m = 0; m < 4; m++)
                    c += e == 0 ? v[m][0] <= x0 : e == 1 ? v[m][0] >= x1 : e == 2 ? v[m][2] <= z0 : v[m][2] >= z1;
                out |= c == 4;
            }
            if (out)
                continue;
            float a = flat_cover(v, x0, z0, step, grid);
            dup |= ((u8 *)q)[11] == 7;
            first = first ? first : q;
            mix |= a * sum < 0.0f;
            sum += a;
            for (int m = 0; m < 4; m++) {
                if (v[m][1] < lo) lo = v[m][1];
                if (v[m][1] > hi) hi = v[m][1];
            }
        }
    }
    for (int i = 0; i < n; i++) {
        const u16 *id = (const u16 *)((u8 *)cells[i] + 2);
        for (int j = ((u8 *)cells[i])[0]; j > 0; j--, id++)
            ((u16 *)(polys + ((unsigned)*id << 4)))[7] &= 0x7FFF;
    }
    for (int i = 0; i < 32; i++)
        mix |= grid[i] != 0xFFFFFFFFu;
    if (!first || dup || mix || hi - lo > 0.01f)
        return;
    g_flat.world = P(GP(0x7CC), 0xC);
    g_flat.polys = polys;
    g_flat.verts = verts;
    g_flat.quad = first;
    memcpy(g_flat.vert, VERT(verts, first[0]), 16);
    g_flat.x0 = x0; g_flat.x1 = x1; g_flat.z0 = z0; g_flat.z1 = z1;
    g_flat.y = hi;
    g_flat.sign = sum;
    g_flat.ok = 1;
    psp_log("sombra: piso plano desde el cuadro %d (%u us)", (int)psp_frame, (unsigned)sceKernelGetSystemTimeLow() - t0);
}

/* Un solo cuadrilátero con la forma de la sombra. */
FAST int flat_floor(u8 *d, const u8 *polys, const u8 *verts, float r, V pos, float u0, float v0, float y0, float y1, f32 *lo, f32 *hi) {
    float xa = pos[0] - r, xb = pos[0] + r, za = pos[2] - r, zb = pos[2] + r, y = g_flat.y;
    if (!g_flat.ok || g_flat.polys != polys || g_flat.verts != verts || g_flat.world != P(GP(0x7CC), 0xC) ||
        xa < g_flat.x0 || xb > g_flat.x1 || za < g_flat.z0 || zb > g_flat.z1 || !(y <= y1) || y < y0 ||
        memcmp(g_flat.vert, VERT(verts, g_flat.quad[0]), 16))
        return 0;
    f32 *o = (f32 *)d;
    for (int m = 0; m < 4; m++, o += 4) {   /* el mismo sentido de giro que los de la pista */
        int k = g_flat.sign > 0.0f ? m : 3 - m, bx = k == 1 || k == 2, bz = k >= 2;
        o[0] = bx ? xb : xa;
        o[1] = y;
        o[2] = bz ? zb : za;
        o[3] = F(g_flat.vert, 12);
        o[16] = u0 + (bx ? -0.5f : 0.5f);
        o[17] = 0.0f;
        o[18] = v0 + (bz ? -0.5f : 0.5f);
        o[19] = 0.0f;
    }
    I(d, 0x4C) = 1;
    U(d, 0x5C) = 0;
    lo[0] = xa; hi[0] = xb;
    lo[1] = hi[1] = y;
    lo[2] = za; hi[2] = zb;
    lo[3] = hi[3] = F(g_flat.vert, 12);
    return 1;
}

int dyn_shadow_collect_quads(float r, float floor_y, void *view, V pos) {
    u8 *c = GP(-0x4610), **cells = (u8 **)(c + 0x400);
    u8 *polys = GP(0x810);
    const u8 *verts = GP(0x820);
    f32 *lo = (f32 *)(c + 0x490), *hi = (f32 *)(c + 0x4A0), *mid = (f32 *)(c + 0x4E0);
    U(c, 0x48C) = 0;
    float k = 0.5f / r, lim = abs_s(F(c, 0x4DC)), off = F(c, 0x4DC), y0 = floor_y - 1.3f, y1 = pos[1] + 1.0f;
    int found = 0, max = I(c, 0x488);
    if (g_flat.ok && flat_floor(P(c, 0x484), polys, verts, r, pos, F(c, 0x4D0), F(c, 0x4D8), y0, y1, lo, hi)) {
        F(c, 0x4D4) = k;
        found = 1;
        goto bounds;
    }
    int n = track_grid_query_cells((void **)cells, r, 0x14, pos);
    if (!n)
        return 0;
    F(c, 0x4D4) = k;
    float ox = F(c, 0x4D0) - off + pos[0] * k, oz = F(c, 0x4D8) - off + pos[2] * k;   /* u - off = ox - x * k */
    u8 *d = P(c, 0x484);
    __asm__ volatile("lv.q C500, 0x4B0(%0)\n lv.q C510, 0x4C0(%0)\n" : : "r"(c) : "memory");   /* mínimo y máximo */
    for (int i = 0; i < n; i++) {
        const u16 *id = (const u16 *)(cells[i] + 2);
        for (int j = cells[i][0]; j > 0; j--, id++) {
            u16 *q = (u16 *)(polys + ((unsigned)*id << 4));
            unsigned fl = q[7];
            if (fl & 0x8000)   /* ya visto en otra celda */
                continue;
            q[7] = fl | 0x8000;
            V a = VERT(verts, q[0]);
            float y = a[1];
            if (((u8 *)q)[11] == 7 || !(y <= y1) || y < y0)
                continue;
            float u[4], v[4];
            unsigned clip = 0, all = 0x3F;
            for (int m = 0; m < 4; m++) {
                V p = VERT(verts, q[m]);
                float x = ox - p[0] * k, z = oz - p[2] * k;
                unsigned f = (x > lim ? 1 : -x > lim ? 2 : 0) | (z > lim ? 16 : -z > lim ? 32 : 0);
                u[m] = x + off;
                v[m] = z + off;
                clip = clip << 6 | f;
                all &= f;
            }
            if (all)
                continue;
            for (int m = 0; m < 4; m++) {
                V p = VERT(verts, q[m]);
                f32 *o = (f32 *)(d + m * 16);
                __asm__ volatile("lv.s S700, 0(%1)\n lv.s S701, 4(%1)\n lv.s S702, 8(%1)\n lv.s S703, 12(%1)\n"
                                 "vmin.q C500, C500, C700\n vmax.q C510, C510, C700\n"
                                 "sv.s S700, 0(%0)\n sv.s S701, 4(%0)\n sv.s S702, 8(%0)\n sv.s S703, 12(%0)\n"
                                 : : "r"(o), "r"(p) : "memory");
                o[16] = u[m];
                o[17] = 0.0f;
                o[18] = v[m];
                o[19] = 0.0f;
            }
            I(d, 0x4C) = (int)q[3] - (int)q[2];
            U(d, 0x5C) = clip;
            if (++found == max)
                goto done;
            d += 0x80;
        }
    }
done:
    for (int i = 0; i < n; i++) {   /* quita la marca de visto */
        const u16 *id = (const u16 *)(cells[i] + 2);
        for (int j = cells[i][0]; j > 0; j--, id++)
            ((u16 *)(polys + ((unsigned)*id << 4)))[7] &= 0x7FFF;
    }
    if (!found)
        return 0;
    __asm__ volatile("sv.q C500, 0x490(%0)\n sv.q C510, 0x4A0(%0)\n" : : "r"(c) : "memory");
    if (found > 24 && psp_frame >= g_flat.retry)
        flat_build(polys, verts, r, pos);
bounds:;
    I(c, 0x48C) = found;
    float s = 0.0f;
    for (int i = 0; i < 3; i++) {
        mid[i] = 0.5f * (lo[i] + hi[i]);
        s += (lo[i] - mid[i]) * (lo[i] - mid[i]);
    }
    mid[3] = 1.0f;
    s = sqrt_s(s);
    F(c, 0x4F0) = s;
    return shadow_cull_sphere(s, view, pos, mid, (f32 *)(c + 0x4F8), c + 0x4F4);
}

/* ---------------------------------------------------------------------------------------------
 * Descompresor de los paquetes del disco (al cargar). Cada orden son 16 bits: literales, relleno, copia hacia adelante o copia
 * al revés. El original copia en bloques que lee enteros antes de escribir; si origen y destino se pisan, aquí se respeta.
 * --------------------------------------------------------------------------------------------- */
typedef struct { u32 w; } __attribute__((packed)) W1;
typedef struct { u32 a, b; } __attribute__((packed)) W2;

FAST void copy_fwd(u8 *d, const u8 *s, unsigned n) {   /* origen al menos 4 bytes antes, o aparte */
    for (; n >= 16; n -= 16, d += 16, s += 16) {
        unsigned a = ((const W1 *)s)[0].w, b = ((const W1 *)s)[1].w, c = ((const W1 *)s)[2].w, e = ((const W1 *)s)[3].w;
        ((W1 *)d)[0].w = a; ((W1 *)d)[1].w = b; ((W1 *)d)[2].w = c; ((W1 *)d)[3].w = e;
    }
    for (; n >= 4; n -= 4, d += 4, s += 4)
        ((W1 *)d)->w = ((const W1 *)s)->w;
    for (; n; n--)
        *d++ = *s++;
}
static COLD void copy_overlap(u8 *d, const u8 *s, unsigned n) {   /* distancia menor de 16: mismos bloques que el original */
    u8 t[16];
    unsigned b = 8;
    if ((unsigned)d & (unsigned)s & 1) {
        *d++ = *s++;
        n--;
    }
    if (!(((unsigned)d | (unsigned)s) & 1))
        b = 16;
    for (; n >= b; n -= b, d += b, s += b) {
        for (unsigned i = 0; i < b; i++) t[i] = s[i];
        for (unsigned i = 0; i < b; i++) d[i] = t[i];
    }
    if (b == 16)
        for (; n >= 2; n -= 2, d += 2, s += 2)
            *(u16 *)d = *(const u16 *)s;
    for (; n; n--)
        *d++ = *s++;
}
int res_lz_decompress(const u8 *s, u8 *d, int size) {
    u8 *end = d + size;
    do {
        unsigned tag = s[0] << 8 | s[1], hi = tag >> 12 & 7, n;
        s += 2;
        if ((tag & 0x8800) == 0x8800) {
            if (!hi) {
                n = tag & 0x7FF;
                copy_fwd(d, s, n);
                s += n;
            } else {
                n = (tag & 0xFF) + 3;
                unsigned v = d[-(int)(hi | (tag >> 5 & 0x38))] * 0x01010101u;
                u8 *p = d;
                unsigned k = n;
                for (; k >= 8; k -= 8, p += 8)
                    ((W2 *)p)->a = ((W2 *)p)->b = v;
                for (; k; k--)
                    *p++ = v;
            }
        } else {
            unsigned off = tag & 0xFFF;
            n = hi + 3;
            if (hi == 7)
                n += *s++;
            const u8 *m = d - off;
            if (!(tag & 0x8000)) {
                if (__builtin_expect(off >= 16 || n < 2, 1)) copy_fwd(d, m, n);
                else copy_overlap(d, m, n);
            } else {
                u8 *p = d, t[8];
                unsigned k = n;
                m += 2;
                for (; k >= 8; k -= 8, p += 8, m -= 8) {
                    for (int i = 0; i < 8; i++) t[i] = m[-i];
                    ((W2 *)p)->a = ((u32 *)t)[0];
                    ((W2 *)p)->b = ((u32 *)t)[1];
                }
                for (; k; k--)
                    *p++ = *m--;
            }
        }
        d += n;
    } while (d < end);
    return size;
}

/* ---------------------------------------------------------------------------------------------
 * Primitivas sueltas (gp-0x6640): transforma los vértices y arma un paquete GIF con ST, color y XYZ de cada uno. Contexto: matriz
 * +0 o la de +0x90, buffer +0x84, palabras escritas +0x88, color por defecto +0xC0.
 * --------------------------------------------------------------------------------------------- */
void prim_draw(unsigned flags, V vert, V col, V st, int n) {
    u8 *c = GP(-0x6640);
    V m = P(c, 0x90) ? (V)P(c, 0x90) : (V)c;
    int start = I(c, 0x88);
    u32 *base = (u32 *)P(c, 0x84), *d = base + start;
    d[0] = 0x13000000u; d[1] = 0;
    d[2] = 1; d[3] = 0x10000000u; d[4] = 0xE; d[5] = 0;
    d[6] = 0; d[7] = 0; d[8] = 0x3F; d[9] = 0;
    d[10] = (unsigned)n | 0x8000;
    d[11] = 0x30004000u | (flags & 0xFF) << 15;
    d[12] = 0x412; d[13] = 0;
    u32 *tag = d + 1;
    d += 14;
    float al[20], *mt = (float *)(((unsigned)al + 15) & ~15u);
    if ((unsigned)m & 15)
        m = memcpy(mt, m, 64);
    __asm__ volatile("lv.q C600, 0(%0)\n lv.q C610, 16(%0)\n lv.q C620, 32(%0)\n lv.q C630, 48(%0)\n" : : "r"(m) : "memory");
    unsigned prev = 0;
    V k = (V)(c + 0xC0);
    for (int i = 0; i < n; i++, vert += 4, d += 12) {
        float x, y, z, w;
        __asm__ volatile("lv.s S700, 0(%4)\n lv.s S701, 4(%4)\n lv.s S702, 8(%4)\n lv.s S703, 12(%4)\n"
                         "vtfm4.q C710, E600, C700\n mfv %0, S710\n mfv %1, S711\n mfv %2, S712\n mfv %3, S713\n"
                         : "=r"(x), "=r"(y), "=r"(z), "=r"(w) : "r"(vert) : "memory");
        if (w != 1.0f) {
            w = 1.0f / w;
            x *= w; y *= w; z *= w;
        }
        if (st) {
            F(d, 0) = st[0] * w;
            F(d, 4) = st[1] * w;
            st += 4;
        } else
            d[0] = d[1] = 0;
        F(d, 8) = w;
        d[3] = 0;
        if (col) {
            k = col;
            col += 4;
        }
        for (int j = 0; j < 4; j++)
            d[4 + j] = (int)(k[j] * 255.0f);
        unsigned clip = x < 0.0f || y < 0.0f || z < 0.0f || x >= 4096.0f || y >= 4096.0f;
        d[8] = (int)(x * 16.0f);
        d[9] = (int)(y * 16.0f);
        d[10] = (int)z << 4;
        d[11] = (prev | clip) << 15;
        prev = clip;
    }
    *tag = (unsigned)(d - tag - 1) >> 2 | 0x50000000u;
    while ((d - base - start) & 3)
        *d++ = 0;
    I(c, 0x88) = d - base;
    gs_ot_add_ref((unsigned)(base + start), (d - base - start) >> 2);
}
