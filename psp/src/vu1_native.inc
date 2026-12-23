/* Programas de VU1 escritos en C. vu1.c lo incluye (usa su memoria de datos y sus registros VF).
 *
 * Cada programa tiene su cálculo por vértice en la VFPU (PSP) y en C (nat_c_*, para la PC y para comprobar la VFPU).
 *
 * 0x2c3: tiras de triángulos con perspectiva (pista, tribunas, autos). Es la mayor parte del tiempo de VU1 en carrera.
 * Lo que hace el microcódigo (ver docs/TECHNICAL.md):
 *   - top+0: x = lotes, y = quadwords de estado del GS (un paquete GIF A+D) que van primero.
 *   - por lote: tag GIF (NLOOP = n vértices, PRE + PRIM, regs ST RGBAQ XYZF2), luego n posiciones (x y z 1),
 *     n ST (s t 1) y n colores (r g b a enteros). El bit bajo del azul es 0 en los vértices que no cierran
 *     triángulo (ADC del GS). El siguiente lote empieza después de los colores.
 *   - pantalla = vf1·x + vf2·y + vf3·z + vf4, dividido por w. vf5..vf8 da las coordenadas de recorte: un triángulo
 *     con todos sus vértices fuera de un mismo plano (|x|, |y|, |z| > w) no se dibuja; uno que cruza un plano se
 *     recorta (el microcódigo lo hace con su propia subrutina).
 * Aquí la tira se manda al GS como lista de triángulos (PRIM tipo 3), ya recortados. */

typedef struct { float p[3], s, t; u32 rgba; float c[4]; } NVtx;   /* c: coordenadas de recorte */

static int g_native = 1;   /* 0: siempre el microcódigo (comparar) */
static GsFx g_fx;
static int g_view_ok;    /* geo.inc: los planos de la pantalla siguen cargados en la VFPU */
static float g_zbias;      /* 0x167 acerca un poco el reflejo a la cámara */
/* vf1..vf4 (malla -> pantalla del GS) llevada a (X, Y, W) del modo 3D: ver psp_fx_begin3. */
static float g_nm[16] __attribute__((aligned(16)));
static float g_na, g_nb;   /* Z del GS = a + b / W */

#define NAT_RGBA(c) ((c)[0] | (c)[1] << 8 | (c)[2] << 16 | (c)[3] << 24)

static void nat_m(const V4 *m, const float *p, float *o) {
    for (int j = 0; j < 4; j++)
        o[j] = m[0].f[j] * p[0] + m[1].f[j] * p[1] + m[2].f[j] * p[2] + m[3].f[j];
}

/* Distancia con signo al plano pl (>= 0 dentro): 0-2 son x, y, z <= w; 3-5 son x, y, z >= -w. */
static inline float nat_dist(const float *c, int pl) { return pl < 3 ? c[3] - c[pl] : c[3] + c[pl - 3]; }

/* ---- Cálculo por vértice en C ---- */
static void nat_c_plain(const float *p, const float *st, Vtx *o) {
    float c[4];
    nat_m((const V4 *)g_nm, p, c);
    o->u = st[0] * g_fx.us3;
    o->v = st[1] * g_fx.vs3;
    o->x = c[0];
    o->y = c[1];
    o->z = c[2];
}

/* Además deja en c2 las coordenadas de recorte; devuelve un bit por plano (ver nat_dist) del que está fuera. */
static u32 nat_c_clip(const float *p, const float *st, Vtx *o, float *c2) {
    nat_c_plain(p, st, o);
    nat_m(&vf[5], p, c2);
    u32 o6 = 0;
    for (int pl = 0; pl < 6; pl++) o6 |= (u32)(nat_dist(c2, pl) < 0) << pl;
    return o6;
}

static u32 nat_c_out(const float *p) {
    float c[4];
    u32 o6 = 0;
    nat_m(&vf[5], p, c);
    for (int pl = 0; pl < 6; pl++) o6 |= nat_dist(c, pl) < 0;
    return o6;
}

static void nat_rot(const float *n, float *o) {
    for (int j = 0; j < 4; j++)
        o[j] = vf[9].f[j] * n[0] + vf[10].f[j] * n[1] + vf[11].f[j] * n[2];
}

/* Dirección a la cámara (eye), normalizada. */
static void nat_view(const V4 *eye, const float *p, float *v) {
    float l = 0;
    for (int j = 0; j < 3; j++) { v[j] = eye->f[j] - p[j]; l += v[j] * v[j]; }
    l = l > 0 ? 1.0f / sqrtf(l) : 0;
    for (int j = 0; j < 3; j++) v[j] *= l;
}

/* color = min((vf13·lx + vf14·ly + vf15·lz + vf16) * vf21, 255), con l = max(luces · normal, 0) */
static u32 nat_c_lit(const float *p, const float *n, const float *st, Vtx *o, int spec) {
    float l[4], c[4];
    nat_c_plain(p, st, o);
    nat_rot(n, l);
    for (int j = 0; j < 4; j++) if (l[j] < 0) l[j] = 0;
    if (spec) {   /* brillo: reflejo de la cámara en la normal, a la cuarta, por vf12.w */
        float v[3], r[3], h[4], d = 0;
        nat_view(&vf[12], p, v);
        for (int j = 0; j < 3; j++) d += n[j] * v[j];
        for (int j = 0; j < 3; j++) r[j] = 2 * n[j] * d - v[j];
        nat_rot(r, h);
        for (int j = 0; j < 3; j++) {
            float x = h[j] > 0 ? h[j] * h[j] : 0;
            l[j] += x * x * vf[12].f[3];
        }
    }
    nat_m(&vf[13], l, c);
    u32 k = 0;
    for (int j = 0; j < 4; j++) {
        float x = c[j] * vf[21].f[j];
        k |= (u32)(x > 255 ? 255 : x < 0 ? 0 : (int)x) << (j * 8);
    }
    return k;
}

/* Reflejo del entorno: r = vf15 - V'/2 + N'(N·V); r.xy es la coordenada de textura. */
static void nat_c_env(const float *p, const float *n, Vtx *o, float *r) {
    float v[3], a[4], b[4], d = 0;
    static const float z[2];
    nat_c_plain(p, z, o);
    nat_view(&vf[16], p, v);
    for (int j = 0; j < 3; j++) d += n[j] * v[j];
    nat_rot(n, a);
    nat_rot(v, b);
    for (int j = 0; j < 3; j++) r[j] = vf[15].f[j] - 0.5f * b[j] + a[j] * d;
}

#ifdef __psp__
/* ---- Lo mismo en la VFPU ----
 * M000 = g_nm   M100 = vf9..11, 0   M200 = vf13..16   M400 = vf5..8
 * C300 = vf21  C330 = escala de textura, -0.5
 * C500 = cámara  C510 = 255 (o vf15 en 0x167)  C730 = 0;  el resto son temporales. */
static void nat_load(int light, const V4 *eye) {
    g_view_ok = 0;
    const V4 *f = vf;
    __asm__ volatile("lv.q C400, 80(%0)\n lv.q C410, 96(%0)\n lv.q C420, 112(%0)\n lv.q C430, 128(%0)\n"
                     "vzero.q C730\n" : : "r"(f) : "memory");
    if (light)
        __asm__ volatile("lv.q C100, 144(%0)\n lv.q C110, 160(%0)\n lv.q C120, 176(%0)\n vzero.q C130\n"
                         "lv.q C200, 208(%0)\n lv.q C210, 224(%0)\n lv.q C220, 240(%0)\n lv.q C230, 256(%0)\n"
                         "lv.q C300, 336(%0)\n mtv %1, S510\n vmov.q C510, C510[x,x,x,x]\n"
                         : : "r"(f), "r"(255.0f) : "memory");
    if (eye)
        __asm__ volatile("lv.q C500, 0(%0)\n" : : "r"(eye) : "memory");
}
static void nat_load_fx(void) {
    float k[4] __attribute__((aligned(16))) = { g_fx.us3, g_fx.vs3, -0.5f, 0 };
    __asm__ volatile("lv.q C000, 0(%1)\n lv.q C010, 16(%1)\n lv.q C020, 32(%1)\n lv.q C030, 48(%1)\n lv.q C330, 0(%0)\n"
                     : : "r"(k), "r"(g_nm), "m"(k) : "memory");
}
/* Los datos pueden venir directo del paquete VIF, alineados solo a 4 bytes: se cargan por componente. */
#define NAT_P(p) "lv.s S600, 0(" p ")\n lv.s S601, 4(" p ")\n lv.s S602, 8(" p ")\n"
#define NAT_N(n) "lv.s S630, 0(" n ")\n lv.s S631, 4(" n ")\n lv.s S632, 8(" n ")\n vzero.s S633\n"
#define NAT_PROJ \
    "vhtfm4.q C610, E000, C600\n" \
    "sv.s S610, 12(%0)\n sv.s S611, 16(%0)\n sv.s S612, 20(%0)\n"
#define NAT_UV(st) \
    "lv.s S620, 0(" st ")\n lv.s S621, 4(" st ")\n" \
    "vmul.p C620, C620, C330\n" \
    "sv.s S620, 0(%0)\n sv.s S621, 4(%0)\n"
#define NAT_VIEW \
    "vsub.t C520, C500, C600\n vdot.t S530, C520, C520\n vrsq.s S530, S530\n vscl.t C520, C520, S530\n" \
    "vdot.t S531, C630, C520\n"
#define NAT_COLOR \
    "vhtfm4.q C720, E200, C710\n" \
    "vmul.q C720, C720, C300\n" \
    "vmin.q C720, C720, C510\n" \
    "vf2iz.q C720, C720, 23\n vi2uc.q S720, C720\n mfv %1, S720\n"

static inline void nat_v_plain(const float *p, const float *st, Vtx *o) {
    __asm__ volatile(NAT_P("%1") NAT_PROJ NAT_UV("%2") : : "r"(o), "r"(p), "r"(st) : "memory");
}
static inline u32 nat_v_clip(const float *p, const float *st, Vtx *o, float *c2) {
    u32 cc, c3;
    __asm__ volatile(NAT_P("%2")
                     "vhtfm4.q C700, E400, C600\n"
                     NAT_PROJ
                     "sv.q C700, 0(%4)\n"
                     "vmov.q C710, C700[w,w,w,w]\n"
                     "vcmp.t GT, C700, C710\n"
                     "vneg.t C710, C710\n"
                     "mfvc %1, $131\n"
                     "vcmp.t LT, C700, C710\n"
                     NAT_UV("%3")
                     "mfvc %5, $131\n"
                     : "+r"(o), "=&r"(cc), "+r"(p), "+r"(st), "+r"(c2), "=&r"(c3) : : "memory");
    return (cc & 7) | (c3 & 7) << 3;
}
/* Solo si el vértice está fuera de algún plano (distinto de 0), sin escribirlo. */
static inline u32 nat_v_out(const float *p) {
    u32 cc, c3;
    __asm__ volatile(NAT_P("%2")
                     "vhtfm4.q C700, E400, C600\n"
                     "vmov.q C710, C700[w,w,w,w]\n"
                     "vcmp.t GT, C700, C710\n"
                     "vneg.t C710, C710\n"
                     "mfvc %0, $131\n"
                     "vcmp.t LT, C700, C710\n"
                     "vnop\n"
                     "mfvc %1, $131\n"
                     : "=&r"(cc), "=&r"(c3) : "r"(p) : "memory");
    return (cc | c3) & 7;
}
static inline u32 nat_v_lit(const float *p, const float *n, const float *st, Vtx *o) {
    u32 c;
    __asm__ volatile(NAT_P("%2") NAT_N("%3")
                     NAT_PROJ
                     "vtfm4.q C710, E100, C630\n"
                     NAT_UV("%4")
                     "vmax.q C710, C710, C730\n"
                     NAT_COLOR
                     : "+r"(o), "=&r"(c) : "r"(p), "r"(n), "r"(st) : "memory");
    return c;
}
static inline u32 nat_v_spec(const float *p, const float *n, const float *st, Vtx *o) {
    u32 c;
    __asm__ volatile(NAT_P("%2") NAT_N("%3")
                     NAT_PROJ
                     "vtfm4.q C710, E100, C630\n"
                     NAT_UV("%4")
                     NAT_VIEW
                     "vadd.s S531, S531, S531\n"
                     "vscl.t C700, C630, S531\n vsub.t C700, C700, C520\n vzero.s S703\n"
                     "vtfm4.q C720, E100, C700\n"
                     "vmax.q C710, C710, C730\n vmax.t C720, C720, C730\n"
                     "vmul.t C720, C720, C720\n vmul.t C720, C720, C720\n"
                     "vscl.t C720, C720, S503\n vadd.t C710, C710, C720\n"
                     NAT_COLOR
                     : "+r"(o), "=&r"(c) : "r"(p), "r"(n), "r"(st) : "memory");
    return c;
}
static inline void nat_v_env(const float *p, const float *n, Vtx *o, float *r) {
    __asm__ volatile(NAT_P("%1") NAT_N("%2")
                     NAT_PROJ
                     NAT_VIEW
                     "vzero.s S523\n"
                     "vtfm4.q C710, E100, C630\n vtfm4.q C720, E100, C520\n"
                     "vscl.t C710, C710, S531\n vscl.t C720, C720, S332\n"
                     "vadd.t C710, C710, C720\n vadd.t C710, C710, C510\n"
                     "sv.q C710, 0(%3)\n"
                     : : "r"(o), "r"(p), "r"(n), "r"(r) : "memory");
}
/* Reflejo con normal s8 (geo.inc): u, v en s16 con el 1.0 en 8192. Tras nat_load(1, cámara) y C510 = vf15. z: el signo dice si
 * apunta hacia atrás (el vector queda en C710). */
static inline u32 nat_v_env8(const float *p, const u32 *n, int *z) {
    u32 uv, k;
    __asm__ volatile(NAT_P("%2")
                     "lv.s S630, 0(%3)\n vc2i.s C630, S630\n vi2f.q C630, C630, 31\n vzero.s S633\n"
                     "vscl.t C630, C630, S333\n"
                     NAT_VIEW
                     "vzero.s S523\n"
                     "vtfm4.q C710, E100, C630\n vtfm4.q C720, E100, C520\n"
                     "vscl.t C710, C710, S531\n vscl.t C720, C720, S332\n"
                     "vadd.t C710, C710, C720\n vadd.t C710, C710, C510\n"
                     "vf2iz.p C720, C710, 29\n vi2s.p S720, C720\n"
                     "mfv %1, S712\n mfv %0, S720\n"
                     : "=&r"(uv), "=&r"(k) : "r"(p), "r"(n) : "memory");
    *z = k;
    return uv;
}
#ifdef AUTO_TRACE   /* comprueba la VFPU contra el C en los primeros vértices de cada programa */
static void nat_check(int id, const Vtx *a, const Vtx *b, u32 ca, u32 cb) {
    static struct { int n; float e[5]; int c; } k[5];
    if (k[id].n >= 2000) return;
    float d[5] = { a->x - b->x, a->y - b->y, a->z - b->z, a->u - b->u, a->v - b->v };
    float big = fabsf(b->x) + fabsf(b->y);
    if (big > 4000) return;   /* casi en el plano de la cámara: el error relativo no dice nada */
    for (int i = 0; i < 5; i++) if (!(fabsf(d[i]) <= k[id].e[i])) k[id].e[i] = fabsf(d[i]);
    for (int i = 0; i < 32; i += 8) {
        int e = abs((int)(ca >> i & 255) - (int)(cb >> i & 255));
        if (e > k[id].c) k[id].c = e;
    }
    if (++k[id].n == 2000)
        psp_log("vfpu: programa %d, error máximo x %.4f y %.4f z %.3f u %.4f v %.4f color %d", id, k[id].e[0], k[id].e[1],
                k[id].e[2], k[id].e[3], k[id].e[4], k[id].c);
}
#else
#define nat_check(id, a, b, ca, cb) ((void)0)
#endif
#else
static void nat_load(int light, const V4 *eye) {}
static void nat_load_fx(void) {}
#define nat_v_plain nat_c_plain
#define nat_v_clip nat_c_clip
#define nat_v_out nat_c_out
#define nat_v_lit(p, n, st, o) nat_c_lit(p, n, st, o, 0)
#define nat_v_spec(p, n, st, o) nat_c_lit(p, n, st, o, 1)
#define nat_v_env nat_c_env
#endif

#ifdef __psp__
/* Como nat_load, con las coordenadas de recorte de m en vez de vf5..8 (geo.inc). */
static void nat_load_cut(const V4 *m) {
    __asm__ volatile("lv.q C400, 0(%0)\n lv.q C410, 16(%0)\n lv.q C420, 32(%0)\n lv.q C430, 48(%0)\n vzero.q C730\n"
                     : : "r"(m) : "memory");
}
#endif

/* Vértice nacido del recorte: se transforma y va al final del lote. */
static u32 nat_add(const NVtx *v) {
    Vtx *o = &g_batch[g_batch_n];
    float p[4] __attribute__((aligned(16))) = { v->p[0], v->p[1], v->p[2], 1 };
    nat_v_plain(p, &v->s, o);
    o->color = fx_color(v->rgba, g_fx.mod);
    return g_batch_n++;
}

static void nat_lerp(NVtx *o, const NVtx *a, const NVtx *b, float t) {
    for (int k = 0; k < 3; k++)
        o->p[k] = a->p[k] + (b->p[k] - a->p[k]) * t;
    o->s = a->s + (b->s - a->s) * t;
    o->t = a->t + (b->t - a->t) * t;
    for (int k = 0; k < 4; k++)
        o->c[k] = a->c[k] + (b->c[k] - a->c[k]) * t;
    u32 r = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        int ca = (a->rgba >> sh) & 0xFF, cb = (b->rgba >> sh) & 0xFF;
        r |= (u32)(ca + (int)((cb - ca) * t)) << sh;
    }
    o->rgba = r;
}

/* Recorte de un triángulo contra los planos que cruza (Sutherland-Hodgman) y abanico de triángulos. */
/* Recorta el triángulo; el polígono queda en *res y se devuelve cuántos vértices tiene. */
static int nat_clip_poly(const NVtx *a, const NVtx *b, const NVtx *c, u32 planes, const NVtx **res) {
    static NVtx buf[2][12];
    int n = 3, cur = 0;
    buf[0][0] = *a; buf[0][1] = *b; buf[0][2] = *c;
    for (int pl = 0; pl < 6 && n >= 3; pl++) {
        if (!(planes & (1u << pl)))
            continue;
        NVtx *in = buf[cur], *out = buf[cur ^ 1];
        int m = 0;
        float d[12];
        for (int i = 0; i < n; i++)
            d[i] = nat_dist(in[i].c, pl);
        for (int i = 0; i < n && m < 11; i++) {
            int j = (i + 1) % n;
            if (d[i] >= 0)
                out[m++] = in[i];
            if ((d[i] >= 0) != (d[j] >= 0) && m < 12) {
                /* siempre desde el que está dentro: el vecino recorre el borde al revés y tiene que dar el mismo punto */
                int p = d[i] >= 0 ? i : j, q = p == i ? j : i;
                nat_lerp(&out[m++], &in[p], &in[q], d[p] / (d[p] - d[q]));
            }
        }
        n = m;
        cur ^= 1;
    }
    *res = buf[cur];
    return n;
}
static void nat_clip_tri(const NVtx *a, const NVtx *b, const NVtx *c, u32 planes) {
    const NVtx *v;
    int n = nat_clip_poly(a, b, c, planes, &v);
    if (n < 3)
        return;
    u32 first = nat_add(&v[0]), prev = nat_add(&v[1]);
    for (int i = 2; i < n; i++) {
        u32 k = nat_add(&v[i]);
        g_idx[g_idx_n++] = first; g_idx[g_idx_n++] = prev; g_idx[g_idx_n++] = k;
        prev = k;
    }
}

/* PRIM del tag. Devuelve 1 si es lista de triángulos sueltos (cada 3 vértices), 0 si es tira. */
static int g_nat_list;
static int nat_prim(const u32 *tag) {
    if (tag[1] & (1u << 14)) {
        u32 prim = (tag[1] >> 15) & 0x7FF;
        g_nat_list = (prim & 7) == 3;
        psp_gs_reg(0x00, (prim & ~7u) | 3);
    }
    return g_nat_list;
}

static u32 g_loaded_gen;       /* estado del GS que está cargado en la VFPU */

/* Lo común a todos: manda el estado del GS y devuelve los lotes y dónde empieza el primero. */
static u32 nat_begin(u32 *a) {
    const u32 *d = psp_vu1_data;
    u32 t = top & 0x3FF;
    if (g_def_n && dbm_hit(t, 1)) vif_flush();
    u32 nb = d[t * 4] & 0xFFFF, ns = d[t * 4 + 1] & 0xFFFF;
    if (g_def_n && ns && t + 1 + ns <= 0x400 && dbm_hit(t + 1, ns)) vif_flush();
    if (ns)
        psp_gif_run(&d[(t + 1) * 4], ns, 0);
    *a = t + 1 + ns;
    g_loaded_gen = 0;   /* entre programas corre código del juego que puede usar la VFPU */
    return nb ? nb : 1;
}

/* vf1..vf4 llevada a la pantalla, en (X, Y, W). */
static void nat_mat(float *m) {
    float kx = g_fx.ax / SCR_HW, ky = -g_fx.ay / SCR_HH, ox = (g_fx.bx - SCR_HW) / SCR_HW, oy = (SCR_HH - g_fx.by) / SCR_HH;
    for (int i = 0; i < 4; i++) {
        const float *f = vf[1 + i].f;
        m[i * 4] = f[0] * kx + f[3] * ox;
        m[i * 4 + 1] = f[1] * ky + f[3] * oy;
        m[i * 4 + 2] = f[3];
    }
}

/* Prepara un lote de n vértices en qw quadwords desde a. 0: no se dibuja. */
static int nat_batch(u32 a, u32 n, u32 qw, int nv, int ni) {
    if (n < 3 || n > 340 || a + qw > 0x400 || !psp_fx_begin3(&g_fx, nv, ni, n, g_na + g_zbias, g_nb))
        return 0;
    if (g_fx.gen != g_loaded_gen) {
        nat_mat(g_nm);
        nat_load_fx();
        g_loaded_gen = g_fx.gen;
    }
    return 1;
}

/* ---- De dónde salen los vértices de un lote ----
 * Cada bloque del lote (posiciones, ST, colores...) llega en varios UNPACK, uno por tira: un tramo son los vértices que
 * vienen juntos en todos los bloques. Un bloque sin copia pendiente se lee de la memoria de VU1. */
typedef struct { const float *a, *b; const u32 *c; u32 n; unsigned char sa, sb, sc; } NSeg;   /* s*: paso en palabras */
#define SEG_MAX 64
static NSeg g_seg[SEG_MAX];

/* n vértices en nblk bloques seguidos desde at; con color, el tercero son colores (un u32 RGBA por vértice). */
static int nat_segs(u32 at, u32 n, int nblk, int color) {
    static u32 cpack[340];
    static const unsigned char words[3] = { 3, 2, 1 };
    u32 hint = 0, k = 0;
    int ns = 0;
    while (k < n) {
        const u32 *src[3] = { 0, 0, 0 };
        u32 step[3] = { 0, 0, 0 }, m = n - k, vu = 0;
        if (ns == SEG_MAX) goto copy;
        for (int b = 0; b < nblk; b++) {
            u32 ad = at + b * n + k;
            if (!(g_dbm[ad >> 5] >> (ad & 31) & 1)) {
                src[b] = &psp_vu1_data[ad * 4]; step[b] = 4; vu |= 1u << b;
                continue;
            }
            u32 t = 0;
            while (t < g_def_n && (g_def[hint].key & 0x3FF) != ad) {
                t++;
                if (++hint >= g_def_n) hint = 0;
            }
            if (t == g_def_n) goto copy;
            u32 key = g_def[hint].key, kind = key >> 20;
            if ((kind == D_C8) != (color && b == 2)) goto copy;
            src[b] = g_def[hint].src; step[b] = words[kind];
            if ((key >> 10 & 0x3FF) < m) m = key >> 10 & 0x3FF;
            if (++hint >= g_def_n) hint = 0;
        }
        for (int b = 0; vu >> b; b++)
            if ((vu >> b & 1) && dbm_hit(at + b * n + k, m)) goto copy;
        if (color && (vu & 4)) {
            for (u32 i = 0; i < m; i++) { const u32 *c = src[2] + i * 4; cpack[k + i] = NAT_RGBA(c); }
            src[2] = &cpack[k]; step[2] = 1;
        }
        g_seg[ns++] = (NSeg){ (const float *)src[0], (const float *)src[1], src[2], m, step[0], step[1], step[2] };
        k += m;
        continue;
    copy:   /* reparto raro: se copia todo a la memoria de VU1 y sale un solo tramo */
        vif_flush();
        k = 0; ns = 0;
    }
    return ns;
}

/* Quadword del tag o de la cabecera: si su copia está pendiente, se hace. */
static inline const u32 *nat_tag(u32 a) {
    a &= 0x3FF;
    if (g_dbm[a >> 5] >> (a & 31) & 1) vif_flush();
    return &psp_vu1_data[a * 4];
}

/* Cada programa en su función: juntos en vu1_run_, GCC deja los contadores del bucle en la pila. */
#define NAT_FN static __attribute__((noinline)) void
/* En lista solo cierra triángulo uno de cada tres vértices (i % 3 == 2, i >= 2); en tira (lm = 0), todos. */
#define NAT_CLOSES(i, lm) (((i) - 2) * (lm) <= 0x55555555u)
#define NAT_TRI(ix, k) ((ix)[0] = (k) - 2, (ix)[1] = (k) - 1, (ix)[2] = (k), (ix) += 3)

/* 0x406 y 0x449 (agua, letreros) son 0x285 y 0x2c3 con un quadword más antes de cada tag: velocidad en s y t, y el paso
 * al que se redondea (z, w = 1/z). El desplazamiento es la fracción de velocidad * reloj (dirección 126). */
static void nat_scroll(const float *v, float o[2]) {
    float t = ((const float *)psp_vu1_data)[126 * 4];
    for (int j = 0; j < 2; j++) {
        float f = v[j] * t;
        f -= (float)(int)f;
        o[j] = (float)(int)(f * v[2]) * v[3];
    }
}

/* 0x285: lo mismo que 0x2c3 pero sin recorte (el juego lo usa con lo que entra completo en pantalla). */
NAT_FN native_285(int scroll) {
    u32 a, nb = nat_begin(&a);
    nat_load(0, 0);
    while (nb--) {
        float off[2], s2[2];
        if (scroll) nat_scroll((const float *)nat_tag(a++), off);
        const u32 *tag = nat_tag(a);
        u32 n = tag[0] & 0x7FFF, at = a;
        const u32 lm = nat_prim(tag) ? 0xAAAAAAABu : 0;
        a += 1 + n * 3;
        if (!nat_batch(at, n, 1 + n * 3, n, n * 3))
            continue;
        const NSeg *s = g_seg, *se = s + nat_segs(at + 1, n, 3, 1);
        Vtx *o = &g_batch[g_batch_n];
        unsigned short *ix = &g_idx[g_idx_n];
        u32 k = g_batch_n, i = 0;
        const int mod = g_fx.mod;
        for (; s < se; s++) {
        const float *p = s->a, *st = s->b;
        const u32 *c = s->c;
        const u32 sp = s->sa, ss = s->sb;
        for (u32 e = i + s->n; i < e; i++, p += sp, st += ss, c++, o++, k++) {
            if (scroll) {
                s2[0] = st[0] + off[0]; s2[1] = st[1] + off[1];
                nat_v_plain(p, s2, o);
            } else
            nat_v_plain(p, st, o);
            o->color = fx_color(*c, mod);
#if defined(__psp__) && defined(AUTO_TRACE)
            { Vtx x; nat_c_plain(p, st, &x); nat_check(0, o, &x, 0, 0); }
#endif
            if (i >= 2 && (*c & 0x10000) && NAT_CLOSES(i, lm))
                NAT_TRI(ix, k);
        }
        }
        g_batch_n = k;
        g_idx_n = ix - g_idx;
    }
}

/* 0x080: malla iluminada. Por lote: tag, n normales, n posiciones, n ST. El bit bajo de la z de la normal es 1 en los
 * vértices que cierran triángulo. 0x0b8 (cull): igual, sin los triángulos con algún vértice fuera de vf5..vf8. */
NAT_FN native_080(int cull) {
    u32 a, nb = nat_begin(&a);
    nat_load(1, 0);
    while (nb--) {
        const u32 *tag = nat_tag(a);
        u32 n = tag[0] & 0x7FFF, at = a, out = 0;
        const u32 lm = nat_prim(tag) ? 0xAAAAAAABu : 0;
        a += 1 + n * 3;
        if (!nat_batch(at, n, 1 + n * 3, n, n * 3))
            continue;
        const NSeg *s = g_seg, *se = s + nat_segs(at + 1, n, 3, 0);
        Vtx *o = &g_batch[g_batch_n];
        unsigned short *ix = &g_idx[g_idx_n];
        u32 k = g_batch_n, i = 0;
        const int mod = g_fx.mod;
        for (; s < se; s++) {
        const float *nr = s->a, *p = s->b, *st = (const float *)s->c;
        const u32 sn = s->sa, sp = s->sb, ss = s->sc;
        for (u32 e = i + s->n; i < e; i++, p += sp, st += ss, nr += sn, o++, k++) {
            if (cull)
                out = out << 1 | (nat_v_out(p) != 0);
            u32 c = nat_v_lit(p, nr, st, o);
            o->color = fx_color(c, mod);
#if defined(__psp__) && defined(AUTO_TRACE)
            { Vtx x; u32 e = nat_c_lit(p, nr, st, &x, 0); nat_check(1, o, &x, c, e); }
#endif
            if (i >= 2 && (((const u32 *)nr)[2] & 1) && !(out & 7) && NAT_CLOSES(i, lm))
                NAT_TRI(ix, k);
        }
        }
        g_batch_n = k;
        g_idx_n = ix - g_idx;
    }
}

/* 0x108: como 0x080 más el brillo especular. Con vi8 distinto de 0 se descarta (sin recortar) el triángulo que tenga
 * algún vértice fuera de vf5..vf8. */
NAT_FN native_108(void) {
    u32 a, nb = nat_begin(&a), cull = vi[8] & 1;
    nat_load(1, &vf[12]);
    while (nb--) {
        const u32 *tag = nat_tag(a);
        u32 n = tag[0] & 0x7FFF, at = a, out = 0;
        const u32 lm = nat_prim(tag) ? 0xAAAAAAABu : 0;
        a += 1 + n * 3;
        if (!nat_batch(at, n, 1 + n * 3, n, n * 3))
            continue;
        const NSeg *s = g_seg, *se = s + nat_segs(at + 1, n, 3, 0);
        Vtx *o = &g_batch[g_batch_n];
        unsigned short *ix = &g_idx[g_idx_n];
        u32 k = g_batch_n, i = 0;
        const int mod = g_fx.mod;
        for (; s < se; s++) {
        const float *nr = s->a, *p = s->b, *st = (const float *)s->c;
        const u32 sn = s->sa, sp = s->sb, ss = s->sc;
        for (u32 e = i + s->n; i < e; i++, p += sp, st += ss, nr += sn, o++, k++) {
            if (cull)
                out = out << 1 | (nat_v_out(p) != 0);
            u32 c = nat_v_spec(p, nr, st, o);
            o->color = fx_color(c, mod);
#if defined(__psp__) && defined(AUTO_TRACE)
            { Vtx x; u32 e = nat_c_lit(p, nr, st, &x, 1); nat_check(2, o, &x, c, e); }
#endif
            if (i >= 2 && (((const u32 *)nr)[2] & 1) && !(out & 7) && NAT_CLOSES(i, lm))
                NAT_TRI(ix, k);
        }
        }
        g_batch_n = k;
        g_idx_n = ix - g_idx;
    }
}

/* 0x167: reflejo del entorno sobre el auto. Por lote: tag, n posiciones, n normales. Color fijo (vf14, entero). La
 * textura sale del reflejo de la cámara; si apunta hacia atrás (r.z < 0) se da vuelta por el borde del círculo. */
NAT_FN native_167(void) {
    u32 a, nb = nat_begin(&a), cull = vi[9] & 1;
    u32 rgba = (vf[14].u[0] & 0xFF) | (vf[14].u[1] & 0xFF) << 8 | (vf[14].u[2] & 0xFF) << 16 | vf[14].u[3] << 24;
    nat_load(1, &vf[16]);
#ifdef __psp__
    __asm__ volatile("lv.q C510, 0(%0)\n" : : "r"(&vf[15]) : "memory");
#endif
    g_zbias = vf[13].f[3];
    while (nb--) {
        const u32 *tag = nat_tag(a);
        u32 n = tag[0] & 0x7FFF, at = a, out = 0;
        const u32 lm = nat_prim(tag) ? 0xAAAAAAABu : 0;
        a += 1 + n * 2;
        if (!nat_batch(at, n, 1 + n * 2, n, n * 3))
            continue;
        const NSeg *s = g_seg, *se = s + nat_segs(at + 1, n, 2, 0);
        Vtx *o = &g_batch[g_batch_n];
        unsigned short *ix = &g_idx[g_idx_n];
        u32 k = g_batch_n, color = fx_color(rgba, g_fx.mod), i = 0;
        for (; s < se; s++) {
        const float *p = s->a, *nr = s->b;
        const u32 sp = s->sa, sn = s->sb;
        for (u32 e = i + s->n; i < e; i++, p += sp, nr += sn, o++, k++) {
            float r[4] __attribute__((aligned(16)));
            if (cull)
                out = out << 1 | (nat_v_out(p) != 0);
            nat_v_env(p, nr, o, r);
#if defined(__psp__) && defined(AUTO_TRACE)
            { Vtx x, y = *o; float e[4]; nat_c_env(p, nr, &x, e); y.u = r[0]; y.v = r[1]; x.u = e[0]; x.v = e[1];
              nat_check(3, &y, &x, 0, 0); }
#endif
            if (r[2] < 0) {
                float m = 0.25f - r[2] * r[2], q = m != 0 ? 1.0f / sqrtf(fabsf(m)) : 0;
                for (int j = 0; j < 2; j++) {
                    float e = r[j] - vf[15].f[j];
                    r[j] = vf[15].f[j] - e + e * q;
                }
            }
            o->u = r[0] * g_fx.us3;
            o->v = r[1] * g_fx.vs3;
            o->color = color;
            if (i >= 2 && (((const u32 *)nr)[2] & 1) && !(out & 7) && NAT_CLOSES(i, lm))
                NAT_TRI(ix, k);
        }
        }
        g_batch_n = k;
        g_idx_n = ix - g_idx;
    }
    g_zbias = 0;
}

/* Recorta el triángulo que cierra el vértice l del tramo s (i en el lote); los dos anteriores pueden ser de otro tramo. */
static __attribute__((noinline)) void nat_cut(const NSeg *s, u32 l, u32 i, float cl2[4][4], u32 planes, const float *off) {
    NVtx v[3];
    for (int k = 2; k >= 0; k--) {
        const float *p = s->a + l * s->sa, *st = s->b + l * s->sb;
        v[k].p[0] = p[0]; v[k].p[1] = p[1]; v[k].p[2] = p[2];
        v[k].s = st[0] + off[0]; v[k].t = st[1] + off[1];
        v[k].rgba = s->c[l];
        memcpy(v[k].c, cl2[(i - 2 + k) & 3], 16);
        if (l) l--;
        else if (k) { s--; l = s->n - 1; }
    }
    nat_clip_tri(&v[0], &v[1], &v[2], planes);
}

/* 0x3ce (objetos chicos) es igual, pero el microcódigo descarta el triángulo que se sale en vez de recortarlo. Aquí también
 * se recorta: así los carteles no desaparecen de golpe en el borde. */
NAT_FN native_2c3(int scroll) {
    u32 a, nb = nat_begin(&a);
    nat_load(0, 0);
    while (nb--) {
        float off[2] = { 0, 0 }, s2[2];
        if (scroll) nat_scroll((const float *)nat_tag(a++), off);
        const u32 *tag = nat_tag(a);
        u32 n = tag[0] & 0x7FFF, at = a;
        const u32 lm = nat_prim(tag) ? 0xAAAAAAABu : 0;
        a += 1 + n * 3;
        /* peor caso del recorte: 9 vértices y 7 triángulos por triángulo */
        if (!nat_batch(at, n, 1 + n * 3, n * 10, n * 21))
            continue;
        const NSeg *s = g_seg, *se = s + nat_segs(at + 1, n, 3, 1);
        static float cl2[4][4] __attribute__((aligned(16)));   /* recorte de los últimos vértices */
        const u32 b0 = g_batch_n;
        const int mod = g_fx.mod;
        g_batch_n += n;
        Vtx *o = &g_batch[b0];
        unsigned short *ix = &g_idx[g_idx_n];
        u32 i = 0, o1 = 0, o2 = 0;   /* o1, o2: planos que dejan fuera a los dos vértices anteriores */
        for (; s < se; s++) {
            const float *p = s->a, *st = s->b;
            const u32 *c = s->c;
            const u32 sp = s->sa, ss = s->sb;
            for (u32 e = i + s->n; i < e; i++, p += sp, st += ss, c++, o++) {
                const float *uv = st;
                if (scroll) { s2[0] = st[0] + off[0]; s2[1] = st[1] + off[1]; uv = s2; }
                u32 q = nat_v_clip(p, uv, o, cl2[i & 3]), a1 = o1, a2 = o2;
                o->color = fx_color(*c, mod);
#if defined(__psp__) && defined(AUTO_TRACE)
                { Vtx x; float f[4]; u32 u = nat_c_clip(p, st, &x, f); nat_check(4, o, &x, q, u); }
#endif
                o2 = a1; o1 = q;
                if (i < 2 || !(*c & 0x10000) || (a2 & a1 & q) || !NAT_CLOSES(i, lm))
                    continue;
                if (!(a2 | a1 | q)) {
                    NAT_TRI(ix, b0 + i);
                    continue;
                }
                g_idx_n = ix - g_idx;
                nat_cut(s, i - (e - s->n), i, cl2, a2 | a1 | q, off);
                ix = &g_idx[g_idx_n];
            }
        }
        g_idx_n = ix - g_idx;
    }
}

/* 0x1b6: destellos (estrellas planas que miran a la cámara). Centro, dos ejes, radio de afuera y de adentro, dos
 * colores y una tira de puntos (x, y, -, banderas): bit 0 elige radio y color, bit 1 marca el que no cierra triángulo.
 * Se descarta el triángulo con algún vértice fuera de vf5..vf8.
 * Son decenas por cuadro con el mismo dibujo: la tira se guarda sin puntos repetidos ni triángulos vacíos (de 42 vértices
 * quedan unos 24), y casi siempre basta mirar el destello entero para saber si está dentro o fuera. */
#define STAR_N 128
typedef struct {
    u32 n, nu, ni;
    float mx, my;                /* |x| y |y| mayores */
    const u32 *src;              /* paquete del que salió, ya comparado en el cuadro frame */
    u32 frame;
    u32 raw[STAR_N][3];          /* x, y, banderas tal como llegan */
    float e[STAR_N][2];
    unsigned char fl[STAR_N], ix[STAR_N * 3];
} Star;

static __attribute__((noinline)) void star_make(Star *t, const u32 *v, u32 n) {
    unsigned char id[STAR_N];
    t->n = n; t->nu = t->ni = 0; t->mx = t->my = 0;
    for (u32 i = 0; i < n; i++, v += 4) {
        const float *f = (const float *)v;
        u32 k = 0, fl = v[3] & 1;
        t->raw[i][0] = v[0]; t->raw[i][1] = v[1]; t->raw[i][2] = v[3];
        while (k < t->nu && !(t->e[k][0] == f[0] && t->e[k][1] == f[1] && t->fl[k] == fl)) k++;
        if (k == t->nu) {
            t->e[k][0] = f[0]; t->e[k][1] = f[1]; t->fl[k] = fl;
            t->nu++;
            if (fabsf(f[0]) > t->mx) t->mx = fabsf(f[0]);
            if (fabsf(f[1]) > t->my) t->my = fabsf(f[1]);
        }
        id[i] = k;
        if (i >= 2 && !(v[3] & 2) && id[i] != id[i - 1] && id[i] != id[i - 2] && id[i - 1] != id[i - 2]) {
            t->ix[t->ni++] = id[i - 2]; t->ix[t->ni++] = id[i - 1]; t->ix[t->ni++] = k;
        }
    }
}

/* f: centro, ejes y radios; ca, cb: color de afuera y de adentro; tag: el tag, con los puntos detrás. pkt: los datos están en
 * el paquete del juego, que no cambia en todo el cuadro: la figura se compara una vez por cuadro. */
u32 psp_frame_count(void);   /* gs_psp.c */
NAT_FN native_star(const float *f, u32 c0, u32 c1, const u32 *tag, int pkt) {
    static Star cache[12];
    static u32 next;
    const u32 n = tag[0] & 0x7FFF, *v = tag + 4;
    if (!n || n > STAR_N)
        return;
    nat_prim(tag);
    const u32 now = psp_frame_count();
    Star *t = 0;
    if (pkt)
        for (int c = 0; c < 12; c++)
            if (cache[c].src == v && cache[c].frame == now && cache[c].n == n) { t = &cache[c]; break; }
    if (!t) {
        for (int c = 0; c < 12 && !t; c++) {
            if (cache[c].n != n) continue;
            const u32 *r = cache[c].raw[0], *w = v, *we = v + n * 4;
            while (w < we && w[0] == r[0] && w[1] == r[1] && w[3] == r[2]) w += 4, r += 3;
            if (w == we) t = &cache[c];
        }
        if (!t) star_make(t = &cache[next++ % 12], v, n);
        t->src = pkt ? v : 0;
        t->frame = now;
    }
    /* centro y ejes en las coordenadas de recorte: el alcance del destello contra cada plano */
    const float ro = fabsf(f[12]) > fabsf(f[13]) ? fabsf(f[12]) : fabsf(f[13]), kx = ro * t->mx, ky = ro * t->my;
    float cc[4], ca[4], cb[4];
    nat_m(&vf[5], f, cc);
    for (int j = 0; j < 4; j++) {
        ca[j] = (vf[5].f[j] * f[4] + vf[6].f[j] * f[5] + vf[7].f[j] * f[6]) * kx;
        cb[j] = (vf[5].f[j] * f[8] + vf[6].f[j] * f[9] + vf[7].f[j] * f[10]) * ky;
    }
    int cross = 0;
    for (int j = 0; j < 3; j++) {
        float r0 = fabsf(ca[3] - ca[j]) + fabsf(cb[3] - cb[j]), r1 = fabsf(ca[3] + ca[j]) + fabsf(cb[3] + cb[j]);
        if (cc[3] - cc[j] + r0 < 0 || cc[3] + cc[j] + r1 < 0) return;
        cross |= cc[3] - cc[j] < r0 || cc[3] + cc[j] < r1;
    }
    if (n < 3 || !psp_fx_begin3(&g_fx, t->nu, t->ni, n, g_na + g_zbias, g_nb))
        return;
    g_loaded_gen = 0;   /* usa los registros de la VFPU del lote */
    static float g_sm[16];   /* como g_nm, pero de un destello a otro casi nunca cambia */
    static u32 sm_gen, sm_vf;
    if (sm_gen != g_fx.gen || sm_vf != g_vf_id) {
        nat_mat(g_sm);
        sm_gen = g_fx.gen;
        sm_vf = g_vf_id;
    }
    float m[2][3][4] __attribute__((aligned(16)));   /* por bandera: eje x, eje y, centro; ya en (X, Y, W) */
    u32 col[2];
    for (int k = 0; k < 2; k++) {
        float r = f[12 + !k];
        for (int j = 0; j < 3; j++) {
            m[k][0][j] = (g_sm[j] * f[4] + g_sm[4 + j] * f[5] + g_sm[8 + j] * f[6]) * r;
            m[k][1][j] = (g_sm[j] * f[8] + g_sm[4 + j] * f[9] + g_sm[8 + j] * f[10]) * r;
            m[k][2][j] = g_sm[j] * f[0] + g_sm[4 + j] * f[1] + g_sm[8 + j] * f[2] + g_sm[12 + j];
        }
        m[k][0][3] = m[k][1][3] = m[k][2][3] = 0;
        col[k] = fx_color(k ? c0 : c1, g_fx.mod);
    }
    Vtx *o = &g_batch[g_batch_n];
    unsigned char out[STAR_N];
#ifdef __psp__
    g_view_ok = 0;
    __asm__ volatile("lv.q C000, 0(%0)\n lv.q C010, 16(%0)\n lv.q C020, 32(%0)\n"
                     "lv.q C100, 48(%0)\n lv.q C110, 64(%0)\n lv.q C120, 80(%0)\n vone.s S602\n" : : "r"(m), "m"(m) : "memory");
#endif
    for (u32 i = 0; i < t->nu; i++, o++) {
        const float *e = t->e[i];
        const u32 k = t->fl[i];
#ifdef __psp__
        if (k) __asm__ volatile("lv.s S600, 0(%1)\n lv.s S601, 4(%1)\n vtfm3.t C610, E100, C600\n"
                                "sv.s S610, 12(%0)\n sv.s S611, 16(%0)\n sv.s S612, 20(%0)\n" : : "r"(o), "r"(e) : "memory");
        else __asm__ volatile("lv.s S600, 0(%1)\n lv.s S601, 4(%1)\n vtfm3.t C610, E000, C600\n"
                              "sv.s S610, 12(%0)\n sv.s S611, 16(%0)\n sv.s S612, 20(%0)\n" : : "r"(o), "r"(e) : "memory");
#else
        o->x = m[k][0][0] * e[0] + m[k][1][0] * e[1] + m[k][2][0];
        o->y = m[k][0][1] * e[0] + m[k][1][1] * e[1] + m[k][2][1];
        o->z = m[k][0][2] * e[0] + m[k][1][2] * e[1] + m[k][2][2];
#endif
        ((u32 *)o)[0] = ((u32 *)o)[1] = 0;   /* sin textura */
        o->color = col[k];
        if (cross) {
            float p[3], r = f[12 + !k];
            for (int j = 0; j < 3; j++) p[j] = f[j] + (f[4 + j] * e[0] + f[8 + j] * e[1]) * r;
            out[i] = nat_c_out(p);
        }
    }
    unsigned short *ix = &g_idx[g_idx_n];
    const unsigned char *q = t->ix, *qe = q + t->ni;
    const u32 b = g_batch_n;
    for (; q < qe; q += 3) {
        if (cross && (out[q[0]] | out[q[1]] | out[q[2]])) continue;
        ix[0] = b + q[0]; ix[1] = b + q[1]; ix[2] = b + q[2];
        ix += 3;
    }
    g_batch_n += t->nu;
    g_idx_n = ix - g_idx;
}

NAT_FN native_1b6(void) {
    if (g_def_n) vif_flush();
    const u32 *d = &psp_vu1_data[(top & 0x3FF) * 4], *c = d + 16, *e = d + 20;
    if ((top & 0x3FF) + 7 + (d[24] & 0x7FFF) > 0x400)
        return;
    native_star((const float *)d, (c[0] & 0xFF) | (c[1] & 0xFF) << 8 | (c[2] & 0xFF) << 16 | c[3] << 24,
                (e[0] & 0xFF) | (e[1] & 0xFF) << 8 | (e[2] & 0xFF) << 16 | e[3] << 24, d + 24, 0);
}

/* 0x4f9 y 0x498: cuadrados con textura que miran a la pantalla (luces lejanas; humo y chispas). Tag y, por cada uno,
 * posición, (giro x, giro y, -, tamaño) y color en flotantes. 0x4f9 da el tamaño en píxeles; 0x498, en unidades de la
 * escena. Se descartan enteros si una esquina se va a más de 2000 píxeles del centro o si W < 0.01.
 * Llegan todos los de la pista en cada cuadro: el que no toca la pantalla se deja apenas se conoce su centro. */
NAT_FN native_quads(int persp) {
    u32 a;
    if (g_def_n) vif_flush();
    nat_begin(&a);
    const u32 *tag = nat_tag(a);
    u32 n = tag[0] & 0x7FFF;
    if (!n || a + 1 + n * 3 > 0x400) return;
    nat_prim(tag);
    static GsFx fx;
    if (!psp_fx_begin(&fx, n * 4, n * 6, n * 4)) return;
    const float *k = (const float *)&psp_vu1_data[120 * 4], asp = k[0], *f = (const float *)(tag + 4);
    Vtx *o = &g_batch[g_batch_n];
    unsigned short *ix = &g_idx[g_idx_n];
    u32 b = g_batch_n;
#ifdef __psp__
    g_view_ok = 0;
    __asm__ volatile("lv.q C000, 16(%0)\n lv.q C010, 32(%0)\n lv.q C020, 48(%0)\n lv.q C030, 64(%0)\n" : : "r"(vf) : "memory");
#endif
    for (; n--; f += 12) {
        float c[4] __attribute__((aligned(16)));
#ifdef __psp__
        __asm__ volatile("lv.q C600, 0(%1)\n vhtfm4.q C610, E000, C600\n sv.q C610, 0(%0)\n" : : "r"(c), "r"(f), "m"(c) : "memory");
#else
        nat_m(&vf[1], f, c);
#endif
        if (!(c[3] >= 0.01f)) continue;
        float q = 1.0f / c[3], x = c[0] * q, y = c[1] * q, z = f[7];
        if (persp) z *= k[2] * q;
        float ax = f[4] * z, ay = f[5] * z * asp, bx = -f[5] * z, by = f[4] * z * asp;
        float hx = fabsf(ax) + fabsf(bx), hy = fabsf(ay) + fabsf(by);
        if (fabsf(x - 2048.0f) + hx > 2000.0f || fabsf(y - 2048.0f) + hy > 2000.0f) continue;
        x = x * fx.ax + fx.bx; y = y * fx.ay + fx.by;
        hx *= fx.ax; hy *= fx.ay;
#ifdef __psp__
        if (x + hx < 0 || x - hx > 2 * SCR_HW || y + hy < 0 || y - hy > 2 * SCR_HH) continue;
#endif
        ax *= fx.ax; bx *= fx.ax; ay *= fx.ay; by *= fx.ay;
        z = c[2] * q * fx.zk;
        if (z > 65535.0f) z = 65535.0f;
        u32 col = fx_color(((int)f[8] & 0xFF) | ((int)f[9] & 0xFF) << 8 | ((int)f[10] & 0xFF) << 16 | (u32)(int)f[11] << 24, fx.mod);
        o[0] = (Vtx){ fx.us, fx.vs, col, x + ax + bx, y + ay + by, z };
        o[1] = (Vtx){ fx.us, 0, col, x - ax + bx, y - ay + by, z };
        o[2] = (Vtx){ 0, fx.vs, col, x + ax - bx, y + ay - by, z };
        o[3] = (Vtx){ 0, 0, col, x - ax - bx, y - ay - by, z };
        ix[0] = b; ix[1] = b + 1; ix[2] = b + 2; ix[3] = b + 1; ix[4] = b + 2; ix[5] = b + 3;
        o += 4; ix += 6; b += 4;
    }
    g_batch_n = b;
    g_idx_n = ix - g_idx;
}

/* Z = a + b / W de la matriz de vf1..vf4 en g_na y g_nb. 0: no se puede; 2: W es constante.
 * Con perspectiva, la fila z de la matriz es a * (fila w) más b en el término fijo. Si no, va el microcódigo. */
static int nat_setup_(void);
static int nat_setup(void) {   /* casi todos los bloques de la pista comparten matriz: se recuerda la última */
    extern int g_rt;
    static u32 key;
    static int last, rt;
    if (key != g_vf_id || rt != g_rt) {
        key = g_vf_id;
        rt = g_rt;
        last = nat_setup_();
    }
    return last;
}
static int nat_setup_(void) {
    float zw = 0, ww = 0, e = 0, zz = 0;
    for (int i = 1; i < 4; i++) { zw += vf[i].f[2] * vf[i].f[3]; ww += vf[i].f[3] * vf[i].f[3]; }
    if (!(ww > 0)) {   /* sin perspectiva (mapa de la pista): solo lo dibuja geo.inc */
        g_na = g_nb = 0;
        return vf[4].f[3] > 0 ? 2 : 0;
    }
    g_na = zw / ww;
    g_nb = vf[4].f[2] - g_na * vf[4].f[3];
    for (int i = 1; i < 4; i++) {
        float d = vf[i].f[2] - g_na * vf[i].f[3];
        e += d * d;
        zz += vf[i].f[2] * vf[i].f[2];
    }
    extern int g_rt;
    if (g_rt)          /* silueta de la sombra: sin prueba de Z, da igual su valor */
        g_na = g_nb = 0;
    else if (e > zz * 1e-6f) {
        return 0;
    }
    return 1;
}

/* 0x545: estelas. Cintas que miran a la pantalla: cuántas y, por cada una, tag y n puntos (posición y medio ancho en w,
 * color en flotantes). En cada punto la cinta se abre a los lados de la bisectriz entre el tramo que llega y el que sale.
 * Un punto con W < 0.01 o a más de 2000 píxeles del centro anula los triángulos que lo tocan (el microcódigo solo anula
 * los que terminan en él).
 * Q llega a tiempo solo por las esperas entre instrucciones (data_stall en vu1.c); sin contarlas salía un rayo. */
NAT_FN native_trail(void) {
    if (g_def_n) vif_flush();
    u32 a = top & 0x3FF;
    const u32 *h = &psp_vu1_data[a * 4];
    const float *lim = (const float *)&psp_vu1_data[119 * 4], *k = (const float *)&psp_vu1_data[120 * 4];
    u32 nb = h[0] & 0xFFFF;
    for (a += 1 + (h[1] & 0xFFFF); nb && nb < 0x8000; nb--) {
        if (a >= 0x400) return;
        const u32 *tag = &psp_vu1_data[a * 4];
        const u32 n = tag[0] & 0x7FFF;
        if (a + 1 + n * 2 > 0x400) return;
        a += 1 + n * 2;
        if (n < 2) continue;
        nat_prim(tag);
        static GsFx fx;
        if (!psp_fx_begin(&fx, n * 2, n * 6, n * 2)) continue;
        const float *f = (const float *)(tag + 4);
        Vtx *o = &g_batch[g_batch_n];
        unsigned short *ix = &g_idx[g_idx_n];
        u32 b = g_batch_n;
        float c[2][4], s[2][3];        /* este punto y el que sigue, en el recorte y en la pantalla */
        float dx = 0, dy = 0, ex, ey;  /* tramo que llega y tramo que sale */
        int was_out = 1;
        for (u32 i = 0; i < 2; i++) {
            nat_m(&vf[1], f + i * 8, c[i]);
            float q = c[i][3] != 0 ? 1.0f / c[i][3] : 0;
            for (int j = 0; j < 3; j++) s[i][j] = c[i][j] * q;
        }
        for (u32 i = 0; i < n; i++, f += 8, o += 2, b += 2) {
            if (i + 1 < n && (i == 0 || c[1][3] > 0)) {
                ex = s[1][0] - s[0][0]; ey = s[1][1] - s[0][1];
                float l = ex * ex + ey * ey;
                l = l > 0 ? 1.0f / sqrtf(l) : 0;
                ex *= l; ey *= l;
            } else ex = ey = 0;
            float x = dx + ex, y = dy + ey, l = x * x + y * y, w = c[0][3];
            l = l > 0 && w != 0 ? f[3] / w * k[2] / sqrtf(l) : 0;
            float px = -y * l, py = x * l * k[1], cx = s[0][0] - lim[0], cy = s[0][1] - lim[1];
            int out = !(w >= 0.01f) || fabsf(cx) + fabsf(px) > lim[3] || fabsf(cy) + fabsf(py) > lim[3];
            float z = s[0][2] * fx.zk;
            if (z > 65535.0f) z = 65535.0f;
            u32 col = fx_color(((int)f[4] & 0xFF) | ((int)f[5] & 0xFF) << 8 | ((int)f[6] & 0xFF) << 16 | (u32)(int)f[7] << 24, fx.mod);
            x = s[0][0] * fx.ax + fx.bx; y = s[0][1] * fx.ay + fx.by;
            px *= fx.ax; py *= fx.ay;
            float u = i & 1 ? fx.us : 0;
            o[0] = (Vtx){ u, 0, col, x + px, y + py, z };
            o[1] = (Vtx){ u, fx.vs, col, x - px, y - py, z };
            if (!out && !was_out) {
                ix[0] = b - 2; ix[1] = b - 1; ix[2] = b; ix[3] = b - 1; ix[4] = b; ix[5] = b + 1;
                ix += 6;
            }
            was_out = out;
            dx = ex; dy = ey;
            memcpy(c[0], c[1], 16); memcpy(s[0], s[1], 12);
            if (i + 2 < n) {
                nat_m(&vf[1], f + 16, c[1]);
                float q = c[1][3] != 0 ? 1.0f / c[1][3] : 0;
                for (int j = 0; j < 3; j++) s[1][j] = c[1][j] * q;
            }
        }
        g_batch_n = b;
        g_idx_n = ix - g_idx;
    }
}

/* Entradas que solo cargan las matrices (direcciones 0 a 11) en vf1..vf12 y dejan listo el programa que sigue.
 * Son más de cien por cuadro. Las que pasan por la subrutina 0x6a traen además los
 * colores de las luces (12 a 15, en vf13..vf16) y su escala (122, en vf21). Devuelve 0 si pc es otra cosa. */
static int nat_consts(u32 pc) {
    u32 next, r = 0, v = 0, lit = 0;
    switch (pc) {
    case 0x07c: lit = 1; next = 0x080; break;
    case 0x0b4: lit = 1; next = 0x0b8; break;
    case 0x100: lit = 1; next = 0x108; r = 8; break;
    case 0x104: lit = 1; next = 0x108; r = 8; v = 1; break;
    case 0x15f: lit = 1; next = 0x167; r = 9; break;
    case 0x163: lit = 1; next = 0x167; r = 9; v = 1; break;
    case 0x1b2: next = 0x1b6; break;
    case 0x247: next = 0x24b; break;
    case 0x281: next = 0x285; break;
    case 0x2bf: next = 0x2c3; break;
    case 0x3ca: lit = 1; next = 0x3ce; break;
    case 0x402: next = 0x406; break;
    case 0x445: next = 0x449; break;
    case 0x494: next = 0x498; break;
    case 0x4f5: next = 0x4f9; break;
    case 0x541: next = 0x545; break;
    default: return 0;
    }
    if (g_def_n && ((g_dbm[0] & (lit ? 0xFFFF : 0xFFF)) || (lit && (g_dbm[122 >> 5] >> (122 & 31) & 1)))) vif_flush();
    u32 m = psp_vu1_low & (lit ? 0x1FFFF : 0xFFF);
    if (m) {   /* solo lo que se escribió */
        psp_vu1_low &= ~m;
        g_vf_id++;
        for (u32 i = 0; i < 16; i++)
            if (m >> i & 1) vf[1 + i] = ((const V4 *)psp_vu1_data)[i];
        if (m >> 16) vf[21] = ((const V4 *)psp_vu1_data)[122];
    }
    if (r) vi[r] = v;
    tpc = next;
    return 1;
}

/* 1 si pc tiene versión en C y ya corrió. */
static int vu1_native_run(u32 pc) {
    switch (pc) {
    case 0x4f9: native_quads(0); return 1;
    case 0x498: native_quads(1); return 1;
    case 0x545: native_trail(); return 1;
    case 0x2c3: case 0x3ce: case 0x449: case 0x285: case 0x406: case 0x080: case 0x0b8: case 0x108: case 0x167: case 0x1b6: break;
    default: return 0;
    }
    if (nat_setup() != 1)
        return 0;
    switch (pc) {
    case 0x2c3: case 0x3ce: native_2c3(0); return 1;
    case 0x449: native_2c3(1); return 1;
    case 0x285: native_285(0); return 1;
    case 0x406: native_285(1); return 1;
    case 0x080: native_080(0); return 1;
    case 0x0b8: native_080(1); return 1;
    case 0x108: native_108(); return 1;
    case 0x167: native_167(); return 1;
    default: native_1b6(); return 1;
    }
}
