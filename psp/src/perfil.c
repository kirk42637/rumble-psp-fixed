/* Perfil de la lógica, solo con PSP_PERFIL="a,b" al compilar y enlazar (en la versión normal este archivo queda vacío).
 * El código del juego se compila con -fsanitize-coverage=trace-pc: cada bloque básico llama aquí y se cuentan
 * las pasadas por dirección entre los cuadros a y b. Deja perfil.bin, que lee psp/tools/perfil.py con rumble.elf.
 * Con PSP_PERFIL="a,b,codigo" simula además la caché de instrucciones. Con PSP_PERFIL="a,b,cache" compila además con -fsanitize=thread, que avisa de cada acceso a memoria, y simula las dos
 * cachés de la PSP (16 KB, 2 vías, líneas de 64 bytes; vacías al empezar el cuadro) para contar los fallos de cada función.
 * Con PSP_PERFIL="a,b,traza" guarda en qué orden corrieron los bloques de los cuadros a y b (para psp/tools/orden.py).
 * En el modo cache se cuenta también el dibujo de psp/src (no el microcódigo recompilado) y qué dato falla. No ve las funciones
 * de libc ni lo que lee la VFPU por su cuenta. */
#ifdef PERFIL_A
#include <pspiofilemgr.h>
#include <stdio.h>
#include <string.h>
#include "platform.h"

extern volatile unsigned int psp_frame;
extern int main(int, char **);
#ifdef PERFIL_TRAZA
#define TRF 4               /* cuadros guardados, repartidos entre a y b */
#define TRN (0x180000 / 4)
static unsigned int g_tr[TRF][TRN], g_trn[TRF];
static int g_done;
void __sanitizer_cov_trace_pc(void) {
    unsigned int k = ((unsigned int)__builtin_return_address(0) - (unsigned int)main) >> 2, f = psp_frame;
    if (f < PERFIL_A) return;
    if (f <= PERFIL_B) {
        const unsigned int st = (PERFIL_B - PERFIL_A) / (TRF - 1), i = (f - PERFIL_A) / st;
        if ((f - PERFIL_A) % st || i >= TRF) return;
        const unsigned int n = g_trn[i];
        if (n < TRN && !(n && g_tr[i][n - 1] == k)) { g_tr[i][n] = k; g_trn[i] = n + 1; }
    } else if (!g_done) {
        char p[300];
        g_done = 1;
        snprintf(p, sizeof p, "%s/perfil.bin", g_dir);
        SceUID fd = sceIoOpen(p, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
        for (int i = 0; i < TRF; i++) { sceIoWrite(fd, &g_trn[i], 4); sceIoWrite(fd, g_tr[i], g_trn[i] * 4); }
        sceIoClose(fd);
        psp_log("perfil: traza de %u, %u, %u y %u bloques", g_trn[0], g_trn[1], g_trn[2], g_trn[3]);
    }
}
#else
static unsigned int g_cnt[0x280000 / 4];   /* una cuenta por palabra de código, contando desde main */
static int g_done;
#ifdef PERFIL_CACHE
static unsigned int g_miss[0x280000 / 4];
typedef struct { unsigned int tag[128][2]; unsigned char last[128]; } Cache;
static Cache g_dc, g_ic;
static int g_on;
static unsigned int g_unc;
#define DL (12u << 20 >> 6)
static unsigned short g_dline[DL];           /* fallos por línea de los datos del programa, desde _fdata */
static unsigned int g_page[0x3800];          /* y por página de 4 KB en toda la memoria */
extern char _fdata[];
static int touch(Cache *c, unsigned int a) {
    unsigned int line = a >> 6, s = line & 127;
    int w = c->tag[s][0] == line ? 0 : c->tag[s][1] == line ? 1 : -1, miss = w < 0;
    if (miss) {
        w = !c->last[s];
        c->tag[s][w] = line;
    }
    c->last[s] = w;
    return miss;
}
static void data(unsigned int a, unsigned int n, unsigned int ra) {
    unsigned int k = (ra - (unsigned int)main) >> 2;
    if (!g_on || k >= sizeof g_miss / 4)
        return;
    if (a & 0x40000000) {   /* sin caché: la lista del GE */
        g_unc += (n + 3) / 4;
        return;
    }
    for (unsigned int l = a & ~63u; l < a + n; l += 64)
        if (touch(&g_dc, l)) {
            unsigned int q = (l - (unsigned int)_fdata) >> 6, g = (l - 0x08800000u) >> 12;
            g_miss[k]++;
            if (q < DL && g_dline[q] != 0xFFFF) g_dline[q]++;
            if (g < sizeof g_page / 4) g_page[g]++;
        }
}
#define RA ((unsigned int)__builtin_return_address(0))
#define ACC(n) \
    void __tsan_read##n(unsigned int a) { data(a, n, RA); } \
    void __tsan_write##n(unsigned int a) { data(a, n, RA); } \
    void __tsan_unaligned_read##n(unsigned int a) { data(a, n, RA); } \
    void __tsan_unaligned_write##n(unsigned int a) { data(a, n, RA); } \
    void __tsan_volatile_read##n(unsigned int a) { data(a, n, RA); } \
    void __tsan_volatile_write##n(unsigned int a) { data(a, n, RA); }
ACC(1) ACC(2) ACC(4) ACC(8) ACC(16)
void __tsan_read_range(unsigned int a, unsigned int n) { data(a, n, RA); }
void __tsan_write_range(unsigned int a, unsigned int n) { data(a, n, RA); }
void __tsan_func_entry(void *p) {}
void __tsan_func_exit(void) {}
void __tsan_init(void) {}
#endif

static void save(void) {
    char p[300];
    unsigned int n = PERFIL_B - PERFIL_A;
    g_done = 1;
    snprintf(p, sizeof p, "%s/perfil.bin", g_dir);
    SceUID fd = sceIoOpen(p, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0)
        return;
    sceIoWrite(fd, &n, 4);
    sceIoWrite(fd, g_cnt, sizeof g_cnt);
#ifdef PERFIL_CACHE
    sceIoWrite(fd, g_miss, sizeof g_miss);
    sceIoWrite(fd, g_dline, sizeof g_dline);
    sceIoWrite(fd, g_page, sizeof g_page);
    unsigned int at[2] = { (unsigned int)main, (unsigned int)_fdata };
    sceIoWrite(fd, at, sizeof at);
#endif
    sceIoClose(fd);
    psp_log("perfil: cuadros %u a %u en perfil.bin", PERFIL_A, PERFIL_B);
#ifdef PERFIL_CACHE
    psp_log("perfil: %u palabras por cuadro sin caché", g_unc / n);
#endif
}

void __sanitizer_cov_trace_pc(void) {
    unsigned int k = ((unsigned int)__builtin_return_address(0) - (unsigned int)main) >> 2, f = psp_frame;
    if (f >= PERFIL_A && f < PERFIL_B) {
        if (k >= sizeof g_cnt / 4)
            return;
        g_cnt[k]++;
#ifdef PERFIL_CACHE
        static unsigned int seen;
        if (seen != f) {
            seen = f;
            memset(&g_dc, 0, sizeof g_dc);
            memset(&g_ic, 0, sizeof g_ic);
        }
        g_on = 1;
        g_miss[k + 1] += touch(&g_ic, (unsigned int)__builtin_return_address(0));   /* al lado: los fallos de código van en la palabra siguiente */
#endif
    } else if (f >= PERFIL_B && !g_done) {
#ifdef PERFIL_CACHE
        g_on = 0;
#endif
        save();
    }
}
#endif
#endif
