/* El código que más se repite al dibujar corre desde la memoria interna de la PSP (16 KB en 0x00010000), que no pasa por la caché
 * ni por el bus: en carrera cerca de la cuarta parte de los ciclos se iba en esperar código de la RAM.
 *
 * link_game.py junta esas funciones (psp/tools/interna.txt) entre psp_int_ini y psp_int_fin. Aquí se copian y se cambian los
 * saltos absolutos (j, jal) del programa que iban a ellas. Los originales quedan en la RAM y siguen sirviendo: un puntero a
 * función o una tabla de saltos lleva ahí y solo pierde velocidad.
 *
 * Hace falta que el sonido ya no use esa memoria (mezcla el Media Engine) y que rumble_me.prx la reponga después de dormir.
 * Primero se mide: si correr desde ahí no es tan rápido como desde la caché, no se hace nada. */
#include "platform.h"
#include "snd_me.h"
#include "snd_spu.h"
#include <pspkernel.h>
#include <string.h>

typedef unsigned int u32v;
#define INNER ((u32v *)0x00010000)
#define INNER_MAX 0x4000
extern u32v psp_int_ini[], psp_int_fin[];
extern u32v _ftext[], _fini[];   /* el .text entero */

/* µs que tardan 400 vueltas de 512 instrucciones seguidas puestas en p. */
static u32v bench(u32v *p) {
    for (int i = 0; i < 510; i++) p[i] = 0x24420001;   /* addiu v0, v0, 1 */
    p[510] = 0x03E00008; p[511] = 0;                   /* jr ra; nop */
    sceKernelDcacheWritebackInvalidateAll();
    sceKernelIcacheInvalidateAll();
    u32v best = ~0u;
    for (int k = 0; k < 4; k++) {
        u32v t = sceKernelGetSystemTimeLow();
        for (int i = 0; i < 400; i++) ((void (*)(void))p)();
        t = sceKernelGetSystemTimeLow() - t;
        if (t < best) best = t;
    }
    return best;
}

/* Salto relativo: 1 y a dónde va. */
static int branch(u32v ins, u32v pc, u32v *to) {
    u32v op = ins >> 26, rs = ins >> 21 & 31;
    if (!(op == 1 || (op >= 4 && op <= 7) || (op >= 20 && op <= 23) || ((op == 17 || op == 18) && rs == 8))) return 0;
    *to = pc + 4 + ((int)(ins << 16) >> 14);
    return 1;
}

/* En cada cuadro del juego, antes de dibujar. */
void psp_inner_check(void) {
    static int done;
    if (done || !snd_me_live()) return;
    done = 1;
    const u32v a = (u32v)psp_int_ini, e = (u32v)psp_int_fin, n = e - a;
    if (n > INNER_MAX || n < 1024) {
        psp_log("interna: %u bytes no sirven", n);
        return;
    }
    for (u32v *p = psp_int_ini; p < psp_int_fin; p++) {
        u32v to;
        if (branch(*p, (u32v)p, &to) && (to < a || to >= e)) {
            psp_log("interna: el salto de %08x sale del bloque; no se usa", (u32v)p);
            return;
        }
    }
    static u32v ram[512] __attribute__((aligned(64)));
    static u32v copy[INNER_MAX / 4] __attribute__((aligned(64)));
    spu_hot_to_ram();
    const u32v tr = bench(ram), ti = bench(INNER);
    if (ti > tr + tr / 5) {
        psp_log("interna: desde ahí el código va más lento (%u us contra %u); no se usa", ti, tr);
        return;
    }
    const int d = (int)((u32v)INNER - a) >> 2;
    u32v hits = 0;
    memcpy(copy, psp_int_ini, n);
    for (int own = 1; own >= 0; own--) {   /* primero la copia; el programa, cuando ya está en su sitio */
        u32v *p = own ? copy : _ftext, *end = own ? copy + n / 4 : _fini;
        for (; p < end; p++) {
            const u32v op = *p >> 26, to = (*p & 0x3FFFFFF) << 2;
            if ((op == 2 || op == 3) && to >= a && to < e) { *p = op << 26 | ((*p & 0x3FFFFFF) + d); hits++; }
        }
        if (own) {
            memcpy(INNER, copy, n);
            sceKernelDcacheWritebackInvalidateAll();
            sceKernelIcacheInvalidateAll();
            snd_me_inner(copy, n);
        }
    }
    sceKernelDcacheWritebackInvalidateAll();
    sceKernelIcacheInvalidateAll();
    psp_log("interna: %u bytes de código en la memoria interna, %u llamadas cambiadas; 512 instrucciones: %u ns desde la caché, %u ns desde ahí",
            n, hits, tr * 1000 / 400, ti * 1000 / 400);
}
