/* Carga y ejecuta el módulo de audio del juego (MODULES/AUDIO.IRX del disco del usuario) dentro de un IOP mínimo.
 * El código del IRX es MIPS I little endian: la PSP lo corre tal cual; en PC (snd_host.c) lo corre un intérprete. */
#ifndef SND_IRX_H
#define SND_IRX_H

#include <setjmp.h>

#define SND_IRX_FILE 91704          /* tamaño del AUDIO.IRX de la versión USA */
#define SND_IRX_MEM 0x16BF0         /* imagen con bss y 0x40 bytes de código propio (ver k_stub) */
#define SND_IRX_TEXT 0xEF40         /* código, al inicio de la imagen */
#define SND_POOL_SIZE 0x110000      /* memoria de IOP: el módulo pide 1 MB más 64 bytes */
#define SND_CACHE_SIZE 0xD0000      /* muestras decodificadas: lo que sobra de los 4 MB de memoria volátil */

#ifdef ME_HILO
#define ME_SLOTS_SIZE 0x40000       /* en un emulador esto sale de la RAM */
#else
#define ME_SLOTS_SIZE SND_CACHE_SIZE
#endif

#ifdef SND_HOST
extern unsigned char *snd_arena;
#define SND_BASE 0x08400000u        /* como en la PSP: así se ven los accesos a direcciones bajas */
#define SND_P(a) ((void *)(snd_arena + ((unsigned int)(a) - SND_BASE)))
#else
#define SND_P(a) ((void *)(a))
#endif

/* Direcciones "de invitado": punteros normales en PSP; en PC, dentro de un bloque que hace de memoria. */
int snd_irx_load(const unsigned char *file, int size, unsigned int image, unsigned int pool, unsigned int pool_size);
int snd_irx_boot(void);                     /* arranca el módulo; necesita antes los registros 0x1E y 0x1F del EE */
void snd_irx_send(unsigned int pkt);        /* paquete de 0x40 bytes del EE: lo atiende y entrega las respuestas */
void snd_irx_spu_irq(void);                 /* una voz pasó por la dirección de IRQ (música en doble buffer). Se puede
                                             * llamar desde el hilo del mezclador si este tiene más prioridad */
int snd_irx_idle(void);                     /* nadie está dentro del módulo */
void snd_irx_tick(void);                    /* en cada bloque, desde el mezclador: cuadros propios si el juego tarda */
extern unsigned int snd_irx_ticks;          /* cuántos van */
extern unsigned int snd_sreg_ee[32], snd_sreg_iop[32];
extern int snd_irx_unknown;                 /* llamadas del módulo que no se atienden */

/* El módulo falló: anotar y, con snd_trap_on puesto, saltar a snd_trap_buf desde el mismo hilo. */
extern jmp_buf snd_trap_buf;
extern volatile int snd_trap_on;            /* hilo que está dentro del módulo, o 0 */
extern volatile int snd_irx_dead;           /* demasiados fallos: ya no se llama al módulo; snd_irx_send solo acepta */
extern int snd_irx_faults;
void snd_irx_fault(unsigned int epc, unsigned int ra, unsigned int cause, unsigned int v0, const unsigned int *stack, int n);

/* Los pone quien aloja el módulo. */
void snd_ee_packet(unsigned int pkt);       /* paquete del IOP para audio_iop_sif_handler; el módulo ya no corre */
unsigned long long snd_usec(void);
int snd_self(void);                         /* número del hilo actual */
unsigned int snd_call(unsigned int fn, unsigned int a0, unsigned int a1);   /* llama código del IRX */
void snd_run(unsigned int fn);              /* corre un bucle del IRX hasta que se duerme */
void snd_sleep(void);                       /* SleepThread del módulo: vuelve a quien llamó a snd_run */
void snd_patch_import(unsigned int stub, int id);
void snd_flush_code(void);

enum {
    IMP_ZERO, IMP_ALLOC, IMP_FREE, IMP_INTR_OFF, IMP_GETSREG, IMP_ADDCMD, IMP_SENDCMD, IMP_DMASTAT, IMP_PRINTF, IMP_MEMMOVE,
    IMP_THCREATE, IMP_ONE, IMP_SLEEP, IMP_WAKEUP, IMP_SYSTIME, IMP_CLOCK2US, IMP_VBLANK, IMP_SETPARAM, IMP_GETPARAM,
    IMP_SETSWITCH, IMP_GETSWITCH, IMP_SETADDR, IMP_GETADDR, IMP_COREATTR, IMP_BATCH, IMP_VOICETRANS, IMP_TRANSCB,
    IMP_IRQCB, IMP_REVERB, IMP_UNKNOWN, IMP_COUNT
};
unsigned int snd_import(int id, const unsigned int *a);   /* a: hasta 6 argumentos */

#endif
