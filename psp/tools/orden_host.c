/* Busca un orden de las funciones que falle menos en la caché de instrucciones de la PSP (16 KB, 2 vías, líneas de 64 bytes),
 * simulándola con lo que corrió en unos cuadros de carrera. Lo compila y usa orden.py.
 * Entrada: zonas, unidades, tramos y cuadros; dónde empieza cada zona; el primer tramo de cada cuadro; por unidad, zona (-1: no se
 * mueve), tamaño, alineación y dirección; por tramo, unidad y bytes [a, b). Salida: las unidades de cada zona en orden y sus fallos. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
enum { ZMAX = 4, CMAX = 64 };
typedef struct { int zone, size, al, base, hot; } Unit;
typedef struct { int u, a, b; } Run;
static Unit *u;
static Run *r;
static int nu, nr, nz, nc, zb[ZMAX], *ord[ZMAX], on[ZMAX], cut[CMAX + 1];
static unsigned rs;
static unsigned rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }

static void place(void) {
    for (int z = 0; z < nz; z++) {
        int at = zb[z];
        for (int i = 0; i < on[z]; i++) {
            Unit *x = &u[ord[z][i]];
            at = (at + x->al - 1) & -x->al;
            x->base = at;
            at += x->size;
        }
    }
}

/* Fallos de los cuadros c0..c1, cada uno desde la caché vacía. */
static int sim(int c0, int c1, int *by) {
    int t[128][2], miss = 0;
    char old[128] = { 0 };
    for (int c = c0; c < c1; c++) {
        memset(t, 0xFF, sizeof t);
        for (int i = cut[c]; i < cut[c + 1]; i++) {
            const int b = u[r[i].u].base, e = (b + r[i].b - 1) >> 6;
            for (int x = (b + r[i].a) >> 6; x <= e; x++) {
                const int s = x & 127;
                if (t[s][0] == x) old[s] = 1;
                else if (t[s][1] == x) old[s] = 0;
                else { t[s][(int)old[s]] = x; old[s] ^= 1; miss++; if (by) by[r[i].u]++; }
            }
        }
    }
    return miss;
}

int main(int argc, char **argv) {   /* entrada segundos semilla cuadros_que_cuentan salida */
    FILE *f = argc > 5 ? fopen(argv[1], "r") : 0;
    if (!f || fscanf(f, "%d %d %d %d", &nz, &nu, &nr, &nc) != 4 || nz > ZMAX || nc > CMAX) return 1;
    const int secs = atoi(argv[2]);
    int ok = 1, train = atoi(argv[4]);
    rs = atoi(argv[3]) * 7919 + 1;
    if (train <= 0 || train > nc) train = nc;
    for (int i = 0; i < nz; i++) ok &= fscanf(f, "%d", &zb[i]) == 1;
    for (int i = 0; i < nc; i++) ok &= fscanf(f, "%d", &cut[i]) == 1;
    cut[nc] = nr;
    u = calloc(nu, sizeof *u);
    r = calloc(nr, sizeof *r);
    int *best_o[ZMAX], *save = malloc(nu * sizeof(int)), hz[ZMAX] = { 0 };
    for (int z = 0; z < nz; z++) { ord[z] = malloc(nu * sizeof(int)); best_o[z] = malloc(nu * sizeof(int)); }
    for (int i = 0; i < nu; i++) ok &= fscanf(f, "%d %d %d %d", &u[i].zone, &u[i].size, &u[i].al, &u[i].base) == 4;
    for (int i = 0; i < nr; i++) { ok &= fscanf(f, "%d %d %d", &r[i].u, &r[i].a, &r[i].b) == 3; if (ok) u[r[i].u].hot = 1; }
    fclose(f);
    if (!ok) return 1;
    /* primero lo que corrió, en el orden de entrada */
    for (int hot = 1; hot >= 0; hot--)
        for (int i = 0; i < nu; i++)
            if (u[i].zone >= 0 && u[i].hot == hot) { ord[u[i].zone][on[u[i].zone]++] = i; hz[u[i].zone] += hot; }
    const int first_t = sim(0, train, 0), first_r = sim(train, nc, 0);   /* como está hoy */
    if (secs > 0) {
        place();
        int cur = sim(0, train, 0), best = cur;
        const time_t t0 = time(0);
        for (int z = 0; z < nz; z++) memcpy(best_o[z], ord[z], on[z] * sizeof(int));
        for (int dt; (dt = time(0) - t0) < secs;) {
            const double q = 1 - (double)dt / secs, T = first_t * 0.001 * q * q;
            const int z = rnd() % nz, n = hz[z];
            if (n < 8) continue;
            int i = rnd() % n, j = rnd() % 3 ? i + (int)(rnd() % 25) - 12 : (int)(rnd() % n), k = rnd() % 4 ? 1 : 1 + rnd() % 6, tmp[8];
            if (i + k > n) k = n - i;
            if (j < 0 || j >= n) continue;
            memcpy(save, ord[z], on[z] * sizeof(int));
            if (rnd() & 1) { const int t = ord[z][i]; ord[z][i] = ord[z][j]; ord[z][j] = t; }
            else {
                if (j > n - k) continue;
                memcpy(tmp, ord[z] + i, k * sizeof(int));
                memmove(ord[z] + i, ord[z] + i + k, (n - i - k) * sizeof(int));
                memmove(ord[z] + j + k, ord[z] + j, (n - k - j) * sizeof(int));
                memcpy(ord[z] + j, tmp, k * sizeof(int));
            }
            place();
            const int m = sim(0, train, 0);
            const double w = T > 0.5 ? (m - cur) / T : 1e9;
            if (m <= cur || rnd() % 100000 < 50000 / (1 + w * (1 + w))) {
                cur = m;
                if (m < best) { best = m; for (int y = 0; y < nz; y++) memcpy(best_o[y], ord[y], on[y] * sizeof(int)); }
            } else
                memcpy(ord[z], save, on[z] * sizeof(int));
        }
        for (int z = 0; z < nz; z++) memcpy(ord[z], best_o[z], on[z] * sizeof(int));
        place();
    }
    int *by = calloc(nu, sizeof(int));
    const int last_t = sim(0, train, by), last_r = sim(train, nc, 0);
    if (!(f = fopen(argv[5], "w"))) return 1;
    for (int z = 0; z < nz; z++)
        for (int i = 0; i < hz[z]; i++) fprintf(f, "%d %d %d\n", z, ord[z][i], by[ord[z][i]]);
    for (int i = 0; i < nu; i++) if (u[i].zone < 0 && by[i]) fprintf(f, "-1 %d %d\n", i, by[i]);
    fclose(f);
    /* si otra cosa cambia de tamaño, la última zona se corre respecto de las demás */
    long shift = 0;
    const int zl = nz - 1, b = zb[zl];
    if (secs > 0) {
        for (int k = 1; k < 128; k += 9) { zb[zl] = b + k * 64; place(); shift += sim(0, train, 0); }
        shift /= 15;
    }
    const int nt = train, nx = nc - train ? nc - train : 1;
    printf("%d %d %d %d %ld\n", first_t / nt, last_t / nt, first_r / nx, last_r / nx, shift / nt);
    return 0;
}
