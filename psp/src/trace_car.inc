/* Traza de autos (AUTO_TRACE=1 al enlazar): qué se encola y qué se dibuja de cada auto. overrides.c lo incluye. */
#include "platform.h"
typedef unsigned char tu8;
extern unsigned int psp_frame_count(void);
#define g_frame psp_frame_count()
extern void __real_car_mesh_submit_base(tu8 *m, int p);
extern void __real_render_obj_draw(tu8 *o, unsigned *cam);
extern void __real_gs_ot_add_ref(unsigned p, int q);
static struct { tu8 *m; tu8 *o[5]; } g_tc[8];
static int g_tn, g_refs;
static unsigned g_tf;

void __wrap_gs_ot_add_ref(unsigned p, int q) { g_refs++; __real_gs_ot_add_ref(p, q); }

void __wrap_car_mesh_submit_base(tu8 *m, int p) {
    if (g_tf != g_frame) { g_tf = g_frame; g_tn = 0; }
    __real_car_mesh_submit_base(m, p);
    if (g_frame % 10 || g_tn >= 8) return;
    g_tc[g_tn].m = m;
    g_tc[g_tn].o[0] = *(tu8 **)m;
    for (int i = 0; i < 4; i++) g_tc[g_tn].o[i + 1] = m + 0x380 + i * 0x90;
    g_tn++;
}

void __wrap_render_obj_draw(tu8 *o, unsigned *cam) {
    int r = g_refs;
    __real_render_obj_draw(o, cam);
    if (g_frame % 10 || g_tf != g_frame) return;
    for (int c = 0; c < g_tn; c++)
        for (int k = 0; k < 5; k++)
            if (g_tc[c].o[k] == o) {
                float *f = (float *)o, *w = (float *)cam;   /* cam+0x40: objeto a cámara */
                if (w[30] < 0.3f || w[30] > 12) continue;
                tu8 *geo = *(tu8 **)(o + 0x70);
                extern int frustum_test_sphere(float *, unsigned char *, unsigned, float);
                float cp[4] __attribute__((aligned(16))), rad = *(float *)(geo + 0x60), *p = (float *)(geo + 0x50);
                for (int i = 0; i < 4; i++)
                    cp[i] = w[16 + i] * p[0] + w[20 + i] * p[1] + w[24 + i] * p[2] + w[28 + i] * p[3];
                psp_log("auto   frustum0 %d frustum2 %d minimo %.4f flags %x escala %.2f centro %.2f %.2f %.2f %.2f",
                        (unsigned char)frustum_test_sphere(cp, (tu8 *)cam, 0, rad), (unsigned char)frustum_test_sphere(cp, (tu8 *)cam, 2, rad),
                        w[0x12D], *(unsigned *)(o + 0x78), *(float *)(o + 0x6C), cp[0], cp[1], cp[2], cp[3]);
                {
                    tu8 *root = *(tu8 **)(geo + 0x10 + (signed char)o[0x88] * 4);
                    int ng = **(short **)(root + 0x10);
                    tu8 *grp = **(tu8 ***)(root + 0x18);
                    int raw = **(short **)(grp + 0x10);
                    if (!raw) { ng = 1; grp = root; }
                    int nm = **(short **)(grp + 0x10);
                    tu8 *mn = nm ? **(tu8 ***)(grp + 0x18) : 0, *mi = mn ? *(tu8 **)(mn + 16) : 0;
                    psp_log("auto   modelo %p grupos %d mallas %d cnt %d ref %x capa %d mf %x", root, ng, nm,
                            mi ? *(int *)(mi + 4) : -1, mn ? *(unsigned *)(mn + 40) : 0, mi ? mi[0x5E] : -1, mi ? mi[0x5F] : 0);
                }
                psp_log("auto f%u c%d %s lod %d refs %d pos %.1f %.1f %.1f ejeX %.2f %.2f %.2f cam %.1f %.1f %.1f radio %.2f",
                        g_frame, c, k ? "llanta" : "chasis", (signed char)o[0x88], g_refs - r, f[12], f[13], f[14],
                        f[0], f[1], f[2], w[28], w[29], w[30], *(float *)(geo + 0x60));
            }
}
