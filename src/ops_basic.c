/* Shared operation helpers; settings, markers, the cursor; attributes and shading; UVs. */
#include "ops.h"

#include <stdio.h>

/* ------------------------------------------------------------------ helpers */

ivec need_faces(pl_ctx *c, const char *what) {
    ivec fs = sel_face_list(&c->m, &c->scratch);
    if (fs.n == 0) {
        if (c->m.selkind != K_FACE && sel_count(&c->m) > 0)
            pl_fail(c, "selection", "%s works on faces, and the selected %s cover no whole face", what,
                    c->m.selkind == K_EDGE ? "edges" : "vertices");
        pl_fail(c, "selection", "%s needs selected faces, and nothing is selected", what);
    }
    return fs;
}

ivec need_verts(pl_ctx *c, const char *what) {
    ivec vs = sel_vert_list(&c->m, &c->scratch);
    if (vs.n == 0) pl_fail(c, "selection", "%s needs a selection, and nothing is selected", what);
    return vs;
}

/* Median: the mean of the positions, summed in index order. Bounds: the bounding box center. */
v3 sel_pivot_point(pl_ctx *c, const char *pivot, const int *verts, int n) {
    mesh *m = &c->m;
    int i;
    if (!strcmp(pivot, "origin")) return V3(0, 0, 0);
    if (!strcmp(pivot, "cursor")) return c->cursor;
    if (n == 0) return V3(0, 0, 0);
    if (!strcmp(pivot, "bounds")) {
        v3 lo = m->co[verts[0]], hi = lo;
        for (i = 1; i < n; i++) {
            v3 p = m->co[verts[i]];
            if (p.x < lo.x) lo.x = p.x;
            if (p.y < lo.y) lo.y = p.y;
            if (p.z < lo.z) lo.z = p.z;
            if (p.x > hi.x) hi.x = p.x;
            if (p.y > hi.y) hi.y = p.y;
            if (p.z > hi.z) hi.z = p.z;
        }
        return v3_mid(lo, hi);
    }
    {
        double x = 0, y = 0, z = 0;
        for (i = 0; i < n; i++) {
            x += m->co[verts[i]].x;
            y += m->co[verts[i]].y;
            z += m->co[verts[i]].z;
        }
        return V3(x / n, y / n, z / n);
    }
}

/* New geometry made by a primitive: rotate (Euler XYZ degrees) about its origin, then move to
 * `at`; tag its faces and give them their material. */
void place_new(pl_ctx *c, int v0, int f0, int w0) {
    mesh *m = &c->m;
    const value *rot = opt(c, "rotate");
    v3 at = opt_vec3(c, "at", V3(0, 0, 0));
    const char *tag = opt_str(c, "tag", NULL), *material = opt_str(c, "material", NULL);
    int i;
    (void)w0;
    if (rot) {
        m3 r = m3_euler_xyz(av_vec3(rot));
        for (i = v0; i < m->nv; i++) m->co[i] = m3_apply(r, m->co[i]);
    }
    for (i = v0; i < m->nv; i++) m->co[i] = v3_add(m->co[i], at);
    if (tag) {
        int t = pl_tag(c, tag, 1);
        for (i = f0; i < m->nf; i++) mesh_face_set_tag(m, i, t, 1);
    }
    if (material) {
        int k = pl_material(c, material);
        for (i = f0; i < m->nf; i++) m->fmat[i] = k;
    }
}

void select_new_faces(pl_ctx *c, int f0) {
    mesh *m = &c->m;
    int i;
    sel_clear(m, K_FACE);
    for (i = f0; i < m->nf; i++) m->fsel[i] = 1;
}

int vert_islands(pl_ctx *c, int **island_of) {
    return mesh_islands(&c->m, &c->scratch, island_of);
}

/* ------------------------------------------------------------------ settings, meta */

void op_expect(pl_ctx *c, const value *a, const uint8_t *g) {
    if (opt(c, "closed")) c->expect_closed = opt_bool(c, "closed", 0);
    if (opt(c, "maxTris")) c->max_tris = opt_int(c, "maxTris", -1);
    if (opt(c, "apart")) {
        const value *v = opt(c, "apart");
        int i;
        for (i = 0; i < v->u.l->n; i++) {
            if (c->napart == 64) pl_fail(c, "arguments", "at most 64 pairs of parts to keep apart");
            c->apart[c->napart][0] = v->u.l->items[i].u.l->items[0].u.s;
            c->apart[c->napart][1] = v->u.l->items[i].u.l->items[1].u.s;
            c->napart++;
        }
    }
}

void op_allow(pl_ctx *c, const value *a, const uint8_t *g) {
    const value *v = opt(c, "codes");
    int i;
    for (i = 0; i < v->u.l->n; i++) {
        if (c->nallow == (int)(sizeof c->allow / sizeof c->allow[0])) pl_fail(c, "arguments", "too many allowed codes");
        c->allow[c->nallow++] = v->u.l->items[i].u.s;
    }
}

void op_seed(pl_ctx *c, const value *a, const uint8_t *g) {
    c->seed = (uint64_t)(int64_t)opt_int(c, "value", 0);
}

void op_symmetry(pl_ctx *c, const value *a, const uint8_t *g) {
    const char *axis = opt_str(c, "axis", "none");
    c->sym_axis = !strcmp(axis, "none") ? -1 : axis[0] - 'x';
    c->sym_at = c->sym_axis >= 0 ? opt_num(c, "at", 0) : 0;
}

/* A property's value for the result (spec/operations.md, marker), copied to c->keep. */
static void prop_value(pl_ctx *c, const value *v, int depth, int *count, plob_value *out) {
    plob_value *items = NULL;
    int i, j, n = v->k == V_LIST ? v->u.l->n : v->k == V_REC ? v->u.r->n : 0;
    memset(out, 0, sizeof *out);
    if (++*count > 4096) pl_fail(c, "arguments", "props: more than 4096 values");
    switch (v->k) {
    case V_NUM:
        out->kind = PLOB_VALUE_NUMBER;
        out->number = v->u.n;
        return;
    case V_BOOL:
        out->kind = PLOB_VALUE_BOOL;
        out->number = v->u.b ? 1 : 0;
        return;
    case V_STR:
        out->kind = PLOB_VALUE_STRING;
        out->string = pl_strndup(&c->keep, v->u.s, strlen(v->u.s));
        return;
    case V_LIST: out->kind = PLOB_VALUE_LIST; break;
    case V_REC: out->kind = PLOB_VALUE_RECORD; break;
    default: pl_fail(c, "arguments", "props: a property is a number, a boolean, a string, or a list or record of them");
    }
    if (depth > 16) pl_fail(c, "arguments", "props: lists and records nested more than 16 deep");
    if (n > 4096 - *count) pl_fail(c, "arguments", "props: more than 4096 values");
    items = PL_NEW(&c->keep, plob_value, n + 1);
    out->count = n;
    out->items = items;
    if (v->k == V_LIST) {
        for (i = 0; i < n; i++) prop_value(c, &v->u.l->items[i], depth + 1, count, &items[i]);
    } else {
        const char **keys = PL_NEW(&c->keep, const char *, n + 1);
        int *order = PL_NEW(&c->scratch, int, n + 1);
        for (i = 0; i < n; i++) { /* by name (insertion: records are short) */
            for (j = i; j > 0 && strcmp(v->u.r->keys[i], v->u.r->keys[order[j - 1]]) < 0; j--) order[j] = order[j - 1];
            order[j] = i;
        }
        for (i = 0; i < n; i++) {
            keys[i] = pl_strndup(&c->keep, v->u.r->keys[order[i]], strlen(v->u.r->keys[order[i]]));
            prop_value(c, &v->u.r->vals[order[i]], depth + 1, count, &items[i]);
        }
        out->keys = keys;
    }
}

void op_marker(pl_ctx *c, const value *a, const uint8_t *g) {
    const value *at = opt(c, "at");
    const value *dir = opt(c, "dir");
    const value *props = opt(c, "props");
    plob_value *pv = NULL;
    marker *mk;
    int i;
    const char *name = opt_str(c, "name", "");
    for (i = 0; i < c->nmarkers; i++)
        if (c->markers[i].obj == c->curobj && !strcmp(c->markers[i].name, name))
            pl_fail(c, "redefined", "object '%s' already has a marker '%s'", c->objs[c->curobj].name, name);
    if (props) {
        int count = 0;
        pv = PL_NEW(&c->keep, plob_value, 1);
        prop_value(c, props, 1, &count, pv);
    }
    PL_ARENA_RESERVE(&c->keep, marker, c->markers, c->capmarkers, c->nmarkers + 1);
    mk = &c->markers[c->nmarkers++];
    mk->name = pl_strndup(&c->keep, name, strlen(name));
    mk->at = at->k == V_STR ? c->cursor : av_vec3(at);
    mk->dir = dir ? av_dir(dir) : V3(0, 0, 0);
    mk->obj = c->curobj;
    mk->props = pv;
}

void op_cursor_to(pl_ctx *c, const value *a, const uint8_t *g) {
    c->cursor = opt_vec3(c, "point", V3(0, 0, 0));
}

void op_cursor_to_selected(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec vs = need_verts(c, "cursorToSelected");
    c->cursor = sel_pivot_point(c, opt_str(c, "pivot", "median"), vs.a, vs.n);
}

/* ------------------------------------------------------------------ attributes */

/* Mirror editing (spec 6.2) covers the face and edge attributes: with it on, these give the faces
 * fs and their mirror faces, ascending (fs itself when it's off), and the mirror twins of the
 * vertices (NULL when it's off). */
static int *mirror_twins(pl_ctx *c) {
    mesh *m = &c->m;
    int *twin;
    if (c->sym_axis < 0) return NULL;
    twin = PL_NEW(&c->scratch, int, m->nv + 1);
    mesh_adj(m);
    pl_mirror_twins(c, c->sym_axis, c->sym_at, twin);
    return twin;
}

static ivec with_mirror_faces(pl_ctx *c, ivec fs) {
    mesh *m = &c->m;
    int *twin = mirror_twins(c), i;
    uint8_t *on;
    ivec out;
    if (!twin) return fs;
    on = PL_NEW(&c->scratch, uint8_t, m->nf + 1);
    for (i = 0; i < fs.n; i++) {
        int h = pl_mirror_face(m, twin, fs.a[i]);
        on[fs.a[i]] = 1;
        if (h >= 0) on[h] = 1;
    }
    memset(&out, 0, sizeof out);
    for (i = 0; i < m->nf; i++)
        if (on[i]) iv_push(&c->scratch, &out, i);
    return out;
}

void op_material(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = with_mirror_faces(c, need_faces(c, "material"));
    int mat = pl_material(c, opt_str(c, "name", "default")), i;
    for (i = 0; i < fs.n; i++) c->m.fmat[fs.a[i]] = mat;
}

/* Properties of a material, by name; may come before or after faces use it. Defined once. */
/* material.define name, from: 'x.plobmat', params: {...}: the material is a material file
 * (spec/materials.md). The step reads its header: the tile drives world-space UV projections. */
static void define_from_file(pl_ctx *c, matdef *md, const char *path) {
    static const char *const plain[] = {"color", "metallic", "roughness", "emit", "texture"};
    const value *pv = opt(c, "params");
    uint8_t *data;
    size_t size;
    char id[1024], err[600];
    plob_mat *m;
    plob_mat_info info;
    int i, k, n;
    for (i = 0; i < 5; i++)
        if (opt(c, plain[i]))
            pl_fail(c, "arguments", "a material from a file takes its %s from the file: give from: or %s:, not both", plain[i], plain[i]);
    if (!pl_result_fetch(pl_ctx_result(c), NULL, path, &data, &size, id, sizeof id, err, sizeof err))
        pl_fail(c, "unresolved", "material file '%s': %s", path, err);
    m = plob_mat_load((const char *)data, size, id);
    pl_free(data);
    md->mat = m; /* owned by the result from here, even if the step fails */
    for (i = 0; i < plob_mat_diag_count(m); i++) {
        const plob_diag *d = plob_mat_diag(m, i);
        if (d->severity != PLOB_ERROR) continue;
        pl_fail(c, !strcmp(d->code, "version") ? "version" : "material", "material file '%s', line %d: %s", path, d->line, d->message);
    }
    if (c->matversion && strcmp(c->matversion, pl_mat_version(m)) != 0)
        pl_fail(c, "version", "material file '%s' is plobmat %s, but this run's material files are plobmat %s: one version per run",
                path, pl_mat_version(m), c->matversion);
    c->matversion = pl_strndup(&c->keep, pl_mat_version(m), strlen(pl_mat_version(m)));
    /* the parameters given, applied and kept sorted by name for the hash */
    n = pv ? pv->u.r->n : 0;
    md->nparams = n;
    md->pnames = PL_NEW(&c->keep, const char *, n + 1);
    md->pncomp = PL_NEW(&c->keep, int, n + 1);
    md->pvals = PL_NEW(&c->keep, double, 3 * n + 1);
    for (i = 0; i < n; i++) {
        const char *key = pv->u.r->keys[i];
        const value *v = &pv->u.r->vals[i];
        double x[3] = {0, 0, 0};
        int nc = 0, j, found = -1;
        for (j = 0; j < plob_mat_param_count(m); j++)
            if (!strcmp(plob_mat_param_get(m, j).name, key)) found = j;
        if (found < 0) {
            char names[400];
            size_t len = 0;
            names[0] = 0;
            for (j = 0; j < plob_mat_param_count(m) && len < sizeof names - 40; j++)
                len += (size_t)snprintf(names + len, sizeof names - len, "%s%s", j ? ", " : "", plob_mat_param_get(m, j).name);
            pl_fail(c, "arguments", "material file '%s' has no param '%s' (it has: %s)", path, key, len ? names : "none");
        }
        if (v->k == V_NUM) {
            x[0] = v->u.n;
            nc = 1;
        } else if (v->k == V_BOOL) {
            x[0] = v->u.b ? 1 : 0;
            nc = 1;
        } else if (v->k == V_LIST && v->u.l->n == 3) {
            for (k = 0; k < 3; k++) {
                if (v->u.l->items[k].k != V_NUM) break;
                x[k] = v->u.l->items[k].u.n;
            }
            if (k == 3) nc = 3;
        }
        if (!nc || nc != plob_mat_param_get(m, found).ncomp || (v->k == V_BOOL) != plob_mat_param_get(m, found).is_switch)
            pl_fail(c, "arguments", "param '%s' of '%s' is %s", key, path,
                    plob_mat_param_get(m, found).is_switch ? "true or false" : plob_mat_param_get(m, found).ncomp == 3 ? "a color [r, g, b]" : "a number");
        if (plob_mat_set_param(m, key, x, nc, err, sizeof err) != 0) {
            for (j = 0; j < plob_mat_diag_count(m); j++)
                if (plob_mat_diag(m, j)->severity == PLOB_ERROR)
                    pl_fail(c, "material", "with %s set, material file '%s', line %d: %s", key, path, plob_mat_diag(m, j)->line,
                            plob_mat_diag(m, j)->message);
            pl_fail(c, "material", "%s", err);
        }
        /* insertion by name (strcmp order) */
        for (j = i; j > 0 && strcmp(md->pnames[j - 1], key) > 0; j--) {
            md->pnames[j] = md->pnames[j - 1];
            md->pncomp[j] = md->pncomp[j - 1];
            memcpy(&md->pvals[3 * j], &md->pvals[3 * (j - 1)], 3 * sizeof(double));
        }
        md->pnames[j] = key;
        md->pncomp[j] = nc;
        memcpy(&md->pvals[3 * j], x, 3 * sizeof(double));
    }
    info = plob_mat_get_info(m);
    md->file = path;
    md->tile[0] = info.tile[0];
    md->tile[1] = info.tile[1];
}

void op_material_define(pl_ctx *c, const value *a, const uint8_t *g) {
    const char *name = opt_str(c, "name", "default");
    int mi = pl_material(c, name), k, tx = -1;
    matdef *md = &c->matdefs[mi];
    /* with a texture the color multiplies it, so it defaults to white */
    v3 col = opt_vec3(c, "color", opt(c, "texture") ? V3(1, 1, 1) : V3(0.8, 0.8, 0.8)), em = opt_vec3(c, "emit", V3(0, 0, 0));
    double met = opt_num(c, "metallic", 0), rough = opt_num(c, "roughness", 0.8);
    const char *tex = opt_str(c, "texture", NULL);
    if (md->defined) pl_fail(c, "redefined", "material '%s' is already defined", name);
    if (opt(c, "params") && !opt(c, "from")) pl_fail(c, "arguments", "params: sets a material file's params; it needs from:");
    if (opt(c, "from")) {
        define_from_file(c, md, opt_str(c, "from", ""));
        col = V3(0.8, 0.8, 0.8);
    }
    for (k = 0; k < 3; k++)
        if (v3_comp(col, k) < 0 || v3_comp(col, k) > 1) pl_fail(c, "arguments", "color components are 0..1");
    if (met < 0 || met > 1 || rough < 0 || rough > 1) pl_fail(c, "arguments", "metallic and roughness are 0..1");
    md->defined = 1;
    md->color = col;
    md->metallic = met;
    md->roughness = rough;
    md->emit = em;
    if (tex) {
        tx = pl_texture_find(c, tex);
        if (tx < 0) pl_fail(c, "unknown-texture", "no texture '%s' has been declared (texture '%s', file: ..., size: [w, h])", tex, tex);
    }
    md->texture = tx;
    md->alpha = opt_str(c, "alpha", "opaque");
}

static const value *frame_field(const value *r, const char *name) {
    int i;
    for (i = 0; i < r->u.r->n; i++)
        if (!strcmp(r->u.r->keys[i], name)) return &r->u.r->vals[i];
    return NULL;
}

static int num2(const value *v, double *o) { /* a number (both) or [a, b] */
    if (v->k == V_NUM) {
        o[0] = o[1] = v->u.n;
        return 1;
    }
    if (v->k == V_LIST && v->u.l->n == 2 && v->u.l->items[0].k == V_NUM && v->u.l->items[1].k == V_NUM) {
        o[0] = v->u.l->items[0].u.n;
        o[1] = v->u.l->items[1].u.n;
        return 1;
    }
    return 0;
}

/* A frame's outline: 3 or more points [x, y], into a scratch array of 2n numbers. */
static int frame_outline(pl_ctx *c, const value *v, int i, double **out) {
    int n, k;
    double *p;
    if (v->k != V_LIST || v->u.l->n < 3) pl_fail(c, "arguments", "frame %d: outline is a list of 3 or more points [x, y]", i);
    n = v->u.l->n;
    p = PL_NEW(&c->scratch, double, 2 * n);
    for (k = 0; k < n; k++)
        if (v->u.l->items[k].k != V_LIST || !num2(&v->u.l->items[k], p + 2 * k))
            pl_fail(c, "arguments", "frame %d: outline is a list of 3 or more points [x, y]", i);
    *out = p;
    return n;
}

/* The affine map (L, t) carrying outline o onto q (n points each), from o's points 0, bi and bj;
 * every point of o must land on q's (spec/operations.md, material.animate). */
static void outline_map(pl_ctx *c, int fi, const double *o, const double *q, int n, int bi, int bj, double *L, double *t) {
    double e1x = o[2 * bi] - o[0], e1y = o[2 * bi + 1] - o[1], e2x = o[2 * bj] - o[0], e2y = o[2 * bj + 1] - o[1];
    double f1x = q[2 * bi] - q[0], f1y = q[2 * bi + 1] - q[1], f2x = q[2 * bj] - q[0], f2y = q[2 * bj + 1] - q[1];
    double det = e1x * e2y - e2x * e1y, x, y;
    int k;
    L[0] = (f1x * e2y - f2x * e1y) / det;
    L[1] = (f2x * e1x - f1x * e2x) / det;
    L[2] = (f1y * e2y - f2y * e1y) / det;
    L[3] = (f2y * e1x - f1y * e2x) / det;
    t[0] = q[0] - (L[0] * o[0] + L[1] * o[1]);
    t[1] = q[1] - (L[2] * o[0] + L[3] * o[1]);
    for (k = 0; k < n; k++) {
        x = L[0] * o[2 * k] + L[1] * o[2 * k + 1] + t[0];
        y = L[2] * o[2 * k] + L[3] * o[2 * k + 1] + t[1];
        if (dm_abs(x - q[2 * k]) > 1e-6 || dm_abs(y - q[2 * k + 1]) > 1e-6)
            pl_fail(c, "arguments",
                    "frame %d: its outline isn't an affine image of frame 0's (point %d lands %g, %g off): give such frames a UV layer each "
                    "(uv.flipbook)",
                    fi, k, x - q[2 * k], y - q[2 * k + 1]);
    }
}

/* material.animate name, scroll: [u, v] | frames: [{ duration, offset, scale, rotate | matrix | outline, texture, uv }],
 * pixels: (spec/operations.md). Frame transforms are kept in UV units: with pixels, given in pixel coordinates
 * of the material's texture (x = u * width, y = v * height) and converted. */
void op_material_animate(pl_ctx *c, const value *a, const uint8_t *g) {
    const char *name = opt_str(c, "name", "");
    int mi = pl_material(c, name), i, k;
    matdef *md = &c->matdefs[mi];
    const value *sc = opt(c, "scroll"), *fr = opt(c, "frames");
    int pixels = opt_bool(c, "pixels", 0), n0 = 0, bi = 0, bj = 0;
    double W = 1, H = 1, *o0 = NULL;
    if (!md->defined) pl_fail(c, "arguments", "material '%s' isn't defined yet: material.define it before animating it", name);
    if (md->anim) pl_fail(c, "redefined", "material '%s' is already animated", name);
    if (!sc == !fr) pl_fail(c, "arguments", "give scroll: or frames: (one of them)");
    if (pixels) {
        if (md->texture < 0 || !c->textures[md->texture].w)
            pl_fail(c, "arguments", "pixels: needs material '%s' to have a texture with a declared size", name);
        W = c->textures[md->texture].w;
        H = c->textures[md->texture].h;
    }
    if (sc) {
        md->anim = PLOB_ANIM_SCROLL;
        md->scroll[0] = sc->u.l->items[0].u.n / W;
        md->scroll[1] = sc->u.l->items[1].u.n / H;
        return;
    }
    if (fr->k != V_LIST || fr->u.l->n < 1 || fr->u.l->n > 4096)
        pl_fail(c, "arguments", "frames: is a list of 1 to 4096 records { duration:, offset:, scale:, rotate:, matrix:, outline:, texture: }");
    if (fr->u.l->items[0].k == V_REC && frame_field(&fr->u.l->items[0], "outline")) {
        /* frame 0's outline, and the pair of its points spanning the most area with its point 0 */
        double best = 0, ar;
        int i2, j2;
        n0 = frame_outline(c, frame_field(&fr->u.l->items[0], "outline"), 0, &o0);
        for (i2 = 1; i2 < n0; i2++)
            for (j2 = i2 + 1; j2 < n0; j2++) {
                ar = dm_abs((o0[2 * i2] - o0[0]) * (o0[2 * j2 + 1] - o0[1]) - (o0[2 * j2] - o0[0]) * (o0[2 * i2 + 1] - o0[1]));
                if (ar > best) {
                    best = ar;
                    bi = i2;
                    bj = j2;
                }
            }
        if (!(best > 0)) pl_fail(c, "arguments", "frame 0: its outline has no area, so there is no map from it");
    }
    md->frames = PL_NEW(&c->keep, plob_uv_frame, fr->u.l->n);
    for (i = 0; i < fr->u.l->n; i++) {
        const value *r = &fr->u.l->items[i], *v;
        plob_uv_frame *f = &md->frames[i];
        double L[4], t[2];
        if (r->k != V_REC) pl_fail(c, "arguments", "frame %d is a record { duration:, ... }", i);
        for (k = 0; k < r->u.r->n; k++) {
            const char *key = r->u.r->keys[k];
            if (strcmp(key, "duration") && strcmp(key, "offset") && strcmp(key, "scale") && strcmp(key, "rotate") && strcmp(key, "matrix") &&
                strcmp(key, "outline") && strcmp(key, "texture") && strcmp(key, "uv"))
                pl_fail(c, "arguments", "frame %d has no '%s' (duration, offset, scale, rotate, matrix, outline, texture, uv)", i, key);
        }
        if (!frame_field(r, "outline") != !o0)
            pl_fail(c, "arguments", "frame %d: give every frame an outline: or none (the others are mapped from frame 0's)", i);
        v = frame_field(r, "duration");
        if (!v || v->k != V_NUM || !(v->u.n > 0)) pl_fail(c, "arguments", "frame %d needs duration: (seconds, above 0)", i);
        f->duration = v->u.n;
        if ((v = frame_field(r, "outline")) != NULL) {
            double *q;
            if (frame_field(r, "matrix") || frame_field(r, "offset") || frame_field(r, "scale") || frame_field(r, "rotate"))
                pl_fail(c, "arguments", "frame %d: give one of outline:, matrix: and offset/scale/rotate", i);
            if (frame_outline(c, v, i, &q) != n0) pl_fail(c, "arguments", "frame %d: its outline has another number of points than frame 0's", i);
            outline_map(c, i, o0, q, n0, bi, bj, L, t);
        } else if ((v = frame_field(r, "matrix")) != NULL) {
            const value *row;
            if (frame_field(r, "offset") || frame_field(r, "scale") || frame_field(r, "rotate"))
                pl_fail(c, "arguments", "frame %d: give matrix: or offset/scale/rotate, not both", i);
            if (v->k != V_LIST || v->u.l->n != 2) pl_fail(c, "arguments", "frame %d: matrix is [[a, b, c], [d, e, f]]", i);
            for (k = 0; k < 2; k++) {
                row = &v->u.l->items[k];
                if (row->k != V_LIST || row->u.l->n != 3 || row->u.l->items[0].k != V_NUM || row->u.l->items[1].k != V_NUM ||
                    row->u.l->items[2].k != V_NUM)
                    pl_fail(c, "arguments", "frame %d: matrix is [[a, b, c], [d, e, f]]", i);
                L[2 * k] = row->u.l->items[0].u.n;
                L[2 * k + 1] = row->u.l->items[1].u.n;
                t[k] = row->u.l->items[2].u.n;
            }
        } else { /* offset + rotate(scale(uv)) */
            double s[2] = {1, 1}, off[2] = {0, 0}, deg = 0, cs, sn;
            if ((v = frame_field(r, "scale")) != NULL && !num2(v, s)) pl_fail(c, "arguments", "frame %d: scale is a number or [su, sv]", i);
            if ((v = frame_field(r, "offset")) != NULL && !(v->k == V_LIST && num2(v, off))) pl_fail(c, "arguments", "frame %d: offset is [u, v]", i);
            if ((v = frame_field(r, "rotate")) != NULL) {
                if (v->k != V_NUM) pl_fail(c, "arguments", "frame %d: rotate is degrees", i);
                deg = v->u.n;
            }
            cs = dm_cosd(deg);
            sn = dm_sind(deg);
            L[0] = cs * s[0]; /* KHR_texture_transform's rotation: counter-clockwise as the image is seen, v down */
            L[1] = sn * s[1];
            L[2] = -sn * s[0];
            L[3] = cs * s[1];
            t[0] = off[0];
            t[1] = off[1];
        }
        /* to UV units: D^-1 (L (D uv) + t), D = diag(W, H) */
        f->matrix[0] = L[0];
        f->matrix[1] = L[1] * H / W;
        f->matrix[2] = t[0] / W;
        f->matrix[3] = L[2] * W / H;
        f->matrix[4] = L[3];
        f->matrix[5] = t[1] / H;
        f->uv_layer = 0;
        if ((v = frame_field(r, "uv")) != NULL) {
            if (v->k != V_STR || !*v->u.s) pl_fail(c, "arguments", "frame %d: uv is a UV layer's name", i);
            f->uv_layer = pl_uv_layer(c, v->u.s, 1);
        }
        f->texture_index = -1;
        if ((v = frame_field(r, "texture")) != NULL) {
            if (v->k != V_STR) pl_fail(c, "arguments", "frame %d: texture is a texture's name", i);
            if (md->file) pl_fail(c, "arguments", "frame %d: material '%s' is made from a material file, which has no texture to replace", i, name);
            f->texture_index = pl_texture_find(c, v->u.s);
            if (f->texture_index < 0) pl_fail(c, "unknown-texture", "frame %d: no texture '%s' has been declared", i, v->u.s);
        }
    }
    md->nframes = fr->u.l->n;
    md->anim = PLOB_ANIM_FRAMES;
}

void op_tag(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = need_faces(c, "tag");
    int t = pl_tag(c, opt_str(c, "name", ""), 1), i;
    for (i = 0; i < fs.n; i++) mesh_face_set_tag(&c->m, fs.a[i], t, 1);
}

void op_untag(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = need_faces(c, "untag");
    int t = pl_tag(c, opt_str(c, "name", ""), 0), i;
    if (t < 0) pl_fail(c, "unknown-tag", "no face has ever been tagged '%s'", opt_str(c, "name", ""));
    for (i = 0; i < fs.n; i++) mesh_face_set_tag(&c->m, fs.a[i], t, 0);
}

ivec pl_all_faces(pl_ctx *c) {
    ivec fs;
    int i;
    memset(&fs, 0, sizeof fs);
    for (i = 0; i < c->m.nf; i++) iv_push(&c->scratch, &fs, i);
    return fs;
}

/* Faces the shading operations act on: the selection read as faces (whole faces), or every face
 * when nothing is selected. */
static ivec shading_faces(pl_ctx *c, const char *what) {
    return sel_count(&c->m) > 0 ? need_faces(c, what) : pl_all_faces(c);
}

/* paint color, alpha: (spec/operations.md): the corners of the selected faces, or of the faces at the
 * selected vertices; with mirror editing, their mirror images too. */
static void paint_corner(mesh *m, int f, int k, const double *rgba) {
    int j;
    if (!(m->fflags[f] & FF_HAS_COLOR)) { /* first paint: the face's corners start white */
        for (j = 0; j < 4 * m->fn[f]; j++) m->ccol[4 * m->fc[f] + j] = 1;
        m->fflags[f] |= FF_HAS_COLOR;
    }
    for (j = 0; j < 4; j++) m->ccol[4 * (m->fc[f] + k) + j] = rgba[j];
}

/* Entry i of `each:`, a gray or a color, into rgba */
static void each_color(const value *each, int i, double *rgba) {
    const value *v = &each->u.l->items[i];
    int k;
    for (k = 0; k < 3; k++) rgba[k] = v->k == V_NUM ? v->u.n : v->u.l->items[k].u.n;
}

/* `each:` has one value for each of the n selected elements, or the step fails */
void check_each(pl_ctx *c, const char *op, const value *each, int n, const char *values, const char *elems) {
    if (each && each->u.l->n != n) pl_fail(c, "arguments", "%s: %d %s for %d selected %s", op, each->u.l->n, values, n, elems);
}

void op_paint(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    const value *col = opt(c, "color"), *each = opt(c, "each"), *near = opt(c, "near");
    double rgba[4];
    int i, k, *twin;
    if (!col == !each) pl_fail(c, "arguments", "give one color, or each: a color for every selected face or vertex");
    rgba[0] = rgba[1] = rgba[2] = 0;
    if (col)
        for (k = 0; k < 3; k++) rgba[k] = col->k == V_NUM ? col->u.n : col->u.l->items[k].u.n;
    rgba[3] = opt_num(c, "alpha", 1);
    for (i = 0; i < (each ? each->u.l->n : 1); i++) {
        if (each) each_color(each, i, rgba);
        for (k = 0; k < 4; k++)
            if (!(rgba[k] >= 0 && rgba[k] <= 1)) pl_fail(c, "arguments", "color and alpha are 0..1");
    }
    if (sel_count(m) > 0 && m->selkind != K_FACE && !near) { /* vertices: their corners, on every face */
        ivec vs = need_verts(c, "paint");
        int *of = PL_NEW(A, int, m->nv + 1); /* the selected vertex whose color a vertex gets, from 1 */
        check_each(c, "paint each", each, vs.n, "colors", "vertices");
        twin = mirror_twins(c);
        for (i = 0; i < vs.n; i++) of[vs.a[i]] = i + 1;
        for (i = 0; i < vs.n && twin; i++)
            if (twin[vs.a[i]] >= 0 && !of[twin[vs.a[i]]]) of[twin[vs.a[i]]] = i + 1;
        for (i = 0; i < m->nf; i++)
            for (k = 0; k < m->fn[i]; k++) {
                int v = of[mesh_fv(m, i, k)];
                if (!v) continue;
                if (each) each_color(each, v - 1, rgba);
                paint_corner(m, i, k, rgba);
            }
    } else { /* faces: all their corners (every face when nothing is selected) */
        ivec fs, item;
        int *of = PL_NEW(A, int, m->nf + 1); /* the entry of each: a face gets, from 1 */
        if (near && m->selkind != K_FACE) fs = pl_all_faces(c);
        else fs = shading_faces(c, "paint");
        if (near) {
            if (each && each->u.l->n != near->u.l->n)
                pl_fail(c, "arguments", "paint each: %d colors for %d points", each->u.l->n, near->u.l->n);
            fs = pl_near_each(c, "paint", K_FACE, &fs, near, &item);
        } else {
            check_each(c, "paint each", each, fs.n, "colors", "faces");
        }
        twin = mirror_twins(c);
        for (i = 0; i < fs.n; i++) of[fs.a[i]] = (near ? item.a[i] : i) + 1;
        for (i = 0; i < fs.n && twin; i++) {
            int h = pl_mirror_face(m, twin, fs.a[i]);
            if (h >= 0 && !of[h]) of[h] = of[fs.a[i]];
        }
        for (i = 0; i < m->nf; i++) {
            if (!of[i]) continue;
            if (each) each_color(each, of[i] - 1, rgba);
            for (k = 0; k < m->fn[i]; k++) paint_corner(m, i, k, rgba);
        }
    }
    mesh_touch(m);
}

void op_smooth(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = with_mirror_faces(c, shading_faces(c, "smooth"));
    const value *ang = opt(c, "angle");
    int weighted = opt_bool(c, "weighted", 0), i, e;
    uint8_t *in = PL_NEW(&c->scratch, uint8_t, m->nf + 1);
    for (i = 0; i < fs.n; i++) {
        in[fs.a[i]] = 1;
        m->fflags[fs.a[i]] |= FF_SMOOTH;
        if (weighted) m->fflags[fs.a[i]] |= FF_WEIGHTED;
        else m->fflags[fs.a[i]] &= ~(uint32_t)FF_WEIGHTED;
    }
    if (ang) {
        /* auto smooth: edges between two of these faces sharper than the angle become sharp, the
         * others between them stop being sharp */
        double lim = ang->u.n;
        mesh_adj(m);
        for (e = 0; e < m->ne; e++) {
            int f0, f1;
            double d, deg;
            if (mesh_edge_nfaces(m, e) != 2) continue;
            f0 = m->ef[m->ef_off[e]];
            f1 = m->ef[m->ef_off[e] + 1];
            if (!in[f0] || !in[f1]) continue;
            d = v3_dot(mesh_face_normal(m, f0), mesh_face_normal(m, f1));
            if (d > 1) d = 1;
            if (d < -1) d = -1;
            deg = dm_acosd(d);
            if (deg > lim) mesh_set_edge_flags(m, m->ev[2 * e], m->ev[2 * e + 1], EA_SHARP, 0);
            else mesh_set_edge_flags(m, m->ev[2 * e], m->ev[2 * e + 1], 0, EA_SHARP);
        }
    }
}

void op_flat(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = with_mirror_faces(c, shading_faces(c, "flat"));
    int i;
    for (i = 0; i < fs.n; i++) c->m.fflags[fs.a[i]] &= ~(uint32_t)(FF_SMOOTH | FF_WEIGHTED);
}

void set_fans(pl_ctx *c, const ivec *fs, const int *start, int on) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int *twin = mirror_twins(c), i, k;
    int *mirrored = PL_NEW(A, int, fs->n + 1), *from = PL_NEW(A, int, fs->n + 1);
    uint8_t *taken = PL_NEW(A, uint8_t, m->nf + 1);
    for (i = 0; i < fs->n; i++) taken[fs->a[i]] = 1;
    for (i = 0; i < fs->n; i++) { /* found before any face is turned: turning one drops the adjacency */
        mirrored[i] = twin ? pl_mirror_face(m, twin, fs->a[i]) : -1;
        if (mirrored[i] >= 0 && taken[mirrored[i]]) mirrored[i] = -1;
        if (mirrored[i] < 0) continue;
        taken[mirrored[i]] = 1;
        from[i] = twin[mesh_fv(m, fs->a[i], start ? start[i] : 0)];
    }
    for (i = 0; i < fs->n; i++)
        for (k = 0; k < 2; k++) {
            int f = k ? mirrored[i] : fs->a[i];
            if (f < 0) continue;
            if (on) mesh_start_face_at(m, A, f, k ? mesh_face_corner(m, f, from[i]) : start ? start[i] : 0);
            m->fflags[f] = on ? m->fflags[f] | FF_FAN : m->fflags[f] & ~(uint32_t)FF_FAN;
        }
}

static int at_point(v3 p, v3 q) { return dm_abs(p.x - q.x) <= 0.001 && dm_abs(p.y - q.y) <= 0.001 && dm_abs(p.z - q.z) <= 0.001; }

/* fan along: the faces of fs with opposite corners at two points of a line start at the first, or, with
 * several such lines, at the corner they share */
static void fan_along(pl_ctx *c, const ivec *fs, const value *lines) {
    mesh *m = &c->m;
    ivec out;
    int l, s, i, k, *start = PL_NEW(&c->scratch, int, m->nf + 1);
    int *set = PL_NEW(&c->scratch, int, m->nf + 1), *other = PL_NEW(&c->scratch, int, m->nf + 1);
    memset(&out, 0, sizeof out);
    for (i = 0; i < m->nf; i++) set[i] = other[i] = -1; /* where the face starts, and where it could as well */
    for (l = 0; l < lines->u.l->n; l++) {
        const vlist *line = lines->u.l->items[l].u.l;
        for (s = 0; s + 1 < line->n; s++) {
            v3 p = av_vec3(&line->items[s]), q = av_vec3(&line->items[s + 1]);
            int hit = 0;
            for (i = 0; i < fs->n; i++) {
                int f = fs->a[i], n = m->fn[f], kp = -1, kq = -1;
                for (k = n - 1; k >= 0; k--) {
                    if (at_point(m->co[mesh_fv(m, f, k)], p)) kp = k;
                    if (at_point(m->co[mesh_fv(m, f, k)], q)) kq = k;
                }
                if (kp < 0 || kq < 0 || kp == kq || (kp + 1) % n == kq || (kq + 1) % n == kp) continue;
                hit = 1;
                if (set[f] >= 0 && (set[f] == kp || set[f] == kq)) {
                    if (other[f] != kp && other[f] != kq) other[f] = -1;
                } else if (other[f] >= 0 && (other[f] == kp || other[f] == kq)) {
                    set[f] = other[f];
                    other[f] = -1;
                } else {
                    set[f] = kp;
                    other[f] = kq;
                }
            }
            if (!hit) pl_fail(c, "arguments", "fan: no selected face has opposite corners at [%g, %g, %g] and [%g, %g, %g]", p.x, p.y, p.z, q.x, q.y, q.z);
        }
    }
    for (i = 0; i < fs->n; i++)
        if (set[fs->a[i]] >= 0) {
            start[out.n] = set[fs->a[i]];
            iv_push(&c->scratch, &out, fs->a[i]);
        }
    set_fans(c, &out, start, 1);
}

/* fan on, from:, corner:, along: (spec/operations.md): the faces' triangulation, the fan from their
 * first corner */
void op_fan(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = need_faces(c, "fan");
    const value *from = opt(c, "from"), *corner = opt(c, "corner"), *along = opt(c, "along");
    int on = opt_bool(c, "on", 1), i, k, j, *start = NULL;
    if (!on && (from || corner || along))
        pl_fail(c, "arguments", "fan false: takes no from:, corner: or along: (the faces are triangulated by their shape again)");
    if ((from != NULL) + (corner != NULL) + (along != NULL) > 1) pl_fail(c, "arguments", "fan: takes one of from:, corner: and along:");
    if (along) {
        fan_along(c, &fs, along);
        return;
    }
    if (corner) {
        int each = corner->u.l->n > 1;
        if (each) check_each(c, "fan corner", corner, fs.n, "numbers", "faces");
        start = PL_NEW(&c->scratch, int, fs.n + 1);
        for (i = 0; i < fs.n; i++) {
            double w = corner->u.l->items[each ? i : 0].u.n;
            int n = m->fn[fs.a[i]];
            if (w != dm_floor(w) || !(dm_abs(w) <= 1e6)) pl_fail(c, "arguments", "fan corner: counts corners, in whole numbers");
            k = (int)w % n;
            start[i] = k < 0 ? k + n : k;
        }
    }
    if (from) {
        start = PL_NEW(&c->scratch, int, fs.n + 1);
        for (i = 0; i < fs.n; i++) {
            start[i] = -1;
            for (k = 0; k < m->fn[fs.a[i]] && start[i] < 0; k++) {
                for (j = 0; j < from->u.l->n && start[i] < 0; j++)
                    if (at_point(m->co[mesh_fv(m, fs.a[i], k)], av_vec3(&from->u.l->items[j]))) start[i] = k;
            }
            if (start[i] < 0) {
                plob_diag *d = pl_diag(c, PLOB_ERROR, "arguments", "fan: a selected face has no corner at a point of from:");
                pl_diag_elems(c, d, K_FACE, &fs.a[i], 1);
                longjmp(c->jb, 1);
            }
        }
    }
    set_fans(c, &fs, start, on);
}

/* markSharp, markSeam, crease: the selected edges, and with mirror editing their mirror edges (the
 * edges between the twins of their ends). */
static void mark_edges(pl_ctx *c, uint32_t flag, const char *what) {
    mesh *m = &c->m;
    ivec es = sel_edge_list(m, &c->scratch);
    int on = opt_bool(c, "on", 1), i, *twin;
    uint32_t set = on ? flag : 0, clear = on ? 0 : flag;
    if (es.n == 0) pl_fail(c, "selection", "%s needs selected edges (or faces, whose edges are used)", what);
    twin = mirror_twins(c);
    for (i = 0; i < es.n; i++) {
        int a0 = m->ev[2 * es.a[i]], b0 = m->ev[2 * es.a[i] + 1];
        mesh_set_edge_flags(m, a0, b0, set, clear);
        if (twin && twin[a0] >= 0 && twin[b0] >= 0 && mesh_edge(m, twin[a0], twin[b0]) >= 0)
            mesh_set_edge_flags(m, twin[a0], twin[b0], set, clear);
    }
}

void op_mark_sharp(pl_ctx *c, const value *a, const uint8_t *g) { mark_edges(c, EA_SHARP, "markSharp"); }
void op_mark_seam(pl_ctx *c, const value *a, const uint8_t *g) { mark_edges(c, EA_SEAM, "markSeam"); }
void op_crease(pl_ctx *c, const value *a, const uint8_t *g) { mark_edges(c, EA_CREASE, "crease"); }
