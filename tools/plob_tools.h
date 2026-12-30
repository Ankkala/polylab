/* Shared declarations of the plob command-line tool. */
#ifndef PLOB_TOOLS_H
#define PLOB_TOOLS_H

#include <stdio.h>
#include "plob3d.h"
#include "paths.h"
#include "render.h"
#include "matview.h"

char *read_file(const char *path, size_t *len);
plob_program *load_program(const char *path);
void print_diag(FILE *o, const char *file, const plob_diag *d, const plob_program *p);

#include <stdint.h>
uint32_t material_color(int index);
uint32_t face_base_color(const plob_result *r, int material);  /* material.define color (as shown: sRGB), or material_color */

int cmd_ops(int argc, char **argv);
int cmd_unused(int argc, char **argv);
int cmd_render(int argc, char **argv);
int cmd_watch(int argc, char **argv);
int cmd_export(int argc, char **argv);
int cmd_uv(int argc, char **argv);
int cmd_bake(int argc, char **argv);
int cmd_mat(int argc, char **argv);
plob_mat *mat_load_file(const char *path, int print_diags); /* NULL if unreadable; diagnostics to stderr */
int mat_render(int argc, char **argv);                      /* plob mat render (matcmd.c) */
#define MAT_MAX_PARAMS 64
int mat_parse_param(const char *arg, char *name, size_t nn, double *v, int *n); /* NAME=VALUE (matcmd.c) */

/* textures.c: a model's textures and their pixels, from the files paths.h names (file textures
 * relative to the model, baked ones in out/bake/ or bake_dir). */
enum { TEX_LOADED, TEX_MISSING, TEX_UNREADABLE, TEX_NOT_BAKED };
typedef struct tex_entry {
    plob_texture info;
    char path[1024];   /* the file the pixels come (or would come) from */
    int status;        /* TEX_* */
    int placeholder;   /* img is a checker: gray when not baked, magenta when the file is missing */
    char note[1400];   /* one line for a footer, or "" */
    rn_rgba img;
} tex_entry;
typedef struct texset {
    int n;             /* entries: the result's textures, then one per material file */
    int ntex;          /* plob_result_texture_count */
    int nmat;
    int *mat_tex;      /* per material: the entry of its material file, or -1 */
    tex_entry *t;
} texset;
/* Material files are evaluated to a preview image (base color x AO, opacity as alpha, at most
 * MATFILE_PREVIEW texels on the long side) that tiles like a texture. */
#define MATFILE_PREVIEW 512
void texset_load(texset *ts, const plob_result *r, const char *model, const char *bake_dir);
int texset_index(const texset *ts, const plob_result *r, int mat); /* the entry material mat's faces show, or -1 */
void texset_free(texset *ts);
void checker_image(rn_rgba *img, int w, int h, int cell, uint32_t a, uint32_t b);
double *face_corner_uvs(const plob_mesh *m, const plob_tris *t); /* 2 per corner, malloc'd */
int material_see_through(const plob_material *mt);                 /* alpha 'cutout' or 'blend' */
const char *base_name(const char *path);

#endif
