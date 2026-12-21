/* Evaluating and showing material files in the tools (matpreview.c, matview.c), shared by plob
 * and Polylab Studio. */
#ifndef PLOB_MATVIEW_H
#define PLOB_MATVIEW_H

#include "plob3d.h"
#include "render.h"

/* evaluate every stage of a material, rows spread over nthreads (matpreview.c) */
void mat_eval_threads(plob_mat_eval *e, int h, int nthreads);
int mat_cpus(void);    /* processors online (1 on Windows) */
double mat_seconds(void); /* a monotonic clock */

/* A material's preview for drawing models: base color x AO in sRGB, opacity as alpha, at most cap
 * texels on the long side (matpreview.c); 0, or 1 with a message */
int mat_preview(const plob_mat *m, int cap, rn_rgba *out, char *err, size_t errlen);

/* Lighting for the sheet's views, to see a material under other conditions (NULL: the fixed setup). */
typedef struct mat_light {
    double hour;     /* time of day, 5 .. 19: the sun of the sphere and the grazing floor, and the sky */
    double overcast; /* 0 clear .. 1 overcast: the sun gives way to a gray sky */
    double ev;       /* exposure, stops */
    double angle;    /* degrees: turns the studio key light (cube) and the raking light about the view */
} mat_light;

/* only: one view (MAT_VIEW_*) in a cell of cw x chh, or -1 for the whole sheet */
enum { MAT_VIEW_CUBE, MAT_VIEW_SPHERE, MAT_VIEW_TILES, MAT_VIEW_RAKE, MAT_VIEW_GRAZE, MAT_VIEW_MAPS, MAT_VIEW_COUNT };
extern const char *const mat_view_names[MAT_VIEW_COUNT]; /* "cube", "sphere", "tiles", "raking", "grazing", "maps" */

/* The contact sheet of a loaded material (matview.c) into *out (rgb, malloc'd): its six views, or
 * the one `only` names; node: one let instead (NULL: the material); light: NULL for the fixed
 * lighting. times gets the evaluation and drawing seconds and the evaluated grid's size. 0, or 1
 * with a message in err. */
int mat_sheet(const plob_mat *m, const char *file, const char *node, int only, const mat_light *light_setup, int cw, int chh, int cap, int nthreads,
              rn_image *out, double *times, char *err, size_t errlen);

#endif
