/* Capturas para revisar lo que se vio en la consola, en <carpeta del EBOOT>/capturas:
 *   aNN.bmp   sola, cada 10 s, a mitad de tamaño; las últimas 60 (se reemplazan en cada partida). La escribe un hilo.
 *   fNNN.bmp  con L + SELECT, a tamaño completo; no se borran. El juego se detiene un instante mientras la guarda.
 * Los FPS salen en la propia imagen, y cada captura queda anotada en log.txt con su cuadro. */
#include "platform.h"
#include <pspkernel.h>
#include <stdio.h>
#include <string.h>

#define W 480
#define H 272
#define BUF_W 512
#define AUTO_US 10000000
#define AUTO_MAX 60

extern char g_dir[];
extern volatile unsigned int psp_frame;
int psp_photo;   /* pad.c: se pidió una foto */

static unsigned char g_small[54 + (W / 2) * 3 * (H / 2)] __attribute__((aligned(64)));
static volatile int g_ready;   /* g_small tiene una captura por escribir */
static int g_num;
static SceUID g_sema = -1;

static void header(unsigned char *b, int w, int h) {
    unsigned int v[13] = { 54 + w * 3 * h, 0, 54, 40, w, h, 1 | 24 << 16, 0, w * 3 * h, 2835, 2835, 0, 0 };
    b[0] = 'B';
    b[1] = 'M';
    memcpy(b + 2, v, 52);
}

/* Una fila de la VRAM (ABGR) a BGR, tomando un píxel de cada step. */
static void row(unsigned char *o, const volatile unsigned int *p, int step) {
    for (int x = 0; x < W; x += step, o += 3) {
        unsigned int c = p[x];
        o[0] = c >> 16;
        o[1] = c >> 8;
        o[2] = c;
    }
}

static int writer(SceSize args, void *argp) {
    (void)args; (void)argp;
    char path[300];
    for (;;) {
        sceKernelWaitSema(g_sema, 1, NULL);
        snprintf(path, sizeof path, "%s/capturas/a%02d.bmp", g_dir, g_num % AUTO_MAX);
        SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
        if (fd >= 0) {
            sceIoWrite(fd, g_small, sizeof g_small);
            sceIoClose(fd);
        }
        g_num++;
        g_ready = 0;
    }
    return 0;
}

static void photo(const volatile unsigned int *fb) {
    static unsigned char b[W * 3 * 16] __attribute__((aligned(64)));
    static int n;
    char path[300];
    SceIoStat st;
    do
        snprintf(path, sizeof path, "%s/capturas/f%03d.bmp", g_dir, n);
    while (sceIoGetstat(path, &st) >= 0 && ++n < 1000);
    SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0)
        return;
    header(b, W, H);
    sceIoWrite(fd, b, 54);
    for (int y = H; y > 0; y -= 16) {
        for (int i = 0; i < 16; i++)
            row(b + i * W * 3, fb + (y - 1 - i) * BUF_W, 1);
        sceIoWrite(fd, b, sizeof b);
    }
    sceIoClose(fd);
    psp_log("captura: f%03d.bmp (cuadro %u)", n, psp_frame);
}

/* Con el cuadro terminado y antes de mostrarlo. buf: su posición en la VRAM. */
void psp_capture(unsigned int buf) {
    static unsigned int last;
    static int off;
    const volatile unsigned int *fb = (const volatile unsigned int *)(0x44000000 + buf);
    unsigned int now = sceKernelGetSystemTimeLow();
    if (off)
        return;
    if (g_sema < 0) {
        char dir[300];
        snprintf(dir, sizeof dir, "%s/capturas", g_dir);
        sceIoMkdir(dir, 0777);
        g_sema = sceKernelCreateSema("captura", 0, 0, 1, NULL);
        SceUID t = sceKernelCreateThread("captura", writer, 0x19, 0x2000, PSP_THREAD_ATTR_USER, NULL);
        if (g_sema < 0 || t < 0) {
            off = 1;
            return;
        }
        sceKernelStartThread(t, 0, NULL);
        last = now;
    }
    if (psp_photo) {
        psp_photo = 0;
#ifdef SND_DIAG
        extern void snd_diag_wav(void);
        snd_diag_wav();
#endif
        photo(fb);
        return;
    }
    if (now - last < AUTO_US || g_ready)
        return;
    last = now;
    header(g_small, W / 2, H / 2);
    for (int y = 0; y < H / 2; y++)
        row(g_small + 54 + y * (W / 2) * 3, fb + (H - 2 - y * 2) * BUF_W, 2);
    psp_log("captura: a%02d.bmp (cuadro %u)", g_num % AUTO_MAX, psp_frame);
    g_ready = 1;
    sceKernelSignalSema(g_sema, 1);
}
