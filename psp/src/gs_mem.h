/* Memoria local del GS y texturas (gs_mem.c). Código propio del port. */
#ifndef GS_MEM_H
#define GS_MEM_H
#include <psptypes.h>

typedef struct {
    u32 *data;             /* RGBA8888 (o índices si clut) en RAM, por bloques (swizzle) y ya escrita a memoria */
    u16 w, h, stride;    /* tamaño de la textura PSP (potencia de 2, máximo 512) */
    u16 shift;           /* reducción respecto del tamaño de PS2 (TW/TH > 512) */
    const u32 *clut;     /* no nulo: data son índices y esta es la paleta RGBA */
    u32 clut_id;         /* cambia cuando cambia el contenido */
    u16 clut_n;          /* colores en la paleta: 16 (data en T4 de PSP) o 256 (T8) */
#define GS_MIPS 4        /* nivel 0 y hasta 3 más (MIPTBP1) */
    u16 levels, mip_stride[GS_MIPS - 1];
    u32 *mip[GS_MIPS - 1];
    const u32 *cmd;      /* órdenes del GE con la dirección, el ancho y el tamaño de cada nivel */
    u32 cmd_n;
} gs_tex_t;

typedef struct {
    unsigned int uploads, local_copies, stores, image_bytes;
    unsigned int binds, decoded, invalidated, pool_resets;
    unsigned int clut_scan, clut_new;   /* paletas miradas al buscar y convertidas */
    unsigned int psm_upload[64], psm_draw[64];
} gs_mem_stats_t;
extern gs_mem_stats_t gs_mem_stats;
extern u32 gs_mem_gen;   /* cambia cuando se descarta una textura o una paleta ya entregada */

/* Memoria de video libre: detrás de los tres cuadros, el Z y la silueta de la sombra (gs_psp.c, presenta.inc). */
#define GS_VRAM_FREE (512 * 272 * 14 + 128 * 128 * 4)
void gs_mem_frame(int ready);
void gs_mem_pools(u32 *o);   /* KB: video usada, video total, RAM usada, RAM total; texturas pedidas en video y en RAM */

/* Registros de transferencia 0x50-0x53 (BITBLTBUF, TRXPOS, TRXREG, TRXDIR). */
void gs_mem_reg(u32 reg, u64 v);
/* Datos de un paquete GIF IMAGE. */
void gs_mem_image(const void *src, u32 qw);
/* Textura de TEX0 decodificada (texa: TA0 | AEM<<15 | TA1<<16). 0 si no se pudo. */
const gs_tex_t *gs_tex_get(u64 tex0, u32 texa, u32 mxl, u64 miptbp1);   /* vale hasta la próxima llamada */

#endif
