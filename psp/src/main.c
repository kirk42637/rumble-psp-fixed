/* Arranque del port en PSP.
 * 1. Carga el segmento del ELF original (tu propio SLUS_201.74, junto al EBOOT) en ps2_image.
 * 2. Traduce los punteros de PS2 guardados en sus datos: a datos -> dentro de ps2_image,
 *    a funciones -> la función compilada para PSP.
 * 3. Llama a game_main en un hilo con pila grande. Todo se anota en log.txt junto al EBOOT. */
#include <pspkernel.h>
#include <psppower.h>
#include <psprtc.h>
#include <psputils.h>
#include <pspintrman.h>
SceUID kuKernelLoadModule(const char *path, int flags, SceKernelLMOption *option);   /* kubridge.S */
#include <pspctrl.h>
#include <pspdebug.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "platform.h"
#include "gs_mem.h"
#include "snd_me.h"
#include "version.h"   /* lo escribe link_game.py desde psp/VERSION */

PSP_MODULE_INFO("RumblePSP", 0, 0, 1);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_MAIN_THREAD_STACK_SIZE_KB(1024);
PSP_HEAP_SIZE_KB(-4096);

#define PS2_IMAGE_BASE 0x00100000u
#define PS2_IMAGE_END  0x0024B010u
#define PS2_TEXT_END   0x001D7BB8u
#define PS2_BSS_START  0x001EEF80u
#define PS2_GP         0x001F16F0u

extern unsigned char ps2_image[];
extern int game_main(unsigned int argc, unsigned int argv);

unsigned int psp_gp_base;
extern unsigned int psp_cd_reads;   /* overrides.c */
unsigned int psp_vu0_vi28;

char g_dir[256];   /* carpeta del EBOOT (la usa también overrides.c) */
static char g_log_path[300];

static char g_log_path_copy[300];   /* para detectar si alguien pisa g_log_path */

/* El log va a un buffer en RAM y el vigía lo guarda cada 2 s abriendo y cerrando el archivo: escribir en la Memory
 * Stick desde el juego lo frena, y lo que no se cierra se pierde si la consola se cuelga. En el arranque, antes de que
 * corra el vigía, cada línea se guarda al momento. */
static char g_log_buf[32768], g_log_out[32768];
static volatile int g_log_n, g_log_lost;
static volatile int g_log_direct = 1;

void psp_log_flush(void) {
    static volatile int busy;   /* la llaman varios hilos y g_log_out es uno: lo que quede sale en la siguiente */
    int st = sceKernelCpuSuspendIntr(), n = busy ? 0 : g_log_n, lost = g_log_lost;
    if (!n) {
        sceKernelCpuResumeIntr(st);
        return;
    }
    busy = 1;
    memcpy(g_log_out, g_log_buf, n);
    g_log_n = g_log_lost = 0;
    sceKernelCpuResumeIntr(st);
    SceUID fd = sceIoOpen(g_log_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd < 0) {
        busy = 0;
        return;
    }
    sceIoWrite(fd, g_log_out, n);
    if (lost) {
        char m[48];
        sceIoWrite(fd, m, snprintf(m, sizeof m, "(%d líneas perdidas)\n", lost));
    }
    sceIoClose(fd);
    busy = 0;
}

extern volatile unsigned int psp_frame;

void psp_log(const char *fmt, ...) {
    char buf[513];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf - 1, fmt, ap);
    va_end(ap);
    int n = strlen(buf);
    buf[n++] = '\n';
    int st = sceKernelCpuSuspendIntr();
    if (g_log_n + n <= (int)sizeof g_log_buf) {
        memcpy(g_log_buf + g_log_n, buf, n);
        g_log_n += n;
    } else
        g_log_lost++;
    sceKernelCpuResumeIntr(st);
    if (g_log_direct || psp_frame < 120)   /* arranque: línea por línea, por si la consola se apaga */
        psp_log_flush();
}

/* La PSP arranca con las excepciones de FPU encendidas (división entre cero, NaN, desborde) y la consola se cuelga donde
 * la PS2 sigue. Se apagan, y los números denormales pasan a cero como en PS2. Es por hilo. PPSSPP no lo imita. */
static void fpu_setup(void) {
    __asm__ volatile("ctc1 %0, $31" : : "r"(0x01000000));
}

static volatile const char *g_last_stub = "";
static volatile unsigned int g_stub_total;

void psp_stub_hit(const char *name, unsigned int ps2_addr, unsigned int *count) {
    g_last_stub = name;
    g_stub_total++;
    if (*count < 3)
        psp_log("stub %s (0x%08X) llamado desde %p", name, ps2_addr, __builtin_return_address(0));
    else if (*count == 3)
        psp_log("stub %s: más llamadas, ya no se anotan", name);
    (*count)++;
}

static void psp_bad_fn(void) {
    static unsigned int hits;
    if (hits++ < 3)
        psp_log("llamada a función PS2 sin equivalente en PSP (desde %p)", __builtin_return_address(0));
}

static unsigned int psp_fn_lookup_quiet(unsigned int ps2_addr) {
    int lo = 0, hi = psp_fn_table_len - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (psp_fn_table[mid].addr == ps2_addr)
            return (unsigned int)psp_fn_table[mid].fn;
        if (psp_fn_table[mid].addr < ps2_addr)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return 0;
}

unsigned int psp_fn_lookup(unsigned int ps2_addr) {
    unsigned int f = psp_fn_lookup_quiet(ps2_addr);
    if (f)
        return f;
    /* Anota quién pide la dirección (PC del llamador: traducir con addr.sh) solo las primeras 8 veces. */
    /* hasta 3 veces por dirección, 32 direcciones distintas */
    static unsigned int seen[32], cnt[32];
    unsigned int k = 0;
    while (k < 32 && seen[k] && seen[k] != ps2_addr)
        k++;
    if (k < 32 && !seen[k])
        seen[k] = ps2_addr;
    if (k < 32 && cnt[k]++ < 3)
        psp_log("psp_fn_lookup: 0x%08X no está en la tabla (llamador pc=%08x)", ps2_addr,
                (unsigned int)__builtin_return_address(0));
    return (unsigned int)psp_bad_fn;
}

/* COP0 Count de la PS2 corre a 294,912 MHz. */
unsigned int psp_cop0_read(int reg) {
    if (reg == 9) {
#ifdef PERFIL_A   /* perfil: el tiempo sale del número de cuadro (33 ms), para que dos corridas sean iguales */
        static unsigned int k;
        return psp_frame * 9830400u + k++ * 64;
#endif
        u64 tick;
        sceRtcGetCurrentTick(&tick);   /* microsegundos */
        return (unsigned int)(tick * 295);
    }
    return 0;
}

typedef struct {
    unsigned char ident[16];
    unsigned short type, machine;
    unsigned int version, entry, phoff, shoff, flags;
    unsigned short ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} Elf32Hdr;

typedef struct {
    unsigned int type, offset, vaddr, paddr, filesz, memsz, flags, align;
} Elf32Phdr;

static int load_ps2_elf(const char *path) {
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0) {
        psp_log("no encuentro %s (copia ahí el SLUS_201.74 de tu disco)", path);
        return -1;
    }
    Elf32Hdr eh;
    sceIoRead(fd, &eh, sizeof eh);
    if (memcmp(eh.ident, "\x7f" "ELF", 4) != 0) {
        psp_log("%s no es un ELF", path);
        sceIoClose(fd);
        return -1;
    }
    int loaded = 0;
    for (int i = 0; i < eh.phnum; i++) {
        Elf32Phdr ph;
        sceIoLseek32(fd, eh.phoff + i * eh.phentsize, PSP_SEEK_SET);
        sceIoRead(fd, &ph, sizeof ph);
        if (ph.type != 1 || ph.filesz == 0)
            continue;
        if (ph.vaddr < PS2_IMAGE_BASE || ph.vaddr + ph.memsz > PS2_IMAGE_END) {
            psp_log("segmento fuera de rango: 0x%08X+0x%X", ph.vaddr, ph.memsz);
            continue;
        }
        sceIoLseek32(fd, ph.offset, PSP_SEEK_SET);
        sceIoRead(fd, ps2_image + (ph.vaddr - PS2_IMAGE_BASE), ph.filesz);
        loaded += ph.filesz;
    }
    sceIoClose(fd);
    /* El _start original limpia el bss antes de main. */
    memset(ps2_image + (PS2_BSS_START - PS2_IMAGE_BASE), 0, PS2_IMAGE_END - PS2_BSS_START);
    psp_log("ELF cargado: %d bytes en ps2_image=%p", loaded, ps2_image);
    return 0;
}

/* Heurística: una palabra alineada dentro del rango del ELF se toma como puntero. */
void idioma_init(void);   /* idioma.c */
static void fix_pointers(void) {
    unsigned int *w = (unsigned int *)(ps2_image + (PS2_TEXT_END - PS2_IMAGE_BASE));
    unsigned int *end = (unsigned int *)(ps2_image + (PS2_BSS_START - PS2_IMAGE_BASE));
    int data_ptrs = 0, fn_ptrs = 0, fn_missing = 0;
    /* Microcódigo de VU1 (cadena DMA con MPG en 0x001D8730, 723 quadwords más la etiqueta): son instrucciones, no
     * punteros. Traducirlas rompía 7 instrucciones con bits parecidos a una dirección. */
    unsigned int *mc0 = (unsigned int *)(ps2_image + (0x001D8730 - PS2_IMAGE_BASE));
    unsigned int *mc1 = mc0 + (1 + 723) * 4;
    /* Letra incluida en el ejecutable (FNTS en 0x001DC7C0, 0x3C52 bytes): 42 grupos de píxeles parecen direcciones y
     * traducirlos manchaba letras y tres filas de su tabla de anchos. */
    unsigned int *fnt0 = (unsigned int *)(ps2_image + (0x001DC7C0 - PS2_IMAGE_BASE)), *fnt1 = fnt0 + (0x3C52 + 3) / 4;
    /* Trozos de texto cuyas letras parecen una dirección ("%s!" = 0x00217325). El de 0x1E937C es el formato del puntaje
     * de las acrobacias: traducirlo cerraba el juego al aterrizar una en los desafíos. */
    static const unsigned int text[] = { 0x1E928C, 0x1E92A0, 0x1E92D0, 0x1E92F0, 0x1E933C, 0x1E9348, 0x1E935C, 0x1E937C,
                                         0x1E95DC, 0 };
    const unsigned int *t = text;
    for (; w < end; w++) {
        if (*t && w == (unsigned int *)(ps2_image + (*t - PS2_IMAGE_BASE))) {
            t++;
            continue;
        }
        if (w >= mc0 && w < mc1) {
            w = mc1 - 1;
            continue;
        }
        if (w >= fnt0 && w < fnt1)
            continue;
        unsigned int v = *w;
        if (v >= PS2_IMAGE_BASE && v < PS2_TEXT_END) {
            unsigned int f = psp_fn_lookup_quiet(v);
            if (f) { *w = f; fn_ptrs++; } else fn_missing++;
        } else if (v >= PS2_TEXT_END && v < PS2_IMAGE_END) {
            *w = (unsigned int)ps2_image + (v - PS2_IMAGE_BASE);
            data_ptrs++;
        }
    }
    psp_log("punteros traducidos: %d a datos, %d a funciones; %d al medio de una función (tablas de switch, se ignoran)",
            data_ptrs, fn_ptrs, fn_missing);
}

static volatile int g_resumed;
static int power_cb(int a, int info, void *c) {
    if (info & PSP_POWER_CB_RESUME_COMPLETE) g_resumed = 1;
    return 0;
}

void guardar_salir(void);   /* guardar.c */
static int exit_cb(int a, int b, void *c) {
    extern void psp_present_off(void);   /* presenta.inc */
    guardar_salir();
    psp_log_flush();
    psp_present_off();
    snd_me_halt();
    sceKernelExitGame();
    return 0;
}

static int cb_thread(SceSize args, void *argp) {
    int id = sceKernelCreateCallback("exit", exit_cb, NULL);
    sceKernelRegisterExitCallback(id);
    id = sceKernelCreateCallback("power", power_cb, NULL);
    scePowerRegisterCallback(-1, id);
    sceKernelSleepThreadCB();
    return 0;
}

/* Globales del juego que se vigilan en el log (dirección de PS2 y nombre). Agregar aquí para seguir uno. */
static const struct { unsigned int addr; const char *name; } g_watch[] = {
    { 0x001EB0A8, "g_scene_mgr" },
};

void psp_watch_log(const char *when) {
    char buf[300];
    int n = 0;
    for (unsigned k = 0; k < sizeof g_watch / sizeof g_watch[0]; k++)
        n += snprintf(buf + n, sizeof buf - n, " %s=%08x", g_watch[k].name,
                      *(unsigned int *)(ps2_image + (g_watch[k].addr - PS2_IMAGE_BASE)));
    psp_log("[vigilar] %s:%s", when, buf);
}

static volatile const char *g_last_fn = "";
static volatile unsigned int g_fn_total;
const char *volatile psp_ring[16];      /* últimas funciones llamadas (traza ligera) */
volatile unsigned int psp_ring_i;
volatile unsigned int psp_frame;        /* cuadros dibujados (gs_psp.c) */

void psp_trace(const char *name, unsigned int *hits) {
    psp_ring[psp_ring_i++ & 15] = name;
    g_last_fn = name;
    g_fn_total++;
    if (*hits < 2)
        psp_log("> %s", name);
    (*hits)++;
}

#ifdef ALIGN_CHECK
/* La PSP real se cae con un acceso desalineado y PPSSPP no: con PSP_OPT="-O2 -fsanitize=alignment" en build_game.py y
 * link_game.py, el compilador llama aquí antes de cada acceso sospechoso. Cada sitio se anota una vez. */
typedef struct { const char *file; unsigned int line, col; const void *type; unsigned char log_align, kind; } AlignData;
__attribute__((no_sanitize("undefined")))
void __ubsan_handle_type_mismatch_v1(AlignData *d, unsigned int p) {
    unsigned int a = 1u << d->log_align;
    if (a > 4) a = 4;   /* más de una palabra solo importa en lv.q/sv.q */
    if (!(p & (a - 1)) || d->col == ~0u)
        return;
    psp_log("DESALINEADO %s:%u:%u dirección %08x (tipo de %u bytes, acceso %d)", d->file, d->line, d->col, p, 1u << d->log_align, d->kind);
    d->col = ~0u;
}
#endif

static SceUID g_main_thid = -1;

/* Vigía: cada 2 s mira si el cuadro avanzó. Si se detuvo, vuelca las últimas funciones llamadas, el último stub y
 * el estado de carga; si no, deja una línea corta cada 10 s. */
static int watchdog_thread(SceSize args, void *argp) {
    unsigned int last_frame = ~0u, tick = 0, stuck_logs = 0;
    fpu_setup();
    memcpy(g_log_path_copy, g_log_path, sizeof g_log_path);
    for (;;) {
        sceKernelDelayThread(2000000);
        psp_log_flush();
        scePowerTick(0);   /* que no se apague la pantalla ni se duerma */
        tick++;
        unsigned int f = psp_frame;
        if (g_log_path_copy[0] && memcmp(g_log_path_copy, g_log_path, sizeof g_log_path)) {
            psp_log("[vigía] ¡g_log_path pisado! ahora: %.40s", g_log_path);
            memcpy(g_log_path, g_log_path_copy, sizeof g_log_path);
        }
        const unsigned char *gp = (const unsigned char *)psp_gp_base;
        if (tick == 1)
            psp_log("[vigía] memoria del juego: %d KB en %08x", *(const int *)(gp - 0x2768) / 1024, *(const unsigned int *)(gp - 0x2764));
        if (f == last_frame) {
            if (stuck_logs++ < 3) {
                char buf[400];
                int n = 0;
                unsigned int ri = psp_ring_i;
                for (int k = 1; k <= 16 && n < (int)sizeof buf - 40; k++) {
                    const char *nm = psp_ring[(ri - k) & 15];
                    if (nm)
                        n += snprintf(buf + n, sizeof buf - n, "%s%s", k > 1 ? " < " : "", nm);
                }
                psp_log("[vigía] cuadro detenido en %u. Últimas funciones: %s", f, n ? buf : "(ninguna)");
                SceKernelThreadInfo ti;
                ti.size = sizeof ti;
                if (g_main_thid >= 0 && sceKernelReferThreadStatus(g_main_thid, &ti) == 0)
                    psp_log("[vigía] hilo del juego: estado %d (1 corre, 2 listo, 4 espera), espera tipo %d id %x",
                            ti.status, ti.waitType, ti.waitId);
                psp_log("[vigía] stubs: %u (último %s); carga: estado %d, lecturas CD %u", g_stub_total,
                        (const char *)g_last_stub, gp[0xaf4], psp_cd_reads);
            }
        } else {
            stuck_logs = 0;
            if (tick % 5 == 0)
                psp_watch_log("vigía"),
                psp_log("[vigía] cuadro %u, stubs %u (último %s), carga: estado %d, lecturas CD %u, pila libre %d KB, memoria libre %d KB",
                        f, g_stub_total, (const char *)g_last_stub, gp[0xaf4], psp_cd_reads,
                        sceKernelGetThreadStackFreeSize(g_main_thid) / 1024, (int)sceKernelTotalFreeMemSize() / 1024);
        }
        last_frame = f;
    }
    return 0;
}

static int game_thread(SceSize args, void *argp) {
    psp_log("game_main: inicio");
    int r = game_main(0, 0);
    psp_log("game_main terminó con %d", r);
    psp_log_flush();
    return 0;
}

/* Muestras para cuelgues de la consola entera (ni excepción ni log.txt): en carrera, cada segundo (o cada 100 ms si no avanza), guarda cuadro, etapa,
 * programa de VU1, últimas funciones y batería en caja.bin, un anillo de 128 sectores que se escribe de inmediato.
 * Se lee con psp/tools/caja.py. Mientras el cuadro avanza basta una muestra cada 200 ms: cada una frena al juego. Aquí no va la pila
 * libre: el sistema recorre el megabyte entero para medirla (varios milisegundos y la caché vacía). */
volatile int psp_stage, psp_in_race;   /* 1 lógica, 2 cadena DMA, 3 espera del GE, 4 vblank (gs_psp.c) */
extern unsigned int psp_vu1_pc;         /* programa de VU1 en curso (ffff: ninguno) */

static int sampler_thread(SceSize args, void *argp) {
    fpu_setup();
    static char __attribute__((aligned(64))) s[512];
    char path[300];
    snprintf(path, sizeof path, "%s/caja.bin", g_dir);
    SceUID fd = -1;
    unsigned int t0 = sceKernelGetSystemTimeLow();
    int volt = 0, pct = 0, temp = 0;
    for (unsigned int k = 0, seen = 0, ticks = 0;; ) {   /* una por segundo; cada 100 ms solo si el cuadro no avanza */
        sceKernelDelayThread(100000);                   /* cada escritura en la memoria le quita tiempo al juego */
        const int stuck = psp_frame == seen;
        seen = psp_frame;
        if (!psp_in_race || (++ticks < 10 && !stuck))
            continue;
        ticks = 0;
        if (fd < 0) {
            fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
            if (fd < 0)
                return 0;
            memset(s, 0, sizeof s);
            for (int i = 0; i < 128; i++)
                sceIoWrite(fd, s, sizeof s);
        }
        if (k % 20 == 0) {
            volt = scePowerGetBatteryVolt();
            pct = scePowerGetBatteryLifePercent();
            temp = scePowerGetBatteryTemp();
        }
        memset(s, 0, sizeof s);
        int n = snprintf(s, sizeof s, "#%u %u ms cuadro %u etapa %d vu %03x bat %d mV %d%% %d C:", k,
                         (sceKernelGetSystemTimeLow() - t0) / 1000, psp_frame, psp_stage, psp_vu1_pc, volt, pct, temp);
        unsigned int ri = psp_ring_i;
        for (int j = 1; j <= 16 && n < (int)sizeof s - 48; j++) {
            const char *nm = psp_ring[(ri - j) & 15];
            if (nm)
                n += snprintf(s + n, sizeof s - n, " %.40s", nm);
        }
        sceIoLseek32(fd, (k++ & 127) * 512, PSP_SEEK_SET);
        sceIoWrite(fd, s, sizeof s);
        sceIoSync("ms0:", 0);
    }
}

/* Caja negra: psp/crash/entry.S deja aquí los registros (el orden está allá) y sigue en crash_user, en este mismo hilo. */
static volatile unsigned int g_crash[1024] __attribute__((aligned(64)));
static jmp_buf g_crash_back;
static volatile int g_crash_test;
extern int psp_snd_on;   /* snd_psp.c */

static void crash_user(void) {
    static char b[4096];
    const volatile unsigned int *c = g_crash, *r = c + 8;
    int n = 0;
    extern void snd_crash(volatile unsigned int *c);
    fpu_setup();
    if (c[0] == 1 && !g_crash_test)
        snd_crash(g_crash);   /* error dentro del módulo de audio: se anota en log.txt y el juego sigue */
    if (c[0] > 3)
        for (;;)
            sceKernelDelayThread(1000000);
    if (c[0] == 1) {
        n = snprintf(b, sizeof b, "EPC %08x RA %08x\ncause %08x badvaddr %08x status %08x fcsr %08x\nps2_image %08x cuadro %u hilo %08x\n",
                     c[1], r[31], c[2], c[3], c[4], c[5], (unsigned)ps2_image, psp_frame, sceKernelGetThreadId());
        for (int i = 0; i < 32; i++)
            n += snprintf(b + n, sizeof b - n, "r%d %08x%c", i, r[i], (i & 3) == 3 ? '\n' : ' ');
        n += snprintf(b + n, sizeof b - n, "funciones:");
        unsigned int ri = psp_ring_i;
        for (int k = 1; k <= 16; k++)
            if (psp_ring[(ri - k) & 15])
                n += snprintf(b + n, sizeof b - n, " %.60s", psp_ring[(ri - k) & 15]);
        n += snprintf(b + n, sizeof b - n, "\npila:");
        unsigned int sp = r[29], text = (unsigned)&crash_user & 0xFF000000;
        if (sp >= 0x08800000 && sp < 0x0C000000 - 1024 && !(sp & 3))   /* posibles direcciones de retorno */
            for (int i = 0; i < 256 && n < (int)sizeof b - 700; i++) {
                unsigned int v = ((unsigned int *)sp)[i];
                if (v >= text && v < (unsigned)ps2_image && !(v & 3))
                    n += snprintf(b + n, sizeof b - n, " %08x", v);
            }
        n += snprintf(b + n, sizeof b - n, "\n\n");
        char path[300];
        snprintf(path, sizeof path, "%s/crash.log", g_dir);
        SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
        if (fd >= 0) {
            sceIoWrite(fd, b, n);
            sceIoClose(fd);
        }
        if (g_crash_test)
            longjmp(g_crash_back, 1);
        SceKernelThreadInfo ti;
        ti.size = sizeof ti;
        if (g_main_thid >= 0 && sceKernelGetThreadId() != g_main_thid && sceKernelReferThreadStatus(0, &ti) == 0) {
            /* Falló un hilo auxiliar: el juego puede seguir sin él. */
            psp_log("[fallo] hilo %s en %08x: quedó en crash.log y el juego sigue sin él", ti.name, c[1]);
            if (!strcmp(ti.name, "sonido"))
                psp_snd_on = 0;
            if (!strcmp(ti.name, "vigia"))
                g_log_direct = 1;
            g_crash[0] = 0;
            sceKernelExitThread(0);
        }
        psp_log_flush();
    }
    pspDebugScreenInit();
    pspDebugScreenPuts("\n  Rumble PSP: the game crashed.\n  Details were saved to crash.log.\n\n");
    b[n < 700 ? n : 700] = 0;
    pspDebugScreenPuts(b);
    pspDebugScreenPuts("\n\n  X: back to the PSP menu\n");
    for (;;) {
        SceCtrlData p;
        sceCtrlPeekBufferPositive(&p, 1);
        if (p.Buttons & PSP_CTRL_CROSS) {
            snd_me_halt();
            sceKernelExitGame();
        }
        sceKernelDelayThread(50000);
    }
}

/* En qué se le va el tiempo al procesador, según sus propios contadores (los suma psp/crash/main.c). Desde el aviso anterior. */
static volatile unsigned int g_hw[20];
void psp_hw_log(void) {
    static unsigned int was[20];
    unsigned int d[20];
    for (int i = 0; i < 20; i++) { d[i] = g_hw[i] - was[i]; was[i] += d[i]; }
    if (!d[0] || !d[2]) return;
    const float pc = 100.0f / d[2], m = 16e-6f / d[0];   /* % de los ciclos; millones por segundo */
    psp_log("cpu: %u s, %.0f MHz; %% de ciclos: propios %.1f, memoria %.1f, cop %.1f, vfpu %.1f, dormido %.1f | por segundo (millones): bus %.2f, "
            "sin caché lee %.2f escribe %.2f, con caché lee %.1f escribe %.1f, fallos código %.3f datos %.3f, bajadas %.3f, fpu %.1f, vfpu %.1f",
            d[0], d[2] * m, d[3] * pc, d[4] * pc, d[5] * pc, d[6] * pc, d[7] * pc, d[8] * m, d[9] * m, d[10] * m, d[11] * m, d[12] * m,
            d[13] * m, d[14] * m, d[15] * m, d[17] * m, d[18] * m);
}

/* Memoria de video: bit 0, los 4 MB están abiertos y la mitad de arriba es memoria aparte; el resto cuenta las veces que se
 * pidieron, porque al volver de reposo hay que pedirlos otra vez y volver a llenar esa mitad (gs_mem_frame). */
int psp_vram_4mb;
static void vram_open(void) {
    static int res[16] __attribute__((aligned(64)));
    char path[300];
    snprintf(path, sizeof path, "%s/rumble_vram.prx", g_dir);
    volatile int *r = (volatile int *)((unsigned int)res | 0x40000000);
    sceKernelDcacheWritebackInvalidateRange(res, sizeof res);
    r[0] = -1, r[1] = 0;
    int *arg = (int *)r, st = 0, ok = 0;
    SceUID m = kuKernelLoadModule(path, 0, NULL);
    int s = m >= 0 ? sceKernelStartModule(m, sizeof arg, &arg, &st, NULL) : m;
    if (r[1] && r[0] >= 0) {   /* con 2 MB, la mitad de arriba es un espejo de la de abajo */
        volatile unsigned int *lo = (volatile unsigned int *)(0x44000000 + GS_VRAM_FREE), *hi = lo + 0x200000 / 4;
        unsigned int a = *lo;
        *hi = 0x5AA51234;
        *lo = 0xC33C8765;
        ok = *hi == 0x5AA51234 && *lo == 0xC33C8765;
        *lo = a;
    }
    psp_vram_4mb = ((psp_vram_4mb >> 1) + 1) << 1 | ok;
    psp_log("video: %s (módulo %08x, inicio %08x, función %s, resultado %08x)", ok ? "4 MB" : "2 MB", (unsigned)m, (unsigned)s,
            r[1] ? "sí" : "no", (unsigned)r[0]);
}
/* Desde el hilo del juego, una vez por cuadro. */
void psp_vram_check(void) {
    if (!g_resumed) return;
    g_resumed = 0;
    vram_open();
    snd_me_resume();
}

static void crash_box_load(void) {
    char path[300];
    snprintf(path, sizeof path, "%s/rumble_crash.prx", g_dir);
    static unsigned int args[3];
    const int emu = sceIoDevctl("kemulator:", 3, NULL, 0, NULL, 0) == 0;
    args[0] = (unsigned int)g_crash, args[1] = (unsigned int)crash_user, args[2] = emu ? 0 : (unsigned int)g_hw;
    SceUID m = kuKernelLoadModule(path, 0, NULL);
    int st = 0, r = m >= 0 ? sceKernelStartModule(m, sizeof args, args, &st, NULL) : m;
    psp_log(r >= 0 ? "caja negra cargada (%08x, inicio %d)" : "caja negra no disponible (%08x, inicio %d)", r, st);
    /* Autoprueba en la consola, una sola vez: un error a propósito, para saber si queda anotado. Si funciona, el
     * arranque sigue. PPSSPP no tiene excepciones de procesador, así que ahí se salta. */
    if (r < 0 || emu)
        return;
    snprintf(path, sizeof path, "%s/prueba_caja3.txt", g_dir);
    SceIoStat io;
    if (sceIoGetstat(path, &io) >= 0)
        return;
    SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT, 0777);
    if (fd < 0)
        return;
    sceIoWrite(fd, "autoprueba hecha\n", 17);
    sceIoClose(fd);
    psp_log("autoprueba de la caja negra: error a propósito");
    g_crash_test = 1;
    if (!setjmp(g_crash_back)) {
        __asm__ volatile("lw $2, 1($0)" ::: "$2");
        psp_log("autoprueba: el error no detuvo al juego");
    } else
        psp_log("autoprueba: la caja negra funciona");
    g_crash_test = 0;
    g_crash[0] = 0;
    fpu_setup();
}

int main(int argc, char **argv) {
    fpu_setup();
    scePowerSetClockFrequency(333, 333, 166);   /* CPU al máximo: el juego es pesado */
    SceUID cb = sceKernelCreateThread("cb", cb_thread, 0x11, 0xFA0, 0, NULL);
    if (cb >= 0)
        sceKernelStartThread(cb, 0, NULL);

    strncpy(g_dir, argc > 0 ? argv[0] : "ms0:/PSP/GAME/RUMBLEPSP/EBOOT.PBP", sizeof g_dir - 1);
    char *slash = strrchr(g_dir, '/');
    if (slash)
        *slash = 0;
    snprintf(g_log_path, sizeof g_log_path, "%s/log.txt", g_dir);
    char before[300];   /* el de la vez anterior se conserva: suele ser el del cierre */
    snprintf(before, sizeof before, "%s/log_previous.txt", g_dir);
    sceIoRemove(before);
    sceIoRename(g_log_path, before);
    sceIoRemove(g_log_path);
    psp_log("Rumble PSP " PORT_VERSION ": start. Folder %s", g_dir);
    psp_log("firmware %08x, CPU %d MHz, bus %d MHz, memoria libre %d KB (bloque mayor %d KB)", sceKernelDevkitVersion(),
            scePowerGetCpuClockFrequencyInt(), scePowerGetBusClockFrequencyInt(), (int)sceKernelTotalFreeMemSize() / 1024,
            (int)sceKernelMaxFreeMemSize() / 1024);
    crash_box_load();
    vram_open();

    char elf[300];
    snprintf(elf, sizeof elf, "%s/SLUS_201.74", g_dir);
    if (load_ps2_elf(elf) == 0) {
        psp_gp_base = (unsigned int)ps2_image + (PS2_GP - PS2_IMAGE_BASE);
        fix_pointers();
        idioma_init();
        psp_watch_log("tras cargar");
        g_main_thid = sceKernelGetThreadId();
        SceUID w = sceKernelCreateThread("vigia", watchdog_thread, 0x18, 0x4000, PSP_THREAD_ATTR_USER, NULL);
        if (w >= 0)
            sceKernelStartThread(w, 0, NULL);
        g_log_direct = w < 0;
        SceUID c = sceKernelCreateThread("muestras", sampler_thread, 0x12, 0x2000, PSP_THREAD_ATTR_USER, NULL);
        if (c >= 0)
            sceKernelStartThread(c, 0, NULL);
#ifdef ALIGN_CHECK
        g_log_direct = 1;
#endif
        game_thread(0, NULL);
    }
    psp_log("fin");
    sceKernelSleepThread();
    return 0;
}
