/* IOP mínimo para el módulo de audio del juego.
 *
 * Cómo funciona el original: el EE manda paquetes de 0x40 bytes por SIF. En +0x1C va el estado (2 trabajo nuevo,
 * 3 aceptado), +0x1D el tipo, +0x1E la casilla, +0x10 el origen, +0x14 el tamaño y +0x20 el destino en memoria del IOP.
 * Tipos: 0 Cvkh, 1 Cvkb, 2 Cshd, 3 VAGM (música), 4 VAGB (locución), 5 comandos del cuadro, 6 control, 7 música para
 * el canal de voz. El módulo contesta "aceptado" al leer cada uno, y tras el 5 actualiza todo y manda su respuesta.
 *
 * Formatos (los interpreta el propio módulo):
 *  - Cshd: u16 versión 7. Tabla de efectos: categoría de volumen, prioridad y variaciones que apuntan a un programa
 *    del banco.
 *  - Cvkh: cabecera de banco. Programas y muestras: desplazamiento en el Cvkb, tono, ADSR y volumen.
 *  - Cvkb: cuerpo del banco, ADPCM de Sony (16 bytes = 28 muestras) que se copia a la RAM del SPU2.
 *  - Ceng: u16 2, u8 1; +8 inicio del Cvkh, +0xC su tamaño, +0x10 tamaño del Cvkb que le sigue. Uno por auto.
 *  - VAGM/VAGB: 0x40 de cabecera (+4 tamaño, +0x14 total de bloques, +0x16 número de bloque) y hasta 0x5FC0 de ADPCM.
 */
#include "snd_irx.h"
#include "snd_spu.h"
#include "platform.h"
#include <stdio.h>
#include <string.h>

unsigned int snd_sreg_ee[32], snd_sreg_iop[32];
int snd_irx_unknown;

static unsigned int g_base, g_pool, g_pool_end, g_pool_top;
static int g_live, g_extra, g_fails;   /* el juego manda cuadros; cuadro propio en curso; fallos recientes */
static volatile int g_trans_pending, g_trans_inside;
static unsigned int g_entry, g_thread, g_ee_handler, g_vblank, g_irq_cb, g_trans_cb;
static volatile int g_wake;

#define RD32(a) (*(unsigned int *)SND_P(a))

/* Funciones importadas: biblioteca, número de función en ella y quién la atiende. */
static const struct { char lib[9]; unsigned char ord, id; } k_imp[] = {
    { "sysmem", 4, IMP_ALLOC }, { "sysmem", 5, IMP_FREE },
    { "intrman", 6, IMP_ZERO }, { "intrman", 7, IMP_INTR_OFF }, { "intrman", 17, IMP_ZERO }, { "intrman", 18, IMP_ZERO },
    { "loadcore", 5, IMP_ZERO },
    { "sifcmd", 4, IMP_ZERO }, { "sifcmd", 5, IMP_ZERO }, { "sifcmd", 6, IMP_GETSREG }, { "sifcmd", 8, IMP_ZERO },
    { "sifcmd", 10, IMP_ADDCMD }, { "sifcmd", 11, IMP_ZERO }, { "sifcmd", 12, IMP_SENDCMD }, { "sifcmd", 13, IMP_SENDCMD },
    { "sifman", 8, IMP_DMASTAT }, { "stdio", 4, IMP_PRINTF }, { "sysclib", 13, IMP_MEMMOVE },
    { "thbase", 4, IMP_THCREATE }, { "thbase", 6, IMP_ZERO }, { "thbase", 20, IMP_ONE }, { "thbase", 24, IMP_SLEEP },
    { "thbase", 26, IMP_WAKEUP }, { "thbase", 33, IMP_ZERO }, { "thbase", 34, IMP_SYSTIME }, { "thbase", 40, IMP_CLOCK2US },
    { "vblank", 8, IMP_VBLANK }, { "vblank", 9, IMP_ZERO },
    { "libsd", 4, IMP_ZERO }, { "libsd", 5, IMP_SETPARAM }, { "libsd", 6, IMP_GETPARAM }, { "libsd", 7, IMP_SETSWITCH },
    { "libsd", 8, IMP_GETSWITCH }, { "libsd", 9, IMP_SETADDR }, { "libsd", 10, IMP_GETADDR }, { "libsd", 11, IMP_COREATTR },
    { "libsd", 16, IMP_BATCH }, { "libsd", 17, IMP_VOICETRANS }, { "libsd", 21, IMP_TRANSCB }, { "libsd", 22, IMP_IRQCB },
    { "libsd", 23, IMP_REVERB },
};

static int find_import(const char *lib, unsigned int ord) {
    for (unsigned int i = 0; i < sizeof k_imp / sizeof k_imp[0]; i++)
        if (k_imp[i].ord == ord && !strncmp(k_imp[i].lib, lib, 8))
            return k_imp[i].id;
    psp_log("sonido: el módulo pide %.8s:%u, no se atiende", lib, ord);
    return IMP_UNKNOWN;
}

static unsigned int f32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (unsigned int)p[3] << 24; }

/* Bucle principal del módulo dentro del texto: se vuelve a entrar por aquí cada vez que lo despiertan. */
#define IRX_LOOP 0x8EB8

/* ---- Arreglos al módulo ----
 * Cada nota apunta a su programa en voz+0x1C. Cuando quedan pocas voces, el repartidor (0xD7E8) le quita una a otro
 * sonido; si todavía había alguna libre, no le avisa al dueño, que la sigue tratando como suya. Al volver a repartirla
 * voz+0x1C queda en 0 hasta que suena, y los motores ni siquiera lo llenan: el dueño anterior actualiza su volumen y lee
 * las direcciones 0 y 2. En el IOP eso es RAM y no pasa nada; en la PSP es una excepción que cierra el juego.
 *  - 0xDCA0 (tono y volumen de una nota): sin programa no hace nada. La música y las locuciones tampoco lo tienen, pero
 *    van con tono fijo (0x10000) y no lo leen: esas siguen.
 *  - 0xA018 (empezar una nota): si la variación no tiene programa, o el dueño ya perdió la voz y llega un 0, falla como
 *    cuando no hay voz.
 *  - 0xD914 (quitar una voz con otras libres): avisa al dueño igual que cuando no queda ninguna. */
#ifndef SND_ORIGINAL    /* solo para reproducir el fallo en PC */
#define IRX_STUB 0x16BB0
static const struct { unsigned int at, was, now; } k_fix[] = {
    { 0xDCA0, 0x27BDFFE8, 0x27BDFFE8 },     /* addiu sp,sp,-24 */
    { 0xDCA4, 0xAFB00010, 0x8C82001C },     /* lw v0,28(a0) */
    { 0xDCA8, 0x00808021, 0xAFBF0014 },     /* sw ra,20(sp) */
    { 0xDCAC, 0x00052C00, 0x14400002 },     /* bnez v0,0xDCB8 */
    { 0xDCB0, 0x00052C03, 0x3C020001 },     /* lui v0,1 */
    { 0xDCB4, 0x00063400, 0x14E20008 },     /* bne a3,v0,0xDCD8 */
    { 0xDCB8, 0xAFBF0014, 0xAFB00010 },     /* sw s0,16(sp) */
    { 0xDCC0, 0x00063403, 0x00808021 },     /* move s0,a0 */

    { 0xA08C, 0x00072C00, 0x00E02821 },     /* move a1,a3 (0xDBF0 ya extiende el signo) */
    { 0xA090, 0x00083400, 0x01003021 },     /* move a2,t0 */
    { 0xA098, 0x00052C03, 0x00021080 },     /* sll v0,v0,2 */
    { 0xA09C, 0x00021080, 0x00821021 },     /* addu v0,a0,v0 */
    { 0xA0A0, 0x00821021, 0x8C420000 },     /* lw v0,0(v0) */
    { 0xA0A4, 0x8C420000, 0x0009100A },     /* movz v0,zero,t1 */
    { 0xA0A8, 0x00063403, 0x10400005 },     /* beqz v0,0xA0C0 */
    { 0xA0AC, 0xAD22001C, 0x8FA7002C },     /* lw a3,44(sp) */
    { 0xA0B0, 0x8FA7002C, 0xAD22001C },     /* sw v0,28(t1) */
};
static const unsigned int k_stub[] = {
    0x27BDFFE8, 0xAFBF0010, 0x8C820020, 0xAFA40014,     /* addiu sp,-24; sw ra,16(sp); lw v0,32(a0); sw a0,20(sp) */
    0x10400003, 0x00000000, 0x0040F809, 0x00000000,     /* beqz v0,+3; nop; jalr v0; nop */
    0x8FA40014, 0x8FBF0010, 0, 0x27BD0018,              /* lw a0,20(sp); lw ra,16(sp); j 0xDD60; addiu sp,24 */
};

static int fix_module(unsigned char *m, unsigned int image) {
    unsigned int n = sizeof k_fix / sizeof k_fix[0], bad = 0;
    for (unsigned int i = 0; i < n; i++)
        if (f32(m + k_fix[i].at) != k_fix[i].was) {
            psp_log("sonido: +%05x tiene %08x y no %08x", k_fix[i].at, f32(m + k_fix[i].at), k_fix[i].was);
            bad++;
        }
    if (bad || f32(m + 0xD914) != (0x0C000000 | ((image + 0xDD60) >> 2 & 0x03FFFFFF)))
        return -5;
    for (unsigned int i = 0; i < n; i++)
        *(unsigned int *)(m + k_fix[i].at) = k_fix[i].now;
    memcpy(m + IRX_STUB, k_stub, sizeof k_stub);
    *(unsigned int *)(m + IRX_STUB + 40) = 0x08000000 | ((image + 0xDD60) >> 2 & 0x03FFFFFF);
    *(unsigned int *)(m + 0xD914) = 0x0C000000 | ((image + IRX_STUB) >> 2 & 0x03FFFFFF);
    return 0;
}
#endif

int snd_irx_load(const unsigned char *f, int size, unsigned int image, unsigned int pool, unsigned int pool_size) {
    if (size != SND_IRX_FILE || f32(f) != 0x464C457F || f32(f + 0x90 + IRX_LOOP) != 0x27BDFFD8)
        return -1;
    unsigned int file_n = 0x103B0;
    unsigned char *m = SND_P(image);
    memcpy(m, f + 0x90, file_n);
    memset(m + file_n, 0, SND_IRX_MEM - file_n);
    g_base = image;
    g_pool = g_pool_top = pool;
    g_pool_end = pool + pool_size;
    g_entry = image + f32(f + 0x18);
    g_wake = 0;
    g_trans_cb = g_irq_cb = g_vblank = g_ee_handler = g_thread = 0;

    /* Reubicaciones: secciones REL (tipo 9). El módulo está enlazado en 0 y sin símbolos: solo se suma la base. */
    unsigned int shoff = f32(f + 0x20), shn = f[0x30] | f[0x31] << 8;
    for (unsigned int s = 0; s < shn; s++) {
        const unsigned char *sh = f + shoff + s * 40;
        if (f32(sh + 4) != 9)
            continue;
        const unsigned char *r = f + f32(sh + 16), *end = r + f32(sh + 20);
        unsigned int hi[32], nhi = 0;
        for (; r < end; r += 8) {
            unsigned int off = f32(r), type = r[4];
            if (off + 4 > file_n)
                return -2;
            unsigned int *w = (unsigned int *)(m + off);
            if (type == 2)
                *w += image;
            else if (type == 4)
                *w = (*w & 0xFC000000) | ((((*w & 0x03FFFFFF) << 2) + image) >> 2 & 0x03FFFFFF);
            else if (type == 5) {
                if (nhi == 32)
                    return -3;
                hi[nhi++] = off;
            } else if (type == 6) {
                int lo = (short)(*w & 0xFFFF);
                static unsigned int last_hi;
                for (unsigned int k = 0; k < nhi; k++) {
                    unsigned int *h = (unsigned int *)(m + hi[k]);
                    last_hi = *h << 16;
                    unsigned int v = last_hi + lo + image;
                    *h = (*h & 0xFFFF0000) | ((v + 0x8000) >> 16);
                }
                nhi = 0;
                *w = (*w & 0xFFFF0000) | ((last_hi + lo + image) & 0xFFFF);
            } else
                return -4;
        }
    }
    /* Tablas de importación: marca 0x41E00000, 0, versión, nombre; luego pares "jr ra; li zero, número". */
    for (unsigned int i = 0; i + 20 < file_n; i += 4) {
        if (f32(m + i) != 0x41E00000)
            continue;
        const char *lib = (const char *)m + i + 12;
        for (unsigned int j = i + 20; f32(m + j); j += 8)
            snd_patch_import(image + j, find_import(lib, f32(m + j + 4) & 0xFFFF));
    }
#ifndef SND_ORIGINAL
    if (fix_module(m, image) < 0)
        return -5;
#endif
    snd_flush_code();
    return 0;
}

static void vblank(void) {
    if (g_vblank)
        snd_call(g_vblank, 0, 0);   /* solo pone al día el reloj del módulo */
}

static void run_loop(void) {
    while (g_wake) {
        g_wake = 0;
        snd_run(g_base + IRX_LOOP);
    }
}

/* Mientras el juego está dentro del módulo, la IRQ del SPU (hilo del mezclador) espera a que salga. */
static volatile int g_busy, g_irq_wait;

static void irq_run(unsigned int arg) {
    (void)arg;
    if (g_irq_cb) {
        vblank();
        snd_call(g_irq_cb, 0, 0);
    }
}

/* ---- Fallos ----
 * Si el módulo provoca una excepción, quien lo aloja (caja negra en la PSP, intérprete en PC) llama a snd_irx_fault y salta
 * a snd_trap_buf: se abandona esa llamada y el siguiente cuadro sigue normal. Con 4 fallos en un minuto se apaga y el
 * juego sigue mudo. Solo un hilo a la vez está dentro del módulo (g_busy), así que basta con un sitio de regreso. */
jmp_buf snd_trap_buf;
volatile int snd_trap_on;
volatile int snd_irx_dead;
int snd_irx_faults;
static int g_failed, g_accepted;                /* falló el paquete que se está atendiendo */

void snd_irx_fault(unsigned int epc, unsigned int ra, unsigned int cause, unsigned int v0, const unsigned int *stack, int n) {
    char b[200];
    int k = 0;
    b[0] = 0;
    for (int i = 0; i < n && k < (int)sizeof b - 8; i++)
        if (stack[i] > g_base && stack[i] < g_base + SND_IRX_TEXT && !(stack[i] & 3))
            k += snprintf(b + k, sizeof b - k, " %05x", stack[i] - g_base);
    psp_log("sonido: el módulo falló en +%05x (llamado desde +%05x), causa %08x, v0 %08x, base %08x, cuadro %s; pila:%s",
            epc - g_base, ra - g_base, cause, v0, g_base, g_extra ? "propio" : "del juego", b);
}

static void failed(void) {
    static unsigned int first;
    unsigned int t = snd_usec();
    snd_trap_on = 0;
    g_failed = 1;
    g_extra = g_wake = g_trans_pending = g_trans_inside = 0;
    snd_irx_faults++;
    if (!g_fails || t - first > 60000000) {
        first = t;
        g_fails = 0;
    }
    if (++g_fails < 4)
        return;
    snd_irx_dead = 1;
    g_live = 0;
    spu_silence();
    psp_log("sonido: %d fallos seguidos, el módulo queda apagado y el juego sigue sin sonido", g_fails);
}

/* Todo lo que entra al módulo después del arranque pasa por aquí. */
static void enter(void (*fn)(unsigned int), unsigned int arg) {
    if (snd_irx_dead)
        return;
    g_busy = 1;
    if (!setjmp(snd_trap_buf)) {
        snd_trap_on = snd_self();
        fn(arg);
        snd_trap_on = 0;
    } else
        failed();
    g_busy = 0;
}

static void leave(void) {
    do {
        g_busy = 1;
        while (g_irq_wait) {
            g_irq_wait = 0;
            irq_run(0);
        }
        g_busy = 0;
    } while (g_irq_wait);
}

int snd_irx_idle(void) { return !g_busy; }

void snd_irx_spu_irq(void) {
    if (g_busy)
        g_irq_wait = 1;
    else
        enter(irq_run, 0);
}

/* Paquetes del módulo hacia el EE: se guardan y se entregan en el hilo del juego cuando el módulo se duerme. La última
 * casilla es para la respuesta del cuadro. */
#define FIFO 33
#define M8_KIND(q) (((unsigned char *)SND_P(q))[0x1D])
static unsigned int g_fifo;
static volatile unsigned int g_fifo_w, g_fifo_r;

/* ---- Ritmo ----
 * En PS2 el módulo trabaja una vez por cuadro del juego, a 60 o 30 por segundo: con cada uno mueve el tono y el volumen
 * de los motores, el paneo, las transiciones y las esperas de los efectos. Con el juego a 8 cuadros por segundo eso
 * suena a escalones y va varias veces más lento. Por eso, si el juego tarda, el hilo del mezclador le da al módulo
 * cuadros propios hasta completar 60 por segundo, con los autos y las cámaras a medio camino entre los dos últimos
 * envíos del juego (van con un cuadro de retraso, como la imagen). Las respuestas de esos cuadros se juntan y el juego
 * las recibe con el siguiente que mande. A 60 cuadros por segundo no hay cuadros propios y todo queda como en PS2.
 *
 * El módulo no contesta un cuadro si no le confirmaron la respuesta anterior: se queda en un bucle que no vuelve a
 * mirar. Aquí se confirma apenas la entrega y la confirmación del juego se descarta. */
#define FRAME_SIZE 0xCC0
#define F_CARS 0xA40                /* 8 autos de 0x40 y 2 oyentes de 0x40 */
#define F_LISTEN 0xC40
#define REP_MAX 64
#define TICK 16667
static unsigned int g_buf;          /* paquetes, cuadro propio y respuesta que está leyendo el juego */
#define G_PKT g_buf
#define G_ACK (g_buf + 0x40)
#define G_FRAME (g_buf + 0x80)
#define G_REP (g_buf + 0x80 + FRAME_SIZE)
#define G_BUF_SIZE (0x80 + FRAME_SIZE + 0x40 + REP_MAX * 0x40)

static unsigned int g_from[0x280 / 4], g_to[0x280 / 4];   /* autos y oyentes: lo que sonaba y lo que pide el juego */
static unsigned char g_head[0x40];                        /* cabecera del último cuadro del juego */
static unsigned int g_t0, g_period, g_next;               /* us */
unsigned int snd_irx_ticks;                               /* cuadros propios */

static unsigned char g_rep[0x40 + REP_MAX * 0x40] __attribute__((aligned(4)));   /* respuestas juntas */
static unsigned char g_rep_pkt[0x40];
static int g_ack5, g_owed, g_want, g_in6;

static int lerp(int a, int b, int f) { return a + (int)(((long long)b - a) * f >> 8); }

/* Autos y oyentes al momento t. Las marcas y lo que no es un nivel van con lo último que mandó el juego. */
static void between(unsigned char *out, unsigned int t) {
    static const unsigned char words[] = { 0x04, 0x08, 0x0C, 0x14, 0x18, 0x1C, 0x24 };
    unsigned int dt = t - g_t0;
    int f = dt >= g_period ? 256 : (int)(dt * 256 / g_period);
    memcpy(out, g_to, sizeof g_to);
    if (f == 256)
        return;
    for (int i = 0; i < 10; i++, out += 0x40) {
        const unsigned char *a = (unsigned char *)g_from + i * 0x40, *b = (unsigned char *)g_to + i * 0x40;
        int car = i < 8, on = car ? a[0] && b[0] : a[0x3D] && b[0x3D], p0 = car ? 4 : 0;
        for (int k = 0; k < 3 && on; k++) {   /* 60 m de un cuadro a otro: apareció en otra parte o cambió la cámara */
            int d = *(int *)(b + p0 + k * 4) - *(int *)(a + p0 + k * 4);
            on = d < 60 * 4096 && d > -60 * 4096;
        }
        if (!on || (car && a[2] != b[2]))
            continue;
        if (car) {
            for (unsigned int k = 0; k < sizeof words; k++)
                *(int *)(out + words[k]) = lerp(*(int *)(a + words[k]), *(int *)(b + words[k]), f);
            *(short *)(out + 0x10) = lerp(*(short *)(a + 0x10), *(short *)(b + 0x10), f);
            out[0x20] = lerp((signed char)a[0x20], (signed char)b[0x20], f);
            out[0x2A] = lerp(a[0x2A], b[0x2A], f);
            out[0x2B] = lerp(a[0x2B], b[0x2B], f);
        } else
            for (int k = 0; k < 0x3C; k += k == 8 ? 0x10 : 4)
                *(int *)(out + k) = lerp(*(int *)(a + k), *(int *)(b + k), f);
    }
}

/* Junta una respuesta del módulo con las que el juego todavía no vio. */
static void merge_reply(const unsigned char *b, const unsigned char *data) {
    int n = *(int *)g_rep, m = *(const int *)data;
    memcpy(g_rep_pkt, b, 0x40);
    memcpy(g_rep + 4, data + 4, 0x3C);
    for (int i = 0; i < m && n < REP_MAX; i++, n++)
        memcpy(g_rep + 0x40 + n * 0x40, data + 0x40 + i * 0x40, 0x40);
    *(int *)g_rep = n;
    g_ack5 = b[0x1E];
}

/* Atiende lo pendiente y confirma las respuestas de cuadro que salgan. */
static void settle(void) {
    run_loop();
    while (g_ack5 >= 0) {
        unsigned char *p = SND_P(G_ACK);
        memset(p, 0, 0x40);
        p[0x1C] = 3;
        p[0x1D] = 5;
        p[0x1E] = g_ack5;
        g_ack5 = -1;
        snd_call(g_ee_handler, G_ACK, 0);
        run_loop();
    }
    leave();
}

static void serve(unsigned int pkt) {
    vblank();
    snd_call(g_ee_handler, pkt, 0);
    settle();
}

static void packet(unsigned int pkt) { enter(serve, pkt); }

int snd_irx_boot(void) {
    g_fifo = g_pool_end -= FIFO * 0x40;
    g_buf = g_pool_end -= G_BUF_SIZE;
    memset(SND_P(G_FRAME), 0, FRAME_SIZE);   /* los comandos de un cuadro propio quedan siempre en 0 */
    g_fifo_w = g_fifo_r = 0;
    *(int *)g_rep = 0;
    g_ack5 = g_owed = -1;
    g_want = g_live = 0;
    g_busy = 1;
    snd_call(g_entry, 0, 0);        /* crea el hilo */
    if (!g_thread)
        return -1;
    snd_run(g_thread);              /* inicia todo y se queda dormido */
    settle();
    return g_ee_handler && snd_sreg_ee[31] > 1 ? 0 : -2;
}

/* Entrega al juego la respuesta juntada. La primera, la del arranque, sale con el primer cuadro: así lo espera
 * audio_init. */
static void deliver(void) {
    if (!g_want || g_owed >= 0)
        return;
    unsigned char *p = SND_P(g_fifo + FIFO * 0x40 - 0x40);
    g_busy = 1;
    memcpy(SND_P(G_REP), g_rep, 0x40 + *(int *)g_rep * 0x40);
    *(int *)g_rep = 0;
    memcpy(p, g_rep_pkt, 0x40);
    leave();
    *(unsigned int *)(p + 0x20) = G_REP;
    g_want = 0;
    g_owed = p[0x1E];
    snd_ee_packet(g_fifo + FIFO * 0x40 - 0x40);
}

/* Cuadro del juego: se guarda lo que pide y el módulo recibe lo que toca sonar ahora. */
static void game_frame(unsigned int pkt) {
    unsigned char *d = SND_P(RD32(pkt + 0x20)), *shown = d + F_CARS;
    unsigned int t = snd_usec(), per = t - g_t0;
    static unsigned int now[0x280 / 4];
    g_busy = 1;
    if (g_live && g_head[0x14])
        between((unsigned char *)now, t);
    else
        memset(now, 0, sizeof now);
    memcpy(g_from, now, sizeof now);
    memcpy(g_to, shown, sizeof g_to);
    memcpy(g_head, d, 0x40);
    g_period = !g_live || per < 25000 ? 1 : per < 400000 ? per : 400000;
    g_t0 = t;
    g_next = t + 25000;
    g_live = 1;
    if (g_head[0x14] && g_period > 1)
        between(shown, t);
    for (int i = 0; i < 8; i++)
        ((unsigned char *)g_to)[i * 0x40 + 0x22] = 0;   /* arranque del motor: solo la primera vez */
    packet(pkt);
    g_want = 1;
}

/* Desde el hilo del mezclador, en cada bloque. */
void snd_irx_tick(void) {
    unsigned int t = snd_usec();
    if (!g_live || g_busy || (int)(t - g_next) < 0)
        return;
    g_next += TICK;
    if (t - g_t0 > 1500000 || (int)(t - g_next) > 100000) {
        g_next = t + TICK;
        if (t - g_t0 > 1500000)   /* el juego no está mandando nada: carga o pausa larga */
            return;
    }
    unsigned char *f = SND_P(G_FRAME), *p = SND_P(G_PKT);
    g_busy = 1;
    memcpy(f, g_head, 0x40);
    *(int *)f = 0;
    static const unsigned char state[] = { 4, 8, 10, 13, 15 };   /* lo que el juego copia de cada respuesta */
    for (unsigned int i = 0; i < sizeof state; i++)
        f[state[i]] = g_rep[state[i]];
    between(f + F_CARS, t);
    memset(p, 0, 0x40);
    p[0x1C] = 2;
    p[0x1D] = 5;
    *(unsigned int *)(p + 0x14) = FRAME_SIZE;
    *(unsigned int *)(p + 0x20) = G_FRAME;
    g_extra = 1;
    packet(G_PKT);
    g_extra = 0;
    snd_irx_ticks++;
}

void snd_irx_send(unsigned int pkt) {
    static int inside;
    const unsigned char *b = SND_P(pkt);
    int job = b[0x1C] == 2;
    g_failed = g_accepted = 0;
    if (snd_irx_dead)
        ;
    else if (b[0x1C] == 3 && b[0x1E] == g_owed && !g_in6)
        g_owed = -1;
    else if (b[0x1C] == 2 && b[0x1D] == 5)
        game_frame(pkt);
    else
        packet(pkt);
    if (job && !g_accepted && (g_failed || snd_irx_dead) && g_fifo_w - g_fifo_r < FIFO - 1) {   /* el juego espera el "aceptado" */
        unsigned char *p = SND_P(g_fifo + g_fifo_w % (FIFO - 1) * 0x40);
        memcpy(p, b, 0x40);
        p[0x1C] = 3;
        g_fifo_w++;
    }
    if (inside)
        return;
    inside = 1;
    while (g_fifo_r != g_fifo_w) {
        unsigned int q = g_fifo + g_fifo_r % (FIFO - 1) * 0x40;
        g_in6 = M8_KIND(q) == 6;
        snd_ee_packet(q);
        g_in6 = 0;
        g_fifo_r++;
    }
    deliver();
    inside = 0;
}

/* Un paquete de 0x3E como "voz" en un lote de libsd significa todas las voces de la máscara. */
static void batch(unsigned int list, int n, unsigned int voices) {
    for (; n > 0; n--, list += 8) {
        unsigned int fe = RD32(list), v = RD32(list + 4), e = fe >> 16;
        int all = ((e >> 1) & 31) == 31;
        for (int k = 0; k < (all ? 24 : 1); k++) {
            unsigned int x = all ? (e & ~0x3Eu) | k << 1 : e;
            if (all && (fe & 0xFFFF) != 2 && !(voices >> k & 1))
                continue;
            switch (fe & 0xFFFF) {
            case 1: spu_set_param(x, v); break;
            case 2: spu_set_switch(x, v); break;
            case 3: spu_set_addr(x, v); break;
            case 4: spu_set_core_attr(x, v); break;
            default: snd_irx_unknown++; break;
            }
            if ((fe & 0xFFFF) == 2)
                break;
        }
    }
}

/* La copia a la RAM del SPU es inmediata; el aviso de fin sale después de actualizar la cola del módulo. */
static void voice_trans(unsigned int mode, unsigned int mem, unsigned int spu, unsigned int size) {
    if (mode & 1)
        spu_read(spu, SND_P(mem), size);
    else
        spu_write(spu, SND_P(mem), size);
    g_trans_pending++;
    if (g_trans_inside)
        return;
    g_trans_inside = 1;
    while (g_trans_pending > 0) {
        g_trans_pending--;
        if (g_trans_cb)
            snd_call(g_trans_cb, 0, 0);
    }
    g_trans_inside = 0;
}

unsigned int snd_import(int id, const unsigned int *a) {
    unsigned int old;
    unsigned long long t;
    switch (id) {
    case IMP_ZERO: return 0;
    case IMP_ONE: return 1;
    case IMP_ALLOC:
        old = (g_pool_top + 63) & ~63u;
        if (old + a[1] > g_pool_end) {
            psp_log("sonido: sin memoria de IOP para %u bytes", a[1]);
            return 0;
        }
        g_pool_top = old + a[1];
        return old;
    case IMP_FREE: return 0;
    case IMP_INTR_OFF: if (a[1]) RD32(a[1]) = 0; return 0;
    case IMP_GETSREG: return snd_sreg_iop[a[0] & 31];
    case IMP_ADDCMD: g_ee_handler = a[1]; return 0;
    case IMP_SENDCMD: {
        if (a[0] == 0x80000001) {
            snd_sreg_ee[RD32(a[1] + 0x10) & 31] = RD32(a[1] + 0x14);
            return 1;
        }
        const unsigned char *b = SND_P(a[1]);
        if (b[0x1C] == 2 && b[0x1D] == 5) {
            merge_reply(b, SND_P(a[3]));
            return 1;
        }
        if (a[5])
            memcpy(SND_P(a[4]), SND_P(a[3]), a[5]);
        if (g_extra && b[0x1C] == 3)
            ;   /* "aceptado" de un cuadro propio */
        else if (g_fifo_w - g_fifo_r < FIFO - 1) {
            memcpy(SND_P(g_fifo + g_fifo_w % (FIFO - 1) * 0x40), b, 0x40);
            g_fifo_w++;
            g_accepted |= b[0x1C] == 3;
        } else
            snd_irx_unknown++;
        return 1;
    }
    case IMP_DMASTAT: return ~0u;
    case IMP_PRINTF: return 0;
    case IMP_MEMMOVE: memmove(SND_P(a[0]), SND_P(a[1]), a[2]); return a[0];
    case IMP_THCREATE: g_thread = RD32(a[0] + 8); return 1;
    case IMP_SLEEP: snd_sleep(); return 0;
    case IMP_WAKEUP: g_wake = 1; return 0;
    case IMP_SYSTIME: t = snd_usec(); RD32(a[0]) = t; RD32(a[0] + 4) = t >> 32; return 0;
    case IMP_CLOCK2US:
        t = (unsigned long long)RD32(a[0] + 4) << 32 | RD32(a[0]);
        RD32(a[1]) = t / 1000000;
        RD32(a[2]) = t % 1000000;
        return 0;
    case IMP_VBLANK: g_vblank = a[2]; return 0;
    case IMP_SETPARAM: spu_set_param(a[0], a[1]); return 0;
    case IMP_GETPARAM: return spu_get_param(a[0]);
    case IMP_SETSWITCH: spu_set_switch(a[0], a[1]); return 0;
    case IMP_GETSWITCH: return spu_get_switch(a[0]);
    case IMP_SETADDR: spu_set_addr(a[0], a[1]); return 0;
    case IMP_GETADDR: return spu_get_addr(a[0]);
    case IMP_COREATTR: spu_set_core_attr(a[0], a[1]); return 0;
    case IMP_REVERB:    /* núcleo, modo, volumen (llega aparte), retardo, realimentación */
        spu_set_reverb(a[0], RD32(a[1] + 4), RD32(a[1] + 12), RD32(a[1] + 16));
        return 0;
    case IMP_BATCH: batch(a[0], a[2], a[3]); return 0;
    case IMP_VOICETRANS: voice_trans(a[1], a[2], a[3], a[4]); return a[4];
    case IMP_TRANSCB: old = g_trans_cb; g_trans_cb = a[1]; return old;
    case IMP_IRQCB: old = g_irq_cb; g_irq_cb = a[0]; return old;
    default: snd_irx_unknown++; return 0;
    }
}
