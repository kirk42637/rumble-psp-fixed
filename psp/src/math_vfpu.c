/* Matrices y vectores de la lógica del juego en la VFPU. Matrices de 4x4 por columnas, como en la VU0 de la PS2.
 * Usan M500, M600 y M700 sin guardarlos: vu1_native.inc carga lo suyo al empezar cada programa. Solo las llama el hilo
 * del juego, que tiene el atributo VFPU. lv.q y sv.q exigen 16 bytes de alineación: si algo no la tiene, se hace en C. */
typedef const float *CF;

void psp_mat4_mul(float *d, CF b, CF a) {
    if (__builtin_expect(((unsigned)d | (unsigned)b | (unsigned)a) & 15, 0)) {
        float t[16];
        for (int c = 0; c < 4; c++)
            for (int i = 0; i < 4; i++)
                t[c * 4 + i] = b[i] * a[c * 4] + b[4 + i] * a[c * 4 + 1] + b[8 + i] * a[c * 4 + 2] + b[12 + i] * a[c * 4 + 3];
        for (int i = 0; i < 16; i++)
            d[i] = t[i];
        return;
    }
    __asm__ volatile("lv.q C600, 0(%1)\n lv.q C610, 16(%1)\n lv.q C620, 32(%1)\n lv.q C630, 48(%1)\n"
                     "lv.q C700, 0(%2)\n lv.q C710, 16(%2)\n lv.q C720, 32(%2)\n lv.q C730, 48(%2)\n"
                     "vmmul.q M500, M600, M700\n"
                     "sv.q C500, 0(%0)\n sv.q C510, 16(%0)\n sv.q C520, 32(%0)\n sv.q C530, 48(%0)\n"
                     : : "r"(d), "r"(b), "r"(a) : "memory");
}

void psp_mat4_vec(float *d, CF m, CF v) {
    if (__builtin_expect((unsigned)m & 15, 0)) {
        float x = v[0], y = v[1], z = v[2], w = v[3];
        for (int i = 0; i < 4; i++)
            d[i] = m[i] * x + m[4 + i] * y + m[8 + i] * z + m[12 + i] * w;
        return;
    }
    __asm__ volatile("lv.q C600, 0(%1)\n lv.q C610, 16(%1)\n lv.q C620, 32(%1)\n lv.q C630, 48(%1)\n"
                     "lv.s S700, 0(%2)\n lv.s S701, 4(%2)\n lv.s S702, 8(%2)\n lv.s S703, 12(%2)\n"
                     "vtfm4.q C710, E600, C700\n"
                     "sv.s S710, 0(%0)\n sv.s S711, 4(%0)\n sv.s S712, 8(%0)\n sv.s S713, 12(%0)\n"
                     : : "r"(d), "r"(m), "r"(v) : "memory");
}
