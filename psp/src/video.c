/* Videos del juego (logo, intro, créditos y final). En el disco son MPEG-2 de 512x448 a 30 cuadros y 4 Mbit/s, que en PS2
 * decodificaba el IPU: demasiado para esta CPU. psp/tools/videos.py los convierte en la PC, desde el disco del usuario, a
 * JPEG, que la consola decodifica por hardware (sceJpeg), con el sonido original en ADPCM. Van en videos/<nombre>.rvd junto al
 * EBOOT; sin el archivo, o si algo falla, el juego sigue sin video.
 *
 * Archivo: cabecera de 2048 bytes (Rvd) y páginas de tamaño fijo, que se leen enteras. Cada página trae cuadros completos y el
 * sonido de ese tramo: primer cuadro, cantidad, posición y tamaño del sonido, y por cuadro posición y tamaño del JPEG.
 *
 * Un hilo lee, otro toca el sonido y el del juego muestra el cuadro que toca según el sonido: si algo se atrasa, se saltan
 * cuadros y el sonido no se corta. La memoria sale del heap del juego y se devuelve antes de volver. */
#include "platform.h"
#include "snd_me.h"
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspctrl.h>
#include <pspaudio.h>
#include <pspjpeg.h>
#include <psputility_avmodules.h>
#include <stdio.h>
#include <string.h>

typedef unsigned int u32v;
typedef struct { u32v magic, w, h, frames, pages, page_size, fps_num, fps_den, rate, audio_blocks; } Rvd;
typedef struct { u32v first, n, audio_off, audio_size; struct { u32v off, size; } f[]; } Page;

#define MAGIC 0x31445652u      /* RVD1 */
#define PAGES 8                /* unos 2 segundos de adelanto; con menos memoria, hasta 3 */
#define BUF_W 512
#define SCR_W 480
#define SCR_H 272
#define OUT_N 1024             /* muestras de salida por entrega, a 44100 Hz */
#define SENTINEL 0x5AA55AA5u

void *heap_alloc(unsigned size, unsigned heap, unsigned align);
void heap_free(void *p);
void audio_set_pause(int on);             /* 0 calla el sonido del juego, 1 lo devuelve */
void psp_ge_guard(const void *p, unsigned bytes);
extern volatile unsigned int psp_frame;

static Rvd g_v;
static unsigned char *g_ring;
static int g_ring_n;
static SceUID g_fd = -1;
static volatile u32v g_wr, g_rv, g_ra;    /* páginas leídas, ya mostradas y ya tocadas */
static volatile int g_stop, g_fail;
static volatile u32v g_pos, g_pos_t;      /* muestras entregadas antes del bloque que suena, y cuándo empezó a sonar */
static volatile u32v g_seq;
static u32v g_read_max;
static short *g_snd;                      /* dos bloques de salida y lo decodificado a 22050 Hz */
#define SND_BYTES ((OUT_N * 4 + (OUT_N / 2 + 28) * 2) * 2)

static Page *vid_page(u32v i) { return (Page *)(g_ring + (i % g_ring_n) * g_v.page_size); }

static int vid_reader(SceSize args, void *argp) {
    (void)args; (void)argp;
    while (!g_stop && g_wr < g_v.pages) {
        u32v done = g_rv < g_ra ? g_rv : g_ra;
        if (g_wr - done >= (u32v)g_ring_n) {
            sceKernelDelayThread(4000);
            continue;
        }
        Page *p = vid_page(g_wr);
        u32v t = sceKernelGetSystemTimeLow();
        int bad = sceIoRead(g_fd, p, g_v.page_size) != (int)g_v.page_size || p->n > 512 || p->audio_off > g_v.page_size ||
                  p->audio_size > g_v.page_size - p->audio_off;
        for (u32v i = 0; !bad && i < p->n; i++)
            bad = p->f[i].off > g_v.page_size || p->f[i].size > g_v.page_size - p->f[i].off;
        if (bad) {
            g_fail = 1;
            break;
        }
        t = sceKernelGetSystemTimeLow() - t;
        if (t > g_read_max) g_read_max = t;
        g_wr++;
    }
    return 0;
}

/* ---- Sonido: ADPCM del SPU, un bloque de 16 bytes (28 muestras) por canal ---- */
static int g_h[2][2];
static void vid_adpcm(const unsigned char *s, short *o, int *h) {
    static const signed char k0[5] = { 0, 60, 115, 98, 122 }, k1[5] = { 0, 0, -52, -55, -60 };
    int sh = s[0] & 15, f = s[0] >> 4, a = h[0], b = h[1];
    if (f > 4) f = 0;
    for (int i = 0; i < 28; i++) {
        int n = s[2 + i / 2] >> (i & 1) * 4 & 15;
        int v = ((short)(n << 12) >> sh) + ((a * k0[f] + b * k1[f] + 32) >> 6);
        v = v < -32768 ? -32768 : v > 32767 ? 32767 : v;
        b = a;
        a = v;
        o[i * 2] = v;
    }
    h[0] = a;
    h[1] = b;
}

static int vid_audio(SceSize args, void *argp) {
    short (*out)[OUT_N * 2] = (void *)g_snd, *lo = g_snd + OUT_N * 4;
    int ch = *(int *)argp, have = 0;
    u32v at = 0, pos = 0;
    short l0 = 0, r0 = 0;
    (void)args;
    memset(g_h, 0, sizeof g_h);
    for (int k = 0; !g_stop; k ^= 1) {
        while (have < OUT_N / 2 && !g_stop) {
            if (g_ra >= g_v.pages) {               /* se acabó el sonido: silencio hasta el último cuadro */
                memset(lo + have * 2, 0, (OUT_N / 2 - have) * 4);
                have = OUT_N / 2;
            } else if (g_ra == g_wr) {             /* la lectura se atrasó: el reloj también espera */
                if (g_fail) return 0;
                sceKernelDelayThread(2000);
            } else {
                Page *p = vid_page(g_ra);
                if (at + 32 > p->audio_size) {
                    at = 0;
                    g_ra++;
                    continue;
                }
                const unsigned char *s = (const unsigned char *)p + p->audio_off + at;
                vid_adpcm(s, lo + have * 2, g_h[0]);
                vid_adpcm(s + 16, lo + have * 2 + 1, g_h[1]);
                at += 32;
                have += 28;
            }
        }
        if (g_stop) break;
        for (int i = 0; i < OUT_N / 2; i++) {      /* 22050 a 44100: punto medio */
            short l = lo[i * 2], r = lo[i * 2 + 1], *o = out[k] + i * 4;
            o[0] = (l0 + l) >> 1;
            o[1] = (r0 + r) >> 1;
            o[2] = l0 = l;
            o[3] = r0 = r;
        }
        have -= OUT_N / 2;
        memmove(lo, lo + OUT_N, have * 4);
        if (sceAudioOutputPannedBlocking(ch, PSP_AUDIO_VOLUME_MAX, PSP_AUDIO_VOLUME_MAX, out[k]) < 0)
            sceKernelDelayThread(OUT_N * 1000 / 44);
        g_seq++;                                   /* vuelve cuando este bloque empieza a sonar */
        g_pos = pos;
        g_pos_t = sceKernelGetSystemTimeLow();
        g_seq++;
        pos += OUT_N;
    }
    return 0;
}

/* Microsegundos de video transcurridos, según el sonido. */
static unsigned long long vid_clock(void) {
    u32v s, p, t;
    do {
        s = g_seq;
        p = g_pos;
        t = g_pos_t;
    } while ((s & 1) || s != g_seq);
    if (!s) return 0;
    t = sceKernelGetSystemTimeLow() - t;
    if (t > OUT_N * 10000u / 441) t = OUT_N * 10000u / 441;
    return p * 10000ull / 441 + t;
}

/* 1 cuando se aprieta START o X; lo que ya venía apretado no cuenta hasta soltarlo. */
static int vid_skip(int *armed, u32v ms, int skip_ms) {
    SceCtrlData c;
    c.Buttons = 0;
    sceCtrlPeekBufferPositive(&c, 1);
    int b = (c.Buttons & (PSP_CTRL_START | PSP_CTRL_CROSS)) != 0 || (skip_ms >= 0 && ms >= (u32v)skip_ms);
    if (!b) *armed = 1;
    return b && *armed;
}

static void vid_copy(const u32v *px, int stride, unsigned fb) {
    volatile u32v *o = (volatile u32v *)(0x44000000u + fb) + (SCR_H - g_v.h) / 2 * BUF_W + (SCR_W - g_v.w) / 2;
    for (u32v y = 0; y < g_v.h; y++, px += stride, o += BUF_W)
        for (u32v x = 0; x < g_v.w; x += 4) {
            u32v a = px[x], b = px[x + 1], c = px[x + 2], d = px[x + 3];
            o[x] = a; o[x + 1] = b; o[x + 2] = c; o[x + 3] = d;
        }
}

static void vid_show(unsigned fb) {
    sceDisplaySetFrameBuf((void *)(0x04000000u + fb), BUF_W, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitVblankStart();
}

/* Reproduce hasta el final o hasta que lo salten. Los buffers de pantalla 0 y 1 son los mismos en los dos modos de presentación. */
static void vid_loop(u32v *px, u32v px_size, int skip_ms) {
    void *was = 0;
    int bw = 0, fmt = 0, armed = 0, stride = 0, cur = -1;
    u32v shown = 0, skipped = 0, dec = 0, dec_max = 0, copy = 0, wait = 0, t0 = sceKernelGetSystemTimeLow(), last;
    unsigned long long now = 0;
    psp_ge_guard(0, 0);                            /* el último cuadro del juego: que termine y se vea */
    for (int i = 0; i < 4; i++) sceDisplayWaitVblankStart();
    sceDisplayGetFrameBuf(&was, &bw, &fmt, PSP_DISPLAY_SETBUF_NEXTFRAME);
    const unsigned home = (u32v)was & 0x1FFFFF, other = home ? 0 : BUF_W * SCR_H * 4;
    unsigned back = other;
    memset((void *)(0x44000000u + other), 0, BUF_W * SCR_H * 4);
    vid_show(other);
    memset((void *)(0x44000000u + home), 0, BUF_W * SCR_H * 4);
    back = home;

    while (g_wr < (u32v)g_ring_n && g_wr < g_v.pages && !g_fail && sceKernelGetSystemTimeLow() - t0 < 4000000)
        sceKernelDelayThread(4000);
    const u32v ready = sceKernelGetSystemTimeLow() - t0;
    int ch = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, OUT_N, PSP_AUDIO_FORMAT_STEREO);
    SceUID au = ch < 0 ? -1 : sceKernelCreateThread("video_sonido", vid_audio, 0x11, 0x2000, PSP_THREAD_ATTR_USER, NULL);
    const int mute = au < 0;
    if (mute) {
        psp_log("video: sin sonido (canal %08x, hilo %08x)", ch, au);
        g_ra = ~0u;
    } else {
        sceKernelStartThread(au, sizeof ch, &ch);
    }
    t0 = last = sceKernelGetSystemTimeLow();
    for (;;) {
        if (sceKernelGetSystemTimeLow() - last > 5000000) {   /* memoria trabada o sonido parado: que el juego siga */
            psp_log("video: detenido en el cuadro %d (página %u de %u)", cur, g_rv, g_wr);
            break;
        }
        now = mute ? sceKernelGetSystemTimeLow() - t0 : vid_clock();
        if (vid_skip(&armed, now / 1000, skip_ms)) {
            psp_log("video: saltado a los %u ms", (u32v)(now / 1000));
            break;
        }
        const int f = now * g_v.fps_num / (g_v.fps_den * 1000000ull);
        if (f >= (int)g_v.frames) break;
        if (g_rv == g_wr) {
            if (g_fail || g_rv >= g_v.pages) break;
            wait++;
            sceKernelDelayThread(2000);
            continue;
        }
        Page *p = vid_page(g_rv);
        if (f >= (int)(p->first + p->n)) {
            g_rv++;
            continue;
        }
        if (f <= cur || f < (int)p->first) {
            sceKernelDelayThread(2000);
            continue;
        }
        unsigned char *jpg = (unsigned char *)p + p->f[f - p->first].off;
        const u32v len = p->f[f - p->first].size;
        u32v t = sceKernelGetSystemTimeLow();
        if (!stride)
            for (u32v i = 0; i < px_size / 4; i++) px[i] = SENTINEL;
        sceKernelDcacheWritebackInvalidateRange(jpg, (len + 63) & ~63);
        sceKernelDcacheWritebackInvalidateRange(px, px_size);
        int r = sceJpegDecodeMJpeg(jpg, len, (u8 *)px, 0);
        sceKernelDcacheInvalidateRange(px, px_size);
        if (r < 0) {
            psp_log("video: el cuadro %d no se decodifica (%08x)", f, r);
            break;
        }
        if (!stride) {   /* no está documentado si las filas salen seguidas o cada 512 píxeles: se mira en el primer cuadro */
            stride = px[(g_v.h - 1) * BUF_W + 8] == SENTINEL ? (int)g_v.w : BUF_W;
            psp_log("video: primer cuadro en %u us, filas cada %d píxeles", sceKernelGetSystemTimeLow() - t, stride);
        }
        u32v u = sceKernelGetSystemTimeLow();
        dec += u - t;
        if (u - t > dec_max && shown) dec_max = u - t;
        vid_copy(px, stride, back);
        copy += sceKernelGetSystemTimeLow() - u;
#ifdef PAD_SCRIPT
        void psp_capture(unsigned int buf);
        psp_capture(back);
#endif
        vid_show(back);
        back = back == home ? other : home;
        skipped += f - cur - 1;
        cur = f;
        last = sceKernelGetSystemTimeLow();
        shown++;
        psp_frame++;                               /* para el vigía: no está detenido */
    }
    g_stop = 1;
    if (!mute) {
        sceKernelWaitThreadEnd(au, NULL);
        sceKernelDeleteThread(au);
    }
    for (int i = 0; ch >= 0 && i < 20 && sceAudioChRelease(ch) < 0; i++)   /* no se suelta mientras le quede algo por tocar */
        sceKernelDelayThread(5000);
    memset((void *)(0x44000000u + back), 0, BUF_W * SCR_H * 4);
    vid_show(back);
    if (back != home) {                            /* el juego sigue con su buffer de siempre, en negro */
        memset((void *)(0x44000000u + home), 0, BUF_W * SCR_H * 4);
        vid_show(home);
    }
    psp_log("video: %u cuadros de %u, %u saltados; decodificar %u us (máx. %u), copiar %u us, esperas de lectura %u, página más lenta "
            "%u us, primera carga %u ms", shown, g_v.frames, skipped, shown ? dec / shown : 0, dec_max, shown ? copy / shown : 0,
            wait, g_read_max, ready / 1000);
}

/* 1 si llegó a callar el juego para mostrarlo. */
static int vid_play(const char *path) {
    if (snd_me_taken()) {   /* sceJpeg corre en el Media Engine, que ahora mezcla el sonido */
        psp_log("video: %s no se repite", path);
        return 0;
    }
    unsigned char head[2048] __attribute__((aligned(64)));
    const char *name = path;
    char file[300], base[32];
    int n = 0, avc = -1, mpg = -1, r = -1, skip_ms = -1;
    for (const char *s = path; *s; s++)
        if (*s == '\\' || *s == '/') name = s + 1;
    while (name[n] && name[n] != '.' && n < 31) base[n] = name[n], n++;
    base[n] = 0;
    snprintf(file, sizeof file, "%s/videos/%s.rvd", g_dir, base);
    g_fd = sceIoOpen(file, PSP_O_RDONLY, 0);
    if (g_fd < 0) {
        psp_log("video: no está videos/%s.rvd", base);
        return 0;
    }
    n = sceIoRead(g_fd, head, sizeof head);
    memcpy(&g_v, head, sizeof g_v);
    if (n != (int)sizeof head || g_v.magic != MAGIC || !g_v.w || !g_v.h || g_v.w > SCR_W || g_v.h > SCR_H || (g_v.w | g_v.h) & 15 ||
        g_v.rate != 22050 || !g_v.fps_num || !g_v.fps_den || g_v.page_size < 0x8000 || g_v.page_size > 0x40000 || g_v.page_size & 2047) {
        psp_log("video: videos/%s.rvd no sirve; volver a generarlo con videos.py", base);
        sceIoClose(g_fd);
        return 0;
    }
#ifdef PAD_SCRIPT   /* salta.txt: milisegundos a los que se aprieta START en cada video, en orden */
    {
        static int turn;
        int v;
        FILE *f = fopen("salta.txt", "r");
        for (int i = 0; f && i <= turn && fscanf(f, "%d", &v) == 1; i++)
            if (i == turn) skip_ms = v;
        if (f) fclose(f);
        turn++;
    }
#endif
    audio_set_pause(0);
    const u32v px_size = BUF_W * SCR_H * 4;        /* alcanza para las dos formas de guardar las filas */
    const int free0 = sceKernelTotalFreeMemSize();
    u32v *px = heap_alloc(px_size + SND_BYTES, 1, 64);
    g_snd = (short *)((unsigned char *)px + px_size);
    g_ring = 0;
    for (g_ring_n = PAGES; px && !g_ring && g_ring_n >= 3; g_ring_n--)
        g_ring = heap_alloc(g_ring_n * g_v.page_size, 1, 64);
    g_ring_n++;
    if (!px || !g_ring) {
        psp_log("video: sin memoria para %s", base);
        goto out;
    }
    avc = sceUtilityLoadAvModule(PSP_AV_MODULE_AVCODEC);
    mpg = sceUtilityLoadAvModule(PSP_AV_MODULE_MPEGBASE);
    if ((r = sceJpegInitMJpeg()) < 0) {
        psp_log("video: sceJpeg no arranca (%08x; módulos %08x %08x)", r, avc, mpg);
        goto out;
    }
    if ((r = sceJpegCreateMJpeg(g_v.w, g_v.h)) < 0) {
        psp_log("video: sceJpeg no acepta %ux%u (%08x)", g_v.w, g_v.h, r);
        sceJpegFinishMJpeg();
        goto out;
    }
    psp_log("video: %s, %ux%u, %u cuadros, %d páginas de %u KB", base, g_v.w, g_v.h, g_v.frames, g_ring_n, g_v.page_size / 1024);
    g_wr = g_rv = g_ra = g_pos = g_pos_t = g_seq = g_read_max = 0;
    g_stop = g_fail = 0;
    SceUID rd = sceKernelCreateThread("video_lector", vid_reader, 0x14, 0x2000, PSP_THREAD_ATTR_USER, NULL);
    if (rd >= 0) {
        sceKernelStartThread(rd, 0, NULL);
        vid_loop(px, px_size, skip_ms);
        g_stop = 1;
        sceKernelWaitThreadEnd(rd, NULL);
        sceKernelDeleteThread(rd);
        if (g_fail) psp_log("video: %s se cortó en la página %u de %u", base, g_wr, g_v.pages);
    }
    sceJpegDeleteMJpeg();
    sceJpegFinishMJpeg();
out:
    if (mpg >= 0) sceUtilityUnloadAvModule(PSP_AV_MODULE_MPEGBASE);
    if (avc >= 0) sceUtilityUnloadAvModule(PSP_AV_MODULE_AVCODEC);
    if (g_ring) heap_free(g_ring);
    if (px) heap_free(px);
    sceIoClose(g_fd);
    g_fd = -1;
    psp_log("video: fin, memoria del sistema %d KB antes y %d KB después", free0 / 1024, (int)sceKernelTotalFreeMemSize() / 1024);
    /* que el botón del salto no llegue a la pantalla siguiente */
    for (int i = 0; i < 60; i++) {
        SceCtrlData c;
        if (sceCtrlPeekBufferPositive(&c, 1) < 1 || !(c.Buttons & (PSP_CTRL_START | PSP_CTRL_CROSS))) break;
        sceDisplayWaitVblankStart();
    }
    return 1;
}

/* La del juego abre el .FLM del disco. arg solo viene puesto desde el menú de créditos, que ya calló la música. */
void mpeg_play_file(const char *path, void *cb, void *arg, int flags) {
    (void)cb; (void)flags;
    if (vid_play(path) || arg)
        audio_set_pause(1);
}
