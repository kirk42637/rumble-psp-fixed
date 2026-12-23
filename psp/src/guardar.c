/* Guardar partida y opciones en la carpeta del juego. Reemplaza la tarjeta de memoria de la PS2.
 *
 *   guardado.bin   cabecera de 32 bytes y el mismo bloque de 0x2544 bytes (con su suma) que el juego escribía en la tarjeta.
 *   guardado.bak   la versión anterior. guardado.tmp: la que se está escribiendo.
 *   opciones.txt   opciones propias del port, "clave=valor" por línea (port_opcion_leer y port_opcion_guardar).
 *
 * Se carga al arrancar, en vez de la pantalla que buscaba la tarjeta. Se guarda al cambiar de pantalla en los menús (en
 * negro, sin saltos) si algo cambió; ahí entran los récords, porque el juego los anota al volver de la carrera. Escribe
 * un hilo aparte: archivo temporal, se relee, el anterior pasa a .bak y el temporal toma su nombre. En cualquier corte
 * queda al menos uno entero, y al cargar gana el más nuevo de los sanos. */
#include "platform.h"
#include <pspiofilemgr.h>
#include <pspintrman.h>
#include <psppower.h>
#include <pspthreadman.h>
#include <stdio.h>
#include <string.h>

typedef unsigned int W32;
extern W32 psp_gp_base;
extern u8 ps2_image[];
extern volatile W32 psp_frame;
#define GPW(o) (*(W32 *)(psp_gp_base + (o)))
#define FE() ((u8 *)GPW(0x120C))   /* estado de los menús */
#define PS2(a) (ps2_image + ((a) - 0x00100000))

void audio_set_ch1_volume(int v);
void audio_set_ch2_volume(int v);
void audio_set_ch4_volume(int v);
void audio_set_ch5_volume(int v);
void audio_set_output_mode(unsigned mode);
int audio_get_ch2_volume(void);
void audio_flush(void);
void audio_stop_music_stream(void);
void audio_play_ui_sfx(short id, int vol);
void stream_music_start(int check);
void frontend_cheat_unlock_all(void);
unsigned char stream_music_is_active(void);
const char *ui_string_get(int id);
int ui_menu_navigate(void *items, int n);
int ui_dialog_prompt(int x, int y, const char *s, void *toggle, int pad);
void ui_draw_button_box(int style, const char *s, int x, int y);

/* ---- el bloque del juego ---------------------------------------------------------------------------------------- */
enum { BLOCK = 0x2544, FILE_SIZE = 9600 };   /* múltiplo de 64: búfer alineado y sin compartir líneas de caché */
#define PACK PS2(0x0022B200)                 /* donde el juego armaba el bloque */

/* lugar en el bloque, dirección en la memoria del juego y bytes */
static const struct { unsigned short at, n; W32 addr; } k_part[] = {
    { 0x002, 22, 0x00228704 },       /* nombres */
    { 0x018, 1, 0x00228723 },
    { 0x01A, 0x132, 0x00228742 },    /* autos, pistas y copas */
    { 0x14C, 2, 0x00228875 },        /* opciones */
    { 0x14E, 3, 0x0022887D },
    { 0x151, 3, 0x0022887A },
    { 0x154, 3, 0x00228877 },
    { 0x157, 5, 0x00228880 },
    { 0x15C, 3, 0x00228891 },
    { 0x15F, 4, 0x00228895 },
    { 0x163, 25, 0x0022889A },
    { 0x17C, 4, 0x002288B5 },
    { 0x180, 0x178E, 0x002288BC },   /* récords, audio y botones */
    { 0x1910, 0xC30, 0x0022A04C },   /* copas ganadas */
};

static W32 block_sum(const u8 *b) {   /* la suma del juego, con su propio campo en cero */
    W32 s = 0, t = 0;
    for (W32 i = 0; i < BLOCK - 4; i++) {
        s += b[i];
        t += i * b[i];
    }
    return (t & 0xFFFF) | s << 16;
}

static void block_pack(void) {
    u8 *b = PACK;
    memset(b, 0, BLOCK);
    b[0] = 8;   /* versión */
    for (W32 i = 0; i < sizeof k_part / sizeof *k_part; i++)
        memcpy(b + k_part[i].at, PS2(k_part[i].addr), k_part[i].n);
    W32 s = block_sum(b);
    memcpy(b + BLOCK - 4, &s, 4);
}

static int block_ok(const u8 *b) {
    W32 s;
    memcpy(&s, b + BLOCK - 4, 4);
    return b[0] == 8 && b[1] == 0 && s == block_sum(b);
}

static void block_apply(const u8 *b, int boot) {
    for (W32 i = 0; i < sizeof k_part / sizeof *k_part; i++)
        memcpy(PS2(k_part[i].addr), b + k_part[i].at, k_part[i].n);
    *(W32 *)(GPW(0xAD0) + 0x20) = 0;
    const u8 *vol = PS2(0x0022A03C);
    audio_set_ch1_volume(vol[0]);
    audio_set_ch5_volume(vol[1]);
    audio_set_ch2_volume(vol[2]);
    audio_set_ch4_volume(vol[3]);
    audio_set_output_mode(vol[5]);
    if (!boot) {   /* al arrancar todavía no hay música que tocar */
        if (audio_get_ch2_volume() == 0) {
            if (stream_music_is_active())
                audio_stop_music_stream();
        } else if (!stream_music_is_active())
            stream_music_start(0);
    }
    audio_flush();
}

/* ---- archivos --------------------------------------------------------------------------------------------------- */
typedef struct { W32 magic, crc, version, size, seq, pad[3]; } Head;   /* crc: todo lo que sigue, hasta el final */
enum { MAGIC = 0x56535252 };                                          /* "RRSV" */
static union { Head h; u8 b[FILE_SIZE]; } g_file __attribute__((aligned(64)));   /* lo último leído o escrito */
#define DATA (g_file.b + sizeof(Head))
static u8 g_io[1024] __attribute__((aligned(64)));   /* relectura (hilo que guarda) */

static volatile int g_busy, g_result;   /* 1: el hilo tiene un guardado; resultado: 1 bien, -1 mal, 0 ya visto */
static int g_have, g_bin_ok, g_dirty;   /* hay partida guardada; guardado.bin está sano; g_file no llegó a la Memory Stick */
static SceUID g_go = -1;

static W32 file_crc(void) {
    W32 c = ~0u;
    for (W32 i = 8; i < FILE_SIZE; i++) {
        c ^= g_file.b[i];
        for (int k = 0; k < 8; k++)
            c = c >> 1 ^ (0xEDB88320 & -(c & 1));
    }
    return ~c;
}

static char *save_path(char *out, const char *name, const char *ext) {
    snprintf(out, 300, "%s/%s.%s", g_dir, name, ext);
    return out;
}

static void ms_sync(void) {   /* que nada quede en la memoria del sistema */
    char dev[16];
    const char *c = strchr(g_dir, ':');
    if (c && c - g_dir < 14) {
        snprintf(dev, sizeof dev, "%.*s:", (int)(c - g_dir), g_dir);
        sceIoSync(dev, 0);
    }
}

/* Escribe name.tmp, lo relee y recién ahí lo cambia por name.ext. Con bak, el anterior queda como name.bak. */
static int write_safe(const char *name, const char *ext, const void *data, int n, int bak) {
    static char tmp[300], dst[300], old[300];
    save_path(tmp, name, "tmp");
    save_path(dst, name, ext);
    save_path(old, name, "bak");
    const char *why = "crear";
    int r = sceIoOpen(tmp, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (r >= 0) {
        SceUID fd = r;
        why = "escribir";
        r = sceIoWrite(fd, data, n);
        int c = sceIoClose(fd);
        if (r == n && c >= 0) {
            why = "releer";
            r = fd = sceIoOpen(tmp, PSP_O_RDONLY, 0);
            if (fd >= 0) {
                int at = 0;
                while (at < n) {
                    int m = n - at < (int)sizeof g_io ? n - at : (int)sizeof g_io;
                    r = sceIoRead(fd, g_io, m);
                    if (r != m || memcmp(g_io, (const u8 *)data + at, m))
                        break;
                    at += m;
                }
                sceIoClose(fd);
                if (at == n)
                    why = 0;
            }
        } else if (c < 0)
            r = c;
    }
    if (why) {
        psp_log("guardar: no se pudo %s %s (%08x)", why, tmp, r);
        sceIoRemove(tmp);
        return -1;
    }
    ms_sync();
    if (bak) {
        sceIoRemove(old);
        sceIoRename(dst, old);
    }
    sceIoRemove(dst);   /* sceIoRename no pisa un archivo que ya existe */
    if ((r = sceIoRename(tmp, dst)) < 0)   /* el temporal está entero: la carga también lo mira */
        psp_log("guardar: %s se queda con ese nombre (%08x)", tmp, r);
    ms_sync();
    return 1;
}

/* ---- opciones del port ------------------------------------------------------------------------------------------ */
static char g_opt[1024];   /* el archivo entero */
static volatile int g_opt_dirty;
static int g_opt_read;

static void opt_load(void) {
    if (g_opt_read)
        return;
    g_opt_read = 1;
    static const char *const ext[2] = { "txt", "tmp" };
    char path[300];
    for (int i = 0; i < 2; i++) {
        SceUID fd = sceIoOpen(save_path(path, "opciones", ext[i]), PSP_O_RDONLY, 0);
        if (fd < 0)
            continue;
        static u8 buf[1024] __attribute__((aligned(64)));
        int n = sceIoRead(fd, buf, sizeof buf), k = 0;
        sceIoClose(fd);
        for (int j = n >= 3 && buf[0] == 0xEF ? 3 : 0; j < n && k < (int)sizeof g_opt - 1; j++)
            if (buf[j] && buf[j] != '\r')
                g_opt[k++] = buf[j];
        g_opt[k] = 0;
        return;
    }
}

static char *opt_find(const char *key) {   /* comienzo de la línea "clave=" */
    int n = strlen(key);
    for (char *p = g_opt; *p; p++) {
        if (!strncmp(p, key, n) && p[n] == '=')
            return p;
        if (!(p = strchr(p, '\n')))
            break;
    }
    return 0;
}

/* Copia el valor de una opción. Devuelve 1, o 0 (y deja `value` como estaba) si no existe. */
int port_opcion_leer(const char *key, char *value, int max) {
    opt_load();
    const char *p = opt_find(key);
    if (!p || max < 1)
        return 0;
    p += strlen(key) + 1;
    int n = 0;
    while (p[n] && p[n] != '\n' && n < max - 1) {
        value[n] = p[n];
        n++;
    }
    value[n] = 0;
    return 1;
}

/* Cambia una opción; el archivo lo escribe el hilo. Clave sin '=' y todo en una línea. */
void port_opcion_guardar(const char *key, const char *value) {
    char now[64];
    if (port_opcion_leer(key, now, sizeof now) && !strcmp(now, value))
        return;
    static char next[sizeof g_opt];
    char *p = opt_find(key);
    int n = 0;
    if (p) {
        n = p - g_opt;
        memcpy(next, g_opt, n);
        p = strchr(p, '\n');
        p = p ? p + 1 : "";
    } else
        p = g_opt;
    int m = strlen(p), sep = m && p[m - 1] != '\n';
    if (n + m + strlen(key) + strlen(value) + 4 > sizeof next)
        return;
    memcpy(next + n, p, m);
    snprintf(next + n + m, sizeof next - n - m, "%s%s=%s\n", sep ? "\n" : "", key, value);
    int st = sceKernelCpuSuspendIntr();
    memcpy(g_opt, next, sizeof g_opt);
    g_opt_dirty = 1;
    sceKernelCpuResumeIntr(st);
    if (g_go >= 0)
        sceKernelSignalSema(g_go, 1);
}

/* ---- hilo que escribe ------------------------------------------------------------------------------------------- */
static int save_thread(SceSize args, void *argp) {
    (void)args; (void)argp;
    for (;;) {
        sceKernelWaitSema(g_go, 1, NULL);
        scePowerLock(0);   /* que no se duerma a la mitad */
        if (g_opt_dirty) {
            static char out[sizeof g_opt] __attribute__((aligned(64)));
            int st = sceKernelCpuSuspendIntr();
            memcpy(out, g_opt, sizeof out);
            g_opt_dirty = 0;
            sceKernelCpuResumeIntr(st);
            if (write_safe("opciones", "txt", out, strlen(out), 0) < 0)
                g_opt_dirty = 1;   /* otra vez con el próximo guardado */
        }
        if (g_busy) {
            W32 t0 = sceKernelGetSystemTimeLow();
            g_file.h.crc = file_crc();
            int r = write_safe("guardado", "bin", g_file.b, FILE_SIZE, g_bin_ok);
            if (r > 0) {
                g_have = g_bin_ok = 1;
                psp_log("guardar: partida %u escrita en %u us", g_file.h.seq, (W32)sceKernelGetSystemTimeLow() - t0);
            }
            g_dirty = r < 0;
            g_result = r;
            g_busy = 0;
        }
        scePowerUnlock(0);
    }
    return 0;
}

/* Pasa la partida al hilo. Sin `force`, solo si cambió desde lo último guardado. Devuelve 1 si hay algo escribiéndose. */
static int save_start(int force) {
    if (g_busy)
        return 1;
    if (g_go < 0)
        return 0;
    block_pack();
    if (!force && !g_dirty && g_have && !memcmp(PACK, DATA, BLOCK))
        return 0;
    memcpy(DATA, PACK, BLOCK);
    g_file.h.magic = MAGIC;
    g_file.h.version = 1;
    g_file.h.size = BLOCK;
    g_file.h.seq++;
    g_result = 0;
    g_busy = 1;
    sceKernelSignalSema(g_go, 1);
    return 1;
}

static int file_read(const char *ext) {   /* 1 sano, 0 no está, -1 dañado */
    char path[300];
    SceUID fd = sceIoOpen(save_path(path, "guardado", ext), PSP_O_RDONLY, 0);
    if (fd < 0)
        return 0;
    memset(&g_file, 0, sizeof g_file);
    int n = sceIoRead(fd, g_file.b, FILE_SIZE);
    sceIoClose(fd);
    if (n == FILE_SIZE && g_file.h.magic == MAGIC && g_file.h.crc == file_crc() && g_file.h.version == 1 && g_file.h.size == BLOCK &&
        block_ok(DATA))
        return 1;
    psp_log("guardar: %s está dañado (%d bytes)", path, n);
    return -1;
}

/* Deja en g_file la partida sana más nueva. Devuelve 1, 0 si no hay ninguna; *hurt = 1 si alguna estaba dañada. */
static int save_load(int *hurt) {
    static const char *const ext[3] = { "bin", "tmp", "bak" };
    int best = -1, last = -1, r[3];
    W32 seq = 0;
    *hurt = 0;
    for (int i = 0; i < 3; i++) {
        r[i] = file_read(ext[i]);
        if (r[i])
            last = i;
        if (r[i] < 0 && i != 1)   /* un .tmp a medias es un corte al escribir: el .bin sigue bien */
            *hurt = 1;
        if (r[i] > 0 && (best < 0 || g_file.h.seq > seq)) {
            best = i;
            seq = g_file.h.seq;
        }
    }
    g_bin_ok = r[0] > 0;
    g_dirty = 0;
    if (best >= 0 && best != last && file_read(ext[best]) <= 0)
        best = -1;
    if (best < 0) {
        memset(&g_file, 0, sizeof g_file);
        if (r[0] < 0) {   /* no se pisa: queda aparte por si sirve */
            char a[300], b[300];
            sceIoRemove(save_path(b, "guardado", "mal"));
            sceIoRename(save_path(a, "guardado", "bin"), b);
        }
        return g_have = 0;
    }
    psp_log("guardar: partida %u cargada de guardado.%s", seq, ext[best]);
    return g_have = 1;
}

/* ---- arranque: en vez de "Checking for Memory Card" ------------------------------------------------------------- */
static int g_msg, g_msg_t;   /* aviso en los menús: texto y cuadros que le quedan */

int memcard_init(void) { return 0; }
void memcard_shutdown(void) {}
unsigned memcard_calc_save_clusters(int *sizes) { (void)sizes; return 1; }
unsigned memcard_format(unsigned port, unsigned slot) { (void)port; (void)slot; return 0; }
void memcard_request_rescan(void) {}
void memcard_boot_screen_init(void) {}
void memcard_boot_screen_shutdown(void) {}

int memcard_boot_screen_update(void) {
    int hurt;
    g_go = sceKernelCreateSema("guardar", 0, 0, 8, NULL);
    SceUID t = sceKernelCreateThread("guardar", save_thread, 0x1C, 0x2000, PSP_THREAD_ATTR_USER, NULL);
    if (g_go < 0 || t < 0 || sceKernelStartThread(t, 0, NULL) < 0) {
        psp_log("guardar: sin hilo (%08x), no se guardará", t);
        g_go = -1;
    }
    if (save_load(&hurt)) {
        block_apply(DATA, 1);
        *PS2(0x00228640) = 2;   /* frontend_init_screens: hay partida, no pongas los valores de fábrica */
    }
    if (hurt) {
        g_msg = g_have ? 9002 : 9003;
        g_msg_t = 600;
    }
    return 0;   /* sigue el juego */
}

/* ---- en los menús, una vez por cuadro (build_game.py la llama desde frontend_dispatch_screen) ---------------------- */
static W32 g_menu_frame;

void guardar_menu(void) {
    static short screen = -1;
    static int check, opened;
    short s = *(short *)FE();
    if (!opened && s == 100) {   /* unlock=all (o todo=si) en opciones.txt: autos, pistas y copas abiertos (el truco del propio juego) */
        char v[4] = "";
        opened = 1;
        if ((port_opcion_leer("unlock", v, sizeof v) && !strcmp(v, "all")) || (port_opcion_leer("todo", v, sizeof v) && !strcmp(v, "si"))) {
            frontend_cheat_unlock_all();
            psp_log("guardar: todo abierto por opciones.txt");
        }
    }
    g_menu_frame = psp_frame;
    if (s != screen) {
        screen = s;
        check = 1;
    }
    if (check && !g_busy) {
        check = 0;
        save_start(0);
    }
    if (g_result && !g_busy && s != 800) {
        if (g_result < 0) {
            g_msg = 9001;
            g_msg_t = 240;
        }
        g_result = 0;
    }
    if (g_msg_t > 0 && s != 2000 && s != 0x7B6) {
        g_msg_t--;
        ui_draw_button_box(1, ui_string_get(g_msg), 0x100, 366);   /* centrado, sobre la línea de ayuda */
    }
}

/* Al salir con HOME: lo cambiado en el menú abierto, y que termine lo que se esté escribiendo. */
void guardar_salir(void) {
    if (g_menu_frame && psp_frame - g_menu_frame < 3)
        save_start(0);
    for (int i = 0; i < 300 && g_go >= 0 && (g_busy || g_opt_dirty); i++)
        sceKernelDelayThread(10000);
}

/* ---- pantalla "Load and Save" ----------------------------------------------------------------------------------- */
/* El dibujo es el del juego (frontend_screen_memcard); aquí van los estados que lee. */
#define MC_PORT (*(int *)PS2(0x0022AC80))           /* -1: acaba de entrar */
#define MC_YESNO PS2(0x0022AC7D)
#define MC_CARD (*(signed char *)PS2(0x0022B1CC))   /* 1: lista */
#define MC_STEPS (*(signed char *)PS2(0x0022B1CD))  /* -1: sin barra */
#define MC_FILE (*(signed char *)PS2(0x0022B1D8))   /* 1: hay partida, -1: no */
#define MC_OP (*(signed char *)PS2(0x0022B1D9))     /* ver abajo; negativo: resultado */
#define MC_OP0 (*(signed char *)PS2(0x0022B1DA))    /* el del cuadro anterior */
#define MC_LAST (*(signed char *)PS2(0x0022B1DB))   /* el anterior distinto: el mensaje que queda */
enum { OP_NONE, OP_LOAD, OP_SAVE, OP_ASK_SAVE, OP_ASK_LOAD, OP_SAVE_BAD = -3, OP_LOAD_BAD = -4, OP_SAVED = -5, OP_LOADED = -6,
       OP_FOUND = -7, OP_EMPTY = -8, OP_CANCEL = -10 };
static int g_op_t;   /* cuadros desde que empezó */

int memcard_ui_poll_state(void) {
    if (MC_PORT < 0) {
        MC_PORT = 0;
        *PS2(0x0022AC7E) = 0;
        *(int *)PS2(0x0022B1C4) = 0;
        MC_CARD = 1;
        MC_STEPS = -1;
        MC_OP = MC_OP0 = OP_NONE;
        MC_LAST = g_have ? OP_FOUND : OP_EMPTY;
    }
    MC_FILE = g_have ? 1 : -1;
    if (MC_OP != MC_OP0) {
        MC_LAST = MC_OP0;
        MC_OP0 = MC_OP;
        g_op_t = 0;
    }
    return 0;
}

void memcard_ui_update_dialogs(int menu) {
    (void)menu;
    u8 *fe = FE();
    int hurt, r;
    switch (MC_OP) {
    case OP_NONE:
        if (ui_menu_navigate(fe + 0xF80, 3) != -1)
            break;
        audio_play_ui_sfx(0x48, 0xFF);
        if (fe[8] == 0 && g_have) {
            *MC_YESNO = 0;
            MC_OP = OP_ASK_LOAD;
        } else if (fe[8] == 1)   /* sin preguntar si se pisa: es la misma partida, y ya se guarda sola */
            MC_OP = OP_SAVE;
        break;
    case OP_ASK_LOAD:
        r = ui_dialog_prompt(0, 0x96, ui_string_get(0x962), MC_YESNO, *PS2(0x0022871A) == 1 ? 0 : -1);
        if (r < 0)
            *(short *)(fe + 0x968) = 1;
        else if (r)
            MC_OP = OP_LOAD;
        else {
            MC_OP = MC_OP0 = OP_NONE;
            MC_LAST = OP_CANCEL;
        }
        break;
    case OP_SAVE:   /* el mensaje se ve al menos medio segundo */
        if (++g_op_t == 2) {
            g_result = 0;
            if (g_go < 0)
                MC_OP = OP_SAVE_BAD;
            else if (g_busy)   /* el automático está escribiendo: espera su turno */
                g_op_t = 1;
            else
                save_start(1);
        } else if (g_op_t > 20 && !g_busy) {
            MC_OP = g_result < 0 ? OP_SAVE_BAD : OP_SAVED;
            g_result = 0;
        }
        break;
    case OP_LOAD:
        if (++g_op_t > 20 && !g_busy) {
            r = save_load(&hurt);
            if (r)
                block_apply(DATA, 0);
            MC_OP = r ? OP_LOADED : OP_LOAD_BAD;
        }
        break;
    default:   /* resultado: el mensaje queda en pantalla */
        MC_OP = OP_NONE;
        *(short *)(fe + 0xC4) = 30;
    }
}
