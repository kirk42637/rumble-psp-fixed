/* Mallas estáticas dibujadas por el GE. vu1.c lo incluye después de vu1_native.inc.
 *
 * La pista, el paisaje y los autos llegan cada cuadro como bloques REF de la cadena DMA: paquetes VIF (estado del GS,
 * vértices en varios UNPACK y un MSCNT por lote) que están en los recursos del juego y no cambian. Cuando un bloque se
 * vio igual en varios cuadros, se convierte una sola vez y EN SU MISMO LUGAR al formato de vértice de la PSP: así no
 * gasta memoria y, si el juego carga otra cosa encima, la marca desaparece y el bloque vuelve a ser un paquete normal.
 * Desde ahí no se recorren sus códigos VIF ni se tocan sus vértices: por grupo de lotes con el mismo estado se prueba una
 * caja contra la pantalla y se manda al GE un desplazamiento y una llamada a las órdenes PRIM, que ya están en el bloque.
 * Los lotes se miran uno a uno solo si el grupo cruza un borde. Los registros del GS que no cambian dentro del bloque se
 * quitan al convertir. Solo pasan por la CPU los lotes de 0x2c3 que cruzan el plano cercano o
 * se salen de la zona de 4096 píxeles donde el GE puede dibujar (los recorta como siempre).
 *
 * Bloque convertido (palabras): cabecera GH_*, órdenes y vértices de 20 bytes:
 *   u, v (s16) | color 8888 o normal s8 | x, y, z (float, relativos al centro del grupo).
 * La luz de 0x080 y 0x108 la calculan las luces del GE. */

#define GEO_MAGIC 0x314F4547u   /* como código VIF sería STCOL: el juego no lo usa */
enum { GK_COLOR, GK_LIT, GK_ENV, GK_POS };   /* qué lleva la segunda palabra del vértice y cómo se dibuja */
enum { GH_MAGIC, GH_SELF, GH_QWC, GH_FLAGS, GH_FRAME, GH_MASK, GH_ROW0, GH_ROW1, GH_ROW2, GH_ROW3, GH_UVS, GH_WORDS, GH_SUM, GH_N };
/* GH_FLAGS: bits 0-1 GK_*, bit 2 colores duplicados (MODULATE), bit 3 textura que se mueve (0x406, 0x449), bit 4 vértices sin centro (cielo), bits 8-15 cuántos MSCNT */
enum { GEO_END, GEO_GIF, GEO_BAT, GEO_UV, GEO_REG, GEO_GRP };   /* UV: 3 y lo que toma nat_scroll. GIF: 1 | qw << 4, datos. BAT: 2 | prims << 4 | vértices << 16 y lo de GB_* */
enum { GB_PRIM = 1, GB_C, GB_E = 5, GB_V = 8, GB_N };   /* BAT solo existe mientras se convierte; al escribir pasa a GRP */
/* REG: 4 | cuántos << 4 y por cada uno registro del GS y sus 64 bits. GRP: 5 | lotes << 4 | prims << 16, caja (centro, medio
 * tamaño), primer vértice (en palabras), vértices; con más de un lote, por cada uno su caja, prims << 16 | vértices y dónde
 * empiezan sus prims; al final las órdenes PRIM de todos y un RET. Así el GE las puede correr con un CALL. */
enum { GG_C = 1, GG_E = 4, GG_V = 7, GG_NV, GG_N, GS_NN = 6, GS_P, GS_N };
#define GEO_GROUP 12.0f   /* medio tamaño de un grupo: lejos del centro, los flotantes de 24 bits del GE pierden precisión */
#define GEO_SPLIT 12.0f   /* tamaño desde el que un lote se parte en cajas más chicas */
#define GEO_FAR 100.0f    /* medio tamaño desde el que un lote es del cielo */
#define GV 5   /* palabras por vértice; GK_POS (silueta) solo lleva x, y, z */
#define GV_OF(kind) ((kind) == GK_POS ? 3 : GV)

/* Lo que se usa de pspgu.h (sus tipos u32 chocan con los de vu1.c) */
#define GU_FRAGMENT_2X 21
#define GU_TEXTURE_16BIT 2
#define GU_COLOR_8888 (7 << 2)
#define GU_NORMAL_8BIT (1 << 5)
#define GU_VERTEX_32BITF (3 << 7)
#define GU_TRANSFORM_3D 0
void sceGuEnable(int state);
void sceGuDisable(int state);

int psp_geo_begin(GsFx *fx, float a, float b);   /* gs_psp.c */
void psp_geo_regs(const u32 *o, u32 n);
u32 psp_geo_sid(void);
extern int g_dirty;
void psp_geo_scale(float s[5]);
void psp_geo_ortho(void);
int psp_geo_mod(void);
int psp_geo_room(void);
int psp_geo_two(u32 af[2]);
void psp_geo_kick(void);
void psp_ge_use(const void *p, u32 bytes);   /* presenta.inc */
u32 psp_frame_count(void);
void sceKernelDcacheWritebackRange(const void *p, unsigned int size);
void sceKernelDcacheWritebackInvalidateRange(const void *p, unsigned int size);
extern int g_rt;

static struct { u32 vge, vcut, tcut, venv, blk, cut, bat, out, ge, two, begin, grp, sub; } g_gs;   /* por perfil: vértices al GE, recortados en CPU... */
static u32 g_geo_blocks, g_geo_kb, g_geo_bad;

/* ---- Lista de sceGu escrita directo (una llamada por orden costaría más que la orden) ---- */
typedef struct { u32 *start, *current; int parent; } GuList;
extern GuList *gu_list;
#define GE(cmd, arg) (*w++ = (u32)(cmd) << 24 | ((u32)(arg) & 0xFFFFFF))
static inline u32 f24(float f) {   /* los flotantes del GE tienen 24 bits: se redondea, no se corta */
    union { float f; u32 u; } c = { f };
    return (c.u + 0x80) >> 8;
}
/* n palabras de la lista para vértices; el GE las salta. Se llenan antes del próximo aviso al GE. */
static u32 *geo_mem(u32 n) {
    u32 *w = gu_list->current, *d = w + 2, a = (u32)(d + n) & 0x0FFFFFFF;
    GE(0x10, a >> 8 & 0xF0000); GE(0x08, a);
    gu_list->current = d + n;
    return d;
}
static inline float f24r(float f) {
    union { float f; u32 u; } c = { f };
    c.u = (c.u + 0x80) & ~0xFFu;
    return c.f;
}

/* Deja el GE como lo esperan los lotes que transforma la CPU. */
static int g_geo_world, g_geo_lit, g_geo_uv;
static u32 g_geo_vt, g_geo_su, g_geo_sv;   /* tipo de vértice y escala de textura puestos (0: hay que ponerlos) */
static u32 g_lit_vf;            /* luces puestas: número de matrices */
static u32 g_geo_rot;      /* giro (número de g_v.id) que tiene puesto el GE; 0: ninguno */
void psp_geo_off(void) {
    u32 *w = gu_list->current;
    for (int m = 0; m < 2; m++) {
        if (m && !g_geo_world) break;
        GE(m ? 0x3A : 0x3C, 0);
        for (int i = 0; i < 12; i++) GE(m ? 0x3B : 0x3D, i % 4 == 0 ? f24(1.0f) : 0);
    }
    GE(0x48, f24(1.0f)); GE(0x49, f24(1.0f));
    if (g_geo_lit) GE(0x17, 0);
    if (g_geo_uv) { GE(0x4A, 0); GE(0x4B, 0); }
    gu_list->current = w;
    g_geo_world = g_geo_lit = g_geo_uv = 0;
    g_geo_rot = g_geo_vt = g_geo_su = 0;
}

/* ------------------------------------------------------------------------------------------ */
/* Conversión                                                                                   */
/* ------------------------------------------------------------------------------------------ */
typedef struct { float u, v; u32 a; float p[3]; } GTmp;
static struct {
    int on, fail, kind, mod;   /* fail: 1 nunca se podrá, 2 ahora no */
    u32 *op, nop, cop, runs;
    GTmp *v;
    u32 nv, cv, nv0;          /* nv0: donde empezó el MSCNT en curso */
    u32 prim;
    float uvmax, big;         /* big: el mayor medio tamaño de un lote */
    int solo;                 /* cada lote es su propio grupo */
    int uv;                   /* ya se guardó un GEO_UV: vale mientras no cambie */
    u32 uvw[4];
} g_rec;

static u32 geo_sum(const u32 *p, u32 n) {
    u32 h = 0x811C9DC5u;
    while (n--) h = (h ^ *p++) * 0x01000193u;
    return h;
}

static u32 *rec_ops(u32 n) {
    if (g_rec.nop + n + 1 > g_rec.cop) { g_rec.fail = 1; return 0; }
    u32 *o = g_rec.op + g_rec.nop;
    g_rec.nop += n;
    return o;
}

static void geo_rec_gif(const u32 *d, u32 qw) {
    u32 *o = rec_ops(1 + qw * 4);
    if (!o) return;
    o[0] = GEO_GIF | qw << 4;
    memcpy(o + 1, d, qw * 16);
    g_rec.prim = ~0u;
}

typedef struct { u32 v0, n; } GStrip;

/* Un grupo de tiras seguidas a una orden BAT. */
static void rec_group(const GTmp *t, const GStrip *s, int ns, int list, u32 prim) {
    float lo[3], hi[3], c[3];
    u32 nv = 0;
    for (int i = 0; i < ns; i++) {
        for (u32 k = 0; k < s[i].n; k++)
            for (int j = 0; j < 3; j++) {
                float x = t[s[i].v0 + k].p[j];
                if (!nv && !k) lo[j] = hi[j] = x;
                if (x < lo[j]) lo[j] = x;
                if (x > hi[j]) hi[j] = x;
            }
        nv += s[i].n;
    }
    u32 np = list ? 1 : ns, *o = rec_ops(GB_N + np);
    if (!o || g_rec.nv + nv > g_rec.cv) { g_rec.fail = 1; return; }
    o[0] = GEO_BAT | np << 4 | nv << 16;
    o[GB_PRIM] = prim;
    o[GB_V] = g_rec.nv;
    for (int j = 0; j < 3; j++) {
        c[j] = floorf((lo[j] + hi[j]) * 32.0f + 0.5f) / 64.0f;
        float e = hi[j] - c[j], e2 = c[j] - lo[j];
        ((float *)o)[GB_C + j] = c[j];
        ((float *)o)[GB_E + j] = e = (e > e2 ? e : e2) * 1.0001f;
        if (e > g_rec.big) g_rec.big = e;
    }
    if (list) o[GB_N] = 0x04000000u | 3 << 16 | nv;
    for (int i = 0; i < ns; i++) {
        if (!list) o[GB_N + i] = 0x04000000u | 4 << 16 | s[i].n;
        for (u32 k = 0; k < s[i].n; k++) {
            GTmp *g = &g_rec.v[g_rec.nv++];
            *g = t[s[i].v0 + k];
            if (fabsf(g->u) > g_rec.uvmax) g_rec.uvmax = fabsf(g->u);
            if (fabsf(g->v) > g_rec.uvmax) g_rec.uvmax = fabsf(g->v);
        }
    }
}

static float strip_ext(const GTmp *t, const GStrip *s, float *lo, float *hi, int first) {
    float m = 0;
    for (u32 k = 0; k < s->n; k++)
        for (int j = 0; j < 3; j++) {
            float x = t[s->v0 + k].p[j];
            if (first && !k) lo[j] = hi[j] = x;
            if (x < lo[j]) lo[j] = x;
            if (x > hi[j]) hi[j] = x;
        }
    for (int j = 0; j < 3; j++) if (hi[j] - lo[j] > m) m = hi[j] - lo[j];
    return m;
}

static inline int geo_scroll(u32 pc) { return pc == 0x406 || pc == 0x449; }
static inline int geo_kind(u32 pc) {
    return pc == 0x2c3 || pc == 0x285 || pc == 0x3ce || geo_scroll(pc) ? GK_COLOR : pc == 0x24b ? GK_POS : pc == 0x080 || pc == 0x0b8 || pc == 0x108 ? GK_LIT : pc == 0x167 ? GK_ENV : -1;
}

/* Antes de que corra un MSCNT del bloque que se convierte: se guardan sus lotes. */
static void geo_rec_run(u32 pc) {
    const int kind = geo_kind(pc), lit = kind == GK_LIT || kind == GK_ENV, pos = kind == GK_POS, nblk = pos ? 1 : kind == GK_ENV ? 2 : 3;
    if (kind < 0 || (g_rec.runs && kind != g_rec.kind)) { g_rec.fail = 1; return; }
    g_rec.kind = kind;
    g_rec.solo |= kind == GK_ENV || pc == 0x108;
    g_rec.runs++;
    g_rec.nv0 = g_rec.nv;
    const u32 *d = psp_vu1_data;
    u32 t = top & 0x3FF;
    if (g_def_n && dbm_hit(t, 1)) vif_flush();
    u32 nb = d[t * 4] & 0xFFFF, ns = d[t * 4 + 1] & 0xFFFF, a = t + 1 + ns;
    if (a > 0x400) { g_rec.fail = 1; return; }
    if (g_def_n && ns && dbm_hit(t + 1, ns)) vif_flush();
    if (ns) geo_rec_gif(&d[(t + 1) * 4], ns);
    int list = g_nat_list, nst = 0;
    u32 acc = 0, prim = ~0u;   /* la silueta trae lotes de pocos vértices: se juntan */
    for (nb = nb ? nb : 1; nb-- && !g_rec.fail;) {
        static GTmp v[680];
        static GStrip st[340];
        if (geo_scroll(pc)) {
            const u32 *q = nat_tag(a++);
            if (!g_rec.uv || memcmp(g_rec.uvw, q, 16)) {
                u32 *o = rec_ops(5);
                if (!o) return;
                o[0] = GEO_UV;
                memcpy(o + 1, q, 16);
                memcpy(g_rec.uvw, q, 16);
                g_rec.uv = 1;
            }
        }
        const u32 *tag = nat_tag(a);
        u32 n = tag[0] & 0x7FFF, at = a, i = 0;
        if (!acc) prim = ~0u;
        if (tag[1] & (1u << 14)) {
            u32 pr = (tag[1] >> 15) & 0x7FF;
            list = (pr & 7) == 3;
            pr = (pr & ~7u) | 3;
            if (pr != g_rec.prim) prim = g_rec.prim = pr;
        }
        a += 1 + n * nblk;
        if (n < 3 || n > 340 || a > 0x400) { if (prim != ~0u) g_rec.fail = 1; continue; }
        const NSeg *s = g_seg, *se = s + nat_segs(at + 1, n, nblk, !lit && !pos);
        u32 closes[340 / 32 + 1];
        memset(closes, 0, sizeof closes);
        for (; s < se; s++)
            for (u32 k = 0; k < s->n; k++, i++) {
                static const float zz[2];
                const float *p = kind == GK_LIT ? s->b + k * s->sb : s->a + k * s->sa;
                const float *uv = kind == GK_LIT ? (const float *)s->c + k * s->sc : kind == GK_ENV || pos ? zz : s->b + k * s->sb;
                GTmp *o = &v[acc + i];
                u32 cl;
                memcpy(o->p, p, 12);
                o->u = uv[0]; o->v = uv[1];
                if (lit) {
                    const float *nr = kind == GK_ENV ? s->b + k * s->sb : s->a + k * s->sa;
                    o->a = 0;
                    for (int j = 0; j < 3; j++) {
                        int q = (int)floorf(nr[j] * 127.0f + 0.5f);
                        o->a |= (u32)((q > 127 ? 127 : q < -127 ? -127 : q) & 0xFF) << (j * 8);
                    }
                    cl = ((const u32 *)nr)[2] & 1;
                } else if (pos) {   /* silueta: solo posiciones, blanco */
                    cl = 1;
                } else {
                    o->a = s->c[k];
                    cl = o->a >> 16 & 1;
                }
                if (i >= 2 && cl && (!list || i % 3 == 2)) closes[i >> 5] |= 1u << (i & 31);
            }
        /* tiras: cada racha de vértices que cierran triángulo, con los dos de antes */
        for (i = 2; i < n; i++) {
            if (!(closes[i >> 5] >> (i & 31) & 1)) continue;
            u32 e = i + 1;
            if (!list) while (e < n && (closes[e >> 5] >> (e & 31) & 1)) e++;
            st[nst++] = (GStrip){ acc + i - 2, e - i + 2 };
            if (nst == 340) { g_rec.fail = 1; return; }
            i = e - 1;
        }
        if (pos && nb && acc + n <= 340 && nst < 170) {
            u32 t1 = nat_tag(a)[1], pr = (t1 >> 15) & 0x7FF;
            if (!(t1 & (1u << 14)) || (((pr & 7) == 3) == list && ((pr & ~7u) | 3) == g_rec.prim)) { acc += n; continue; }
        }
        acc = 0;
        /* grupos: se corta donde la caja crecería mucho, para que casi todo quede de un lado u otro de la pantalla */
        int g0 = 0;
        float lo[3], hi[3], ext = 0;
        u32 nv = 0;
        for (int k = 0; k <= nst && !g_rec.fail; k++) {
            float l2[3], h2[3], e2 = 0;
            if (k < nst) {
                memcpy(l2, lo, 12); memcpy(h2, hi, 12);
                e2 = strip_ext(v, &st[k], l2, h2, k == g0);
            }
            if (k > g0 && (k == nst || nv + st[k].n > 340 || (kind == GK_COLOR && e2 > GEO_SPLIT && e2 > ext * 1.3f))) {
                rec_group(v, &st[g0], k - g0, list, prim);
                prim = ~0u;
                g0 = k;
                nv = 0;
                if (k == nst) break;
                e2 = strip_ext(v, &st[k], l2, h2, 1);
            }
            if (k == nst) break;
            nv += st[k].n;
            ext = e2;
            memcpy(lo, l2, 12); memcpy(hi, h2, 12);
        }
        nst = 0;
        if (prim != ~0u && !g_rec.fail) {   /* lote sin triángulos: el PRIM igual queda puesto */
            u32 *o = rec_ops(GB_N);
            if (o) { memset(o, 0, GB_N * 4); o[0] = GEO_BAT; o[GB_PRIM] = prim; }
        }
    }
}

/* Después del MSCNT: ya se sabe si la textura duplica el color. */
static void geo_rec_after(u32 pc, int ok) {
    if (g_rec.fail) return;
    if (pc == 0x24b) return;   /* corre recompilado; no tiene color que convertir */
    if (!ok && !(pc == 0x285 && nat_setup() == 2)) { g_rec.fail = 2; return; }
    if (g_rec.nv == g_rec.nv0) return;
    int mod = psp_geo_mod();
    if (g_rec.mod >= 0 && g_rec.mod != mod) { g_rec.fail = 1; return; }
    g_rec.mod = mod;
    if (g_rec.kind == GK_COLOR)
        for (u32 i = g_rec.nv0; i < g_rec.nv; i++) g_rec.v[i].a = fx_color(g_rec.v[i].a, g_rec.mod);
}

/* Solo códigos que se pueden guardar: todo lo que sube es relativo a TOPS y lo consumen sus propios MSCNT. */
static int geo_scan(const u32 *p, u32 nw) {
    const u32 *e = p + nw;
    int runs = 0;
    while (p < e) {
        u32 c = *p++, cmd = c >> 24 & 0x7F, n = 0;
        if (cmd >= 0x60) {
            if (!(c & 0x8000)) return 0;
            n = unpack_words(c);
        } else switch (cmd) {
        case 0x00: case 0x10: case 0x11: case 0x13: break;
        case 0x01: if ((c & 0xFFFF) != 0x0101) return 0; break;
        case 0x17: runs++; break;
        case 0x20: n = 1; break;
        case 0x30: n = 4; break;
        case 0x50: n = (c & 0xFFFF) * 4; if (!n) return 0; break;
        default: return 0;
        }
        if (n > (u32)(e - p)) return 0;
        p += n;
    }
    return runs > 0 && runs < 256;
}

/* ---- De las órdenes anotadas a las del bloque ---- */
static struct { u32 *o, n, c; int fail; } g_out;
static u32 *out_ops(u32 n) {
    if (g_out.n + n + 1 > g_out.c) { g_out.fail = 1; return g_out.o; }
    u32 *o = g_out.o + g_out.n;
    g_out.n += n;
    return o;
}

/* Registros del GS del bloque: lo pendiente se escribe justo antes de dibujar, y solo si cambia respecto de lo que el mismo
 * bloque ya puso. */
static struct { u32 v[96][2], w[96][2]; } g_regs;
static int reg_plain(u32 r) {   /* los que solo guardan un valor */
    return r <= 0x09 ? r == 0 || r >= 6 : r == 0x14 || r == 0x15 || r == 0x1A || r == 0x1B || r == 0x34 || r == 0x35 || r == 0x3B ||
           r == 0x42 || r == 0x43 || r == 0x47 || r == 0x48 || r == 0x4E || r == 0x4F;
}
static unsigned char g_reg_has[96], g_reg_pend[96];
static void reg_set(u32 r, u32 lo, u32 hi) { g_regs.w[r][0] = lo; g_regs.w[r][1] = hi; g_reg_pend[r] = 1; }
static void regs_out(void) {
    u32 n = 0, at = g_out.n;
    static const unsigned char order[] = { 0x1A, 0x1B, 0x00, 0x3B, 0x42, 0x43, 0x47, 0x48, 0x4E, 0x4F, 0x14, 0x15, 0x06, 0x07, 0x08, 0x09, 0x34, 0x35 };
    for (u32 i = 0; i < sizeof order; i++) {
        u32 r = order[i];
        if (!g_reg_pend[r]) continue;
        g_reg_pend[r] = 0;
        if (g_reg_has[r] && g_regs.v[r][0] == g_regs.w[r][0] && g_regs.v[r][1] == g_regs.w[r][1]) continue;
        g_reg_has[r] = 1;
        g_regs.v[r][0] = g_regs.w[r][0]; g_regs.v[r][1] = g_regs.w[r][1];
        if (!n++) out_ops(1);
        u32 *o = out_ops(3);
        o[0] = r; o[1] = g_regs.v[r][0]; o[2] = g_regs.v[r][1];
    }
    if (n && !g_out.fail) g_out.o[at] = GEO_REG | n << 4;
}
/* Paquete GIF: si son todos registros simples quedan pendientes; si no, va entero y se olvida lo sabido. */
static void gif_out(const u32 *d, u32 qw) {
    int ok = 1;
    for (int pass = 0; pass < 2; pass++)
        for (const u32 *p = d, *e = d + qw * 4; p < e && ok;) {
            u32 n = p[0] & 0x7FFF;
            if ((p[1] & 0xFC004000u) != 0x10000000u || (p[2] & 0xF) != 0xE || n > (u32)(e - p) / 4 - 1) { ok = 0; break; }
            for (p += 4; n--; p += 4) {
                u32 r = p[2] & 0xFF;
                if (r == 0x3F) continue;   /* TEXFLUSH: aquí no hace nada */
                if (!reg_plain(r)) { ok = 0; break; }
                if (pass) reg_set(r, p[0], p[1]);
            }
        }
    if (ok) return;
    regs_out();
    u32 *o = out_ops(1 + qw * 4);
    if (g_out.fail) return;
    o[0] = GEO_GIF | qw << 4;
    memcpy(o + 1, d, qw * 16);
    memset(g_reg_has, 0, sizeof g_reg_has);
}

static float box_add(float *lo, float *hi, const u32 *o) {   /* la caja crece con el lote; devuelve su lado mayor */
    float m = 0;
    for (int j = 0; j < 3; j++) {
        float c = ((const float *)o)[GB_C + j], e = ((const float *)o)[GB_E + j];
        if (c - e < lo[j]) lo[j] = c - e;
        if (c + e > hi[j]) hi[j] = c + e;
        if (hi[j] - lo[j] > m) m = hi[j] - lo[j];
    }
    return m;
}

/* El cielo son capas de pocos grupos enormes, una encima de otra. Con un desplazamiento por grupo, el redondeo del GE movía
 * 1/16 de píxel sus bordes comunes y por ahí se veían puntos de la capa de atrás. Sus vértices no llevan centro: todos los
 * grupos usan las mismas matrices y no quedan rendijas. */
static int geo_far(void) { return tpc == 0x2c3 && g_rec.kind == GK_COLOR && g_rec.big > GEO_FAR; }

/* Lotes seguidos (nb, desde o) con el mismo estado: un grupo. Los vértices quedan relativos a su centro (ver geo_far). */
static void group_out(const u32 *o, u32 nb) {
    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f }, c[3];
    const u32 *q = o;
    u32 np = 0, nv = 0;
    for (u32 i = 0; i < nb; i++, q += GB_N + (*q >> 4 & 0xFFF)) { box_add(lo, hi, q); np += *q >> 4 & 0xFFF; nv += *q >> 16; }
    const u32 hn = GG_N + (nb > 1 ? nb * GS_N : 0);
    u32 *g = out_ops(hn + np + 1);
    if (g_out.fail) return;
    g[0] = GEO_GRP | nb << 4 | np << 16;
    if (nb == 1) {
        memcpy(&g[GG_C], &o[GB_C], 12);
        memcpy(&g[GG_E], &o[GB_E], 12);
        memcpy(c, &o[GB_C], 12);
    } else
        for (int j = 0; j < 3; j++) {
            c[j] = floorf((lo[j] + hi[j]) * 32.0f + 0.5f) / 64.0f;
            float e = hi[j] - c[j], e2 = c[j] - lo[j];
            ((float *)g)[GG_C + j] = c[j];
            ((float *)g)[GG_E + j] = e > e2 ? e : e2;
        }
    if (geo_far()) c[0] = c[1] = c[2] = 0;
    g[GG_V] = o[GB_V];   /* geo_write lo pasa a palabras */
    g[GG_NV] = nv;
    u32 *p = g + hn, *s = g + GG_N;
    q = o;
    for (u32 i = 0; i < nb; i++) {
        u32 n = *q >> 4 & 0xFFF, m = *q >> 16;
        if (nb > 1) {
            memcpy(s, &q[GB_C], 12);
            memcpy(s + 3, &q[GB_E], 12);
            s[GS_NN] = n << 16 | m;
            s[GS_P] = p - g;
            s += GS_N;
        }
        memcpy(p, &q[GB_N], n * 4);
        p += n;
        for (GTmp *v = &g_rec.v[q[GB_V]]; m--; v++)
            for (int j = 0; j < 3; j++) v->p[j] -= c[j];
        q += GB_N + n;
    }
    *p = 0x0B000000u;   /* RET */
}

static int geo_ops(void) {
    memset(g_reg_has, 0, sizeof g_reg_has);
    memset(g_reg_pend, 0, sizeof g_reg_pend);
    g_out.n = g_out.fail = 0;
    const u32 *o = g_rec.op, *end = o + g_rec.nop;
    while (o < end && !g_out.fail) {
        u32 k = *o & 15;
        if (k == GEO_GIF) { gif_out(o + 1, *o >> 4); o += 1 + (*o >> 4) * 4; continue; }
        if (k == GEO_UV) {
            regs_out();
            memcpy(out_ops(5), o, 20);
            o += 5;
            continue;
        }
        if (o[GB_PRIM] != ~0u) reg_set(0x00, o[GB_PRIM], 0);
        u32 np = *o >> 4 & 0xFFF;
        if (!np) { o += GB_N; continue; }
        regs_out();
        float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
        const u32 *q = o + GB_N + np;
        u32 nb = 1;
        box_add(lo, hi, o);
        if (!g_rec.solo)   /* el brillo y el reflejo se calculan con el centro de cada lote */
            for (; q < end && (*q & 15) == GEO_BAT && (*q >> 4 & 0xFFF) && nb < 255; nb++) {
                if (q[GB_PRIM] != ~0u && q[GB_PRIM] != g_regs.v[0][0]) break;
                np += *q >> 4 & 0xFFF;
                if (np > 0x7FFF || box_add(lo, hi, q) > 2 * GEO_GROUP) break;
                q += GB_N + (*q >> 4 & 0xFFF);
            }
        group_out(o, nb);
        o = q;
    }
    regs_out();
    return !g_out.fail;
}

/* Escribe el bloque convertido encima del paquete. */
static int geo_write(u32 *b, u32 qwc) {
    const u32 gv = GV_OF(g_rec.kind);
    u32 words = 0;
    g_out.c = qwc * 4;
    g_out.o = malloc(g_out.c * 4);
    if (!g_out.o) return 0;
    if (!geo_ops() || (words = GH_N + g_out.n + 1 + g_rec.nv * gv) > qwc * 4) {
        free(g_out.o);
        return 0;
    }
    float s = 1.0f;
    while (g_rec.uvmax * (32768.0f / 32767.0f) > s && s < 4096) s *= 2;
    memset(b, 0, GH_N * 4);
    b[GH_MAGIC] = GEO_MAGIC;
    b[GH_SELF] = (u32)b;
    b[GH_QWC] = qwc;
    b[GH_FLAGS] = g_rec.kind | (g_rec.mod > 0) << 2 | g_rec.uv << 3 | geo_far() << 4 | g_rec.runs << 8;
    b[GH_MASK] = mask;
    memcpy(&b[GH_ROW0], row, 16);
    if (g_rec.kind == GK_ENV) s = 4.0f;
    ((float *)b)[GH_UVS] = s;
    b[GH_WORDS] = words;
    u32 v0 = GH_N + g_out.n + 1;
    for (u32 *o = g_out.o, *e = o + g_out.n; o < e;) {   /* índices de vértice a palabras dentro del bloque */
        u32 k = *o & 15, n = *o >> 4;
        if (k == GEO_GIF) { o += 1 + n * 4; continue; }
        if (k == GEO_REG) { o += 1 + n * 3; continue; }
        if (k == GEO_UV) { o += 5; continue; }
        n &= 0xFFF;
        o[GG_V] = v0 + o[GG_V] * gv;
        o += GG_N + (n > 1 ? n * GS_N : 0) + (*o >> 16) + 1;
    }
    memcpy(b + GH_N, g_out.o, g_out.n * 4);
    b[GH_N + g_out.n] = GEO_END;
    free(g_out.o);
    u32 *o = b + v0;
    float k = 32768.0f / s;
    for (u32 i = 0; i < g_rec.nv; i++, o += gv) {
        const GTmp *g = &g_rec.v[i];
        if (gv == 3) { memcpy(o, g->p, 12); continue; }
        int u = (int)floorf(g->u * k + 0.5f), v = (int)floorf(g->v * k + 0.5f);
        o[0] = (u & 0xFFFF) | (u32)v << 16;
        o[1] = g->a;
        memcpy(o + 2, g->p, 12);
    }
    b[GH_SUM] = geo_sum(b + GH_N, words - GH_N);
    sceKernelDcacheWritebackInvalidateRange(b, words * 4);
    g_geo_blocks++;
    g_geo_kb += words * 4;
    return 1;
}

/* Bloques vistos: uno se convierte cuando su contenido fue el mismo en varios cuadros. */
typedef struct { u32 addr, qwc, h, frame; short n, no; } GSeen;
#define SEEN 1024
static GSeen g_seen[SEEN];
static u32 g_conv_frame, g_conv_qw;
/* Al empezar la carrera, o cuando la cámara salta a otro lugar, llega de golpe una escena sin convertir y cada cuadro por el
 * camino largo cuesta 100 ms en la consola. Con tanto pendiente conviene hacerlo todo ya: un cuadro largo en vez de quince. */
#define BURST_QW 10000
static u32 g_new_frame, g_new_qw, g_burst;   /* quadwords sin convertir vistos en este cuadro; 1: en el anterior pasaron de BURST_QW */

static inline void new_seen(u32 f, u32 qwc) {
    if (f != g_new_frame) { g_burst = f == g_new_frame + 1 && g_new_qw > BURST_QW; g_new_frame = f; g_new_qw = 0; }
    g_new_qw += qwc;
}

/* Una escena entera nueva (la partida): reconocer las mallas toma dos cuadros, y dibujarlos por el camino largo
 * cuesta unos 150 ms cada uno en la consola. Esos dos no se dibujan: sigue en pantalla el anterior y el tercero sale ya convertido.
 * Con más de HIDE_QW sin ver y casi ninguna malla en el cuadro anterior, se deja de dibujar lo nuevo. */
#define HIDE_QW 5000
int psp_can_hide(void);   /* gs_psp.c */
int psp_geo_hide;         /* este cuadro no se muestra */
static u32 g_hide_first, g_hide_qw, g_hide_last, g_hide_blk, g_hide_prev;   /* blk: bloques convertidos dibujados */
void psp_geo_frame(void) {   /* al empezar cada cuadro */
    const u32 f = psp_frame_count();
    g_hide_qw = 0; g_hide_prev = g_hide_blk; g_hide_blk = 0;
    if (psp_geo_hide && f - g_hide_first >= 2) { psp_geo_hide = 0; g_hide_last = f; }
}
static void hide_count(u32 f, u32 qwc) {
    if (psp_geo_hide || (g_hide_qw += qwc) <= HIDE_QW || g_hide_prev > 7 || !psp_can_hide()) return;
    psp_geo_hide = 1;
    g_hide_first = f;
    static int said;
    if (said++ < 12) psp_log("geo: escena nueva en el cuadro %u: se prepara sin mostrarla", f + 1);
}

static u32 geo_sample(const u32 *p, u32 nw) {
    u32 h = geo_sum(p, 16), st = nw / 8 | 1;
    for (u32 i = 16; i < nw; i += st) h = (h ^ p[i]) * 0x01000193u;
    return (h ^ p[nw - 1]) * 0x01000193u;
}

static __attribute__((noinline)) void geo_draw(u32 *b);
static int geo_new(const u32 *p, u32 qwc);

/* Bloque REF de la cadena. 1: ya se dibujó. */
int psp_geo_feed(const u32 *p, u32 qwc) {
    if (p[0] == GEO_MAGIC) {
        static int said;
        if (p[GH_QWC] != qwc && said++ < 8)
            psp_log("geo: bloque %08x pedido con %u qw y tiene %u", (u32)p, qwc, p[GH_QWC]);
        geo_draw((u32 *)p);
        return 1;
    }
    return geo_new(p, qwc);
}
#ifdef VU1_REC
static int geo_convert(GSeen *s, const u32 *p, u32 qwc, u32 f, u32 nw);
#endif
/* Bloque todavía sin convertir. Aparte, para que no ocupe la caché de código junto al dibujo. */
static __attribute__((noinline)) int geo_new(const u32 *p, u32 qwc) {
#ifdef VU1_REC
    if (qwc < 12 || v_pending || !g_native || psp_gs_dumping || g_rec_ok != 1)
        return 0;
    if ((u32)p < 0x08800000u) return 0;
    GEO_T(T_FEED);
    u32 f = psp_frame_count(), nw = qwc * 4;
    GSeen *s = 0, *old = 0;
    for (u32 i = 0, k = ((u32)p >> 4) * 0x9E3779B1u >> 22; i < 4; i++, k++) {
        GSeen *q = &g_seen[k & (SEEN - 1)];
        if (q->addr == (u32)p) { s = q; break; }
        if (!old || q->frame < old->frame) old = q;
    }
    if (!s) {
        new_seen(f, qwc);
        *old = (GSeen){ (u32)p, qwc, geo_sample(p, nw), f, 1, 0 };
        hide_count(f, qwc);
        return psp_geo_hide;
    }
    if (s->frame == f) return psp_geo_hide;
    if (s->no > 0) { s->no--; s->frame = f; return psp_geo_hide; }   /* descartado: se vuelve a mirar mucho después */
    s->frame = f;
    new_seen(f, qwc);
    if (s->n < 4) {
        u32 h = geo_sample(p, nw);
        if (h != s->h || qwc != s->qwc) { s->h = h; s->qwc = qwc; s->n = 1; return psp_geo_hide; }
        if ((g_burst || psp_geo_hide) && s->n < 2) s->n = 2;   /* dos cuadros iguales por la muestra y un tercero entero */
        if (++s->n == 3 && !geo_scan(p, nw)) { s->no = 600; s->n = 0; return psp_geo_hide; }
        if (g_burst || psp_geo_hide) s->n = 4;
        if (s->n == 4) s->h = geo_sum(p, nw);
        return psp_geo_hide;
    }
    return geo_convert(s, p, qwc, f, nw);
#else
    return 0;
#endif
}
#ifdef VU1_REC
static __attribute__((noinline)) int geo_convert(GSeen *s, const u32 *p, u32 qwc, u32 f, u32 nw) {
    if (f != g_conv_frame) { g_conv_frame = f; g_conv_qw = 0; }
    if (g_conv_qw > (f == g_hide_last ? ~0u : g_burst ? 60000 : 6000)) return 0;   /* unos 3000 vértices por cuadro: sin tirones al empezar la carrera */
    if (s->qwc != qwc || geo_sum(p, nw) != s->h) { s->n = 0; s->h = 0; return 0; }
    g_conv_qw += qwc;
    memset(&g_rec, 0, sizeof g_rec);
    g_rec.cop = nw;
    g_rec.cv = nw / 3 + 1;
    g_rec.op = malloc(g_rec.cop * 4);
    g_rec.v = malloc(g_rec.cv * sizeof(GTmp));
    if (!g_rec.op || !g_rec.v) { free(g_rec.op); free(g_rec.v); s->no = 60; return 0; }
    g_rec.prim = ~0u;
    g_rec.mod = -1;
    g_rec.on = 1;
    vif_flush();
    psp_vif1_feed(p, nw);
    g_rec.on = 0;
    if (g_rec.fail || v_pending || g_def_n || !g_rec.nv || !geo_write((u32 *)p, qwc)) {
        s->no = g_rec.fail == 2 ? 30 : 600;
        s->n = 0;
        g_geo_bad++;
        if (g_rec.fail != 2) {
            static int said;
            if (said++ < 30)
                psp_log("geo: no se convierte %08x (%u qw, fallo %d, %u vértices, %u órdenes, prog %x)", (u32)p, qwc, g_rec.fail,
                        g_rec.nv, g_rec.nop, tpc);
        }
    } else {
        s->addr = 0;
    }
    free(g_rec.op);
    free(g_rec.v);
    return 1;
}
#endif

/* ------------------------------------------------------------------------------------------ */
/* Dibujo                                                                                       */
/* ------------------------------------------------------------------------------------------ */
/* Planos contra los que se prueba la caja de cada lote, en grupos de 4 y por columnas (x, y, z, 1), para la VFPU:
 * 0: los lados de la pantalla (W - X, W + X, W - Y, W + Y); 1: Z cercano, Z lejano, W y W del plano cercano del GE;
 * 2: la zona donde el GE todavía dibuja. pa: lo mismo en valor absoluto y sin término fijo, para el radio de la caja. */
static struct {
    float m[4][4];        /* malla -> (X, Y, W, 0) */
    float pl[3][4][4], pa[3][4][4];
    u32 id;               /* cambia con cada matriz nueva */
    int ok;
} g_v __attribute__((aligned(16)));

static inline float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

#define GUARD_X 8.0f    /* 2048 / 240, con margen */
#define GUARD_Y 14.0f
#define CUT_X 7.0f      /* geo_cut recorta aquí, ya dentro de la zona */
#define CUT_Y 12.0f
/* Los planos solo se rehacen con otra matriz (la pista comparte una sola) o con otra pantalla. */
static __attribute__((noinline)) void geo_view(int clip) {
    static u32 kv, ks;
    static int kc;
    const u32 sid = psp_geo_sid();
    if (g_v.ok && kv == g_vf_id && ks == sid && kc == clip)
        return;
    float s[5];
    psp_geo_scale(s);
    kv = g_vf_id; ks = sid; kc = clip;
    if (!++g_v.id) g_v.id = 1;
    g_v.ok = 1;
    g_view_ok = 0;
    float kx = s[0] / SCR_HW, ky = -s[2] / SCR_HH, ox = (s[1] - SCR_HW) / SCR_HW, oy = (SCR_HH - s[3]) / SCR_HH;
    float d = 65535.0f - s[4] * g_na;   /* Z = zk (a + b / W) = 65535 */
    float wnear = g_nb * s[4] > 0 && d > 0 ? g_nb * s[4] / d * 1.0002f : 0;
    if (wnear < 1e-4f) wnear = 1e-4f;
    for (int i = 0; i < 4; i++) {
        const float *f = vf[1 + i].f, *c = vf[5 + i].f;
        float x = f[0] * kx + f[3] * ox, y = f[1] * ky + f[3] * oy, z = f[3];
        if (i < 3) { x = f24r(x); y = f24r(y); z = f24r(z); }   /* la parte de rotación, igual a la que tendrá el GE */
        g_v.m[i][0] = x; g_v.m[i][1] = y; g_v.m[i][2] = z; g_v.m[i][3] = 0;
        float *p = g_v.pl[0][i];
        p[0] = z - x; p[1] = z + x; p[2] = z - y; p[3] = z + y;
        p = g_v.pl[1][i];
        p[0] = clip ? c[3] - c[2] : 0; p[1] = clip ? c[3] + c[2] : 0; p[2] = z; p[3] = z - (i == 3 ? wnear : 0);
        p = g_v.pl[2][i];
        p[0] = GUARD_X * z - x; p[1] = GUARD_X * z + x; p[2] = GUARD_Y * z - y; p[3] = GUARD_Y * z + y;
        for (int k = 0; k < 3; k++)
            for (int j = 0; j < 4; j++) g_v.pa[k][i][j] = i < 3 ? fabsf(g_v.pl[k][i][j]) : 0;
    }
}

static void geo_box_load(void) {
    __asm__ volatile("lv.q C000, 0(%0)\n lv.q C010, 16(%0)\n lv.q C020, 32(%0)\n lv.q C030, 48(%0)\n"
                     "lv.q C200, 64(%0)\n lv.q C210, 80(%0)\n lv.q C220, 96(%0)\n lv.q C230, 112(%0)\n"
                     "lv.q C400, 128(%0)\n lv.q C410, 144(%0)\n lv.q C420, 160(%0)\n lv.q C430, 176(%0)\n"
                     "lv.q C100, 0(%1)\n lv.q C110, 16(%1)\n lv.q C120, 32(%1)\n vzero.q C130\n"
                     "lv.q C300, 0(%2)\n lv.q C310, 16(%2)\n lv.q C320, 32(%2)\n vzero.q C330\n"
                     "lv.q C500, 0(%3)\n lv.q C510, 16(%3)\n lv.q C520, 32(%3)\n vzero.q C530\n vzero.q C730\n"
                     : : "r"(g_v.pl), "r"(g_v.pa[0]), "r"(g_v.pa[1]), "r"(g_v.pa[2]) : "memory");
    g_view_ok = 1;
}
/* Caja (centro c, medio tamaño e) contra la pantalla. 0: no se ve; 1: entera adentro; 2: cruza un borde, pero el GE puede con
 * ella; 3: hay que recortar. */
static inline int geo_box(const float *c, const float *e, int clip) {
    u32 a, b, g;
    __asm__ volatile("lv.s S600, 0(%1)\n lv.s S601, 4(%1)\n lv.s S602, 8(%1)\n"
                     "lv.s S610, 0(%2)\n lv.s S611, 4(%2)\n lv.s S612, 8(%2)\n"
                     "vhtfm4.q C620, E000, C600\n vhtfm4.q C630, E100, C610\n"
                     "vadd.q C720, C620, C630\n"
                     "vcmp.q LT, C720, C730\n"
                     "vhtfm4.q C700, E200, C600\n"
                     "mfvc %0, $131\n" : "=&r"(a) : "r"(c), "r"(e) : "memory");
    if (a & 15) return 0;
    __asm__ volatile("vhtfm4.q C710, E300, C610\n"
                     "vsub.q C620, C620, C630\n"
                     "vadd.q C720, C700, C710\n vsub.q C700, C700, C710\n"
                     "vcmp.q LT, C720, C730\n"
                     "vnop\n"
                     "mfvc %0, $131\n"
                     "vcmp.q LT, C700, C730\n"
                     "vnop\n"
                     "mfvc %1, $131\n"
                     "vcmp.q LT, C620, C730\n"
                     "vnop\n"
                     "mfvc %2, $131\n" : "=&r"(a), "=&r"(b), "=&r"(g));
    if (a & 7) return 0;
    if (!((b | g) & 15)) return 1;
    if (!clip) return 2;
    if (b & 11) return 3;
    __asm__ volatile("vhtfm4.q C620, E400, C600\n"
                     "vhtfm4.q C630, E500, C610\n"
                     "vsub.q C620, C620, C630\n"
                     "vcmp.q LT, C620, C730\n"
                     "vnop\n"
                     "mfvc %0, $131\n" : "=&r"(g));
    return g & 15 ? 3 : 2;
}

/* W constante: después de geo_view. La tercera fila pasa a ser la profundidad ya lista (-1 a 1) y la proyección es la identidad. */
static __attribute__((noinline)) void geo_view_ortho(const float *c) {   /* c: centro del primer lote */
    float s[5], iw = 1.0f / vf[4].f[3];
    psp_geo_scale(s);
    float zc = vf[1].f[2] * c[0] + vf[2].f[2] * c[1] + vf[3].f[2] * c[2] + vf[4].f[2];
    int flat = s[4] * zc * iw > 65000.0f;   /* pegada a la cámara (minimapa): todo queda en el tope, como en la CPU */
    for (int i = 0; i < 4; i++) {
        g_v.m[i][0] *= iw;
        g_v.m[i][1] *= iw;
        g_v.m[i][3] = 0;
        g_v.m[i][2] = flat ? (i == 3 ? -0.9998f : 0) : ((i == 3 ? 32767.0f : 0) - s[4] * 0.9999f * vf[1 + i].f[2] * iw) / 32768.0f;   /* un poco menos que 1: en el plano cercano justo, el GE recorta */
    }
}

/* Luces del GE para 0x080 y 0x108. R: giro con la cámara en +Z, que es donde el GE la supone para el brillo. */
static __attribute__((noinline)) void geo_lights(int spec, const float *c, float R[3][3]) {
    float col[4][4], len[3];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            float x = vf[13 + i].f[j] * vf[21].f[j];
            col[i][j] = x > 0 ? x : 0;
        }
    for (int i = 0; i < 3; i++) {
        float d[3] = { vf[9].f[i], vf[10].f[i], vf[11].f[i] };
        len[i] = sqrtf(dot3(d, d));
    }
    if (spec) {
        float *e = R[2], l;
        for (int j = 0; j < 3; j++) e[j] = vf[12].f[j] - c[j];
        l = dot3(e, e);
        l = l > 0 ? 1.0f / sqrtf(l) : 0;
        for (int j = 0; j < 3; j++) e[j] *= l;
        if (!l) e[2] = 1;
        float ax[3] = { 0, 0, 0 };
        ax[fabsf(e[0]) < 0.6f ? 0 : 1] = 1;
        float *u = R[0], *v = R[1];
        u[0] = ax[1] * e[2] - ax[2] * e[1]; u[1] = ax[2] * e[0] - ax[0] * e[2]; u[2] = ax[0] * e[1] - ax[1] * e[0];
        l = 1.0f / sqrtf(dot3(u, u));
        for (int j = 0; j < 3; j++) u[j] *= l;
        v[0] = e[1] * u[2] - e[2] * u[1]; v[1] = e[2] * u[0] - e[0] * u[2]; v[2] = e[0] * u[1] - e[1] * u[0];
    }
    u32 *w = gu_list->current;
    if (!g_geo_lit) {
        GE(0x17, 1); GE(0x1B, 0);
        GE(0x53, 0); GE(0x54, 0); GE(0x55, 0xFFFFFF); GE(0x56, 0xFFFFFF); GE(0x57, 0xFFFFFF); GE(0x58, 0xFF);
        GE(0x5B, f24(16.0f)); GE(0x5E, 0);
        g_geo_lit = 1;
    }
#define C8(x) ({ float y_ = (x); y_ >= 255.0f ? 255u : (u32)(int)y_; })
#define RGB(v, s) (C8((v)[0] * (s)) | C8((v)[1] * (s)) << 8 | C8((v)[2] * (s)) << 16)
    GE(0x5C, RGB(col[3], 1.0f));
    GE(0x5D, C8(col[3][3] * 2.0f));
    for (int i = 0; i < 3; i++) {
        int on = len[i] > 0 && col[i][0] + col[i][1] + col[i][2] > 0;   /* el juego suele usar una sola */
        GE(0x18 + i, on);
        if (!on) continue;
        float d[3] = { vf[9].f[i], vf[10].f[i], vf[11].f[i] }, n = 1.0f / len[i];
        for (int j = 0; j < 3; j++) d[j] *= n;
        GE(0x5F + i, spec ? 1 : 0);
        for (int j = 0; j < 3; j++) GE(0x63 + i * 3 + j, f24(spec ? dot3(R[j], d) : d[j]));
        GE(0x8F + i * 3, 0);
        GE(0x90 + i * 3, RGB(col[i], len[i]));
        float s = len[i] * len[i];
        GE(0x91 + i * 3, spec ? RGB(col[i], s * s * vf[12].f[3]) : 0);
    }
    gu_list->current = w;
}

/* Lote que cruza el plano cercano o se sale de la zona del GE. La mayoría de sus triángulos igual entra completa: esos van
 * al GE con los vértices del bloque, por tramos de cada tira (órdenes en g_run). Solo los que cruzan se recortan en la CPU,
 * en las coordenadas de la malla, y van detrás como abanicos: el GE los transforma con la misma matriz que a sus vecinos y
 * no quedan rendijas de un píxel en el borde que comparten. El que está entero del otro lado de un plano
 * se salta. Los lados se recortan en CUT_X y CUT_Y, no en el borde de la pantalla: de eso se encarga el GE. */
static u32 g_run[340 * 5 + 32];
#define FAN_V 512
static u32 g_fan_v[FAN_V * GV], g_fan_op[FAN_V / 3 + 1], g_fan_n, g_fan_ops;
static u32 *fan_out(u32 *w) {   /* lo recortado, a la lista del GE */
    if (!g_fan_ops) return w;
    u32 *d = geo_mem(g_fan_n * GV), va = (u32)d & 0x0FFFFFFF;
    for (u32 i = 0; i < g_fan_n * GV; i++) d[i] = g_fan_v[i];
    GE(0x10, va >> 8 & 0xF0000); GE(0x01, va);
    for (u32 i = 0; i < g_fan_ops; i++) *w++ = g_fan_op[i];
    g_fan_n = g_fan_ops = 0;
    return w;
}
static inline u32 fan_uv(float x) { return (u32)(int)(x < 0 ? x - 0.5f : x + 0.5f) & 0xFFFF; }
/* Un bit por plano que deja fuera al vértice (0-5), y por lado de la pantalla (6-9): con los tres del mismo lado no hay nada
 * que recortar. C300: CUT_X, CUT_Y. */
static inline u32 geo_code(const float *p) {
    u32 a, b, c, d;
    __asm__ volatile("lv.s S600, 0(%4)\n lv.s S601, 4(%4)\n lv.s S602, 8(%4)\n"
                     "vhtfm4.q C700, E400, C600\n"
                     "vmov.q C710, C700[w,w,w,w]\n"
                     "vmul.p C720, C700, C300\n"
                     "vcmp.t GT, C700, C710\n"
                     "vneg.t C630, C710\n"
                     "mfvc %0, $131\n"
                     "vcmp.t LT, C700, C630\n"
                     "vnop\n"
                     "mfvc %1, $131\n"
                     "vcmp.p GT, C720, C710\n"
                     "vnop\n"
                     "mfvc %2, $131\n"
                     "vcmp.p LT, C720, C630\n"
                     "vnop\n"
                     "mfvc %3, $131\n" : "=&r"(a), "=&r"(b), "=&r"(c), "=&r"(d) : "r"(p) : "memory");
    return (a & 7) | (b & 7) << 3 | (c & 3) << 6 | (d & 3) << 8;
}
/* vt: vértices del lote; pr, np: sus órdenes PRIM; c: el centro al que son relativos. */
static __attribute__((noinline)) u32 geo_cut(const u32 *vt, u32 nv, const u32 *pr, u32 np, const float *c) {
    static unsigned short code[340];
    static V4 cm[4] __attribute__((aligned(16)));
    for (int i = 0; i < 4; i++) {
        float *f = cm[i].f;
        if (i < 3) memcpy(f, &vf[5 + i], 16); else nat_m(&vf[5], c, f);
        f[0] *= 1.0f / CUT_X; f[1] *= 1.0f / CUT_Y;
    }
    g_view_ok = 0;
    nat_load_cut(cm);
    static const float ck[2] = { CUT_X, CUT_Y };
    __asm__ volatile("lv.s S300, 0(%0)\n lv.s S301, 4(%0)\n" : : "r"(ck), "m"(ck));
    u32 *w = g_run, va = (u32)vt & 0x0FFFFFFF, i = 0, at, ncut = 0;
#define RUN(v, prim, n) do { \
        u32 q_ = va + (v) * GV * 4; \
        if (at != (v)) { GE(0x10, q_ >> 8 & 0xF0000); GE(0x01, q_); } \
        *w++ = 0x04000000u | (prim) << 16 | (n); at = (v) + (n); } while (0)
    at = ~0u;
    for (u32 k = 0; k < np; k++) {
        const u32 n = pr[k] & 0xFFFF, prim = pr[k] >> 16 & 7, step = prim == 3 ? 3 : 1, v0 = i;
        u32 any = 0, all = ~0u;
        for (; i < v0 + n; i++) { u32 x = geo_code((const float *)&vt[i * GV + 2]); code[i] = x; any |= x; all &= x; }
        if (!(any & 63)) { RUN(v0, prim, n); continue; }
        if (all) continue;   /* toda del otro lado de un plano */
        u32 r0 = ~0u, r1 = 0;   /* tramo abierto: primer vértice y el que sigue al último */
        for (u32 l = v0; l + 2 < v0 + n; l += step) {
            u32 x = code[l], y = code[l + 1], z = code[l + 2];
            if (!((x | y | z) & 63)) {
                if (r0 == ~0u) r0 = l;
                r1 = l + 3;
                continue;
            }
            if (r0 != ~0u) { RUN(r0, prim, r1 - r0); r0 = ~0u; }
            if (x & y & z) continue;
            NVtx v[3];
            for (int a = 0; a < 3; a++) {
                const float *p = (const float *)(vt + (l + a) * GV + 2);
                memcpy(v[a].p, p, 12);
                nat_m(cm, p, v[a].c);
            }
            ncut++;
            for (int a = 0; a < 3; a++) {
                const u32 *q = vt + (l + a) * GV;
                v[a].s = (short)q[0]; v[a].t = (int)q[0] >> 16;
                v[a].rgba = q[1];
            }
            const NVtx *r;
            int m = nat_clip_poly(&v[0], &v[1], &v[2], (x | y | z) & 63, &r);
            if (m < 3) continue;
            if (g_fan_n + m > FAN_V || g_fan_ops >= FAN_V / 3) { w = fan_out(w); at = ~0u; }
            g_fan_op[g_fan_ops++] = 0x04000000u | 5 << 16 /* abanico */ | m;
            for (u32 *q = &g_fan_v[g_fan_n * GV]; m; m--, r++, q += GV, g_fan_n++) {
                q[0] = fan_uv(r->s) | fan_uv(r->t) << 16;
                q[1] = r->rgba;
                memcpy(&q[2], r->p, 12);
            }
        }
        if (r0 != ~0u) RUN(r0, prim, r1 - r0);
    }
#undef RUN
    w = fan_out(w);
    g_gs.vcut += nv;
    g_gs.tcut += ncut;
    g_gs.cut++;
    return w - g_run;
}

/* Reflejo (0x167): la CPU solo calcula u, v y los escribe en los mismos vértices. Con el bloque ya usado en este cuadro
 * el GE todavía los tiene que leer: esa vez van a una copia en la lista. */
static __attribute__((noinline)) u32 *geo_env(u32 *v, u32 nv, const float *c, int copy) {
    V4 eye __attribute__((aligned(16)));
    float k[4] __attribute__((aligned(16))) = { 0, 0, -0.5f, 128.0f / 127.0f };
    for (int j = 0; j < 3; j++) eye.f[j] = vf[16].f[j] - c[j];
    eye.f[3] = 0;
    nat_load(1, &eye);
    __asm__ volatile("lv.q C510, 0(%0)\n lv.q C330, 0(%1)\n" : : "r"(&vf[15]), "r"(k), "m"(k) : "memory");
    u32 *o = v;
    if (copy) {
        o = geo_mem(nv * GV);
        memcpy(o, v, nv * GV * 4);
    }
    u32 *r0 = o;
    for (u32 i = 0; i < nv; i++, v += GV, o += GV) {
        int z;
        o[0] = nat_v_env8((const float *)&v[2], &v[1], &z);
        if (z < 0) {   /* apunta hacia atrás: se da vuelta por el borde del círculo */
            float r[4] __attribute__((aligned(16)));
            __asm__ volatile("sv.q C710, 0(%0)\n" : : "r"(r) : "memory");
            float m = 0.25f - r[2] * r[2], q = m != 0 ? 1.0f / sqrtf(fabsf(m)) : 0;
            for (int j = 0; j < 2; j++) {
                float e = r[j] - vf[15].f[j];
                r[j] = vf[15].f[j] - e + e * q;
            }
            int x = (int)(r[0] * 8192.0f), y = (int)(r[1] * 8192.0f);
            x = x > 32767 ? 32767 : x < -32768 ? -32768 : x;
            y = y > 32767 ? 32767 : y < -32768 ? -32768 : y;
            o[0] = (x & 0xFFFF) | (u32)y << 16;
        }
    }
    if (!copy) sceKernelDcacheWritebackRange(r0, nv * GV * 4);
    g_gs.venv += nv;
    return r0;
}

static __attribute__((noinline)) void geo_moved(u32 *b) {   /* el juego movió el bloque: el GE lee memoria, no la caché */
    b[GH_SELF] = (u32)b;
    sceKernelDcacheWritebackInvalidateRange(b, b[GH_WORDS] * 4);
}

/* Estado del GE para los grupos que siguen; w: la lista. c: centro del primero (el brillo mira desde ahí). */
static __attribute__((noinline)) void geo_state(const u32 *b, u32 pc, const float *c, const float *off, int ortho) {
    const u32 fl = b[GH_FLAGS], kind = fl & 3;
    const int lit = kind == GK_LIT, spec = pc == 0x108;
    const float uvs = ((const float *)b)[GH_UVS];
    if (ortho) psp_geo_ortho();
    float R[3][3];
    if (lit) {
        if (spec || !g_geo_lit || g_lit_vf != g_vf_id) {
            geo_lights(spec, c, R);
            g_lit_vf = g_vf_id;
        }
    }
    u32 *w = gu_list->current;
    if (!lit && g_geo_lit) { GE(0x17, 0); g_geo_lit = 0; }
    const u32 vt = 0x12000000u | (kind == GK_POS ? 0 : (kind ? GU_NORMAL_8BIT : GU_COLOR_8888) | GU_TEXTURE_16BIT) | GU_VERTEX_32BITF | GU_TRANSFORM_3D;
    if (vt != g_geo_vt) *w++ = g_geo_vt = vt;
    const u32 su = 0x48000000u | f24(g_fx.us3 * uvs), sv = 0x49000000u | f24(g_fx.vs3 * uvs);
    if (su != g_geo_su || sv != g_geo_sv) { *w++ = g_geo_su = su; *w++ = g_geo_sv = sv; }
    if ((fl & 8) || g_geo_uv) {
        GE(0x4A, f24(off[0] * g_fx.us3)); GE(0x4B, f24(off[1] * g_fx.vs3));
        g_geo_uv = fl & 8;
    }
    if (kind == GK_ENV || kind == GK_POS) {   /* sin color por vértice, el GE usa el del material */
        u32 rgba = kind == GK_POS ? ~0u : fx_color((vf[14].u[0] & 0xFF) | (vf[14].u[1] & 0xFF) << 8 | (vf[14].u[2] & 0xFF) << 16 | vf[14].u[3] << 24, g_fx.mod);
        GE(0x53, 0); GE(0x55, rgba); GE(0x58, rgba >> 24);
    }
    if (spec || g_geo_rot != g_v.id) {
        GE(0x3C, 0);
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                GE(0x3D, f24(spec ? g_v.m[0][j] * R[i][0] + g_v.m[1][j] * R[i][1] + g_v.m[2][j] * R[i][2] : g_v.m[i][j]));
        g_geo_rot = spec ? 0 : g_v.id;
    }
    if (spec || g_geo_world) {
        GE(0x3A, 0);
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) GE(0x3B, f24(spec ? R[j][i] : i == j));
        g_geo_world = spec;
    }
    gu_list->current = w;
    if (((fl >> 2) & 1) != (u32)(g_fx.mod != 0) && !kind) {
        static int said;
        if (said++ < 8) psp_log("geo: bloque %08x con otro modo de color", (u32)b);
    }
}

/* Órdenes PRIM de un tramo de vértices; call: se corren en el bloque, que termina en RET. af: segunda pasada de la prueba de
 * alfa (AFAIL = FB_ONLY), con los píxeles que no la pasaron y sin escribir Z. */
static u32 *geo_prims(u32 *w, const u32 *vp, const u32 *p, u32 np, int call, const u32 *af) {
    const u32 va = (u32)vp & 0x0FFFFFFF;
    for (int pass = 0; ; pass++) {
        if (vp) { GE(0x10, va >> 8 & 0xF0000); GE(0x01, va); }
        if (call) { const u32 a = (u32)p & 0x0FFFFFFF; GE(0x10, a >> 8 & 0xF0000); GE(0x0A, a); }
        else { u32 k = 0; do *w++ = p[k]; while (++k < np); }
        if (pass || !af) break;
        *w++ = af[1]; GE(0xE7, 1);
    }
    if (af) { *w++ = af[0]; GE(0xE7, 0); }
    return w;
}

/* Bloque en curso. set: geo_state ya corrió con estas matrices; moved: el desplazamiento del grupo ya está puesto. */
static struct {
    u32 *b, pc, af[2];
    const float *c;
    const u32 *end;      /* donde termina la lista de PRIM del grupo (ahí hay un RET) */
    float za, off[2];
    int begun, set, moved, ortho, env, twice, two;
} g_d;

/* Prepara el GE para el grupo: estado si cambió y desplazamiento. 0: no se dibuja. */
static int geo_ready(void) {
    if (!g_d.begun) {
        GEO_T(T_BEGIN);
        g_gs.begin++;
        int r = psp_geo_begin(&g_fx, g_d.za, g_nb);
        if (!r) { GEO_T(T_DRAW); return 0; }
        if (r == 1 || !g_d.set) geo_state(g_d.b, g_d.pc, g_d.c, g_d.off, g_d.ortho);
        g_d.begun = 1;
        g_d.set = g_d.pc != 0x108;
        g_d.two = psp_geo_two(g_d.af);
        GEO_T(T_DRAW);
    }
    if (!g_d.moved) {
        const float *c = g_d.c;
        u32 *w = gu_list->current;
        GE(0x3C, 9);
        for (int j = 0; j < 3; j++) GE(0x3D, f24(g_v.m[0][j] * c[0] + g_v.m[1][j] * c[1] + g_v.m[2][j] * c[2] + g_v.m[3][j]));
        gu_list->current = w;
        g_d.moved = 1;
    }
    return 1;
}

/* nv vértices desde v con np órdenes PRIM; cut: hay que recortarlos. */
static void geo_emit(const u32 *v, u32 nv, const u32 *p, u32 np, int cut) {
    if (cut && !psp_geo_room()) g_d.begun = 0;   /* psp_geo_begin vacía la lista */
    if (!geo_ready()) return;
    if (g_d.env) {
        GEO_T(T_ENV);
        v = geo_env((u32 *)v, nv, g_d.c, g_d.twice);
        GEO_T(T_DRAW);
    }
    if (cut) {
        GEO_T(T_CUT);
        np = geo_cut(v, nv, p, np, g_d.c);
        GEO_T(T_DRAW);
        if (!np) return;   /* todo lo que se ve de este lote salió recortado */
        p = g_run; v = 0;
    }
    gu_list->current = geo_prims(gu_list->current, v, p, np, v && np > 4 && p + np == g_d.end, g_d.two ? g_d.af : 0);
    if (g_d.two) g_gs.two += nv;
    g_gs.vge += nv;
    g_gs.ge++;
}

/* Grupo que cruza un borde (o que va en dos pasadas): sus lotes de a uno; los vecinos que se ven salen juntos. */
static __attribute__((noinline)) void geo_split(const u32 *op, u32 nb, const u32 *vp, u32 gv, int how, int clip) {
    const u32 *v = 0, *p = 0;
    u32 nv = 0, np = 0;
    for (const u32 *s = &op[GG_N]; nb--; s += GS_N) {
        const u32 m = s[GS_NN] & 0xFFFF, n = s[GS_NN] >> 16;
        int h = how;
        if (h != 1) {
            if (!g_view_ok) geo_box_load();
            h = geo_box((const float *)s, (const float *)s + 3, clip);
        }
        g_gs.sub++;
        if (h && !geo_ready()) return;
        if (nv && (h == 0 || h == 3 || g_d.two)) { geo_emit(v, nv, p, np, 0); nv = np = 0; }
        if (h == 3) geo_emit(vp, m, op + s[GS_P], n, 1);
        else if (h) {
            if (!nv) { v = vp; p = op + s[GS_P]; }
            nv += m; np += n;
        } else g_gs.out++;
        vp += m * gv;
    }
    if (nv) geo_emit(v, nv, p, np, 0);
}

static __attribute__((noinline)) void geo_draw(u32 *b) {
    GEO_T(T_DRAW);
    if (b[GH_SELF] != (u32)b) geo_moved(b);
#ifdef GEO_CHECK   /* ¿alguien escribe en un bloque convertido? */
    if ((b[GH_FLAGS] & 3) != GK_ENV && geo_sum(b + GH_N, b[GH_WORDS] - GH_N) != b[GH_SUM]) {
        static int said;
        if (said++ < 40) psp_log("geo: bloque %08x cambiado después de convertirlo (cuadro %u)", (u32)b, psp_frame_count());
    }
#endif
    /* estado del VIF como lo dejaría el paquete */
    if (v_pending || g_def_n) { vif_flush(); v_pending = 0; }
    cl = wl = 1; mode = 0;
    mask = b[GH_MASK];
    row[0] = b[GH_ROW0]; row[1] = b[GH_ROW1]; row[2] = b[GH_ROW2]; row[3] = b[GH_ROW3];
    const u32 fl = b[GH_FLAGS], runs = fl >> 8 & 0xFF;
    if (runs) {   /* como tantos MSCNT: solo importan los dos últimos valores de TOPS */
        dbf ^= (runs - 1) & 1;
        if (runs > 1) tops = dbf ? base + ofst : base;
        top = tops; dbf ^= 1; tops = dbf ? base + ofst : base;
    }

    const u32 pc = tpc;
    const int kind = fl & 3, clip = pc == 0x2c3 || pc == 0x3ce || pc == 0x449;
    int ok = nat_setup(), ready = 0;
    const int ortho = ok == 2;
    if (kind != geo_kind(pc) || !ok || (ortho && pc != 0x285) || (int)(fl >> 3 & 1) != geo_scroll(pc)) {
        static int said;
        if (said++ < 20) psp_log("geo: bloque %08x con el programa %x (tipo %d, perspectiva %d)", (u32)b, pc, kind, ok);
        ok = 0;
    }
    psp_ge_use(b, b[GH_WORDS] * 4);
    g_gs.blk++; g_hide_blk++;
    static u32 frame;
    if (frame != psp_frame_count()) { frame = psp_frame_count(); g_view_ok = 0; }   /* la lógica del juego también usa la VFPU */
    g_d.b = b; g_d.pc = pc;
    g_d.za = g_na;
    g_d.off[0] = g_d.off[1] = 0;
    g_d.begun = g_d.set = 0;
    g_d.ortho = ortho;
    g_d.env = kind == GK_ENV;
    if (kind == GK_ENV) {   /* se dibuja encima de la malla ya pintada: 2 pasos más cerca de lo que ya pide, por el redondeo del GE */
        g_d.za += vf[13].f[3] + 2.0f * 256.0f;
        g_d.twice = b[GH_FRAME] == psp_frame_count() + 1;   /* otra copia del auto: el GE aún no leyó la primera */
        b[GH_FRAME] = psp_frame_count() + 1;
    }
    for (const u32 *o = b + GH_N;;) {
        const u32 k = *o & 15;
        if (k == GEO_GRP) {
            const u32 nb = *o >> 4 & 0xFFF, np = *o >> 16, *op = o, *pr = o + GG_N + (nb > 1 ? nb * GS_N : 0);
            o = pr + np + 1;
            if (!ok) continue;
            const float *c = (const float *)&op[GG_C];
            if (!ready) {
                geo_view(clip);
                if (ortho) geo_view_ortho(c);
                ready = 1;
            }
            g_gs.grp++; g_gs.bat += nb;
            int how = 1;
            if (!ortho) {
                if (!g_view_ok) geo_box_load();
                how = geo_box(c, (const float *)&op[GG_E], clip);
                if (!how) { g_gs.out += nb; continue; }
            }
            static const float zero[3];
            g_d.c = fl & 16 ? zero : c; g_d.moved = 0; g_d.end = pr + np;
            const u32 *vp = b + op[GG_V];
            if (nb == 1) geo_emit(vp, op[GG_NV], pr, np, how == 3);
            else if (how != 1 || (geo_ready() && g_d.two)) geo_split(op, nb, vp, GV_OF(kind), how, clip);
            else if (g_d.begun) geo_emit(vp, op[GG_NV], pr, np, 0);
        } else if (k == GEO_REG) {
            psp_geo_regs(o + 1, *o >> 4);
            o += 1 + (*o >> 4) * 3;
            if (g_dirty) g_d.begun = 0;
        } else if (k == GEO_END) {
            break;
        } else if (k == GEO_GIF) {
            psp_gif_run(o + 1, *o >> 4, 0);
            o += 1 + (*o >> 4) * 4;
            g_d.begun = g_d.set = ready = 0;
        } else {   /* GEO_UV */
            nat_scroll((const float *)o + 1, g_d.off);
            o += 5;
            g_d.begun = g_d.set = 0;
        }
    }
    if (ortho) g_v.ok = 0;   /* geo_view_ortho la cambió */
    g_loaded_gen = 0;
    if (ready && ok) psp_geo_kick();
    GEO_T(T_WALK);
}

void geo_log(void) {
    if (g_gs.blk | g_geo_blocks)
        psp_log("geo: por cuadro %u bloques, %u lotes en %u grupos (%u mirados de a uno, %u fuera, %u tramos al GE, %u recortados: %u vértices mirados y %u triángulos cortados), "
                "%u preparaciones, vértices %u al GE (%u con reflejo de la CPU, %u en dos pasadas) | %u bloques convertidos, %u KB dentro de los paquetes, %u descartados",
                g_gs.blk / 120, g_gs.bat / 120, g_gs.grp / 120, g_gs.sub / 120, g_gs.out / 120, g_gs.ge / 120, g_gs.cut / 120, g_gs.vcut / 120, g_gs.tcut / 120, g_gs.begin / 120, g_gs.vge / 120, g_gs.venv / 120, g_gs.two / 120,
                g_geo_blocks, g_geo_kb >> 10, g_geo_bad);
    memset(&g_gs, 0, sizeof g_gs);
}
