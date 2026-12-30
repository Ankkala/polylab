/* plob render / plob watch: turn a result into a renderer scene and draw the contact sheet.
 * The current object (what the shown step worked on) is drawn with its selection; --all adds the
 * other exported objects. Textured faces show their textures (textures.c finds the files). */
#if !defined(_WIN32)
#define _DEFAULT_SOURCE 1 /* nanosleep under -std=c11 */
#endif
#include "plob_tools.h"
#include "render.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#include <windows.h>
#define mkdir_p(d) _mkdir(d)
#else
#include <time.h>
#include <unistd.h>
#define mkdir_p(d) mkdir(d, 0755)
#endif

typedef struct render_opts {
    const char *out;
    int at;
    int focus;
    int all;          /* also draw every other exported object */
    int untextured;   /* material colors only */
    int cell_w, cell_h;
} render_opts;

/* A soft, distinct color per material: by its index (0 is 'default', gray), so two materials
 * never share a color until the palette runs out. */
uint32_t material_color(int index) {
    static const uint32_t pal[] = {0xc9a27e, 0x8fa9c4, 0x9cbf8a, 0xd7c27a, 0xb79ac8, 0x86c1bd,
                                   0xd99a8e, 0xa7a28f, 0x7f97b8, 0xc4b5a0, 0x9fb7a3, 0xcfa6b9};
    if (index <= 0) return 0xb4b8bd;
    return pal[(index - 1) % (int)(sizeof pal / sizeof pal[0])];
}

/* A material's color as shown: linear, so encoded to sRGB (as Studio and glTF viewers do; for a
 * textured material it multiplies the texels, which are sRGB too). */
static uint32_t srgb_pack(const double *lin) { /* linear RGB to 0xRRGGBB, sRGB */
    uint32_t c = 0;
    int k;
    for (k = 0; k < 3; k++) {
        double x = lin[k] <= 0.0031308 ? lin[k] * 12.92 : 1.055 * pow(lin[k], 1 / 2.4) - 0.055;
        c = c << 8 | (uint32_t)(x * 255 + 0.5);
    }
    return c;
}

static uint32_t srgb_color(const plob_material *mt) { return srgb_pack(mt->color); }

uint32_t face_base_color(const plob_result *r, int material) {
    plob_material mt = plob_result_material(r, material);
    if (!mt.defined) return material_color(material);
    return srgb_color(&mt);
}

/* Texture files of the last render: `plob watch` re-renders when one of them changes too (a new
 * bake, an edited image). */
#define WATCH_MAX 64
static char watch_paths[WATCH_MAX][1024];
static int nwatch;

static int is_state_error(const char *code) {
    static const char *const codes[] = {"degenerate", "zero-area", "non-manifold-edge", "flipped", "duplicate-face",
                                        "expect", "empty-selection", NULL};
    int i;
    for (i = 0; codes[i]; i++)
        if (!strcmp(codes[i], code)) return 1;
    return 0;
}

typedef struct scene_buf {
    rn_tri *tris;
    rn_line *lines;
    rn_point *points;
    rn_label3d *labels;
    rn_rgba *textures; /* views of the texset's images (not owned) */
    int nt, nl, capl, np, capp, nlab;
    int textured_sel;  /* selected faces include textured ones */
    int nouv_faces;    /* faces of a textured material without UVs */
    uint8_t *tex_used; /* per texture: drawn on some face */
    int placed_face;   /* face ids for placed models' faces, after every object's */
} scene_buf;

#define SYMMETRY_COLOR 0x0097a7 /* the mirror plane of mirror editing (`symmetry`) */

static void add_line(scene_buf *s, const double *a, const double *b, uint32_t color, uint32_t flags) {
    if (s->nl == s->capl) {
        s->capl = s->capl ? s->capl * 2 : 256;
        s->lines = (rn_line *)realloc(s->lines, sizeof(rn_line) * (size_t)s->capl);
    }
    memcpy(s->lines[s->nl].a, a, sizeof(double) * 3);
    memcpy(s->lines[s->nl].b, b, sizeof(double) * 3);
    s->lines[s->nl].color = color;
    s->lines[s->nl].flags = flags;
    s->nl++;
}

static void add_point(scene_buf *s, const double *p, uint32_t color, uint32_t flags) {
    if (s->np == s->capp) {
        s->capp = s->capp ? s->capp * 2 : 256;
        s->points = (rn_point *)realloc(s->points, sizeof(rn_point) * (size_t)s->capp);
    }
    memcpy(s->points[s->np].p, p, sizeof(double) * 3);
    s->points[s->np].color = color;
    s->points[s->np].flags = flags;
    s->np++;
}

/* Triangles of one object. Face ids are offset per object so the wire pass never merges faces of
 * different objects. The current object carries the selection and the diagnostics' flags. */
static void add_object_tris(plob_result *r, int obj, int is_cur, const uint8_t *fflag, const texset *ts, int face0, scene_buf *sb) {
    plob_mesh m;
    plob_tris t;
    int i, k;
    plob_result_object_mesh(r, obj, &m);
    plob_result_object_tris(r, obj, &t);
    sb->tris = (rn_tri *)realloc(sb->tris, sizeof(rn_tri) * (size_t)(sb->nt + t.ntris + 1));
    for (i = 0; i < t.ntris; i++) {
        rn_tri *tr = &sb->tris[sb->nt + i];
        int f = t.tri_face[i], mat = m.face_material[f];
        plob_material mt = plob_result_material(r, mat);
        memset(tr, 0, sizeof *tr);
        for (k = 0; k < 3; k++) {
            int v = t.indices[3 * i + k];
            memcpy(tr->p[k], t.positions + 3 * v, sizeof(double) * 3);
            memcpy(tr->n[k], t.normals + 3 * v, sizeof(double) * 3);
            tr->uv[k][0] = t.uvs[2 * v];
            tr->uv[k][1] = t.uvs[2 * v + 1];
        }
        tr->color = face_base_color(r, mat);
        tr->face = face0 + f;
        tr->tex = -1;
        if (is_cur) {
            tr->flags = fflag[f];
            if (m.selection_kind == PLOB_FACE && m.face_selected[f]) tr->flags |= RN_SELECTED;
        }
        if (m.face_flags[f] & PLOB_FACE_HAS_COLOR) { /* corner colors multiply the material's */
            tr->flags |= RN_VCOLOR;
            for (k = 0; k < 3; k++) tr->vcolor[k] = srgb_pack(t.colors + 4 * t.indices[3 * i + k]);
        }
        if (mt.animation == PLOB_ANIM_FRAMES && mt.frames[0].uv_layer > 0 && mt.frames[0].uv_layer < t.nuv_layers &&
            (m.face_uv_layers[f] >> mt.frames[0].uv_layer & 1)) /* time 0: frame 0's UV layer */
            for (k = 0; k < 3; k++) {
                tr->uv[k][0] = t.layer_uvs[mt.frames[0].uv_layer][2 * t.indices[3 * i + k]];
                tr->uv[k][1] = t.layer_uvs[mt.frames[0].uv_layer][2 * t.indices[3 * i + k] + 1];
            }
        if (mt.animation == PLOB_ANIM_FRAMES) { /* time 0: frame 0's transform */
            const double *M = mt.frames[0].matrix;
            for (k = 0; k < 3; k++) {
                double u = tr->uv[k][0], v = tr->uv[k][1];
                tr->uv[k][0] = M[0] * u + M[1] * v + M[2];
                tr->uv[k][1] = M[3] * u + M[4] * v + M[5];
            }
        }
        if (ts && texset_index(ts, r, mat) >= 0) {
            int ti = texset_index(ts, r, mat);
            if (mt.animation == PLOB_ANIM_FRAMES && mt.frames[0].texture_index >= 0 && mt.frames[0].texture_index < ts->ntex) ti = mt.frames[0].texture_index;
            if (m.face_flags[f] & PLOB_FACE_HAS_UV) {
                tr->flags |= RN_TEXTURED;
                tr->color = srgb_color(&mt);
                if (mt.alpha && !strcmp(mt.alpha, "add")) tr->flags |= RN_GLOW; /* additive: by its bright texels */
                else if (material_see_through(&mt)) tr->flags |= RN_CUTOUT; /* 'blend' drawn as cutout too */
                tr->tex = ti;
                sb->tex_used[ti] = 1;
                if (tr->flags & RN_SELECTED) sb->textured_sel = 1;
            } else if (i == 0 || t.tri_face[i - 1] != f) { /* triangles come face by face */
                sb->nouv_faces++;
            }
        }
    }
    sb->nt += t.ntris;
    for (i = 0; i < m.nloose; i++) {
        double a[3], b[3];
        memcpy(a, m.positions + 3 * m.loose_edges[2 * i], sizeof a);
        memcpy(b, m.positions + 3 * m.loose_edges[2 * i + 1], sizeof b);
        add_line(sb, a, b, 0x303030, 0);
    }
}

/* The exported objects of a placed model (an instance's result) under transform M (3x4), instances
 * within it included: plain material colors, normals by the inverse transpose, the winding
 * reversed when M mirrors. */
static void add_placed_model(plob_result *r, const double *M, scene_buf *sb) {
    int i, t, k, nobj = plob_result_object_count(r);
    double d = M[0] * (M[5] * M[10] - M[6] * M[9]) - M[1] * (M[4] * M[10] - M[6] * M[8]) + M[2] * (M[4] * M[9] - M[5] * M[8]), sg = d < 0 ? -1 : 1;
    double IT[9];
    IT[0] = (M[5] * M[10] - M[6] * M[9]) * sg, IT[1] = (M[6] * M[8] - M[4] * M[10]) * sg, IT[2] = (M[4] * M[9] - M[5] * M[8]) * sg;
    IT[3] = (M[2] * M[9] - M[1] * M[10]) * sg, IT[4] = (M[0] * M[10] - M[2] * M[8]) * sg, IT[5] = (M[1] * M[8] - M[0] * M[9]) * sg;
    IT[6] = (M[1] * M[6] - M[2] * M[5]) * sg, IT[7] = (M[2] * M[4] - M[0] * M[6]) * sg, IT[8] = (M[0] * M[5] - M[1] * M[4]) * sg;
    for (i = 0; i < nobj; i++) {
        plob_object o = plob_result_object(r, i);
        plob_mesh m;
        plob_tris tr;
        if (!o.exported) continue;
        if (o.kind == PLOB_OBJECT_INSTANCE) {
            double C[12];
            int a, b;
            for (a = 0; a < 3; a++) {
                for (b = 0; b < 3; b++) C[4 * a + b] = M[4 * a] * o.transform[b] + M[4 * a + 1] * o.transform[4 + b] + M[4 * a + 2] * o.transform[8 + b];
                C[4 * a + 3] = M[4 * a] * o.transform[3] + M[4 * a + 1] * o.transform[7] + M[4 * a + 2] * o.transform[11] + M[4 * a + 3];
            }
            add_placed_model(plob_result_instance_result(r, i), C, sb);
            continue;
        }
        plob_result_object_mesh(r, i, &m);
        plob_result_object_tris(r, i, &tr);
        sb->tris = (rn_tri *)realloc(sb->tris, sizeof(rn_tri) * (size_t)(sb->nt + tr.ntris + 1));
        for (t = 0; t < tr.ntris; t++) {
            rn_tri *o3 = &sb->tris[sb->nt++];
            memset(o3, 0, sizeof *o3);
            for (k = 0; k < 3; k++) {
                int v = tr.indices[3 * t + (d < 0 && k ? 3 - k : k)], a;
                const double *p = tr.positions + 3 * v, *n = tr.normals + 3 * v;
                double nn[3], l;
                for (a = 0; a < 3; a++) {
                    o3->p[k][a] = M[4 * a] * p[0] + M[4 * a + 1] * p[1] + M[4 * a + 2] * p[2] + M[4 * a + 3];
                    nn[a] = IT[3 * a] * n[0] + IT[3 * a + 1] * n[1] + IT[3 * a + 2] * n[2];
                }
                l = sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
                for (a = 0; a < 3; a++) o3->n[k][a] = l > 0 ? nn[a] / l : 0;
            }
            o3->color = face_base_color(r, m.face_material[tr.tri_face[t]]);
            o3->face = sb->placed_face + tr.tri_face[t];
            o3->tex = -1;
            if (m.face_flags[tr.tri_face[t]] & PLOB_FACE_HAS_COLOR) {
                o3->flags |= RN_VCOLOR;
                for (k = 0; k < 3; k++) o3->vcolor[k] = srgb_pack(tr.colors + 4 * tr.indices[3 * t + (d < 0 && k ? 3 - k : k)]);
            }
        }
        sb->placed_face += m.nfaces;
    }
}

/* Build the scene: the current object with its selection and diagnostics (errors magenta,
 * warnings orange), and with `all` every other exported object. ts: textures, or NULL. */
static void build_scene(plob_result *r, int all, const texset *ts, rn_scene *sc, scene_buf *sb, double *sel_center, double *sel_radius) {
    plob_mesh m;
    int i, k, nsel = 0, cur = plob_result_current_object(r), nobj = plob_result_object_count(r), face0 = 0;
    uint8_t *fflag;
    double lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    memset(sb, 0, sizeof *sb);
    memset(&m, 0, sizeof m);
    if (cur >= 0) plob_result_object_mesh(r, cur, &m);
    sb->tex_used = (uint8_t *)calloc((size_t)(ts ? ts->n : 0) + 1, 1);
    fflag = (uint8_t *)calloc((size_t)m.nfaces + 1, 1);
    for (i = 0; cur >= 0 && i < plob_result_diag_count(r); i++) {
        const plob_diag *d = plob_result_diag(r, i);
        uint32_t fl = d->severity == PLOB_ERROR ? RN_ERROR : d->severity == PLOB_WARNING ? RN_WARNING : 0;
        if (!fl || d->transient) continue;
        for (k = 0; k < d->nelems && d->object == cur; k++) {
            if (d->kind == PLOB_FACE && d->elems[k] < m.nfaces) fflag[d->elems[k]] |= (uint8_t)fl;
            else if (d->kind == PLOB_EDGE && d->elems[2 * k] < m.nverts && d->elems[2 * k + 1] < m.nverts)
                add_line(sb, m.positions + 3 * d->elems[2 * k], m.positions + 3 * d->elems[2 * k + 1],
                         fl == RN_ERROR ? 0xff00ff : 0xff9900, RN_SELECTED);
            else if (d->kind == PLOB_VERT && d->elems[k] < m.nverts)
                add_point(sb, m.positions + 3 * d->elems[k], fl == RN_ERROR ? 0xff00ff : 0xff9900, RN_SELECTED);
        }
    }
    if (cur >= 0) {
        add_object_tris(r, cur, 1, fflag, ts, 0, sb);
        face0 = m.nfaces;
    }
    sb->placed_face = 1 << 28;
    for (i = 0; i < nobj; i++) { /* instances: the scene's placed models, always drawn */
        plob_object o = plob_result_object(r, i);
        if (o.kind == PLOB_OBJECT_INSTANCE && (o.exported || i == cur)) add_placed_model(plob_result_instance_result(r, i), o.transform, sb);
    }
    for (i = 0; all && i < nobj; i++) {
        plob_mesh om;
        if (i == cur || !plob_result_object(r, i).exported || plob_result_object(r, i).kind == PLOB_OBJECT_INSTANCE) continue;
        plob_result_object_mesh(r, i, &om);
        add_object_tris(r, i, 0, NULL, ts, face0, sb);
        face0 += om.nfaces;
    }
    /* selection: edges and vertices; also its bounds for --focus */
    for (i = 0; i < m.nverts; i++) {
        int on = 0;
        if (m.selection_kind == PLOB_VERT) on = m.vert_selected[i];
        if (on) add_point(sb, m.positions + 3 * i, 0xff3b1f, RN_SELECTED);
    }
    if (m.selection_kind == PLOB_EDGE)
        for (i = 0; i < m.nselected_edges; i++)
            add_line(sb, m.positions + 3 * m.selected_edges[2 * i], m.positions + 3 * m.selected_edges[2 * i + 1], 0xff7a00, RN_SELECTED);
    for (i = 0; i < m.nverts; i++) {
        if (!(m.selection_kind == PLOB_VERT && m.vert_selected[i])) continue;
        for (k = 0; k < 3; k++) {
            double x = m.positions[3 * i + k];
            if (!nsel || x < lo[k]) lo[k] = x;
            if (!nsel || x > hi[k]) hi[k] = x;
        }
        nsel++;
    }
    if (m.selection_kind == PLOB_FACE)
        for (i = 0; i < m.nfaces; i++)
            if (m.face_selected[i])
                for (k = 0; k < m.face_size[i]; k++) {
                    int v = m.face_verts[m.face_start[i] + k], a;
                    for (a = 0; a < 3; a++) {
                        double x = m.positions[3 * v + a];
                        if (!nsel || x < lo[a]) lo[a] = x;
                        if (!nsel || x > hi[a]) hi[a] = x;
                    }
                    nsel++;
                }
    if (m.selection_kind == PLOB_EDGE)
        for (i = 0; i < 2 * m.nselected_edges; i++) {
            int v = m.selected_edges[i], a;
            for (a = 0; a < 3; a++) {
                double x = m.positions[3 * v + a];
                if (!nsel || x < lo[a]) lo[a] = x;
                if (!nsel || x > hi[a]) hi[a] = x;
            }
            nsel++;
        }
    *sel_radius = 0;
    if (nsel) {
        double d2 = 0;
        for (k = 0; k < 3; k++) {
            sel_center[k] = (lo[k] + hi[k]) / 2;
            d2 += (hi[k] - lo[k]) * (hi[k] - lo[k]);
        }
        *sel_radius = sqrt(d2) / 2 * 1.4 + 0.02;
    }
    /* markers */
    sb->nlab = plob_result_marker_count(r);
    sb->labels = (rn_label3d *)calloc((size_t)sb->nlab + 2, sizeof(rn_label3d));
    for (i = 0; i < sb->nlab; i++) {
        plob_marker mk = plob_result_marker(r, i);
        memcpy(sb->labels[i].p, mk.at, sizeof(double) * 3);
        sb->labels[i].color = 0x1060c0;
        sb->labels[i].text = mk.name;
        add_point(sb, mk.at, 0x1060c0, RN_SELECTED);
    }
    /* mirror editing: its plane as a frame around the object, with a cross through it */
    {
        int ax;
        double at;
        if (plob_result_symmetry(r, &ax, &at) && m.nverts > 0) {
            static char text[64];
            int u = (ax + 1) % 3, v = (ax + 2) % 3;
            double blo[3], bhi[3], c[4][3], mid[2][2][3], pad;
            for (k = 0; k < 3; k++) blo[k] = bhi[k] = m.positions[k];
            for (i = 1; i < m.nverts; i++)
                for (k = 0; k < 3; k++) {
                    double x = m.positions[3 * i + k];
                    if (x < blo[k]) blo[k] = x;
                    if (x > bhi[k]) bhi[k] = x;
                }
            pad = 0.08 * (bhi[u] - blo[u] > bhi[v] - blo[v] ? bhi[u] - blo[u] : bhi[v] - blo[v]) + 0.05;
            for (k = 0; k < 4; k++) {
                c[k][ax] = at;
                c[k][u] = (k == 1 || k == 2) ? bhi[u] + pad : blo[u] - pad;
                c[k][v] = k >= 2 ? bhi[v] + pad : blo[v] - pad;
            }
            for (k = 0; k < 4; k++) add_line(sb, c[k], c[(k + 1) % 4], SYMMETRY_COLOR, RN_OVERLAY);
            for (k = 0; k < 2; k++) { /* the cross: midlines of the frame */
                mid[k][0][ax] = mid[k][1][ax] = at;
                mid[k][0][u] = k ? (c[0][u] + c[1][u]) / 2 : c[0][u];
                mid[k][1][u] = k ? (c[0][u] + c[1][u]) / 2 : c[1][u];
                mid[k][0][v] = k ? c[0][v] : (c[0][v] + c[2][v]) / 2;
                mid[k][1][v] = k ? c[2][v] : (c[0][v] + c[2][v]) / 2;
                add_line(sb, mid[k][0], mid[k][1], SYMMETRY_COLOR, RN_OVERLAY);
            }
            snprintf(text, sizeof text, "mirror %c = %g", "xyz"[ax], at);
            memcpy(sb->labels[sb->nlab].p, c[3], sizeof(double) * 3);
            sb->labels[sb->nlab].color = SYMMETRY_COLOR;
            sb->labels[sb->nlab].text = text;
            sb->nlab++;
        }
    }
    free(fflag);
    memset(sc, 0, sizeof *sc);
    if (ts && ts->n) {
        sb->textures = (rn_rgba *)calloc((size_t)ts->n, sizeof(rn_rgba));
        for (i = 0; i < ts->n; i++) sb->textures[i] = ts->t[i].img;
        sc->textures = sb->textures;
        sc->ntextures = ts->n;
    }
    sc->tris = sb->tris;
    sc->ntris = sb->nt;
    sc->lines = sb->lines;
    sc->nlines = sb->nl;
    sc->points = sb->points;
    sc->npoints = sb->np;
    sc->labels = sb->labels;
    sc->nlabels = sb->nlab;
    sc->draw_wire = 1;
}

static void free_scene(scene_buf *sb) {
    free(sb->tris);
    free(sb->lines);
    free(sb->points);
    free(sb->labels);
    free(sb->textures);
    free(sb->tex_used);
}

static int render_file(const char *path, const render_opts *o) {
    plob_program *p = load_program(path);
    plob_result *r;
    rn_scene sc;
    scene_buf sb;
    rn_view views[6];
    rn_sheet_opts so;
    rn_image img;
    texset ts;
    char out[1024], title[512], footer[8192];
    double sel_c[3] = {0, 0, 0}, sel_r = 0;
    int i, nviews, failed_step = 0, k, shown_state;
    size_t fl = 0;
    if (!p) return 1;
    r = tools_run(p, o->at);
    for (k = 0; k < plob_result_diag_count(r); k++) {
        const plob_diag *d = plob_result_diag(r, k);
        if (d->severity != PLOB_INFO && !d->transient) print_diag(stdout, path, d, p);
    }
    shown_state = plob_result_steps_run(r);
    if (!plob_result_ok(r) && plob_program_ok(p)) {
        /* the failing step: show its state if the mesh is consistent, else the state before it */
        const plob_diag *err = NULL;
        for (k = 0; k < plob_result_diag_count(r); k++)
            if (plob_result_diag(r, k)->severity == PLOB_ERROR) err = plob_result_diag(r, k);
        failed_step = plob_result_steps_run(r) + 1;
        if (err && is_state_error(err->code)) shown_state = failed_step;
        else {
            plob_result *prev = tools_run(p, plob_result_steps_run(r));
            /* keep the errors of the failing run for the footer, draw the previous state */
            plob_result *tmp = r;
            r = prev;
            prev = tmp;
            fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "showing the state before step %d, which failed:\n", failed_step);
            for (k = 0; k < plob_result_diag_count(prev); k++) {
                const plob_diag *d = plob_result_diag(prev, k);
                if (d->severity == PLOB_ERROR && fl < sizeof footer)
                    fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "error line %d: %s\n", d->line, d->message);
            }
            plob_result_free(prev);
        }
    }
    memset(&ts, 0, sizeof ts);
    if (!o->untextured) texset_load(&ts, r, path, NULL);
    for (nwatch = 0; nwatch < ts.n && nwatch < WATCH_MAX; nwatch++) snprintf(watch_paths[nwatch], sizeof watch_paths[nwatch], "%s", ts.t[nwatch].path);
    build_scene(r, o->all, o->untextured ? NULL : &ts, &sc, &sb, sel_c, &sel_r);
    nviews = rn_standard_views(views);
    if (o->focus && sel_r > 0)
        for (i = 0; i < nviews; i++) {
            memcpy(views[i].frame_center, sel_c, sizeof sel_c);
            views[i].frame_radius = sel_r;
        }
    {
        int n = plob_program_step_count(p);
        int s = shown_state > n ? n : shown_state;
        plob_step_info si = plob_program_step(p, s);
        plob_mesh m;
        int sel = 0;
        plob_result_mesh(r, &m);
        if (m.selection_kind == PLOB_FACE)
            for (i = 0; i < m.nfaces; i++) sel += m.face_selected[i] != 0;
        else if (m.selection_kind == PLOB_VERT)
            for (i = 0; i < m.nverts; i++) sel += m.vert_selected[i] != 0;
        else sel = m.nselected_edges;
        char objname[160] = "";
        int nobj = plob_result_object_count(r), cur = plob_result_current_object(r);
        if (nobj > 1 || (nobj == 1 && strcmp(plob_result_object(r, 0).name, "main") != 0))
            snprintf(objname, sizeof objname, "  object '%s'", cur >= 0 ? plob_result_object(r, cur).name : "(empty)");
        snprintf(title, sizeof title, "%s%s   after step %d/%d%s%s (line %d)   %d verts  %d faces   selected: %d %s", base_name(path), objname,
                 s, n, si.op ? ": " : "", si.op ? si.op : "", si.line, m.nverts, m.nfaces, sel,
                 m.selection_kind == PLOB_FACE ? "faces" : m.selection_kind == PLOB_EDGE ? "edges" : "verts");
        for (k = 0; k < plob_result_diag_count(r) && fl + 200 < sizeof footer; k++) {
            const plob_diag *d = plob_result_diag(r, k);
            if (d->severity == PLOB_INFO || d->transient) continue;
            fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "%s [%s] %s\n", plob_severity_name(d->severity), d->code, d->message);
        }
        /* objects other than the shown ones, textures that can't be drawn */
        if (nobj > 1 && fl + 600 < sizeof footer) {
            fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "objects:");
            for (i = 0; i < nobj && fl + 200 < sizeof footer; i++) {
                plob_object ob = plob_result_object(r, i);
                const char *st = i == cur ? "shown, current" : (o->all && ob.exported) ? "shown" : ob.exported ? "hidden: --all shows it" : "not exported, hidden";
                fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "%s %s (%s)", i ? "," : "", ob.name, st);
            }
            fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "\n");
        }
        for (i = 0; i < ts.n && fl + 200 < sizeof footer; i++)
            if (sb.tex_used[i] && ts.t[i].note[0]) fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "%s\n", ts.t[i].note);
        if (sb.nouv_faces && fl + 200 < sizeof footer)
            fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "%d face%s of a textured material %s no UVs and show%s the material color (uv.box, uv.fit, uv.unwrap ...)\n",
                                   sb.nouv_faces, sb.nouv_faces == 1 ? "" : "s", sb.nouv_faces == 1 ? "has" : "have", sb.nouv_faces == 1 ? "s" : "");
        {
            int ax;
            double at;
            if (plob_result_symmetry(r, &ax, &at) && fl + 200 < sizeof footer)
                fl += (size_t)snprintf(footer + fl, sizeof footer - fl,
                                       "cyan: mirror editing is on (symmetry '%c'): transforms of one side also move the other side, mirrored across %c = %g\n",
                                       "xyz"[ax], "xyz"[ax], at);
        }
        if (fl + 200 < sizeof footer)
            fl += (size_t)snprintf(footer + fl, sizeof footer - fl,
                                   "red: selected faces (%shatched where hidden)  orange: selected edges  blue tint: back faces%s",
                                   sb.textured_sel ? "textured ones too, " : "", plob_result_marker_count(r) ? "  blue dots: markers" : "");
        if (fl && footer[fl - 1] == '\n') footer[--fl] = 0;
        if (!fl) footer[0] = 0;
    }
    memset(&so, 0, sizeof so);
    so.cell_w = o->cell_w;
    so.cell_h = o->cell_h;
    so.cols = 3;
    so.title = title;
    so.footer = footer[0] ? footer : NULL;
    if (rn_render_sheet(&sc, views, nviews, &so, &img) != 0) {
        fprintf(stderr, "plob: render failed\n");
        free_scene(&sb);
        texset_free(&ts);
        plob_result_free(r);
        plob_program_free(p);
        return 1;
    }
    if (o->out) snprintf(out, sizeof out, "%s", o->out);
    else {
        const char *b = base_name(path);
        const char *dot = strrchr(b, '.');
        int len = dot ? (int)(dot - b) : (int)strlen(b);
        mkdir_p("out");
        if (o->at >= 0) snprintf(out, sizeof out, "out/%.*s.at%d.png", len, b, o->at);
        else snprintf(out, sizeof out, "out/%.*s.png", len, b);
    }
    if (rn_png_write(out, &img) != 0) {
        fprintf(stderr, "plob: can't write %s\n", out);
        k = 1;
    } else {
        printf("wrote %s\n", out);
        k = plob_result_ok(r) && !failed_step ? 0 : 1;
    }
    rn_free(&img);
    free_scene(&sb);
    texset_free(&ts);
    plob_result_free(r);
    plob_program_free(p);
    return k;
}

static int parse_render_opts(int argc, char **argv, render_opts *o, const char **file) {
    int i;
    memset(o, 0, sizeof *o);
    o->at = PLOB_ALL_STEPS;
    o->cell_w = 480;
    o->cell_h = 400;
    *file = NULL;
    for (i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) o->out = argv[++i];
        else if (!strcmp(argv[i], "--at") && i + 1 < argc) o->at = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--focus")) o->focus = 1;
        else if (!strcmp(argv[i], "--all")) o->all = 1;
        else if (!strcmp(argv[i], "--untextured")) o->untextured = 1;
        else if (!strcmp(argv[i], "--size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &o->cell_w, &o->cell_h) != 2) return 0;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "plob: unknown option %s\n", argv[i]);
            return 0;
        } else *file = argv[i];
    }
    return *file != NULL;
}

int cmd_render(int argc, char **argv) {
    render_opts o;
    const char *file;
    if (!parse_render_opts(argc, argv, &o, &file)) {
        fprintf(stderr, "usage: plob render FILE [-o OUT.png] [--at STEP] [--focus] [--all] [--untextured] [--size WxH]\n");
        return 2;
    }
    return render_file(file, &o);
}

static long long mtime_of(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return -1;
#if defined(__APPLE__)
    return (long long)st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
    return (long long)st.st_mtime;
#endif
}

/* The model's and its textures' modification times, folded into one number. */
static long long watch_stamp(const char *file) {
    long long s = mtime_of(file);
    int i;
    for (i = 0; i < nwatch; i++) s = s * 31 + mtime_of(watch_paths[i]);
    return s;
}

int cmd_watch(int argc, char **argv) {
    render_opts o;
    const char *file;
    long long last = -2;
    if (!parse_render_opts(argc, argv, &o, &file)) {
        fprintf(stderr, "usage: plob watch FILE [render options]\n");
        return 2;
    }
    for (;;) {
        long long t = watch_stamp(file);
        if (t != last) {
            printf("---- %s\n", file);
            render_file(file, &o);
            last = watch_stamp(file); /* with the texture list of this render */
            fflush(stdout);
        }
#if defined(_WIN32)
        Sleep(200);
#else
        {
            struct timespec ts;
            ts.tv_sec = 0;
            ts.tv_nsec = 200000000L;
            nanosleep(&ts, NULL);
        }
#endif
    }
    return 0;
}
