/* Texture files for the tools: a model's textures and their pixels.
 *
 * File textures are read relative to the model's directory; baked textures from where `plob bake`
 * writes them, the model's project's out/bake/ (tools/paths.c). Textures that can't be drawn get
 * a placeholder checker: gray for a bake target that hasn't been baked, magenta for a missing or
 * unreadable file, so it is obvious in a render. */
#include "plob_tools.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void checker_image(rn_rgba *img, int w, int h, int cell, uint32_t a, uint32_t b) {
    int x, y;
    if (w <= 0) w = 64;
    if (h <= 0) h = 64;
    if (cell <= 0) cell = 8;
    img->w = w;
    img->h = h;
    img->rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
    if (!img->rgba) {
        img->w = img->h = 0;
        return;
    }
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            uint32_t c = ((x / cell) + (y / cell)) & 1 ? b : a;
            uint8_t *p = img->rgba + 4 * ((size_t)y * (size_t)w + (size_t)x);
            p[0] = (uint8_t)(c >> 16);
            p[1] = (uint8_t)(c >> 8);
            p[2] = (uint8_t)c;
            p[3] = 255;
        }
}

/* Placeholder: 8 x 8 checks over the declared size (or 64 x 64). */
static void placeholder(tex_entry *e, uint32_t a, uint32_t b) {
    int w = e->info.width > 0 ? e->info.width : 64, h = e->info.height > 0 ? e->info.height : 64;
    int cell = (w < h ? w : h) / 8;
    if (w > 1024 || h > 1024) { /* keep the checks, not the pixel count */
        int big = w > h ? w : h;
        w = w * 128 / big;
        h = h * 128 / big;
        if (w < 16) w = 16;
        if (h < 16) h = 16;
        cell = (w < h ? w : h) / 8;
    }
    checker_image(&e->img, w, h, cell > 0 ? cell : 1, a, b);
    e->placeholder = 1;
}

int material_see_through(const plob_material *mt) { return mt->alpha && strcmp(mt->alpha, "opaque") != 0; }

/* A material file's preview (matpreview.c), tiling like a texture. */
static void load_material_file(tex_entry *e, const plob_result *r, int mat, const char *model) {
    plob_material mt = plob_result_material(r, mat);
    char err[400];
    memset(&e->info, 0, sizeof e->info);
    e->info.name = mt.name;
    e->info.file = mt.file;
    e->info.tile[0] = mt.tile[0];
    e->info.tile[1] = mt.tile[1];
    e->info.space = "srgb";
    e->info.key = -1;
    if (tools_resolve(mt.origin ? mt.origin : model, mt.file, e->path, sizeof e->path, err, sizeof err) != 0) snprintf(e->path, sizeof e->path, "%s", mt.file);
    if (mat_preview(plob_result_material_file(r, mat), MATFILE_PREVIEW, &e->img, err, sizeof err) != 0) {
        e->status = TEX_UNREADABLE;
        snprintf(e->note, sizeof e->note, "material '%s' (%s): %s (magenta checker)", mt.name, mt.file, err);
        placeholder(e, 0xff00ff, 0x202020);
        return;
    }
    e->info.width = e->img.w;
    e->info.height = e->img.h;
    e->status = TEX_LOADED;
}

int texset_index(const texset *ts, const plob_result *r, int mat) {
    plob_material mt = plob_result_material(r, mat);
    if (mt.texture_index >= 0 && mt.texture_index < ts->ntex) return mt.texture_index;
    return mat >= 0 && mat < ts->nmat ? ts->mat_tex[mat] : -1;
}

void texset_load(texset *ts, const plob_result *r, const char *model, const char *bake_dir) {
    int i, n = plob_result_texture_count(r), nmat = plob_result_material_count(r), nfiles = 0;
    memset(ts, 0, sizeof *ts);
    for (i = 0; i < nmat; i++) nfiles += plob_result_material(r, i).file != NULL;
    ts->ntex = n;
    ts->nmat = nmat;
    ts->n = n + nfiles;
    ts->t = (tex_entry *)calloc((size_t)(ts->n > 0 ? ts->n : 1), sizeof(tex_entry));
    ts->mat_tex = (int *)malloc(sizeof(int) * (size_t)(nmat + 1));
    if (!ts->t || !ts->mat_tex) {
        free(ts->t);
        free(ts->mat_tex);
        memset(ts, 0, sizeof *ts);
        return;
    }
    for (i = 0, nfiles = 0; i < nmat; i++) {
        ts->mat_tex[i] = -1;
        if (plob_result_material(r, i).file) {
            ts->mat_tex[i] = n + nfiles;
            load_material_file(&ts->t[n + nfiles++], r, i, model);
        }
    }
    for (i = 0; i < n; i++) {
        tex_entry *e = &ts->t[i];
        char err[256], id[1200];
        e->info = plob_result_texture(r, i);
        const char *base = e->info.origin ? e->info.origin : model; /* an imported texture: relative to its model */
        if (e->info.file) {
            texture_file_path(base, e->info.file, e->path, sizeof e->path);
            if (tools_resolve(base, e->info.file, id, sizeof id, err, sizeof err) != 0) { /* the path rules, on disk */
                e->status = TEX_MISSING;
                snprintf(e->note, sizeof e->note, "texture '%s': %s (magenta checker)", e->info.name, err);
                placeholder(e, 0xff00ff, 0x202020);
                continue;
            }
        } else if (e->info.origin) /* baked by the model it comes from */
            baked_texture_path(e->info.origin, NULL, e->info.origin_name, e->path, sizeof e->path);
        else baked_texture_path(model, bake_dir, e->info.name, e->path, sizeof e->path);
        if (rn_png_load_ex(e->path, e->info.key, &e->img, err, sizeof err) == 0) {
            e->status = TEX_LOADED;
            if ((e->info.width && e->info.width != e->img.w) || (e->info.height && e->info.height != e->img.h))
                snprintf(e->note, sizeof e->note, "texture '%s': %s is %dx%d but its declared size is [%d, %d] (uv.fit pixels: use the declared size)",
                         e->info.name, e->path, e->img.w, e->img.h, e->info.width, e->info.height);
            continue;
        }
        if (!e->info.file) {
            FILE *f = fopen(e->path, "rb");
            if (f) {
                fclose(f);
                e->status = TEX_UNREADABLE;
                snprintf(e->note, sizeof e->note, "texture '%s': can't read %s: %s (magenta checker)", e->info.name, e->path, err);
                placeholder(e, 0xff00ff, 0x202020);
            } else {
                e->status = TEX_NOT_BAKED;
                snprintf(e->note, sizeof e->note, "texture '%s' is not baked yet (gray checker): `plob bake` writes %s", e->info.name, e->path);
                placeholder(e, 0xc8ccd0, 0x8a9098);
            }
        } else {
            FILE *f = fopen(e->path, "rb");
            e->status = f ? TEX_UNREADABLE : TEX_MISSING;
            if (f) fclose(f);
            if (f) snprintf(e->note, sizeof e->note, "texture '%s': can't read %s: %s (magenta checker)", e->info.name, e->path, err);
            else snprintf(e->note, sizeof e->note, "texture '%s': file %s is missing (magenta checker)", e->info.name, e->path);
            placeholder(e, 0xff00ff, 0x202020);
        }
    }
}

void texset_free(texset *ts) {
    int i;
    for (i = 0; i < ts->n; i++) rn_rgba_free(&ts->t[i].img);
    free(ts->t);
    free(ts->mat_tex);
    memset(ts, 0, sizeof *ts);
}

/* Corner UVs of every face of an object, from its render triangles (each triangle vertex knows
 * its source mesh vertex; a face's corners are distinct vertices). Returns 2 doubles per corner,
 * aligned with face_verts, malloc'd; faces without UVs get zeros. */
double *face_corner_uvs(const plob_mesh *m, const plob_tris *t) {
    int nc = 0, i, k;
    double *uv;
    for (i = 0; i < m->nfaces; i++) nc += m->face_size[i];
    uv = (double *)calloc((size_t)(nc > 0 ? nc : 1) * 2, sizeof(double));
    if (!uv) return NULL;
    for (i = 0; i < t->ntris; i++) {
        int f = t->tri_face[i];
        if (f < 0 || f >= m->nfaces) continue;
        for (k = 0; k < 3; k++) {
            int tv = t->indices[3 * i + k], sv = t->source_vert[tv], c;
            for (c = 0; c < m->face_size[f]; c++)
                if (m->face_verts[m->face_start[f] + c] == sv) {
                    uv[2 * (m->face_start[f] + c)] = t->uvs[2 * tv];
                    uv[2 * (m->face_start[f] + c) + 1] = t->uvs[2 * tv + 1];
                    break;
                }
        }
    }
    return uv;
}
