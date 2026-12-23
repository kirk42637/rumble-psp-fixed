/* Textos del juego (menús y marcador) para PSP. En la selección de auto eran un tercio de la lógica: medían cada frase dos o tres
 * veces, calculaban cuatro colores por letra aunque se repiten y copiaban el paquete ya armado. Hacen lo mismo que las
 * originales, escritas de nuevo. Los desplazamientos son los de sus estructuras. */
#include <string.h>
#include "platform.h"

typedef unsigned char u8;
typedef unsigned int __attribute__((may_alias)) u32;
typedef float __attribute__((may_alias)) f32;
#define U(p, o) (*(u32 *)((u8 *)(p) + (o)))
#define I(p, o) (*(int *)((u8 *)(p) + (o)))
#define F(p, o) (*(f32 *)((u8 *)(p) + (o)))
#define P(p, o) (*(u8 **)((u8 *)(p) + (o)))
#define C(p, o) (*((u8 *)(p) + (o)))
extern unsigned char *psp_gp_base_p __asm__("psp_gp_base");
#define GP(o) P(psp_gp_base_p, o)

/* Fuente: alto de línea, letras (256 punteros), base y cursor del paquete, letras en el lote, modo (0 sprites, 1 tiras).
 * Letra: ancho +0, alto +4, cuatro UV +8, avance +0x18, corrimiento +0x1C y +0x20. */
enum { LINE_H = 0x186A0, GLYPHS = 0x186B0, BASE = 0x18AB8, CURSOR = 0x18ABC, COUNT = 0x18AEC, MODE = 0x18AF4 };
/* Estado de dibujo */
enum { GRAD_START = 0, GRAD_INV = 8, GRAD = 0xC, STOPS = 0x10, COLOR = 0x58, AREA_X = 0x5C, AREA_Y = 0x60, AREA_W = 0x64, AREA_H = 0x68,
       X = 0x6C, Y = 0x70, ADV_SCALE = 0x74, SCALE_X = 0x78, SCALE_Y = 0x7C, ASPECT = 0x84, FLAGS = 0x98, COLOR_I = 0xA0, WRAP = 0xA1,
       FIXED = 0xA2, FIXED_W = 0xA4, ROT = 0xA8, ALIGN_X = 0xAC, ALIGN_Y = 0xB0, SH_COLOR_I = 0xB4, SH_COLOR = 0xB8, SH_DX = 0xBC,
       SH_DY = 0xC0, TEXT = 0xC4 };

float text_measure_width(u8 *font, u8 *s, const u8 *str) {
    u8 *const *g = (u8 *const *)(font + GLYPHS);
    float k = F(s, ADV_SCALE) * F(s, SCALE_X), w = 0.0f;
    unsigned c;
    if (C(s, FIXED)) {
        k *= F(s, FIXED_W);
        for (; (c = *str); str++)
            if (g[c]) w += k;
    } else
        for (; (c = *str); str++)
            if (g[c]) w += k * F(g[c], 0x18);
    return w;
}

int text_locate_char(u8 *font, u8 *s, const u8 *str, int at, signed char ch, f32 *accum, f32 *adv, f32 *ox, f32 *oy) {
    u8 *const *g = (u8 *const *)(font + GLYPHS);
    float k = F(s, ADV_SCALE) * F(s, SCALE_X), w = 0.0f, fixed = F(s, FIXED_W);
    unsigned c;
    int fix = C(s, FIXED);
    for (str += at; (c = *str); str++) {
        if (!g[c])
            continue;
        float a = k * (fix ? fixed : F(g[c], 0x18));
        if (c == (u8)ch) {
            if (accum) *accum = w;
            if (adv) *adv = a;
            if (ox) *ox = F(g[c], 0x1C) * k;
            if (oy) *oy = F(g[c], 0x20) * k;
            return at;
        }
        w += a;
        at++;
    }
    return -1;
}

/* Color entre dos paradas del degradado (posición, RGBA, 1/tramo). */
static inline unsigned mix(const u8 *a, const u8 *b, float t) {
    unsigned ca = U(a, 4), cb = U(b, 4), r = 0;
    if (ca == cb || t == 0.0f) return ca;
    if (t == 1.0f) return cb;
    for (int i = 0; i < 4; i++) {
        int x = a[4 + i], y = b[4 + i];
        r |= ((unsigned)(int)((float)x + t * (float)(y - x)) & 0xFF) << (i * 8);
    }
    return r;
}
static inline float frac(float x) {
    x -= (float)(int)x;
    return x < 0.0f ? x + 1.0f : x;
}
/* u va de 0 a 1 en la frase (degradado horizontal, paradas 0 a 4) y v de 0 a 1 en la línea (vertical, paradas 4 y 5; manda). */
static unsigned grad_u(const u8 *s, float u) {
    const u8 *a = s + STOPS;
    u = frac(F(s, GRAD_INV) * (u - F(s, GRAD_START)));
    for (int i = 0; i < 4; i++, a += 12)
        if (u <= F(a, 12))
            return mix(a, a + 12, F(a, 8) * (u - F(a, 0)));
    return 0;
}
static unsigned grad_v(const u8 *s, float v) { return mix(s + STOPS + 48, s + STOPS + 60, frac(v)); }
unsigned text_gradient_color(u8 *s, float inv_w, float inv_h, float u, float v) {
    unsigned m = C(s, GRAD);
    return m & 2 ? grad_v(s, v * inv_h) : m & 1 ? grad_u(s, u * inv_w) : 0;
}

int text_layout_wrapped(u8 *font, u8 *s, int render, const u8 *str);

/* Vértice de textos: color, UV y XY (con el Z más cercano), 8 bytes cada uno. */
#define PUT(a, b) (p[0] = (a), p[1] = (b), p += 2)
#define XY(x, y) ((unsigned)((x) | (y) << 16))

static void render(u8 *font, u8 *s, const u8 *str, float w, int have_w, unsigned color0, float x, float y) {
    u8 *const *glyphs = (u8 *const *)(font + GLYPHS);
    float sx = F(s, SCALE_X), sy = F(s, SCALE_Y), aspect = F(s, ASPECT), rot = F(s, ROT);
    float aw = (float)I(s, AREA_W), ah = (float)I(s, AREA_H), kx = 16.0f * (aw * sx), ky = 16.0f * (aspect * (ah * sy));
    unsigned fl = U(s, FLAGS);
    float ax = !(fl & 0xFF) ? 0.0f : fl & 1 ? 1.0f : fl & 2 ? 0.5f : fl & 4 ? F(s, ALIGN_X) : 0.0f;
    float ay = !(fl & 0xFF00) ? 0.0f : fl & 0x100 ? 1.0f : fl & 0x200 ? 0.5f : fl & 0x400 ? F(s, ALIGN_Y) : 0.0f;
    float sn = 0.0f, cs = 1.0f, up = F(font, LINE_H) * sy * ay;
    unsigned grad = C(s, GRAD);
    if (!have_w && (ax != 0.0f || grad))
        w = text_measure_width(font, s, str);
    if (rot != 0.0f) {
        const f32 *t = (const f32 *)GP(0x954);
        int a = (int)(2607.5945f * rot);
        sn = t[a & 0x3FFF];
        cs = t[(a + 0x1000) & 0x3FFF];
    }
    x -= cs * (w * ax) + sn * up;
    y += sn * (w * ax) - cs * up;
    x = 16.0f * ((float)I(s, AREA_X) + (1792.0f + x * aw));
    y = 16.0f * ((2048.0f - 224.0f * aspect + aspect * (y * ah)) + (float)I(s, AREA_Y) * aspect);

    const u32 *pal = (const u32 *)(psp_gp_base_p - 0x7CB0);
    float ka = F(s, ADV_SCALE), fixed = F(s, FIXED_W), inv_w = 0.0f, inv_h = 0.0f, dist = 0.0f;
    int fix = C(s, FIXED), mode = C(font, MODE), n = 0;
    unsigned color = color0, c, last_a = 0, last_b = 0, last_ca = 0, last_cb = 0;
    if (grad) {
        inv_w = 1.0f / (w / sx);
        inv_h = 1.0f / F(font, LINE_H);
    }
    u32 *p = (u32 *)P(font, CURSOR);
    for (;; str++) {
        c = *str;
        if (c == 2) {
            color = color0;
            c = *++str;
        } else if (c == 1) {
            color = pal[(signed char)str[1]];
            str += 2;
            c = *str;
        }
        if (!c)
            break;
        const u8 *g = glyphs[c];
        if (!g)
            continue;
        if (c != ' ') {
            float gw = F(g, 0), gh = F(g, 4), ox = F(g, 0x1C), oy = F(g, 0x20);
            n++;
            if (mode == 0) {
                float x0 = x + ox * kx, y0 = y + oy * ky;
                PUT(color, 0);
                PUT(U(g, 8), 0);
                PUT(XY((int)x0, (int)y0), 0xFFFFFF);
                PUT(U(g, 0x14), 0);
                PUT(XY((int)(x0 + gw * kx), (int)(y0 + gh * ky)), 0xFFFFFF);
            } else if (mode == 1) {
                unsigned q0, q1, q2, q3, c0 = color, c1 = color, c2 = color, c3 = color;
                if (rot != 0.0f) {
                    float x0 = x + (sn * oy + cs * ox) * kx, y0 = y + (cs * oy - sn * ox) * ky;
                    float x1 = x0 + cs * gw * kx, y1 = y0 - sn * gw * ky, dx = sn * gh * kx, dy = cs * gh * ky;
                    q0 = XY((int)x0, (int)y0);
                    q1 = XY((int)x1, (int)y1);
                    q2 = XY((int)(x0 + dx), (int)(y0 + dy));
                    q3 = XY((int)(x1 + dx), (int)(y1 + dy));
                } else {
                    float x0 = x + ox * kx, y0 = y + oy * ky;
                    int xa = (int)x0, ya = (int)y0, xb = (int)(x0 + gw * kx), yb = (int)(y0 + gh * ky);
                    q0 = XY(xa, ya);
                    q1 = XY(xb, ya);
                    q2 = XY(xa, yb);
                    q3 = XY(xb, yb);
                }
                if (grad) {
                    /* Vertical: la misma altura da el mismo color, y casi todas las letras comparten las dos. */
                    if (grad & 4)
                        c0 = c1 = c2 = c3 = text_gradient_color(s, inv_w, inv_h, 0.5f * gw + (dist + ox), 0.5f * gh + oy);
                    else if (grad & 2) {
                        float va = oy * inv_h, vb = (oy + gh) * inv_h;
                        union { float f; unsigned u; } a = { va }, b = { vb };
                        if (n == 1 || a.u != last_a) last_ca = grad_v(s, va), last_a = a.u;
                        if (n == 1 || b.u != last_b) last_cb = grad_v(s, vb), last_b = b.u;
                        c0 = c1 = last_ca;
                        c2 = c3 = last_cb;
                    } else if (grad & 1) {
                        c0 = c2 = grad_u(s, (dist + ox) * inv_w);
                        c1 = c3 = grad_u(s, (dist + ox + gw) * inv_w);
                    } else
                        c0 = c1 = c2 = c3 = 0;
                }
                PUT(c0, 0); PUT(U(g, 8), 0);    PUT(q0, 0xFFFFFF);
                PUT(c1, 0); PUT(U(g, 0xC), 0);  PUT(q1, 0xFFFFFF);
                PUT(c2, 0); PUT(U(g, 0x10), 0); PUT(q2, 0xFFFFFF);
                PUT(c3, 0); PUT(U(g, 0x14), 0); PUT(q3, 0xFFFFFF);
            }
        }
        float adv = ka * (fix ? fixed : F(g, 0x18));
        dist += adv;
        x += cs * adv * kx;
        y -= sn * adv * ky;
    }
    P(font, CURSOR) = (u8 *)p;
    I(font, COUNT) += n;
}

static inline unsigned pick(unsigned index, unsigned color) {
    return index == 0x12 ? color : *(const u32 *)(psp_gp_base_p - 0x7CB0 + index * 4);
}

void text_render_string(u8 *font, u8 *s, const u8 *str) {
    if (C(s, WRAP) && !str) {
        text_layout_wrapped(font, s, 1, 0);
        return;
    }
    if (!str)
        str = s + TEXT;
    float w = 0.0f, x = F(s, X), y = F(s, Y);
    int have = 0;
    if (U(s, FLAGS) & 0x10000) {   /* sombra: la misma frase corrida y con otro color, antes */
        w = text_measure_width(font, s, str);
        have = 1;
        render(font, s, str, w, 1, pick(C(s, SH_COLOR_I), U(s, SH_COLOR)), x + F(s, SH_DX), y + F(s, SH_DY));
    }
    render(font, s, str, w, have, pick(C(s, COLOR_I), U(s, COLOR)), x, y);
}

/* El paquete se arma directo en el buffer del cuadro (gestor en gp-0x7C3C: base +0x1C, cuadrupalabras usadas +0x20), adonde
 * gs_ot_add_copy lo iba a copiar: al llegar allá ya está en su lugar. `buf` era la memoria rápida de la PS2 o la de la fuente. */
void text_batch_begin(u8 *font, u8 *buf) {
    u8 *mgr = GP(-0x7C3C);
    u32 *p = (u32 *)(U(mgr, 0x1C) + (U(mgr, 0x20) << 4));
    unsigned mode = C(font, MODE), fl = U(font, 0x186A4) | 0x158, prim = 0;
    (void)buf;
    if (mode == 1) {
        fl &= ~0x80u;
        prim = fl | 4;
    } else if (mode == 0)
        prim = fl | 6;
    p[0] = p[1] = 0;
    p[2] = 0x13000000u;
    p[3] = 0;
    p[4] = 5;
    p[5] = prim << 15 | 0x10004000u;
    p[6] = 0xE;
    p[7] = 0;
    unsigned clut = U(font, 0x18AE8), th = U(font, 0x18AE0);
    p[8] = (U(font, 0x18AD0) & ~0x30000u) | U(font, 0x18AD8) << 14 | U(font, 0x18AD4) << 20 | U(font, 0x18ADC) << 26 | th << 30;
    p[9] = th >> 2 | 4 | clut << 5 | 0x20000000u;
    p[10] = 0x06; p[11] = 0;
    p[12] = 0x60; p[13] = 0; p[14] = 0x14; p[15] = 0;
    p[16] = 0x44; p[17] = 0; p[18] = 0x42; p[19] = 0;
    p[20] = 0x8000; p[21] = 0xFF; p[22] = 0x3B; p[23] = 0;
    p[24] = fl; p[25] = 0; p[26] = 0x1B; p[27] = 0;
    p[28] = 0x8000;
    p[29] = mode == 1 ? 0xC4000000u : 0x54000000u;
    p[30] = mode == 1 ? 0x31C31C31u : 0x43431u;
    p[31] = mode == 1 ? 0x4314u : 0;
    P(font, 0x186A8) = (u8 *)(p + 28);
    P(font, 0x186AC) = P(font, BASE) = (u8 *)p;
    P(font, CURSOR) = (u8 *)(p + 32);
    I(font, COUNT) = 0;
}
