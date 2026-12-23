/* Prueba en la PC de psp/src/ipu.c: decodifica un archivo "ipum" a PPM.
 * gcc -O2 -I psp/src psp/tools/ipu_host.c psp/src/ipu.c -o ipu_host && ./ipu_host imagen.ipu salida.ppm */
#include <stdio.h>
#include <stdlib.h>
#include "ipu.h"
int main(int c, char **v) {
    static unsigned char s[1 << 21];
    FILE *f = c > 2 ? fopen(v[1], "rb") : 0;
    if (!f) return 1;
    unsigned n = fread(s, 1, sizeof s, f);
    int w = s[8] | s[9] << 8, h = s[10] | s[11] << 8;
    unsigned *o = calloc(w * h, 4);
    int r = ipu_decode(s, n, o, w, h);
    printf("%s: %dx%d opciones %02x, %d de %d macrobloques\n", v[1], w, h, s[16], r, (w >> 4) * (h >> 4));
    f = fopen(v[2], "wb");
    fprintf(f, "P6 %d %d 255\n", w, h);
    for (int i = 0; i < w * h; i++) fwrite(&o[i], 1, 3, f);
    fclose(f);
    return r != (w >> 4) * (h >> 4);
}
