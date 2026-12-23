/* Cabecera de compatibilidad PS2 -> PSP.
 * Va antes que decomp/include en la ruta de includes, así que los fuentes de la decomp la toman
 * en lugar de su ps2types.h. Reusa la original y reemplaza lo que no existe en el Allegrex de PSP
 * (instrucciones de 128 bits, COP0, VU0). La PSP también es MIPS de 32 bits little-endian, así que
 * los offsets de estructuras y el tamaño de los punteros no cambian. */
#ifndef PSP_COMPAT_PS2TYPES_H
#define PSP_COMPAT_PS2TYPES_H

/* Las versiones PS2 de estas ayudas se compilan con otro nombre y no se usan. */
#define ps2_copy_qword     ps2_copy_qword__ps2
#define ps2_mfc0_count     ps2_mfc0_count__ps2
#define ps2_mfc0_status    ps2_mfc0_status__ps2
#define ps2_di             ps2_di__ps2
#define ps2_ei             ps2_ei__ps2
#define ps2_sync_l         ps2_sync_l__ps2
#define ps2_sync_p         ps2_sync_p__ps2
#define ps2_cfc2_vi28      ps2_cfc2_vi28__ps2
#define ps2_ctc2_vi28      ps2_ctc2_vi28__ps2
#define ps2_call_00156830  ps2_call_00156830__ps2
#define ps2_rsqrt_div_rz   ps2_rsqrt_div_rz__ps2
#define ps2_rsqrtf_rz      ps2_rsqrtf_rz__ps2
#define ps2_vcross_norm    ps2_vcross_norm__ps2
#define ps2_vmul_mat4x4_v4 ps2_vmul_mat4x4_v4__ps2
#define ps2_vmul_mat4x4    ps2_vmul_mat4x4__ps2

/* "Full build" usa un $gp fijo en vez del registro $28; abajo se cambia por un buffer propio. */
#define PS2_FULL_BUILD 1
#include_next "ps2types.h"

#undef ps2_copy_qword
#undef ps2_mfc0_count
#undef ps2_mfc0_status
#undef ps2_di
#undef ps2_ei
#undef ps2_sync_l
#undef ps2_sync_p
#undef ps2_cfc2_vi28
#undef ps2_ctc2_vi28
#undef ps2_call_00156830
#undef ps2_rsqrt_div_rz
#undef ps2_rsqrtf_rz
#undef ps2_vcross_norm
#undef ps2_vmul_mat4x4_v4
#undef ps2_vmul_mat4x4

/* División e inverso de raíz con los topes de la PS2 (divisor cero o denormal: el mayor número). La versión de la
 * decomp imita además el redondeo hacia cero con productos de 64 bits, que aquí cuestan más de 100 instrucciones. */
static inline f32 psp_rsqrt(f32 num, f32 x) {
    x = ps2_fabsf(x);
    if (x < 1.17549435e-38f)
        return num < 0.0f ? -3.40282347e+38f : 3.40282347e+38f;
    return num / ps2_sqrtf(x);
}
static inline f32 psp_div(f32 num, f32 den) {
    if (ps2_fabsf(den) < 1.17549435e-38f)
        return (num < 0.0f) != (den < 0.0f) ? -3.40282347e+38f : 3.40282347e+38f;
    return num / den;
}
#define ps2_rsqrt_div_rz(num, x) psp_rsqrt((num), (x))
#define ps2_rsqrtf_rz(x)         psp_rsqrt(1.0f, (x))
static inline void ps2_vcross_norm(f32 *dst, const f32 *a, const f32 *b) {   /* dst.xyz = a x b, normalizado */
    f32 x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    f32 n = x * x + y * y + z * z, k = n > 0.0f ? psp_rsqrt(1.0f, n) : 0.0f;
    dst[0] = x * k; dst[1] = y * k; dst[2] = z * k; dst[3] = 0.0f;
}
/* Matrices por columnas, en la VFPU (psp/src/math_vfpu.c). El destino puede ser una de las entradas. */
extern void psp_mat4_mul(f32 *dst, const f32 *b, const f32 *a);   /* dst = b * a */
extern void psp_mat4_vec(f32 *dst, const f32 *m, const f32 *v);
#define ps2_vmul_mat4x4(dst, b, a)    psp_mat4_mul((dst), (b), (a))
#define ps2_vmul_mat4x4_v4(dst, m, v) psp_mat4_vec((dst), (m), (v))

/* Área de datos chicos: en PS2 vive en 0x001F16F0 ($gp). En PSP la copiamos a un buffer propio. */
extern unsigned int psp_gp_base;
#undef ps2_gp
#define ps2_gp (psp_gp_base)
#define ps2_gp_r (psp_gp_base) /* algunos fuentes leen $gp por su nombre de registro */

/* El segmento único del ELF original (0x00100000..0x0024B010) se carga en ps2_image. */
extern unsigned char ps2_image[];
extern unsigned char psp_spr[];   /* scratchpad de PS2 (0x70000000, 16 KB) */
#define PS2_SPR(a) ((u32)(psp_spr + ((u32)(a) - 0x70000000u)))
#define PS2_IMAGE_BASE 0x00100000u
#define PS2_DATA(a) ((u32)(ps2_image + ((u32)(a) - PS2_IMAGE_BASE)))
/* Dirección de una función original -> función compilada para PSP (o un stub que avisa). */
extern u32 psp_fn_lookup(u32 ps2_addr);
#define PS2_CODE(a) (psp_fn_lookup((u32)(a)))

/* COP0 no se lee en modo usuario: la plataforma PSP da un contador equivalente. */
extern u32 psp_cop0_read(int reg);
#undef __builtin_mips_mfc0
#define __builtin_mips_mfc0(reg, sel) psp_cop0_read(reg)

/* lq/sq ignoran los 4 bits bajos de la dirección; se conserva ese efecto. */
static inline void ps2_copy_qword(u32 dst, u32 src) {
    __asm__ volatile("lv.q C700, 0(%1)\n sv.q C700, 0(%0)" : : "r"(dst & ~15u), "r"(src & ~15u) : "memory");
}
static inline u32 ps2_mfc0_count(void) { return psp_cop0_read(9); }
static inline u32 ps2_mfc0_status(void) { return psp_cop0_read(12); }
/* Interrupciones y barreras: el port no toca hardware directo, así que no hacen nada. */
/* Banco de registros de VU0 que la decomp pasa entre funciones con lqc2/sqc2/qmfc2 (transformación vu0_regs). */
extern unsigned int psp_vu0_vf[32][4];
static inline void psp_vu0_lq(int r, const unsigned char *p) {
    const unsigned int *w = (const unsigned int *)p;
    if (r) { psp_vu0_vf[r][0] = w[0]; psp_vu0_vf[r][1] = w[1]; psp_vu0_vf[r][2] = w[2]; psp_vu0_vf[r][3] = w[3]; }
}
static inline void psp_vu0_sq(int r, unsigned char *p) {
    unsigned int *w = (unsigned int *)p;
    if (!r) { w[0] = w[1] = w[2] = 0; w[3] = 0x3F800000u; return; }   /* vf0 = (0,0,0,1) */
    w[0] = psp_vu0_vf[r][0]; w[1] = psp_vu0_vf[r][1]; w[2] = psp_vu0_vf[r][2]; w[3] = psp_vu0_vf[r][3];
}
static inline unsigned long long psp_vu0_hi(int r) {
    return psp_vu0_vf[r][2] | (unsigned long long)psp_vu0_vf[r][3] << 32;
}
static inline void psp_vu0_set(int r, unsigned int x, unsigned int y, unsigned int z, unsigned int w) {
    psp_vu0_vf[r][0] = x; psp_vu0_vf[r][1] = y; psp_vu0_vf[r][2] = z; psp_vu0_vf[r][3] = w;
}
static inline void ps2_di(void) {}
static inline void ps2_ei(void) {}
static inline void ps2_sync_l(void) { __asm__ volatile("sync" ::: "memory"); }
static inline void ps2_sync_p(void) { __asm__ volatile("" ::: "memory"); }
/* VI28 de VU0 (estado de microprograma): sin VU0 en PSP, lo guarda la capa de plataforma. */
extern u32 psp_vu0_vi28;
extern volatile u32 psp_hw_dmac_stat;   /* D_STAT de PS2: siempre "canal terminado" */
static inline u32 ps2_cfc2_vi28(void) { return psp_vu0_vi28; }
static inline void ps2_ctc2_vi28(u32 v) { psp_vu0_vi28 = v; }
/* func_00156830 recibe un u128 en $a0: en PSP se le pasa un puntero (NULL = cero). */
extern void psp_call_00156830(const void *qptr, u32 mode);
static inline void ps2_call_00156830(const void *qptr, u32 mode) { psp_call_00156830(qptr, mode); }

/* Traza de entrada a funciones (la inserta build_game.py).
 * Por defecto: anillo con las últimas 16 funciones (dos escrituras por llamada); el vigía lo vuelca si el juego
 * se detiene. Con PSP_TRACE=1 (PSP_TRACE_FULL): además anota en el log las dos primeras entradas a cada función. */
extern const char *volatile psp_ring[16];
extern volatile unsigned int psp_ring_i;
extern void psp_trace(const char *name, unsigned int *hits);
#ifdef PSP_TRACE_FULL
#define PSP_TRACE_ENTER(n) do { static unsigned int _psp_hits; psp_trace((n), &_psp_hits); } while (0)
#else
#define PSP_TRACE_ENTER(n) (psp_ring[psp_ring_i++ & 15] = (n))
#endif

/* Bucles (`while`): build_game.py les agrega un contador local y PSP_SPIN_N. Cada 16384 vueltas llama a psp_spin_slow
 * (overrides.c), que mira el reloj: si pasan 2 s sin que avance el cuadro, lo anota (función y línea) y lo corta. PSP_SPIN es
 * la versión con contador estático, para los pocos bucles donde no se puede declarar uno local. */
extern volatile unsigned int psp_frame;
extern unsigned int psp_spin_slow(const char *fn, int line, unsigned int n);
#define PSP_SPIN_N(n) (__builtin_expect((++(n) & 16383) != 0, 1) || ((n) = psp_spin_slow(__func__, __LINE__, (n))) != 0)
#define PSP_SPIN() ({ static unsigned int _psp_sp; PSP_SPIN_N(_psp_sp); })

#endif
