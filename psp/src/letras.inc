/* Letras del español que las fuentes del juego no traen (í ó ú ñ ¿ ¡ y mayúsculas; en la del marcador, también á y É). Se arman al
 * cargar cada fuente con sus propias letras: la tilde sale de comparar é con e o Á con A, el lugar de la virgulilla, de la
 * diéresis, y ¿ ¡ son ? ! giradas. Van en filas nuevas al final de la textura; las letras que ya estaban no cambian.
 *
 * Fuente: +0x0A cantidad de letras, +0x0C banderas (4: con borde), +0x14 registros de 11 bytes, +0x1C textura: 16 bytes con ancho
 * y alto en +4 y +6, y 4 bits por punto. Registro: código, ancho, alto, u, v, avance y corrimiento en x e y. */
typedef struct { int code, w, h, u, v, adv, x, y; } Glyph;
enum { CW = 56, CH = 72, OX = 12, OY = 20 };   /* lienzo y dónde queda la pluma */
typedef struct {
    const u8 *px;
    int w, n;
    const u8 *rec;
    u8 c[CH][CW];
} Font;

static int glyph(const Font *f, int code, Glyph *g) {
    for (int i = 0; i < f->n; i++) {
        const u8 *r = f->rec + i * 11;
        if ((r[0] | r[1] << 8) == code) {
            *g = (Glyph){ code, r[2], r[3], r[4] | r[5] << 8, r[6] | r[7] << 8, (signed char)r[8], (signed char)r[9], (signed char)r[10] };
            return 1;
        }
    }
    return 0;
}

static int texel(const Font *f, const Glyph *g, int x, int y) {
    int i = (g->v + y) * f->w + g->u + x;
    return f->px[i >> 1] >> (i & 1) * 4 & 15;
}

/* Suma al lienzo las filas [y0, y1) de una letra (alturas respecto a la pluma). */
static void stamp(Font *f, const Glyph *g, int y0, int y1, int dx, int dy) {
    for (int y = 0; y < g->h; y++)
        for (int x = 0; x < g->w; x++) {
            int cy = OY + g->y + y + dy, cx = OX + g->x + x + dx, v = texel(f, g, x, y);
            if (g->y + y >= y0 && g->y + y < y1 && cy >= 0 && cy < CH && cx >= 0 && cx < CW && v > f->c[cy][cx])
                f->c[cy][cx] = v;
        }
}

static int center2(const Glyph *g) { return 2 * g->x + g->w; }   /* el doble del centro */
static int half(int v) { return v >= 0 ? (v + 1) >> 1 : -((1 - v) >> 1); }

static void tilde(Font *f, float cx, float cy, float w, float band, int outline) {
    if (outline)
        band -= 2.4f;
    float r = band * 0.27f, a = band * 0.25f;
    if (r < 0.6f) r = 0.6f;
    for (int y = 0; y < CH; y++)
        for (int x = 0; x < CW; x++) {
            float d = 99.0f;
            for (int i = 0; i <= 24; i++) {   /* onda: sube, baja */
                float t = i / 12.0f - 1.0f, u = t < 0 ? t + 1.0f : t, s = 4.0f * u * (1.0f - u) * (t < 0 ? -a : a);
                float ex = OX + cx + t * w * 0.5f - x - 0.5f, ey = OY + cy + s - y - 0.5f, q = ex * ex + ey * ey;
                if (q < d) d = q;
            }
            d = __builtin_sqrtf(d) - r + 0.5f;
            float v = outline ? d <= 0 ? 15 : d < 1 ? 15 - 7 * d : d < 2.6f ? 8 - 5 * (d - 1) : 0 : d <= 0 ? 15 : d < 1 ? 15 * (1 - d) : 0;
            if (v > f->c[y][x])
                f->c[y][x] = (u8)v;
        }
}

/* Arma en el lienzo la letra `code`. Devuelve el avance, o -1 si a la fuente le falta algo. */
static int compose(Font *f, int code, int outline) {
    static const struct { unsigned char code, base, kind; } k[] = {
        { 0xE1, 'a', 1 }, { 0xE9, 'e', 1 }, { 0xED, 'i', 1 }, { 0xF3, 'o', 1 }, { 0xFA, 'u', 1 }, { 0xF1, 'n', 2 },
        { 0xC1, 'A', 3 }, { 0xC9, 'E', 3 }, { 0xCD, 'I', 3 }, { 0xD3, 'O', 3 }, { 0xDA, 'U', 3 }, { 0xD1, 'N', 4 },
        { 0xBF, '?', 5 }, { 0xA1, '!', 5 } };
    Glyph b, x, m, o;
    unsigned i = 0;
    while (k[i].code != code)
        i++;
    memset(f->c, 0, sizeof f->c);
    if (!glyph(f, k[i].base, &b) || !glyph(f, 'x', &x))
        return -1;
    int kind = k[i].kind;
    if (kind == 5) {   /* media vuelta, y baja hasta asomar bajo el renglón */
        int dy = (x.y - b.y) * 2 / 3;
        for (int y = 0; y < b.h; y++)
            for (int c = 0; c < b.w; c++)
                f->c[OY + b.y + dy + y][OX + b.x + c] = texel(f, &b, b.w - 1 - c, b.h - 1 - y);
        return b.adv;
    }
    stamp(f, &b, code == 0xED ? x.y : -99, 99, 0, 0);
    if (kind == 1 || kind == 3) {
        int low = kind == 1 || !glyph(f, 0xC1, &m) || !glyph(f, 'A', &o);
        if (low && (!glyph(f, 0xE9, &m) || !glyph(f, 'e', &o)))
            return -1;
        /* la base de la tilde va a la misma distancia de la letra */
        int up = kind == 3 && low ? b.y - o.y : kind == 3 ? b.y - o.y : 0;
        stamp(f, &m, -99, o.y, half(center2(&b) - center2(&o)), up);
    } else {
        int up = 0;
        if (kind == 4 ? !glyph(f, 0xC4, &m) || !glyph(f, 'A', &o) : !glyph(f, 0xF6, &m) || !glyph(f, 'o', &o))
            return -1;
        if (kind == 4) up = b.y - o.y;
        int x0 = 99, x1 = -99, y0 = 99, y1 = -99;   /* caja de los dos puntos */
        for (int y = 0; y < m.h && m.y + y < o.y; y++)
            for (int c = 0; c < m.w; c++)
                if (texel(f, &m, c, y) > 6) {
                    if (c < x0) x0 = c;
                    if (c > x1) x1 = c;
                    if (y < y0) y0 = y;
                    if (y > y1) y1 = y;
                }
        if (x1 < 0)
            return -1;
        float band = y1 - y0 + 2;
        tilde(f, m.x + (x0 + x1 + 1) * 0.5f + (center2(&b) - center2(&o)) * 0.5f, m.y + y0 + band * 0.5f - 0.5f + up,
              b.w * (outline ? 0.5f : 0.56f), band, outline);
    }
    return b.adv;
}

/* Copia la fuente con las letras que falten. Devuelve los bytes escritos; 0: no hace falta o no se puede. */
static int font_extend(const u8 *in, u8 *out, int max) {
    static const u8 want[] = { 0xE1, 0xE9, 0xED, 0xF3, 0xFA, 0xF1, 0xC1, 0xC9, 0xCD, 0xD3, 0xDA, 0xD1, 0xBF, 0xA1 };
    enum { N = sizeof want };
    static Font f;
    Glyph g;
    int n = in[10] | in[11] << 8, recs, tex, w, h;
    memcpy(&recs, in + 0x14, 4);
    memcpy(&tex, in + 0x1C, 4);
    const u8 *t = in + tex;
    w = t[4] | t[5] << 8;
    h = t[6] | t[7] << 8;
    f.px = t + 16;
    f.w = w;
    f.n = n;
    f.rec = in + recs;
    if (n < 60 || w < 64 || w > 512 || h > 256)
        return 0;
    int nt = (recs + (n + N) * 11 + 15) & ~15, extra = 2 * CH;
    if (nt + 16 + w * (h + extra) / 2 > max)
        extra = (max - nt - 16) * 2 / w - h;
    if (extra < 8)
        return 0;
    memcpy(out, in, recs + n * 11);
    memcpy(out + nt, t, 16 + w * h / 2);
    u8 *px = out + nt + 16, *rec = out + recs + n * 11;
    memset(px + w * h / 2, 0, w * extra / 2);
    int cx = 1, cy = h + 1, row = 0, added = 0;
    for (int i = 0; i < N; i++) {
        if (glyph(&f, want[i], &g))
            continue;
        int adv = compose(&f, want[i], in[0xC] & 4), x0 = CW, x1 = -1, y0 = CH, y1 = -1;
        for (int y = 0; adv >= 0 && y < CH; y++)
            for (int x = 0; x < CW; x++)
                if (f.c[y][x]) {
                    if (x < x0) x0 = x;
                    if (x > x1) x1 = x;
                    if (y < y0) y0 = y;
                    if (y > y1) y1 = y;
                }
        if (x1 < 0)
            continue;
        int gw = x1 - x0 + 1, gh = y1 - y0 + 1;
        if (cx + gw + 1 > w) {
            cx = 1;
            cy += row + 1;
            row = 0;
        }
        if (cy + gh + 1 > h + extra)
            break;
        for (int y = 0; y < gh; y++)
            for (int x = 0; x < gw; x++) {
                int p = (cy + y) * w + cx + x;
                px[p >> 1] |= f.c[y0 + y][x0 + x] << (p & 1) * 4;
            }
        const u8 r[11] = { want[i], 0, gw, gh, cx, cx >> 8, cy, cy >> 8, adv, x0 - OX, y0 - OY };
        memcpy(rec, r, 11);
        rec += 11;
        added++;
        cx += gw + 1;
        if (gh > row) row = gh;
    }
    if (!added)
        return 0;
    n += added;
    h = cy + row + 1;
    out[10] = n;
    out[11] = n >> 8;
    out[nt + 6] = h;
    out[nt + 7] = h >> 8;
    memcpy(out + 0x1C, &nt, 4);
    return nt + 16 + (w * h + 1) / 2;
}
