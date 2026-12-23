/* Capa de plataforma PSP del port: lo que los fuentes de la decomp esperan de la PS2. */
#ifndef RUMBLE_PSP_PLATFORM_H
#define RUMBLE_PSP_PLATFORM_H

typedef struct {
    unsigned int addr;   /* dirección de la función en el ELF de PS2 */
    void *fn;            /* función compilada para PSP (o stub) */
} psp_fn_entry;

extern const psp_fn_entry psp_fn_table[];
extern const int psp_fn_table_len;

extern char g_dir[256];

void psp_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void psp_stub_hit(const char *name, unsigned int ps2_addr, unsigned int *count);

/* Función que todavía no existe en PSP: avisa las primeras veces y devuelve 0. */
#define PSP_STUB(name, addr)                                         \
    int name(void) {                                                 \
        static unsigned int hits;                                    \
        psp_stub_hit(#name, (addr), &hits);                          \
        return 0;                                                    \
    }

#endif
