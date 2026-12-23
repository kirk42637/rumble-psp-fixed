/* SPU2 por software: lo justo que usa el módulo de audio del juego (voces ADPCM, envolventes, volúmenes, IRQ). */
#ifndef SND_SPU_H
#define SND_SPU_H

typedef unsigned char u8_t;
typedef unsigned short u16_t;
typedef unsigned int u32_t;

#define SPU_RAM_SIZE 0x200000u
/* Mezcla interna a 22050 Hz: la música y las locuciones están a esa frecuencia y los efectos entre 12000 y 24000.
 * spu_up2 la sube a 44100 para la salida. El SPU2 real va a 48000; el paso de cada voz se ajusta. */
#ifdef SND_REF              /* solo en PC: a 48000 Hz y siempre con el filtro del SPU2, para comparar */
#define SND_RATE 48000
#else
#define SND_RATE 22050
#endif
#define SND_OUT_RATE (2 * SND_RATE)
#define SPU_SUB 32          /* muestras entre actualizaciones de la envolvente */

typedef struct {
    u32_t ssa, lsa, nax;            /* direcciones en bytes dentro de la RAM del SPU */
    u16_t pitch, adsr1, adsr2;      /* 0x1000 = 48000 Hz */
    short voll, volr;
    volatile u8_t state;            /* 0 apagada, 1 ataque, 2 caída, 3 sostenido, 4 liberación */
    u8_t lsa_fixed;                 /* el módulo fijó LSAX */
    volatile int env;               /* 0..0x7FFF */
    int cnt;                        /* pasos de 1/48000 s acumulados para la envolvente */
    u32_t pos;                      /* 16.16 dentro de keep */
    short left;                     /* muestras que faltan para el fin del efecto; -1 si no se conoce */
    u8_t nkeep, blind;              /* blind: bloques con la historia todavía incompleta */
    short keep[36] __attribute__((aligned(4)));                /* ya decodificadas y sin usar, con 3 de historia para el filtro */
} __attribute__((aligned(64))) spu_voice;   /* dos líneas de caché */

extern spu_voice spu_v[48];
extern volatile unsigned int spu_kon_count;   /* key-on recibidos */
extern unsigned int spu_rv_us;                /* tiempo gastado en la reverberación */
extern int spu_rv_mode;                       /* modo de libsd: 0 sin reverberación, 7 y 8 eco, los demás la red completa */

void spu_init(unsigned char *ram);
void spu_cache(void *mem, unsigned int size);   /* memoria para muestras ya decodificadas; sin ella todo suena igual */
void spu_set_param(unsigned int entry, unsigned int v);
unsigned int spu_get_param(unsigned int entry);
void spu_set_switch(unsigned int entry, unsigned int v);
unsigned int spu_get_switch(unsigned int entry);
void spu_set_addr(unsigned int entry, unsigned int v);
unsigned int spu_get_addr(unsigned int entry);
void spu_set_core_attr(unsigned int entry, unsigned int v);
void spu_set_reverb(unsigned int core, unsigned int mode, unsigned int delay, unsigned int feedback);
void spu_write(unsigned int addr, const void *src, unsigned int size);
void spu_read(unsigned int addr, void *dst, unsigned int size);
/* Mezcla n muestras estéreo (múltiplo de SPU_SUB, hasta 256). Devuelve 1 si alguna voz pasó por la dirección de IRQ. */
int spu_mix(short *out, int n);
void spu_up2(const short *in, short *out, int n);   /* n pares de entrada -> 2n de salida */
int spu_active(void);
void spu_silence(void);

#endif
