/* Sonido en PSP: aloja el módulo de audio del disco (snd_irx.c), mezcla su SPU2 (snd_spu.c) en un hilo propio y hace
 * de SIF para las funciones de audio de la decomp. Sin módulo, sin memoria o sin canal, el juego sigue mudo. */
#include "snd_irx.h"
#include "snd_spu.h"
#include "snd_me.h"
#include "platform.h"
#include <pspkernel.h>
#include <pspaudio.h>
#include <pspsuspend.h>
#include <stdio.h>
#include <string.h>

int psp_snd_on;                             /* lo miran audio_update y compañía (ver EDITS en build_game.py) */

extern int psp_iso_load(const char *path, void *dst, unsigned int max);   /* overrides.c */

static unsigned char g_image[(SND_IRX_MEM + 63) & ~63] __attribute__((aligned(64)));
static unsigned char *g_cache;              /* muestras decodificadas (snd_spu.c) */
static unsigned char *g_mem;                /* RAM del SPU, memoria del IOP y sitio para el archivo */
#define MEM_SIZE (SPU_RAM_SIZE + SND_POOL_SIZE + ((SND_IRX_FILE + 63) & ~63))

/* ---- Llamadas entre el módulo (convención O32) y este código (EABI) ----
 * O32 pasa 4 argumentos en registros, los demás en 16(sp) y 20(sp), y quien llama reserva 16 bytes para el llamado.
 * Los registros que se conservan (s0-s7, fp, gp, ra) son los mismos en las dos. */
__asm__(
"   .text\n   .set push\n   .set noreorder\n   .set noat\n   .align 2\n"
"   .globl snd_thunk\n   .ent snd_thunk\nsnd_thunk:\n"       /* número de importación en v1 */
"   addiu $sp, $sp, -48\n"
"   sw $ra, 40($sp)\n"
"   sw $a0, 16($sp)\n   sw $a1, 20($sp)\n   sw $a2, 24($sp)\n   sw $a3, 28($sp)\n"
"   lw $t0, 64($sp)\n   lw $t1, 68($sp)\n"
"   sw $t0, 32($sp)\n   sw $t1, 36($sp)\n"
"   move $a0, $v1\n"
"   jal snd_import\n"
"   addiu $a1, $sp, 16\n"
"   lw $ra, 40($sp)\n"
"   jr $ra\n"
"   addiu $sp, $sp, 48\n"
"   .end snd_thunk\n"
"   .globl snd_call\n   .ent snd_call\nsnd_call:\n"          /* fn, a0, a1 */
"   addiu $sp, $sp, -32\n"
"   sw $ra, 24($sp)\n"
"   move $t9, $a0\n   move $a0, $a1\n"
"   jalr $t9\n"
"   move $a1, $a2\n"
"   lw $ra, 24($sp)\n"
"   jr $ra\n"
"   addiu $sp, $sp, 32\n"
"   .end snd_call\n"
"   .globl snd_run\n   .ent snd_run\nsnd_run:\n"             /* vuelve cuando el módulo llama a snd_sleep */
"   addiu $sp, $sp, -64\n"
"   sw $s0, 16($sp)\n   sw $s1, 20($sp)\n   sw $s2, 24($sp)\n   sw $s3, 28($sp)\n"
"   sw $s4, 32($sp)\n   sw $s5, 36($sp)\n   sw $s6, 40($sp)\n   sw $s7, 44($sp)\n"
"   sw $fp, 48($sp)\n   sw $gp, 52($sp)\n   sw $ra, 56($sp)\n"
"   lui $t0, %hi(snd_run_sp)\n"
"   move $t9, $a0\n"
"   jalr $t9\n"
"   sw $sp, %lo(snd_run_sp)($t0)\n"
"   .globl snd_sleep\nsnd_sleep:\n"
"   lui $t0, %hi(snd_run_sp)\n"
"   lw $sp, %lo(snd_run_sp)($t0)\n"
"   lw $s0, 16($sp)\n   lw $s1, 20($sp)\n   lw $s2, 24($sp)\n   lw $s3, 28($sp)\n"
"   lw $s4, 32($sp)\n   lw $s5, 36($sp)\n   lw $s6, 40($sp)\n   lw $s7, 44($sp)\n"
"   lw $fp, 48($sp)\n   lw $gp, 52($sp)\n   lw $ra, 56($sp)\n"
"   jr $ra\n"
"   addiu $sp, $sp, 64\n"
"   .end snd_run\n   .set pop\n");

unsigned int snd_run_sp;
extern void snd_thunk(void);

void snd_patch_import(unsigned int stub, int id) {
    unsigned int *w = (unsigned int *)stub;
    w[0] = 0x08000000 | (((unsigned int)snd_thunk >> 2) & 0x03FFFFFF);   /* j snd_thunk */
    w[1] = 0x24030000 | id;                                             /* li v1, id */
}

void snd_flush_code(void) {
    sceKernelDcacheWritebackAll();
    sceKernelIcacheInvalidateAll();
}

unsigned long long snd_usec(void) { return sceKernelGetSystemTimeWide(); }

/* ---- Pruebas (SND_DUMP=1 al enlazar) ----
 * sonido.raw: lo que sale, 44100 Hz estéreo de 16 bits. sonido.rec: cada paquete del juego con su hora, para repetirlo en
 * PC con snd_host. SND_LENTO=N: desde el cuadro de audio SND_DESDE, cada cuadro tarda N ms más, y uno de cada 40 tarda 300. */
#ifdef SND_DUMP
#include <pspiofilemgr.h>
#define SND_DESDE 350   /* poco antes de la selección de auto con el guion de menús */
#define RAW_N (1 << 17)
static unsigned char *g_raw;
static volatile unsigned int g_raw_w;
static int dump_thread(SceSize args, void *argp) {
    (void)args; (void)argp;
    char path[280];
    snprintf(path, sizeof path, "%s/sonido.raw", g_dir);
    int fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    for (unsigned int r = 0;;) {
        unsigned int n = g_raw_w - r;
        if (n < 0x8000) {
            sceKernelDelayThread(20000);
            continue;
        }
        sceIoWrite(fd, g_raw + r % RAW_N, 0x8000);
        r += 0x8000;
    }
    return 0;
}
static void dump_raw(const void *p, unsigned int n) {   /* n divide a RAW_N */
    if (!g_raw)
        return;
    memcpy(g_raw + g_raw_w % RAW_N, p, n);
    g_raw_w += n;
}
static void dump_rec(const void *pkt, const void *src, unsigned int size) {
    static int fd = -1;
    if (fd < 0) {
        char path[280];
        snprintf(path, sizeof path, "%s/sonido.rec", g_dir);
        fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
        unsigned int h[4] = { 0x43455253, snd_sreg_ee[30], snd_sreg_ee[31], snd_sreg_iop[31] };
        sceIoWrite(fd, h, 16);
        g_raw = g_cache + SND_CACHE_SIZE - RAW_N;   /* del final de la memoria de muestras */
        sceKernelStartThread(sceKernelCreateThread("volcado", dump_thread, 0x15, 0x2000, PSP_THREAD_ATTR_USER, NULL), 0, NULL);
    }
    unsigned int h[2] = { sceKernelGetSystemTimeLow(), size };
    sceIoWrite(fd, h, 8);
    sceIoWrite(fd, pkt, 0x40);
    if (size)
        sceIoWrite(fd, src, size);
}
#else
#define dump_raw(p, n) ((void)0)
#define dump_rec(k, p, n) ((void)0)
#endif

/* ---- Fallos del módulo ----
 * Lo llama la caja negra (crash_user, main.c) en el hilo que falló, antes de anotar nada. Si ese hilo estaba dentro del
 * módulo no vuelve: abandona la llamada y el juego sigue (ver enter en snd_irx.c). c: lo que dejó psp/crash/entry.S. */
int snd_self(void) { return sceKernelGetThreadId(); }

void snd_crash(volatile unsigned int *c) {
    const volatile unsigned int *r = c + 8;
    if (!snd_trap_on || snd_trap_on != snd_self())
        return;
    unsigned int sp = r[29];
    snd_irx_fault(c[1], r[31], c[2], r[2], (const unsigned int *)sp, sp & 3 || sp < 0x08800000 || sp > 0x0BFFFF00 ? 0 : 48);
    c[0] = 0;   /* la caja negra queda lista para el siguiente error */
    longjmp(snd_trap_buf, 1);
}

/* ---- Mezclador ---- */
#define OUT_N 1024                          /* muestras de salida por entrega: 23,2 ms, para aguantar los paros de 13 ms que
                                             * se midieron en la consola */
#define BLK 256                             /* muestras a 22050 Hz por bloque: 11,6 ms */
static volatile unsigned int g_mix_us, g_tick_us, g_mix_n, g_mix_max, g_cuts;
static volatile int g_voices_max;
static int g_started;
static SceUID g_mix_thid = -1;

static int mix_thread(SceSize args, void *argp) {
    (void)args; (void)argp;
    static short out[2][OUT_N * 2] __attribute__((aligned(64)));
    static short lo[BLK * 2] __attribute__((aligned(64)));
    int ch = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, OUT_N, PSP_AUDIO_FORMAT_STEREO);
    if (ch < 0) {
        psp_log("sonido: no hay canal de audio (%08x); la música avanza sin salida", ch);
        /* El módulo necesita que las voces avancen para pedir más datos. */
    }
    for (int k = 0;; k ^= 1) {
        for (int j = 0; j < OUT_N; j += 2 * BLK) {
            unsigned int t = sceKernelGetSystemTimeLow(), u;
            int irq = snd_me_block(out[k] + 2 * j, BLK);
            if (irq < 0) {
                irq = spu_mix(lo, BLK);
                spu_up2(lo, out[k] + 2 * j, BLK);
            }
            if (irq)
                snd_irx_spu_irq();
            u = sceKernelGetSystemTimeLow();
            snd_irx_tick();
            g_tick_us += sceKernelGetSystemTimeLow() - u;
            int a = spu_active();
            t = u - t;
            g_mix_us += t;
            g_mix_n++;
            if (t > g_mix_max)
                g_mix_max = t;
            if (a > g_voices_max)
                g_voices_max = a;
        }
        dump_raw(out[k], sizeof out[k]);
        if (ch < 0) {
            sceKernelDelayThread(OUT_N * 1000 / 44);
            continue;
        }
        if (g_started++ > 4 && sceAudioGetChannelRestLen(ch) == 0)
            g_cuts++;
        if (sceAudioOutputPannedBlocking(ch, PSP_AUDIO_VOLUME_MAX, PSP_AUDIO_VOLUME_MAX, out[k]) < 0)
            sceKernelDelayThread(OUT_N * 1000 / 44);
        if (snd_irx_dead) {
            psp_snd_on = 0;
            break;
        }
    }
    if (ch >= 0)
        sceAudioChRelease(ch);
    return 0;
}

/* ---- Registro ---- */
static unsigned int g_irx_us, g_irx_frames;

/* Avisa una vez por efecto si el juego pide uno que ningún banco cargado define. */
static void check_commands(const unsigned char *b) {
    static unsigned char seen[384 / 8];
    static unsigned int odd;
    int n = *(const int *)b;
    for (const unsigned char *c = b + 0x40; n > 0 && n <= 40; n--, c += 0x40) {
        unsigned int op = c[0], id = c[2] | c[3] << 8;
        if ((op == 3 || op == 0x13 || (op == 0x21 && c[1])) && id < 384) {
            if (g_image[0x12860 + id] == 0xFF && !(seen[id / 8] >> (id % 8) & 1)) {
                seen[id / 8] |= 1 << (id % 8);
                psp_log("sonido: efecto %u sin datos en los bancos cargados (comando %02x)", id, op);
            }
        } else if (op == 0 || op > 0x21) {
            if (!(odd >> (op & 31) & 1))
                psp_log("sonido: comando desconocido %02x", op);
            odd |= 1u << (op & 31);
        }
    }
}

static void stats(void) {
    static unsigned int last, music, ticks, run0;
    spu_voice *m = &spu_v[24];
    if (!music && m[0].state && m[1].state) {
        music = 1;
        psp_log("sonido: música en marcha, ADPCM estéreo a %d Hz, volumen %d/%d", m->pitch * 48000 / 4096, m[0].voll, m[1].volr);
    }
    unsigned int now = sceKernelGetSystemTimeLow();
    if (!last)
        last = now;
    if (now - last < 10000000)
        return;
    unsigned int span = now - last;
    last = now;
    SceKernelThreadRunStatus st;   /* tiempo de CPU del hilo, sin lo que le quitan otros hilos ni la espera del canal */
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    unsigned int run = sceKernelReferThreadRunStatus(g_mix_thid, &st) >= 0 ? st.runClocks.low - run0 : 0;
    run0 += run;
    unsigned int us = g_mix_us, n = g_mix_n, f = g_irx_frames ? g_irx_frames : 1;
    n = n ? n : 1;
    unsigned int per = (unsigned int)((unsigned long long)us * 10000 / ((unsigned long long)n * 11610));   /* centésimas de % */
    psp_log("sonido: mezcla %u us por bloque (%u.%02u %% de CPU, máx. %u), voces %d (máx. %d), notas %u, cortes %u, "
            "módulo %u us por cuadro, %u cuadros propios (%u us), sin atender %d, fallos %d, hilo %u.%u %% de CPU, reverberación %d (%u us)", us / n, per / 100, per % 100, g_mix_max, spu_active(), g_voices_max,
            spu_kon_count, g_cuts, g_irx_us / f, snd_irx_ticks - ticks, g_tick_us / (snd_irx_ticks - ticks + !(snd_irx_ticks - ticks)),
            snd_irx_unknown, snd_irx_faults, run / (span / 100), run / (span / 1000) % 10,
            spu_rv_mode, spu_rv_us / n);
    snd_me_log();
    spu_rv_us = 0;
    ticks = snd_irx_ticks;
    g_mix_us = g_tick_us = g_mix_n = g_mix_max = 0;
    g_voices_max = 0;
    g_irx_us = g_irx_frames = 0;
}

/* ---- Funciones del EE que hablaban con el IOP ---- */
static void (*g_handler)(void *);

void snd_ee_packet(unsigned int pkt) {
    if (g_handler)
        g_handler((void *)pkt);
}

/* Pasos de 1/60 s que duró el último cuadro del juego (de 1 a 30), para lo que el juego cuenta en cuadros. */
static int g_steps = 1;
int psp_audio_steps(void) { return g_steps; }

static void count_steps(void) {
    static unsigned int last, rest;
    unsigned int now = sceKernelGetSystemTimeLow(), d = now - last + rest;
    last = now;
    g_steps = d / 16667;
    rest = d % 16667;
    if (g_steps < 1) {
        g_steps = 1;
        rest = 0;
    } else if (g_steps > 30)
        g_steps = 30;
}

static int snd_load(void) {
    void *p = 0;
    int size = 0, r = sceKernelVolatileMemTryLock(0, &p, &size);
    if (r < 0 || !p || size < (int)MEM_SIZE) {
        if (r >= 0)
            sceKernelVolatileMemUnlock(0);
        SceUID b = sceKernelAllocPartitionMemory(PSP_MEMORY_PARTITION_USER, "sonido", PSP_SMEM_Low, MEM_SIZE, NULL);
        p = b >= 0 ? sceKernelGetBlockHeadAddr(b) : 0;
        psp_log("sonido: memoria volátil no disponible (%08x, %d KB); bloque propio %08x", r, size / 1024, b);
        if (!p)
            return -1;
        size = 0;
    }
    g_mem = p;
    unsigned char *file = g_mem + SPU_RAM_SIZE + SND_POOL_SIZE;
    int n = psp_iso_load("\\MODULES\\AUDIO.IRX;1", file, SND_IRX_FILE);
    r = snd_irx_load(file, n, (unsigned int)g_image, (unsigned int)g_mem + SPU_RAM_SIZE, SND_POOL_SIZE);
    psp_log("sonido: AUDIO.IRX %d bytes, carga %d, memoria en %p", n, r, p);
    if (r < 0)
        return -1;
    spu_init(g_mem);
    g_cache = g_mem + MEM_SIZE;
    if (size >= (int)(MEM_SIZE + SND_CACHE_SIZE))   /* solo si entró en la memoria volátil */
#ifdef SND_DUMP
        spu_cache(g_cache, SND_CACHE_SIZE - RAW_N);
#else
        spu_cache(g_cache, SND_CACHE_SIZE);
#endif
    return 0;
}

int iop_load_module(const char *name) {
    if (!strstr(name, "AUDIO.IRX"))
        return 0;
    if (!psp_snd_on)
        psp_snd_on = snd_load() == 0;
    return psp_snd_on ? 0 : -1;
}

void iop_sif_add_cmd_handler(int id, void *handler, int data) {
    (void)id; (void)data;
    g_handler = (void (*)(void *))handler;
}

void iop_sif_remove_cmd_handler(int id) {
    (void)id;
    g_handler = 0;
}

int sceSif_get_cmd_handler(int reg) { return snd_sreg_ee[reg & 31]; }

/* Registros compartidos. El 0x1F es el último que manda audio_iop_init: con él arranca el módulo. */
void iop_sif_send_init_cmd(int reg, int value, int intr) {
    static int started;
    (void)intr;
    snd_sreg_iop[reg & 31] = value;
    if (reg != 0x1F || started)
        return;
    started = 1;
    int r = psp_snd_on && value != 1 ? snd_irx_boot() : -9;
    SceUID t = -1;
    if (r == 0) {   /* por encima del juego (0x20) y del vigía (0x18) */
        t = g_mix_thid = sceKernelCreateThread("sonido", mix_thread, 0x14, 0x8000, PSP_THREAD_ATTR_USER, NULL);
        if (t >= 0)
            sceKernelStartThread(t, 0, NULL);
    }
    psp_log("sonido: arranque del módulo %d, memoria de IOP %08x+%x, hilo %08x", r, snd_sreg_ee[0x1E], snd_sreg_ee[0x1F], t);
    if (r < 0 || t < 0) {
        psp_snd_on = 0;
        snd_sreg_ee[0x1F] = 1;   /* "no hay audio" para audio_iop_init */
    }
}

/* Paquete y datos hacia el IOP. La copia y la respuesta son inmediatas, así que al volver el juego ya puede soltar
 * los datos (lo hace audio_iop_sif_handler cuando recibe el "aceptado"). */
int iop_sif_send_cmd_sync(int cid, void *pkt, int len, void *src, void *dst, unsigned int size, int wait, int intr) {
    (void)cid; (void)len; (void)wait; (void)intr;
    if (snd_irx_dead)
        psp_snd_on = 0;
    if (!psp_snd_on) {
        if (snd_irx_dead)   /* se apagó a medio juego: los trabajos en cola tienen que darse por aceptados */
            snd_irx_send((unsigned int)pkt);
        return 0;
    }
    const unsigned char *b = pkt;
    int frame = b[0x1C] == 2 && b[0x1D] == 5;
    if (size) {
        unsigned int d = (unsigned int)dst, lo = (unsigned int)g_mem + SPU_RAM_SIZE;
        if (d < lo || d + size > lo + SND_POOL_SIZE) {
            psp_log("sonido: destino fuera de la memoria de IOP: %08x+%x", d, size);
            return 0;
        }
        memcpy(dst, src, size);
        if (frame)
            check_commands(src);
    }
    dump_rec(pkt, src, size);
    unsigned int t = sceKernelGetSystemTimeLow();
    snd_irx_send((unsigned int)pkt);
    g_irx_us += sceKernelGetSystemTimeLow() - t;
    if (frame) {
        g_irx_frames++;
        count_steps();
        stats();
#ifdef SND_LENTO
        static int nf;
        if (++nf > SND_DESDE)
            sceKernelDelayThread((nf % 40 ? SND_LENTO : 300) * 1000);
#endif
    }
    return 1;
}
