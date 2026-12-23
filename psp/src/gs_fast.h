/* Camino rápido de vértices: gs_psp.c (dueño del lote) y vu1_native.inc escriben triángulos indexados directo. */
#ifndef GS_FAST_H
#define GS_FAST_H

typedef struct {
    float u, v;
    unsigned int color;
    float x, y, z;
} Vtx;

#define BATCH_MAX 4096
#define IDX_MAX 16384
extern Vtx *g_batch;             /* ventana del lote abierto: siempre hay lugar para BATCH_MAX y IDX_MAX */
extern unsigned short *g_idx;
extern int g_batch_n, g_idx_n;

/* Estado del GS ya calculado para todo un paquete: pantalla PSP = píxel de PS2 * a + b. */
typedef struct {
    float ax, bx, ay, by;   /* x, y en píxeles de PS2 (sin el 1/16) */
    float zk;               /* z (24 bits) al Z de 16 bits */
    float us, vs;           /* tamaño de la textura */
    float us3, vs3;         /* lo mismo para el modo 3D (coordenadas de 0 a 1) */
    unsigned int gen;       /* versión del estado con que se calculó (0: nunca) */
    int mod;                /* se duplica todo el color (MODULATE), si no solo el alfa */
} GsFx;

/* Prepara el estado y el lote para nv vértices y ni índices más. 0: estos dibujos no se ven o hay que usar el
 * camino normal. n = vértices del paquete (estadísticas). */
int psp_fx_begin(GsFx *fx, int nv, int ni, int n);

/* Igual, para mallas en modo 3D: el vértice lleva (X, Y, W) ya transformados, con pantalla = centro + mitad * (X, -Y) / W,
 * y el GE divide, interpola con perspectiva y saca Z = a + b / W (en unidades de Z del GS). */
#define SCR_HW 240.0f   /* mitad de la pantalla de PSP */
#define SCR_HH 136.0f
int psp_fx_begin3(GsFx *fx, int nv, int ni, int n, float a, float b);

/* Leer el reloj cuesta: el perfil fino (por programa de VU1 y por paquete GIF) se toma 1 de cada tantos cuadros. */
#define PROF_EVERY 30
extern int psp_prof_on;   /* 1: por programa y por paquete; 2: reparto de la cadena por partes (psp_part); 0: sin reloj */
enum { T_WALK, T_VIF, T_VU1, T_GIF, T_FEED, T_DRAW, T_BEGIN, T_CUT, T_ENV, T_N };
int psp_part_(int k);     /* desde aquí el tiempo va a la parte k; devuelve la de antes */
#define psp_part(k) (__builtin_expect(psp_prof_on == 2, 0) ? psp_part_(k) : 0)
#define GEO_T(k) ((void)psp_part(k))

/* Color PS2 (0x80 = 1.0) a PSP: duplica el alfa con tope. El RGB va tal cual: con MODULATE el GE duplica el resultado
 * (GU_FRAGMENT_2X, tex_bind). Duplicarlo aquí volvía blanco todo color de más de 0x80, como los del marcador. */
static inline unsigned int fx_color(unsigned int c, int mod) {
    unsigned int hi = (c >> 7) & 0x01010101u, d = ((c & 0x7F7F7F7Fu) << 1) | ((hi << 8) - hi);
    (void)mod;
    return (c & 0x00FFFFFFu) | (d & 0xFF000000u);
}
#endif
