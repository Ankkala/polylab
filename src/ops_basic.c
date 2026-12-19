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
 * `at`; tag its faces. */
void place_new(pl_ctx *c, int v0, int f0, int w0) {
    mesh *m = &c->m;
    const value *rot = opt(c, "rotate");
    v3 at = opt_vec3(c, "at", V3(0, 0, 0));
    const char *tag = opt_str(c, "tag", NULL);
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

void op_marker(pl_ctx *c, const value *a, const uint8_t *g) {
    const value *at = opt(c, "at");
    const value *dir = opt(c, "dir");
    marker *mk;
    int i;
    const char *name = opt_str(c, "name", "");
    for (i = 0; i < c->nmarkers; i++)
        if (c->markers[i].obj == c->curobj && !strcmp(c->markers[i].name, name))
            pl_fail(c, "redefined", "object '%s' already has a marker '%s'", c->objs[c->curobj].name, name);
    PL_RESERVE(marker, c->markers, c->capmarkers, c->nmarkers + 1);
    mk = &c->markers[c->nmarkers++];
    mk->name = pl_strndup(&c->keep, name, strlen(name));
    mk->at = at->k == V_STR ? c->cursor : av_vec3(at);
    mk->dir = dir ? av_dir(dir) : V3(0, 0, 0);
    mk->obj = c->curobj;
}

void op_cursor_to(pl_ctx *c, const value *a, const uint8_t *g) {
    c->cursor = opt_vec3(c, "point", V3(0, 0, 0));
}

void op_cursor_to_selected(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec vs = need_verts(c, "cursorToSelected");
    c->cursor = sel_pivot_point(c, opt_str(c, "pivot", "median"), vs.a, vs.n);
}

/* ------------------------------------------------------------------ attributes */

void op_material(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = need_faces(c, "material");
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

/* Faces the shading operations act on: the selection read as faces (whole faces), or every face
 * when nothing is selected. */
static ivec shading_faces(pl_ctx *c, const char *what) {
    mesh *m = &c->m;
    ivec fs;
    int i;
    if (sel_count(m) > 0) return need_faces(c, what);
    memset(&fs, 0, sizeof fs);
    for (i = 0; i < m->nf; i++) iv_push(&c->scratch, &fs, i);
    return fs;
}

void op_smooth(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = shading_faces(c, "smooth");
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
    ivec fs = shading_faces(c, "flat");
    int i;
    for (i = 0; i < fs.n; i++) c->m.fflags[fs.a[i]] &= ~(uint32_t)(FF_SMOOTH | FF_WEIGHTED);
}

static void mark_edges(pl_ctx *c, uint32_t flag, const char *what) {
    mesh *m = &c->m;
    ivec es = sel_edge_list(m, &c->scratch);
    int on = opt_bool(c, "on", 1), i;
    if (es.n == 0) pl_fail(c, "selection", "%s needs selected edges (or faces, whose edges are used)", what);
    for (i = 0; i < es.n; i++) {
        int e = es.a[i];
        mesh_set_edge_flags(m, m->ev[2 * e], m->ev[2 * e + 1], on ? flag : 0, on ? 0 : flag);
    }
}

void op_mark_sharp(pl_ctx *c, const value *a, const uint8_t *g) { mark_edges(c, EA_SHARP, "markSharp"); }
void op_mark_seam(pl_ctx *c, const value *a, const uint8_t *g) { mark_edges(c, EA_SEAM, "markSeam"); }
void op_crease(pl_ctx *c, const value *a, const uint8_t *g) { mark_edges(c, EA_CREASE, "crease"); }
