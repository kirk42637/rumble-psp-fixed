/* Imágenes "ipum" (MPEG-2 intra) del juego: ver ipu.c. */
#ifndef IPU_H
#define IPU_H
int ipu_decode(const unsigned char *src, unsigned size, unsigned *out, int w, int h);
#endif
