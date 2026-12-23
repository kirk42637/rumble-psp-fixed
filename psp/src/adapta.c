/* Adaptación a PSP: lo que en la PS2 mostraba su control o su tarjeta de memoria.
 *
 *   pantallas.bin   dibujos de la PSP para las pantallas de ayuda y el menú de controles. Lo arma psp/tools/pantallas.py
 *                   con el disco del usuario y va junto al EBOOT; si no está, queda la imagen original.
 *   pantallas_es.bin   lo mismo en español (pantallas_es.py): se busca primero ahí, y lo que no traiga, en el otro.
 *   textos          los que hablaban de tarjetas, puertos o vibración; ui_string_get entrega los de aquí.
 *   controles       el menú de configuración, con un solo control en grande.
 *
 * Los botones de cada configuración están en pad.c. */
#include "platform.h"
#include <pspiofilemgr.h>
#include <pspthreadman.h>
#include <stdio.h>
#include <string.h>

typedef unsigned int W32;
extern W32 psp_gp_base;
extern u8 ps2_image[];
#define GPW(o) (*(W32 *)(psp_gp_base + (o)))
#define FE() ((u8 *)GPW(0x120C))   /* estado de los menús */
#define PS2(a) (ps2_image + ((a) - 0x00100000))

extern int g_es;   /* idioma.c */

/* ---- pantallas.bin: "RPA1", cantidad y parches ------------------------------------------------------------------ */
typedef struct {
    W32 key;               /* suma de la imagen o textura original */
    W32 at;                /* imagen: x | y << 16; textura: byte dentro del archivo original */
    unsigned short w, h;   /* imagen: tamaño del recorte en RGB de 24 bits; textura: h = 0 y w bytes / 16 */
    W32 src;               /* posición en pantallas.bin */
} Patch;
static struct { int n; Patch p[96]; } g_file[2] = { { -1 }, { -1 } };   /* 0: pantallas.bin, 1: pantallas_es.bin */

static W32 sum(const void *p, W32 n) {
    const W32 *w = p;
    W32 s = n;
    for (n >>= 2; n; n--)
        s = (s << 5 | s >> 27) ^ *w++;
    return s;
}

static SceUID patch_open(int es) {
    char path[300];
    snprintf(path, sizeof path, "%s/%s", g_dir, es ? "pantallas_es.bin" : "pantallas.bin");
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (g_file[es].n < 0) {
        W32 h[2] = { 0, 0 };
        Patch *p = g_file[es].p;
        g_file[es].n = 0;
        if (fd >= 0 && sceIoRead(fd, h, 8) == 8 && h[0] == 0x31415052 && h[1] <= sizeof g_file->p / sizeof *p &&
            sceIoRead(fd, p, h[1] * sizeof *p) == (int)(h[1] * sizeof *p))
            g_file[es].n = h[1];
        psp_log("%s: %d parches", es ? "pantallas_es" : "pantallas", g_file[es].n);
    }
    return fd;
}

/* Reemplaza partes de una imagen ya decodificada (px, RGBA) o de un archivo de texturas en memoria (px = 0). */
static int patch_from(int es, W32 key, void *data, W32 size, W32 *px, W32 w, W32 h) {
    if (!g_file[es].n)
        return 0;
    static u8 __attribute__((aligned(64))) buf[512 * 3 * 4];
    W32 t0 = sceKernelGetSystemTimeLow(), n = 0;
    SceUID fd = -1;
    if (g_file[es].n < 0)
        fd = patch_open(es);
    for (int i = 0; i < g_file[es].n; i++) {
        const Patch *q = &g_file[es].p[i];
        if (q->key != key || !q->h != !px)
            continue;
        if (fd < 0 && (fd = patch_open(es)) < 0)
            return 0;
        sceIoLseek32(fd, q->src, PSP_SEEK_SET);
        n++;
        if (!px) {
            if (q->at + q->w * 16u <= size)
                sceIoRead(fd, (u8 *)data + q->at, q->w * 16);
            continue;
        }
        W32 x0 = q->at & 0xFFFF, y0 = q->at >> 16;
        if (x0 + q->w > w || y0 + q->h > h || w > 512)
            continue;
        for (W32 y = 0; y < q->h; y += 4) {
            W32 rows = q->h - y < 4 ? q->h - y : 4;
            if (sceIoRead(fd, buf, rows * q->w * 3) != (int)(rows * q->w * 3))
                break;
            const u8 *s = buf;
            for (W32 r = 0; r < rows; r++) {
                W32 *o = px + (y0 + y + r) * w + x0;
                for (W32 x = 0; x < q->w; x++, s += 3)
                    *o++ = s[0] | s[1] << 8 | s[2] << 16 | 0x80000000u;
            }
        }
    }
    if (fd >= 0)
        sceIoClose(fd);
    if (n)
        psp_log("pantallas: %u parches en %08x, %u us", n, key, (W32)sceKernelGetSystemTimeLow() - t0);
    return n;
}
static int patch(void *data, W32 size, W32 *px, W32 w, W32 h) {
    if (!g_file[0].n && (!g_es || !g_file[1].n))
        return 0;
    W32 key = sum(data, size);
    int n = g_es ? patch_from(1, key, data, size, px, w, h) : 0;
    return n ? n : patch_from(0, key, data, size, px, w, h);
}

/* Desde ipu_decode_image. Tienen parches las imágenes de pantalla completa y, en español, las de escribir el nombre. */
void adapta_image(void *src, W32 size, W32 *px, W32 w, W32 h) {
    if ((w == 512 && h == 448) || (g_es && (w == 192 || w == 160)))
        patch(src, size, px, w, h);
}

/* Texturas de los menús: 1 trae los íconos de L1 y R1 de la línea de ayuda; la del bloque 'txf2', el control. */
W32 txf_load(W32 *node);
void RR_HandleTxf(W32 *node) {
    W32 slot = node[8];
    if (slot == 1)
        patch((void *)node[0], node[9], 0, 0, 0);
    W32 **table = (W32 **)GPW(-0x6AEC);
    (*table)[slot * 2] = 0;
    W32 bank = txf_load(node);
    (*table)[slot * 2] = bank;
}
static int g_art;   /* la textura del control ya es la PSP */
void RR_HandleTxf2(W32 *node) {
    W32 *slot = (W32 *)(FE() + 0x454 + (node[8] - 2) * 4);
    if (patch((void *)node[0], node[9], 0, 0, 0))
        g_art = 1;
    slot[0] = node[0];
    slot[1] = 0;
}

/* ---- textos ----------------------------------------------------------------------------------------------------- */
/* '[+n]' ensancha el cuadro de ayuda; ~ * # @ $ ^ + _ son íconos de botones; '{' es un guion y '|' un asterisco. */
typedef struct { int id; const char *s; } Text;
static const Text k_text[] = {   /* en orden */
    { 111, "[+20]Needs a second controller. Not available on PSP." },
    { 621, "[+37]Load or save your progress, or use a password." },
    { 622, "Memory Stick" },
    { 650, "Controls" },
    { 651, "[+22]Choose how the PSP buttons work." },
    { 660, "Language" },
    { 661, "[+10]Choose the language of the game." },
    { 2403, "Please do not remove the Memory Stick or turn off the console." },
    { 2404, "Memory Stick" },
    { 2801, "2 Players needs a second controller. Not available on PSP." },
    { 3012, "~ Previous Menu    $ Change Config" },
    { 9001, "Could not save. Check the space left on the Memory Stick." },   /* avisos de guardar.c */
    { 9002, "The save file was damaged. The previous copy was loaded." },
    { 9003, "The save file is damaged. Starting from scratch." },
    /* menú de controles */
    { 9101, "Power{Up 1" }, { 9102, "Power{Up 2" }, { 9103, "Stunt|" }, { 9104, "Camera/Horn" }, { 9105, "Steering" }, { 9106, "Rear{View" },
    { 9107, "Hand Brake" }, { 9108, "Accelerate" }, { 9109, "Brake/Reverse" }, { 9110, "Pause" }, { 9111, "Reset Vehicle" },
    { 9112, "Tap Up to change the camera, hold it for the horn" }, { 9113, "|Hold it in the air and push the stick or the D{pad" },
};

const char *idioma_text(int id, const char *original);   /* idioma.c: la traducción, o 0 */

static const char *find(const Text *t, int n, int id) {   /* ordenada por número */
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int m = (lo + hi) >> 1;
        if (t[m].id == id)
            return t[m].s;
        if (t[m].id < id) lo = m + 1;
        else hi = m - 1;
    }
    return 0;
}

const char *ui_string_get(int id) {
    if (id < 0)
        id = 0;
    const char *s = find(k_text, sizeof k_text / sizeof *k_text, id);
    if (!s)
        s = find(*(const Text **)(FE() + 0x450), *(int *)(FE() + 0x44C), id);
    const char *t = idioma_text(id, s);
    return t ? t : s;
}

/* ---- menú de controles ------------------------------------------------------------------------------------------ */
unsigned ui_select_bimg(int id);
int ui_sprite_slot_bind_tex(int x, int y, int bank, int slot, int w, int h, int uw, int uh);
void frontend_sync_pad_config(int port, int a, int b);
void ui_draw_wave_background(int v);
void ui_draw_rect(int r, int g, int b, int x0, int y0, int x1, int y1, int mode);
void ui_draw_line(int r, int g, int b, int x0, int y0, int x1, int y1, int thick, int mode);
void ui_draw_frame_border(int a, int b, int c, int x0, int y0, int x1, int y1, int style);
void ui_draw_sprite_quad(float x0, float y0, float x1, float y1, float z, int slot);
void ui_draw_help_banner(int port, const char *s, int x, int y, int x0, int x1);
void ui_text_select_font(int f);
void ui_text_set_shadow(float d, float a);
void text_set_advance_scale(float s);
int ui_text_draw(int r, int g, int b, const char *s, int x, int y, int align);
void ui_pad_poll(void);
void ui_pad_update_repeat(void);
signed char ui_pad_button_hit(int mask, int port, int repeat);

/* Filas usadas de la textura de 256x256 y altura de cada etiqueta en ella: igual que console() en pantallas.py. */
enum { TEX_H = 160, PX0 = 30, PX1 = 446, PY0 = 52, PY1 = 384, DX = 109, DY = 84 };
static const u8 k_row[12] = { 8, 38, 59, 76, 100, 8, 32, 59, 76, 92, 108, 126 };
#define TY(v) (DY + (v) * 448 / 272.f * 480 / 512)   /* fila de la textura a altura en 512x448, con píxeles cuadrados */

void frontend_screen_controller(void) {
    enum { L = 0, R = 5, T = 6 };   /* filas que cambian con la configuración */
    static const short act[3][3] = { { 9101, 9103, 9102 }, { 9103, 9101, 9102 }, { 9101, 9102, 9103 } };
    static const short rows[12] = { 0, 9104, 9105, 9106, 9105, 0, 0, 9107, 9108, 9109, 9110, 9111 };
    u8 *fe = FE(), *players = PS2(0x0022871A), *cfg = PS2(0x0022A044);
    if (fe[6]) {   /* entrada */
        ui_select_bimg(4);
        ui_sprite_slot_bind_tex(0x100, 0x100, 2, 0, 0x100, 0x100, 0x100, TEX_H);
        frontend_sync_pad_config(-1, 0, 0);
        fe[0x461] = *players;
        *(W32 *)(fe + 0xC8) = *cfg;
        *(unsigned short *)(fe + 0xC4) = 0;
        *players = 1;
    }
    if (*cfg > 2)
        *cfg = 0;
    ui_draw_wave_background(0x800);
    fe[0xD3] = 0;

    /* pestaña con el número y panel, como en el original */
    char title[40];
    snprintf(title, sizeof title, "%s %d", ui_string_get(2507), *cfg + 1);
    ui_draw_rect(0x3B, 0x3D, 0x32, PX0, PY0, PX1, PY1, -0xBF);
    ui_draw_rect(0x3B, 0x3D, 0x32, PX0, PY0 - 22, 175, PY0 - 2, -0xC9);
    ui_draw_line(0xF0, 0xDC, 0xBE, PX0, PY0 - 22, 175, PY0 - 22, 1, 0);
    ui_draw_line(0xF0, 0xDC, 0xBE, PX0, PY0 - 22, PX0, PY0, 1, 0);
    ui_draw_line(0xF0, 0xDC, 0xBE, 175, PY0 - 22, 175, PY0 - 1, 1, 0);
    ui_draw_frame_border(0, 0, 0, PX0, PY0, PX1, PY1, 0);
    ui_text_select_font(0);
    ui_text_draw(0xE0, 0xE0, 10, title, PX0 + 9, PY0 - 20, 0);
    ui_draw_help_banner(0, ui_string_get(3012), 0xB6, PY0 - 21, 0xB6, PX1);

    if (g_art)   /* sin pantallas.bin no hay dibujo: cada etiqueta dice su botón */
        ui_draw_sprite_quad(DX, DY, DX + 256, TY(TEX_H), 0.0f, 0);
    ui_text_select_font(0);
    ui_text_set_shadow(1.0f, 0.95f);
    text_set_advance_scale(0.94f);
    for (int i = 0; i < 12; i++) {
        const char *s = ui_string_get(i == L ? act[*cfg][0] : i == R ? act[*cfg][1] : i == T ? act[*cfg][2] : rows[i]);
        static const char *const key[12] = { "L", "Up", "Left/Right", "Down", "Stick", "R", "~", "@", "*", "#", "START", "SELECT" };
        if (!g_art) {
            snprintf(title, sizeof title, "%s  %s", key[i], s);
            ui_text_draw(0x9B, 0x9B, 0x9B, title, i < R ? PX0 + 14 : DX + 150, PY0 + 40 + (i < R ? i : i - R) * 32, 0);
            continue;
        }
        ui_text_draw(0x9B, 0x9B, 0x9B, s, i < R ? DX + 27 : DX + 227, (int)TY(k_row[i]) - 9, i < R ? 2 : 0);
    }
    text_set_advance_scale(1.0f);
    ui_text_draw(0xE0, 0xE0, 10, ui_string_get(9112), 237, PY1 - 30, 1);
    ui_text_draw(0xE0, 0xE0, 10, ui_string_get(9113), 237, PY1 + 14, 1);
    ui_text_set_shadow(0.0f, 0.0f);

    ui_pad_poll();
    int d = ui_pad_button_hit(0x2000, 0, 1) ? 1 : ui_pad_button_hit(0x8000, 0, 1) ? 2 : 0;
    if (d) {
        *cfg = (*cfg + d) % 3;
        fe[0xC] = 1;
    } else if (ui_pad_button_hit(0x10, 0, 1)) {
        *(short *)(fe + 4) = 400;   /* volver a las opciones */
    }
    ui_pad_update_repeat();
    if (fe[7]) {   /* salida: con otra configuración, la próxima carga muestra su ayuda */
        *players = fe[0x461];
        if (*(W32 *)(fe + 0xC8) != *cfg)
            *PS2(0x0022871D) = 1;
    }
}
