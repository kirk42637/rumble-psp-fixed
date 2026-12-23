/* Imágenes comprimidas "ipum" (fondos, miniaturas de autos y pistas): en PS2 las decodifica el IPU. Son macrobloques
 * intra de MPEG-2 en orden de lectura, sin cabeceras de secuencia. Código propio según ISO/IEC 13818-2.
 *
 * Formato: "ipum", tamaño (u32), ancho y alto (u16), cuadros (u32); luego un byte de opciones (IDP 0-1, DTD 2, AS 4,
 * IVF 5, QST 6, MPEG1 7) y los macrobloques.
 * Se compila también en la PC para probarlo (IPU_HOST, ver psp/tools/ipu_host.c). */
#include <string.h>
#include "ipu.h"

typedef struct { unsigned char run, level, len; unsigned short code; } Vlc;
/* Coeficientes AC: tablas B-14 y B-15 de la norma (sin el bit de signo). */
static const Vlc k_b14[] = {
    {0,1,2,0x3}, {1,1,3,0x3}, {0,2,4,0x4}, {2,1,4,0x5}, {0,3,5,0x5}, {3,1,5,0x7}, {4,1,5,0x6}, {1,2,6,0x6},
    {5,1,6,0x7}, {6,1,6,0x5}, {7,1,6,0x4}, {0,4,7,0x6}, {2,2,7,0x4}, {8,1,7,0x7}, {9,1,7,0x5}, {0,5,8,0x26},
    {0,6,8,0x21}, {1,3,8,0x25}, {3,2,8,0x24}, {10,1,8,0x27}, {11,1,8,0x23}, {12,1,8,0x22}, {13,1,8,0x20},
    {0,7,10,0xA}, {1,4,10,0xC}, {2,3,10,0xB}, {4,2,10,0xF}, {5,2,10,0x9}, {14,1,10,0xE}, {15,1,10,0xD},
    {16,1,10,0x8}, {0,8,12,0x1D}, {0,9,12,0x18}, {0,10,12,0x13}, {0,11,12,0x10}, {1,5,12,0x1B}, {2,4,12,0x14},
    {0,12,13,0x1A}, {0,13,13,0x19}, {0,14,13,0x18}, {0,15,13,0x17}, {3,3,12,0x1C}, {4,3,12,0x12}, {6,2,12,0x1E},
    {7,2,12,0x15}, {8,2,12,0x11}, {17,1,12,0x1F}, {18,1,12,0x1A}, {19,1,12,0x19}, {20,1,12,0x17}, {21,1,12,0x16},
    {1,6,13,0x16}, {1,7,13,0x15}, {2,5,13,0x14}, {3,4,13,0x13}, {5,3,13,0x12}, {9,2,13,0x11}, {10,2,13,0x10},
    {22,1,13,0x1F}, {23,1,13,0x1E}, {24,1,13,0x1D}, {25,1,13,0x1C}, {26,1,13,0x1B}, {0,16,14,0x1F}, {0,17,14,0x1E},
    {0,18,14,0x1D}, {0,19,14,0x1C}, {0,20,14,0x1B}, {0,21,14,0x1A}, {0,22,14,0x19}, {0,23,14,0x18}, {0,24,14,0x17},
    {0,25,14,0x16}, {0,26,14,0x15}, {0,27,14,0x14}, {0,28,14,0x13}, {0,29,14,0x12}, {0,30,14,0x11}, {0,31,14,0x10},
    {0,32,15,0x18}, {0,33,15,0x17}, {0,34,15,0x16}, {0,35,15,0x15}, {0,36,15,0x14}, {0,37,15,0x13}, {0,38,15,0x12},
    {0,39,15,0x11}, {0,40,15,0x10}, {1,8,15,0x1F}, {1,9,15,0x1E}, {1,10,15,0x1D}, {1,11,15,0x1C}, {1,12,15,0x1B},
    {1,13,15,0x1A}, {1,14,15,0x19}, {1,15,16,0x13}, {1,16,16,0x12}, {1,17,16,0x11}, {1,18,16,0x10}, {6,3,16,0x14},
    {11,2,16,0x1A}, {12,2,16,0x19}, {13,2,16,0x18}, {14,2,16,0x17}, {15,2,16,0x16}, {16,2,16,0x15}, {27,1,16,0x1F},
    {28,1,16,0x1E}, {29,1,16,0x1D}, {30,1,16,0x1C}, {31,1,16,0x1B},
};
static const Vlc k_b15[] = {
    {0,1,2,0x2}, {1,1,3,0x2}, {0,2,3,0x6}, {2,1,5,0x5}, {0,3,4,0x7}, {3,1,5,0x7}, {4,1,6,0x6}, {1,2,5,0x6},
    {5,1,6,0x7}, {6,1,7,0x6}, {7,1,7,0x4}, {0,4,5,0x1C}, {2,2,7,0x7}, {8,1,7,0x5}, {9,1,7,0x78}, {0,5,5,0x1D},
    {0,6,6,0x5}, {1,3,7,0x79}, {3,2,8,0x26}, {10,1,7,0x7A}, {11,1,8,0x21}, {12,1,8,0x25}, {13,1,8,0x24}, {0,7,6,0x4},
    {1,4,8,0x27}, {2,3,8,0xFC}, {4,2,8,0xFD}, {5,2,9,0x4}, {14,1,9,0x5}, {15,1,9,0x7}, {16,1,10,0xD}, {0,8,7,0x7B},
    {0,9,7,0x7C}, {0,10,8,0x23}, {0,11,8,0x22}, {1,5,8,0x20}, {2,4,10,0xC}, {0,12,8,0xFA}, {0,13,8,0xFB},
    {0,14,8,0xFE}, {0,15,8,0xFF}, {3,3,12,0x1C}, {4,3,12,0x12}, {6,2,12,0x1E}, {7,2,12,0x15}, {8,2,12,0x11},
    {17,1,12,0x1F}, {18,1,12,0x1A}, {19,1,12,0x19}, {20,1,12,0x17}, {21,1,12,0x16}, {1,6,13,0x16}, {1,7,13,0x15},
    {2,5,13,0x14}, {3,4,13,0x13}, {5,3,13,0x12}, {9,2,13,0x11}, {10,2,13,0x10}, {22,1,13,0x1F}, {23,1,13,0x1E},
    {24,1,13,0x1D}, {25,1,13,0x1C}, {26,1,13,0x1B}, {0,16,14,0x1F}, {0,17,14,0x1E}, {0,18,14,0x1D}, {0,19,14,0x1C},
    {0,20,14,0x1B}, {0,21,14,0x1A}, {0,22,14,0x19}, {0,23,14,0x18}, {0,24,14,0x17}, {0,25,14,0x16}, {0,26,14,0x15},
    {0,27,14,0x14}, {0,28,14,0x13}, {0,29,14,0x12}, {0,30,14,0x11}, {0,31,14,0x10}, {0,32,15,0x18}, {0,33,15,0x17},
    {0,34,15,0x16}, {0,35,15,0x15}, {0,36,15,0x14}, {0,37,15,0x13}, {0,38,15,0x12}, {0,39,15,0x11}, {0,40,15,0x10},
    {1,8,15,0x1F}, {1,9,15,0x1E}, {1,10,15,0x1D}, {1,11,15,0x1C}, {1,12,15,0x1B}, {1,13,15,0x1A}, {1,14,15,0x19},
    {1,15,16,0x13}, {1,16,16,0x12}, {1,17,16,0x11}, {1,18,16,0x10}, {6,3,16,0x14}, {11,2,16,0x1A}, {12,2,16,0x19},
    {13,2,16,0x18}, {14,2,16,0x17}, {15,2,16,0x16}, {16,2,16,0x15}, {27,1,16,0x1F}, {28,1,16,0x1E}, {29,1,16,0x1D},
    {30,1,16,0x1C}, {31,1,16,0x1B},
};
enum { AC_EOB = 64, AC_ESC = 65 };
/* Todo código de 10 bits o más empieza con seis ceros: lo corto se busca con 9 bits y lo que empieza así con 16. */
typedef struct { unsigned char run, level, len; } Ac;
static Ac g_ac[2][512 + 1024];
static int g_ready;

static const unsigned char k_zigzag[2][64] = {
    { 0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
      35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 },
    { 0, 8, 16, 24, 1, 9, 2, 10, 17, 25, 32, 40, 48, 56, 57, 49, 41, 33, 26, 18, 3, 11, 4, 12, 19, 27, 34, 42, 50, 58, 35, 43,
      51, 59, 20, 28, 5, 13, 6, 14, 21, 29, 36, 44, 52, 60, 37, 45, 53, 61, 22, 30, 7, 15, 23, 31, 38, 46, 54, 62, 39, 47, 55, 63 } };
static const unsigned char k_quant[64] = {
    8, 16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34, 34, 38, 22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58, 26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83 };
static const unsigned char k_nonlinear[32] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 18, 20, 22, 24, 28, 32, 36, 40, 44,
                                               48, 52, 56, 64, 72, 80, 88, 96, 104, 112 };

static void ac_put(Ac *t, int run, int level, int len, unsigned code) {
    Ac e = { run, level, len };
    unsigned a = code << (16 - len), n = 1u << (16 - len);
    if (a < 1024)
        for (unsigned i = 0; i < n; i++) t[512 + a + i] = e;
    else
        for (unsigned i = 0; i < n >> 7; i++) t[(a >> 7) + i] = e;
}

static void build(void) {
    for (unsigned i = 0; i < sizeof k_b14 / sizeof *k_b14; i++)
        ac_put(g_ac[0], k_b14[i].run, k_b14[i].level, k_b14[i].len, k_b14[i].code);
    for (unsigned i = 0; i < sizeof k_b15 / sizeof *k_b15; i++)
        ac_put(g_ac[1], k_b15[i].run, k_b15[i].level, k_b15[i].len, k_b15[i].code);
    ac_put(g_ac[0], AC_EOB, 0, 2, 2);
    ac_put(g_ac[1], AC_EOB, 0, 4, 6);
    ac_put(g_ac[0], AC_ESC, 0, 6, 1);
    ac_put(g_ac[1], AC_ESC, 0, 6, 1);
    g_ready = 1;
}

/* Lee 32 bits sin alinear desde el byte en curso; quedan al menos 25 válidos y nunca se piden más de 16. */
typedef struct { const unsigned char *p; unsigned pos, end; int err; } Bits;
typedef struct __attribute__((packed, may_alias)) { unsigned v; } Una;
static inline unsigned peek(Bits *b, int k) {
    return __builtin_bswap32(((const Una *)(b->p + (b->pos >> 3)))->v) << (b->pos & 7) >> (32 - k);
}
static inline void skip(Bits *b, int k) { b->pos += k; }
static inline unsigned get(Bits *b, int k) { unsigned v = peek(b, k); skip(b, k); return v; }

static int dc_diff(Bits *b, int chroma) {   /* tablas B-12 (luma) y B-13 (croma) */
    int size, ones = 0;
    unsigned v = peek(b, 10);
    if (!chroma && v >> 7 < 7) {
        static const unsigned char s[7] = { 1, 1, 2, 2, 0, 3, 4 }, l[7] = { 2, 2, 2, 2, 3, 3, 3 };
        size = s[v >> 7];
        skip(b, l[v >> 7]);
    } else if (chroma && v >> 8 < 3) {
        size = v >> 8;
        skip(b, 2);
    } else {   /* una fila de unos: la cantidad da el tamaño */
        int max = chroma ? 10 : 9;
        while (ones < max && v >> (9 - ones) & 1) ones++;
        size = ones == max ? 11 : ones + (chroma ? 1 : 2);
        skip(b, ones == max ? max : ones + 1);
    }
    if (!size)
        return 0;
    int d = get(b, size);
    return d >> (size - 1) ? d : d - (1 << size) + 1;
}

/* IDCT 8x8 en punto flotante: filas y luego columnas, con la separación par/impar. */
static inline void idct1(float *v, int s) {
    const float c1 = 0.98078528f, c2 = 0.92387953f, c3 = 0.83146961f, c4 = 0.70710678f, c5 = 0.55557023f,
                c6 = 0.38268343f, c7 = 0.19509032f;
    float x0 = v[0], x1 = v[s], x2 = v[2 * s], x3 = v[3 * s], x4 = v[4 * s], x5 = v[5 * s], x6 = v[6 * s], x7 = v[7 * s];
    float p = (x0 + x4) * c4, q = (x0 - x4) * c4, r = x2 * c2 + x6 * c6, t = x2 * c6 - x6 * c2;
    float e0 = p + r, e3 = p - r, e1 = q + t, e2 = q - t;
    float o0 = x1 * c1 + x3 * c3 + x5 * c5 + x7 * c7, o1 = x1 * c3 - x3 * c7 - x5 * c1 - x7 * c5;
    float o2 = x1 * c5 - x3 * c1 + x5 * c7 + x7 * c3, o3 = x1 * c7 - x3 * c5 + x5 * c3 - x7 * c1;
    v[0] = (e0 + o0) * 0.5f; v[7 * s] = (e0 - o0) * 0.5f; v[s] = (e1 + o1) * 0.5f; v[6 * s] = (e1 - o1) * 0.5f;
    v[2 * s] = (e2 + o2) * 0.5f; v[5 * s] = (e2 - o2) * 0.5f; v[3 * s] = (e3 + o3) * 0.5f; v[4 * s] = (e3 - o3) * 0.5f;
}

#ifdef __psp__
/* La misma IDCT en la VFPU: cada pasada son dos productos de 4x4 (pares e impares) y una suma. Usa las matrices 0 a 7; fuera
 * de un programa de la VU1 nadie guarda nada ahí (vu1_native.inc y geo.inc cargan lo suyo al empezar). */
#define H1 0.49039264f
#define H2 0.46193977f
#define H3 0.41573481f
#define H4 0.35355339f
#define H5 0.27778512f
#define H6 0.19134172f
#define H7 0.09754516f
static const float k_even[16] __attribute__((aligned(16))) = {
    H4, H2, H4, H6,  H4, H6, -H4, -H2,  H4, -H6, -H4, H2,  H4, -H2, H4, -H6 };
static const float k_odd[16] __attribute__((aligned(16))) = {
    H1, H3, H5, H7,  H3, -H7, -H1, -H5,  H5, -H1, H7, H3,  H7, -H5, H3, -H1 };
#define MIX "vmmul.q M200, M000, M600\n vmmul.q M300, M100, M700\n" \
            "vadd.q C400, C200, C300\n vadd.q C410, C210, C310\n vadd.q C420, C220, C320\n vadd.q C430, C230, C330\n" \
            "vsub.q C500, C230, C330\n vsub.q C510, C220, C320\n vsub.q C520, C210, C310\n vsub.q C530, C200, C300\n"
static void idct_load(void) {
    __asm__ volatile("lv.q C600, 0(%0)\n lv.q C610, 16(%0)\n lv.q C620, 32(%0)\n lv.q C630, 48(%0)\n"
                     "lv.q C700, 0(%1)\n lv.q C710, 16(%1)\n lv.q C720, 32(%1)\n lv.q C730, 48(%1)\n"
                     : : "r"(k_even), "r"(k_odd), "m"(k_even), "m"(k_odd));
}
static void idct8(float *f) {
    for (float *p = f; p < f + 8; p += 4)   /* a lo alto, cuatro columnas por vuelta */
        __asm__ volatile("lv.q C000, 0(%0)\n lv.q C010, 64(%0)\n lv.q C020, 128(%0)\n lv.q C030, 192(%0)\n"
                         "lv.q C100, 32(%0)\n lv.q C110, 96(%0)\n lv.q C120, 160(%0)\n lv.q C130, 224(%0)\n" MIX
                         "sv.q C400, 0(%0)\n sv.q C410, 32(%0)\n sv.q C420, 64(%0)\n sv.q C430, 96(%0)\n"
                         "sv.q C500, 128(%0)\n sv.q C510, 160(%0)\n sv.q C520, 192(%0)\n sv.q C530, 224(%0)\n" : : "r"(p) : "memory");
    for (float *p = f; p < f + 64; p += 32)   /* a lo ancho, cuatro filas por vuelta */
        __asm__ volatile("lv.q R400, 0(%0)\n lv.q R401, 32(%0)\n lv.q R402, 64(%0)\n lv.q R403, 96(%0)\n"
                         "lv.q R500, 16(%0)\n lv.q R501, 48(%0)\n lv.q R502, 80(%0)\n lv.q R503, 112(%0)\n"
                         "vmov.q C000, C400\n vmov.q C010, C420\n vmov.q C020, C500\n vmov.q C030, C520\n"
                         "vmov.q C100, C410\n vmov.q C110, C430\n vmov.q C120, C510\n vmov.q C130, C530\n" MIX
                         "sv.q R400, 0(%0)\n sv.q R401, 32(%0)\n sv.q R402, 64(%0)\n sv.q R403, 96(%0)\n"
                         "sv.q R500, 16(%0)\n sv.q R501, 48(%0)\n sv.q R502, 80(%0)\n sv.q R503, 112(%0)\n" : : "r"(p) : "memory");
}
static void fill64(float *f, float d) {
    __asm__ volatile("mtv %0, S000\n vscl.q C010, C010[1,1,1,1], S000\n" : : "r"(d));
    for (int i = 0; i < 64; i += 8)
        __asm__ volatile("sv.q C010, 0(%0)\n sv.q C010, 16(%0)\n" : : "r"(f + i) : "memory");
}
/* 16 píxeles: la conversión de punto fijo recorta a 0-255 sola (vf2iz con 23 bits y vi2uc). La matriz 5 lleva las constantes. */
static const float k_yuv[16] __attribute__((aligned(16))) = {
    1.1640625f, 0.5f - 16.0f * 1.1640625f, 128.0f, 0,  1.59375f, -0.8125f, -0.390625f, 2.015625f, 1, 1, 1, 1, 0, 0, 0, 0 };
static void row16(unsigned *o, const float *l0, const float *l1, const float *cb, const float *cr) {
#define PX4(c, d) "vscl.q C100, C100, S500\n vadd.q C100, C100, C530\n" \
                  "vmov.q C110, C300" c "\n vmov.q C120, C310" c "\n" \
                  "vscl.q C200, C120, S510\n vscl.q C210, C120, S511\n vscl.q C220, C110, S512\n vscl.q C230, C110, S513\n" \
                  "vadd.q C000, C100, C200\n vadd.q C010, C100, C210\n vadd.q C010, C010, C220\n vadd.q C020, C100, C230\n" \
                  "vf2iz.q C000, C000, 23\n vf2iz.q C010, C010, 23\n vf2iz.q C020, C020, 23\n" \
                  "vi2uc.q S400, R000\n vi2uc.q S401, R001\n vi2uc.q S402, R002\n vi2uc.q S403, R003\n sv.q C400, " d "\n"
    for (int i = 0; i < 2; i++, o += 8, cb += 4, cr += 4, l0 = l1)
        __asm__ volatile("lv.q C300, %3\n lv.q C310, %4\n vsub.q C300, C300, C520\n vsub.q C310, C310, C520\n"
                         "lv.q C100, %1\n" PX4("[x,x,y,y]", "%0")
                         "lv.q C100, %2\n" PX4("[z,z,w,w]", "16+%0")
                         : "=o"(*(struct { unsigned w[8]; } *)o)
                         : "m"(*(const struct { float w[4]; } *)l0), "m"(*(const struct { float w[4]; } *)(l0 + 4)),
                           "m"(*(const struct { float w[4]; } *)cb), "m"(*(const struct { float w[4]; } *)cr));
}
static void yuv_load(void) {   /* C530 = suma de la luma, C520 = 128, S500 = escala; el alfa 0x80 queda en C030 */
    static const unsigned a[4] __attribute__((aligned(16))) = { 0x40000000, 0x40000000, 0x40000000, 0x40000000 };
    __asm__ volatile("lv.q C500, 0(%0)\n lv.q C510, 16(%0)\n lv.q C520, 32(%0)\n"
                     "vscl.q C530, C520, S501\n vscl.q C520, C520, S502\n lv.q C030, 0(%1)\n"
                     : : "r"(k_yuv), "r"(a), "m"(k_yuv), "m"(a));
}
#endif
int ipu_lento;   /* 1: todo en C (para comparar con la VFPU) */

static void block(Bits *b, float *f, int chroma, int *pred, int flags, int q) {
    int prec = flags & 3, mpeg1 = flags >> 7 & 1;
    const Ac *t = g_ac[flags >> 5 & 1];
    const unsigned char *zz = k_zigzag[flags >> 4 & 1];
    unsigned rows = 0;
#ifdef __psp__
    if (!ipu_lento)
        fill64(f, 0.0f);
    else
#endif
        memset(f, 0, 64 * sizeof *f);
    *pred += dc_diff(b, chroma);
    f[0] = (float)(*pred << (3 - prec));
    for (int i = 1;;) {
        unsigned v = peek(b, 16);
        const Ac *e = v < 1024 ? &t[512 + v] : &t[v >> 7];
        int run, level;
        if (!e->len) { b->err = 1; return; }
        skip(b, e->len);
        if (e->run == AC_EOB)
            break;
        if (e->run == AC_ESC) {
            run = get(b, 6);
            if (mpeg1) {
                level = (int)(signed char)get(b, 8);
                if (level == 0) level = get(b, 8);
                else if (level == -128) level = (int)get(b, 8) - 256;
            } else {
                level = (int)get(b, 12);
                if (level & 0x800) level -= 4096;
            }
        } else {
            run = e->run;
            level = get(b, 1) ? -(int)e->level : e->level;
        }
        i += run;
        if (i > 63) { b->err = 2; return; }
        int k = zz[i++];
        int c = level * q * k_quant[k] / 16;
        f[k] = (float)(c > 2047 ? 2047 : c < -2048 ? -2048 : c);
        rows |= 1u << (k >> 3);
    }
    if (!rows) {   /* solo DC */
        float d = f[0] * 0.125f;
#ifdef __psp__
        if (!ipu_lento) {
            fill64(f, d);
            return;
        }
#endif
        for (int i = 0; i < 64; i++) f[i] = d;
        return;
    }
#ifdef __psp__
    if (!ipu_lento) {
        idct8(f);
        return;
    }
#endif
    rows |= 1;
    for (int r = 0; r < 8; r++)
        if (rows >> r & 1) idct1(f + r * 8, 1);
    for (int c = 0; c < 8; c++) idct1(f + c, 8);
}

static inline unsigned clamp8(float v) { int i = (int)v; return i < 0 ? 0 : i > 255 ? 255 : i; }

/* Decodifica a RGBA de PS2 (alfa 0x80 = opaco), ancho por alto redondeados a 16. Devuelve los macrobloques leídos. */
int ipu_decode(const unsigned char *src, unsigned size, unsigned *out, int w, int h) {
    if (!g_ready)
        build();
    int mw = w >> 4, mh = h >> 4, n = 0;
    Bits b = { src + 17, 0, (size > 17 ? size - 17 : 0) * 8 + 64, 0 };
    int flags = src[16], prec = flags & 3;
    int nl = flags >> 6 & 1, q = nl ? k_nonlinear[1] : 2, pred[3];
    pred[0] = pred[1] = pred[2] = 128 << prec;
    for (; n < mw * mh; n++) {
        if (n && !get(&b, 1))   /* incremento de dirección: siempre 1 */
            return n;
        if (!get(&b, 1)) {      /* macroblock_type: 1 intra, 01 intra con cuantizador nuevo */
            if (!get(&b, 1))
                return n;
            int field = flags & 4 ? get(&b, 1) : 0;
            int c = get(&b, 5);
            q = nl ? k_nonlinear[c] : c * 2;
            flags = (flags & ~0x100) | field << 8;
        } else {
            flags = (flags & ~0x100) | (flags & 4 ? get(&b, 1) : 0) << 8;
        }
        static float __attribute__((aligned(64))) f[6][64];
#ifdef __psp__
        if (!ipu_lento)
            idct_load();
#endif
        for (int i = 0; i < 6; i++) {
            block(&b, f[i], i > 3, &pred[i > 3 ? i - 3 : 0], flags, q);
            if (b.err || b.pos > b.end)
                return n;
        }
#ifdef __psp__
        int fast = !ipu_lento && !((unsigned)out & 15) && !(w & 3);
        if (fast)
            yuv_load();
#endif
        unsigned *o = out + (n / mw) * 16 * w + (n % mw) * 16;
        for (int y = 0; y < 16; y++, o += w) {
            /* con dct_type = campo, los bloques 0-1 son las líneas pares y los 2-3 las impares */
            const float *l = flags & 0x100 ? f[(y & 1) * 2] + (y >> 1) * 8 : f[(y >> 3) * 2] + (y & 7) * 8;
            const float *cb = f[4] + (y >> 1) * 8, *cr = f[5] + (y >> 1) * 8;
#ifdef __psp__
            if (fast) {
                row16(o, l, l + 64, cb, cr);
                continue;
            }
#endif
            for (int x = 0; x < 16; x++) {
                float yy = (l[x < 8 ? x : x - 8 + 64] - 16.0f) * 1.1640625f + 0.5f, u = cb[x >> 1] - 128.0f, v = cr[x >> 1] - 128.0f;
                o[x] = clamp8(yy + 1.59375f * v) | clamp8(yy - 0.390625f * u - 0.8125f * v) << 8 |
                       clamp8(yy + 2.015625f * u) << 16 | 0x80000000u;
            }
        }
    }
    return n;
}
