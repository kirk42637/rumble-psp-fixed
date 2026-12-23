/* Cuentas para compilar guiado por carreras reales, solo con PGO=gen al compilar y enlazar (en la versión normal queda vacío).
 * Todo se compila con -fprofile-generate y cada objeto deja su tabla en la sección pgo_tab. Al llegar al cuadro PGO_AT se
 * escribe pgo.bin junto al EBOOT, que psp/tools/pgo.py junta en psp/tools/pgo.zip. */
#ifdef PGO_GEN
#include <gcov.h>
#include <pspiofilemgr.h>
#include <stdio.h>
#include <string.h>
#include "platform.h"

extern const struct gcov_info *const __start_pgo_tab[], *const __stop_pgo_tab[];
static unsigned char g_buf[256 * 1024], g_out[64 * 1024];
static unsigned int g_n, g_o;
static SceUID g_fd;

static void flush(void) { sceIoWrite(g_fd, g_out, g_o); g_o = 0; }
static void put(const void *p, unsigned int n) {
    if (g_o + n > sizeof g_out) flush();
    if (n > sizeof g_out) { sceIoWrite(g_fd, p, n); return; }
    memcpy(g_out + g_o, p, n);
    g_o += n;
}
static void name(const char *f, void *arg) { *(const char **)arg = f; }
static void chunk(const void *p, unsigned int n, void *arg) {
    if (g_n + n <= sizeof g_buf) memcpy(g_buf + g_n, p, n);
    g_n += n;
}
static void *alloc(unsigned int n, void *arg) { static unsigned int m[1024]; return n <= sizeof m ? m : 0; }

void psp_pgo_frame(unsigned int frame) {   /* desde el fin de cuadro */
    static int done;
    if (done || frame < PGO_AT) return;
    done = 1;
    char p[300];
    snprintf(p, sizeof p, "%s/pgo.bin", g_dir);
    g_fd = sceIoOpen(p, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    int files = 0;
    for (const struct gcov_info *const *i = __start_pgo_tab; i < __stop_pgo_tab; i++) {
        const char *f = "";
        g_n = 0;
        __gcov_info_to_gcda(*i, name, chunk, alloc, &f);
        if (g_n > sizeof g_buf) { psp_log("pgo: %s no cabe (%u)", f, g_n); continue; }
        unsigned int h[2] = { strlen(f), g_n };
        put(h, 8);
        put(f, h[0]);
        put(g_buf, g_n);
        files++;
    }
    flush();
    sceIoClose(g_fd);
    psp_log("pgo: %d tablas en pgo.bin (cuadro %u)", files, frame);
}
#endif
