/* Idioma: el juego en español o en inglés, a elegir en Game Options.
 *
 *   textos_es.inc   las traducciones: por número (tabla del disco) o por la dirección del puntero (ejecutable).
 *   letras.inc      las letras con tilde, la ñ y los signos que las fuentes del juego no traen.
 *
 * Si no se ha elegido uno, manda el idioma de la consola. Una traducción cuyos formatos (%s, %d...) no coincidan con los del
 * original no se usa. Para revisar los textos con el disco: psp/tools/idioma.py. */
#include "platform.h"
#include <pspsysmem.h>
#include <psputility.h>
#include <string.h>

typedef unsigned char u8;
typedef unsigned int __attribute__((may_alias)) W32;
extern W32 psp_gp_base;
extern u8 ps2_image[];
#define GP(o) ((u8 *)(psp_gp_base + (o)))
#define GPW(o) (*(W32 *)GP(o))
#define FE() ((u8 *)GPW(0x120C))
#define PS2(a) (ps2_image + ((a) - 0x00100000))

#include "letras.inc"

/* guardar.c: opciones del port en la Memory Stick */
int port_opcion_leer(const char *key, char *value, int max);
void port_opcion_guardar(const char *key, const char *value);

int g_es;   /* 1: español */

typedef struct { int id; char *s; } Text;
static Text k_disc[] = {
#define T(id, s) { id, (char[]){ s } },
#include "textos_es.inc"
#undef T
};
static Text k_exe[] = {
#define E(at, s) { at, (char[]){ s } },
#include "textos_es.inc"
#undef E
};
enum { DISC = sizeof k_disc / sizeof *k_disc, EXE = sizeof k_exe / sizeof *k_exe };
static W32 g_exe_en[EXE];

static void latin1(char *s) {   /* UTF-8 a la codificación de las fuentes, en el sitio */
    u8 *o = (u8 *)s;
    for (const u8 *p = o; *p; p++)
        *o++ = (*p & 0xE0) == 0xC0 ? (p++, p[-1] << 6 | (*p & 0x3F)) : *p;
    *o = 0;
}

static int same_format(const char *a, const char *b) {
    for (;; a++, b++) {
        a = strchr(a, '%');
        b = strchr(b, '%');
        if (!a || !b)
            return a == b;
        do
            if (*++a != *++b)
                return 0;
        while (*a && !strchr("diufscxX%", *a));
        if (!*a)
            return 1;
    }
}

/* Traducción de un texto de la tabla, o 0 si va el original (en inglés, o porque no la hay). */
const char *idioma_text(int id, const char *original) {
    if (!g_es)
        return 0;
    int lo = 0, hi = DISC - 1;
    while (lo <= hi) {
        int m = (lo + hi) >> 1;
        if (k_disc[m].id == id)
            return !original || same_format(k_disc[m].s, original) ? k_disc[m].s : 0;
        if (k_disc[m].id < id) lo = m + 1;
        else hi = m - 1;
    }
    return 0;
}

static void apply(int es) {
    if (es != g_es) {
        /* "Vuelta:" y "Queda:" son más anchos que en inglés: los tiempos del marcador se corren (cinco disposiciones de pantalla) */
        for (int i = 0; i < 5; i++) {
            float d = i < 3 ? 0.03f : 0.045f;
            *(float __attribute__((may_alias)) *)GP(i * 0x100 - 0x3B4C) += es ? d : -d;
            *(float __attribute__((may_alias)) *)GP(i * 0x100 - 0x3B34) += es ? d : -d;
        }
        /* puntos de una acrobacia: el signo que abre; %d por %ld (aquí son lo mismo) para que quepa en los mismos 8 bytes */
        if (!memcmp(PS2(0x001E9378), es ? "%ld %s!" : "\xA1%d %s!", 8))
            memcpy(PS2(0x001E9378), es ? "\xA1%d %s!" : "%ld %s!", 8);
    }
    g_es = es;
    for (int i = 0; i < EXE; i++)
        if (k_exe[i].s)
            *(W32 *)PS2(k_exe[i].id) = es ? (W32)k_exe[i].s : g_exe_en[i];
}

/* Tras cargar el ejecutable y corregir sus punteros. */
void idioma_init(void) {
    int bad = 0, sys = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    for (int i = 0; i < DISC; i++)
        latin1(k_disc[i].s);
    for (int i = 0; i < EXE; i++) {
        latin1(k_exe[i].s);
        W32 p = g_exe_en[i] = *(W32 *)PS2(k_exe[i].id);
        if (p < (W32)ps2_image || p >= (W32)PS2(0x00200000) || !same_format(k_exe[i].s, (char *)p)) {
            k_exe[i].s = 0;
            bad++;
        }
    }
    char v[8];
    int es;
    if (port_opcion_leer("idioma", v, sizeof v))
        es = !strcmp(v, "es");
    else {
        sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_LANGUAGE, &sys);
        es = sys == PSP_SYSTEMPARAM_LANGUAGE_SPANISH;
    }
    apply(es);
    psp_log("idioma: %s, %d textos sin usar", es ? "es" : "en", bad);
}

/* ---- letras: cada fuente entra con las que le faltan ------------------------------------------------------------ */
void text_load_font(int slot, void *data, int keep);
void heap_free(void *p);
void RR_HandleSfn(W32 *chunk) {
    void *data = (void *)chunk[0];
    int keep = (chunk[8] & 0x80) != 0, size = 0;   /* 0x80: la de las placas, que el juego dibuja punto por punto */
    enum { MAX = 40 * 1024 };
    SceUID m = keep ? -1 : sceKernelAllocPartitionMemory(2, "letras", PSP_SMEM_High, MAX + 64, NULL);
    u8 *buf = m >= 0 ? (u8 *)(((W32)sceKernelGetBlockHeadAddr(m) + 63) & ~63u) : 0;
    if (buf)
        size = font_extend(data, buf, MAX);
    text_load_font(chunk[8] & ~0x80, size ? buf : data, keep);
    if (m >= 0)
        sceKernelFreePartitionMemory(m);
    heap_free(chunk);
}

/* ---- pausa: ": NO/SÍ ?" ------------------------------------------------------------------------------------------ */
void hud_pause_get_menu_layout(int mode, char *out, int *total, int *visible) {   /* mode 0: marcado el NO */
    if (g_es) {
        strcpy(out, mode == 0 ? ": **NO*/S\xCD ?" : ": NO/**S\xCD* ?");
        *total = mode == 0 ? 10 : 7;
        *visible = mode == 0 ? 6 : 3;
    } else {
        strcpy(out, (char *)PS2(mode == 0 ? 0x001E93B0 : 0x001E93C0));
        *total = mode == 0 ? 11 : 8;
        *visible = mode == 0 ? 7 : 3;
    }
}

/* ---- Game Options, con la fila del idioma ------------------------------------------------------------------------ */
const char *ui_string_get(int id);
void frontend_textbox_layout_line(void *box, int i, const char *s);
unsigned ui_select_bimg(int id);
void ui_menu_init_items(void *rows, int n);
int ui_menu_navigate(void *rows, int n);
void ui_draw_wave_background(int v);
void ui_draw_info_box(int w, int h, const char *s);
void ui_draw_help_banner(int port, const char *s, int x, int y, int x0, int x1);
void ui_highlight_pulse(int *r, int *g, int *b, int on);
void ui_draw_menu_item(int r, int g, int b, void *rows, int i);
void ui_draw_menu_widget(int r, int g, int b, void *row, const char *s);
int ui_dialog_prompt(int port, int y, const char *s, u8 *yes, int pad);
signed char ui_pad_button_hit(int mask, int port, int repeat);
void ui_pad_poll(void);
void ui_pad_update_repeat(void);
void frontend_reset_records(short what, int v);
void audio_play_ui_sfx(int id, int pan);
int pad_get_type(int port);

typedef struct {
    const char *title;
    short x, y;
    const char *help;
    struct { char *s; short w, h; } *info;
    int pad10;
    short back, go;   /* pantallas a las que lleva; -1: ninguna */
    u8 kind, width;
    short grow;
    signed char dx;
    u8 on, pad1E[2];
} Row;
/* Fila en el ejecutable: número del título (los que siguen son sus explicaciones), pantallas, cuántas explicaciones, ayuda... */
typedef struct {
    int id;
    short back, pad6, go, padA;
    int infos, help;
    signed char kind, pad15[3], width, pad19[3], dx, pad1D[3];
} RowDef;
#define HELP ((const char **)GP(0x13B0))   /* líneas de ayuda: textos 3000 a 3030 */
int text_get_width_px(const char *s);
void ui_text_select_font(int f);
void *heap_alloc(W32 size, int mode, int align);

static void row_text(Row *r, const RowDef *d) {
    r->title = ui_string_get(d->id);
    r->help = HELP[d->help];
    for (int i = d->infos - 1; i >= 0; i--)
        frontend_textbox_layout_line(r, i, ui_string_get(d->id + 1 + i));
    /* el valor va a la derecha del título: si la traducción es más larga, se corre */
    int dx = d->dx, w = (u8)d->width;
    if (g_es && w) {
        ui_text_select_font(1);
        int need = text_get_width_px(r->title) + 14 - 148;
        if (need > dx) dx = need;
        w = (u8)d->width + d->dx - dx;
        if (w < 96) w = 96;
    }
    r->dx = dx;
    r->width = w;
}

void frontend_textbox_create(Row *r, const RowDef *d, unsigned short x, unsigned short y) {
    r->info = d->infos > 0 ? heap_alloc(d->infos * 8, 2, 0) : 0;
    row_text(r, d);
    r->x = x;
    r->y = y;
    r->back = d->back;
    r->go = d->go;
    r->kind = d->kind;
    r->on = 0;
}

/* Lo que los menús guardaron al armarse: filas, ayudas y valores. */
static void menus_text(void) {
    static const struct { W32 def; unsigned short row, n; } rows[] = {
        { 0x1EC470, 0xB00, 7 }, { 0x1EC550, 0xBE0, 5 }, { 0x1EC5F0, 0xC80, 5 }, { 0x1EC690, 0xD20, 3 }, { 0x1EC6F0, 0xD80, 4 },
        { 0x1EC770, 0xE00, 6 }, { 0x1EC830, 0xEC0, 6 }, { 0x1EC8F0, 0xF80, 3 }, { 0x1EC950, 0xFE0, 3 } };
    static const struct { short gp, id, n; } values[] = {   /* gp + 0x13B0: 0x001F2AA0 */
        { 0x1390, 122, 5 }, { 0x1388, 132, 2 }, { 0x1384, 203, 1 }, { 0x1380, 214, 1 }, { 0x1378, 304, 2 }, { 0x1370, 314, 2 },
        { 0x1368, 612, 2 }, { 0x1360, 622, 2 }, { 0x1358, 632, 2 }, { 0x1350, 642, 2 }, { 0x1340, 742, 4 }, { 0x1330, 752, 3 },
        { 0x1320, 2605, 3 }, { 0x13B0, 3000, 31 } };
    for (W32 i = 0; i < sizeof values / sizeof *values; i++)
        for (int j = 0; j < values[i].n; j++)
            ((const char **)GP(values[i].gp))[j] = ui_string_get(values[i].id + j);
    for (W32 i = 0; i < sizeof rows / sizeof *rows; i++)
        for (int j = 0; j < rows[i].n; j++)
            row_text((Row *)(FE() + rows[i].row) + j, (const RowDef *)PS2(rows[i].def) + j);
}

enum { ROWS = 7, R_NAME = 1, R_SAVE, R_CLEAR, R_VIEW, R_CONTROLS, R_LANG };
static Row g_rows[ROWS];

static void rows_build(void) {   /* las seis del juego, más juntas arriba, y la del idioma */
    static const RowDef lang = { .id = 660, .back = -1, .go = 100, .infos = 1, .help = 7, .kind = 2, .width = 0x8B, .dx = -32 };
    static __typeof__(*g_rows[0].info) info[1];
    memcpy(g_rows, FE() + 0xE00, 6 * sizeof(Row));
    Row *r = &g_rows[R_LANG];
    r->info = info;
    row_text(r, &lang);
    r->back = lang.back;
    r->go = lang.go;
    r->kind = lang.kind;
    for (int i = 0; i < ROWS; i++) {
        g_rows[i].x = 0x48;
        g_rows[i].y = 0x8E + i * 0x20;
    }
}

static void language(int es) {
    apply(es);
    port_opcion_guardar("idioma", es ? "es" : "en");
    menus_text();
    u8 on[ROWS];
    short grow[ROWS];
    for (int i = 0; i < ROWS; i++)
        on[i] = g_rows[i].on, grow[i] = g_rows[i].grow;
    rows_build();
    for (int i = 0; i < ROWS; i++)
        g_rows[i].on = on[i], g_rows[i].grow = grow[i];
    *(int *)(FE() + 0x10) = -2;   /* el fondo trae el título dibujado: que lo vuelva a leer */
    ui_select_bimg(15);
}

/* fe: +4 pantalla a la que se va, +6 entrando, +8 fila, +0xC sentido del cambio, +0xC4 borrado de récords (-1 nada, 0 y 1
 * pregunta, 10 y 11 hecho), +0xD0 aparición de la explicación, +0x918 aviso de que falta un control. */
void frontend_screen_settings(void) {
    u8 *fe = FE(), *players = PS2(0x0022871A), *yes = PS2(0x0022AC7D), *sel = fe + 8;
    u8 *const value[ROWS] = { 0, PS2(0x00228877), PS2(0x00228878), PS2(0x00228879), PS2(0x00228880), 0, 0 };
    static const short names[ROWS] = { 0, 0x1368, 0x1360, 0x1358, 0x1350, 0, 0 };
    short *next = (short *)(fe + 4), *ask = (short *)(fe + 0xC4), grow = *(short *)(fe + 0xD0);
    if (fe[6]) {
        ui_select_bimg(15);
        rows_build();
        ui_menu_init_items(g_rows, ROWS);
        *players = 2;
        *ask = -1;
        fe[0x918] = 0;
    }
    ui_draw_wave_background(20000);
    if (grow >= 0x1F && g_rows[*sel].info)
        ui_draw_info_box(g_rows[*sel].info->w * grow >> 10, g_rows[*sel].info->h * grow >> 10, g_rows[*sel].info->s);
    ui_draw_help_banner(0, g_rows[*sel].help, 0x21, 400, 0x24, 0x1DA);
    for (int i = 0; i < ROWS; i++) {
        int r, g, b;
        const char *s = i == R_LANG ? g_es ? "Espa\xF1ol" : "English" : value[i] ? ((const char **)GP(names[i]))[*value[i]] : 0;
        ui_highlight_pulse(&r, &g, &b, i == *sel);
        ui_draw_menu_item(r, g, b, g_rows, i);
        if (s)
            ui_draw_menu_widget(r, g, b, &g_rows[i], s);
    }
    ui_pad_poll();
    if (fe[0x918]) {
        if (ui_dialog_prompt(0, 100, ui_string_get(fe[0x918] == 1 ? 2800 : 2801), 0, -1) != -1)
            fe[0x918] = 0;
    } else if (*ask >= 0) {
        int done = *ask >= 2, r = ui_dialog_prompt(0, 100, ui_string_get(done ? *ask == 10 ? 2302 : 2303 : 2300 + *ask), done ? 0 : yes, -1);
        if (r != -1) {
            if (!done && r) {
                frontend_reset_records(*ask, 0);
                fe[0xD3] = 1;
                *ask += 10;
            } else
                *ask = -1;
        }
    } else {
        int r = (signed char)ui_menu_navigate(g_rows, ROWS), row = *sel;
        if (!r) {
            int d = ui_pad_button_hit(0x8000, -1, 1) ? -1 : ui_pad_button_hit(0x2000, -1, 1) ? 1 : 0;
            if (row == R_LANG && d)
                language(!g_es);
            else if (value[row])
                *value[row] ^= d & 1;   /* todas tienen dos valores */
            else
                d = 0;
            fe[0xC] = d;
        } else if (r == -1) {
            if (row == R_CLEAR) {
                *yes = 0;
                *ask = *value[R_CLEAR];
                audio_play_ui_sfx(0x48, -1);
            } else if (row == R_SAVE)
                *next = *value[R_SAVE] ? 700 : 800;
        } else if (*next == 1100) {
            int need = *value[R_NAME] ? pad_get_type(0) < 2 || pad_get_type(1) < 2 ? 2 : 0 : *(signed char *)(fe + 0xF8) ? 1 : 0;
            if (need) {
                fe[0x918] = need;
                *next = -1;
                audio_play_ui_sfx(0x4C, -1);
            } else {
                *players = *value[R_NAME] + 1;
                fe[0x919] = fe[0x91A] = 0;
            }
        }
    }
    ui_pad_update_repeat();
}
