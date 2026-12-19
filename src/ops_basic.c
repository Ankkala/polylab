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

void op_marker(pl_ctx *c, const value *a, const uint8_t *g) {
    const value *at = opt(c, "at");
    const value *dir = opt(c, "dir");
    marker *mk;
    int i;
    const char *name = opt_str(c, "name", "");
    for (i = 0; i < c->nmarkers; i++)
        if (!strcmp(c->markers[i].name, name)) pl_fail(c, "redefined", "there is already a marker '%s'", name);
    PL_RESERVE(marker, c->markers, c->capmarkers, c->nmarkers + 1);
    mk = &c->markers[c->nmarkers++];
    mk->name = pl_strndup(&c->keep, name, strlen(name));
    mk->at = at->k == V_STR ? c->cursor : av_vec3(at);
    mk->dir = dir ? av_dir(dir) : V3(0, 0, 0);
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
void op_material_define(pl_ctx *c, const value *a, const uint8_t *g) {
    const char *name = opt_str(c, "name", "default");
    int mi = pl_material(c, name), k;
    matdef *md = &c->matdefs[mi];
    v3 col = opt_vec3(c, "color", V3(0.8, 0.8, 0.8)), em = opt_vec3(c, "emit", V3(0, 0, 0));
    double met = opt_num(c, "metallic", 0), rough = opt_num(c, "roughness", 0.8);
    const char *tex = opt_str(c, "texture", NULL);
    if (md->defined) pl_fail(c, "redefined", "material '%s' is already defined", name);
    for (k = 0; k < 3; k++)
        if (v3_comp(col, k) < 0 || v3_comp(col, k) > 1) pl_fail(c, "arguments", "color components are 0..1");
    if (met < 0 || met > 1 || rough < 0 || rough > 1) pl_fail(c, "arguments", "metallic and roughness are 0..1");
    md->defined = 1;
    md->color = col;
    md->metallic = met;
    md->roughness = rough;
    md->emit = em;
    md->texture = tex ? pl_strndup(&c->keep, tex, strlen(tex)) : NULL;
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

/* ------------------------------------------------------------------ UVs (meters) */

/* Project with tangent axes (u, v) chosen per face direction: the face's dominant axis picks the
 * plane, with u and v oriented so the texture reads upright and unmirrored from outside. */
static void box_axes(v3 n, v3 *u, v3 *v) {
    double ax = dm_abs(n.x), ay = dm_abs(n.y), az = dm_abs(n.z);
    if (az >= ax && az >= ay) {
        *u = V3(n.z >= 0 ? 1 : -1, 0, 0);
        *v = V3(0, 1, 0);
    } else if (ax > ay) { /* ties go to y: the dominant axis is z, then y, then x */
        *u = V3(0, n.x >= 0 ? 1 : -1, 0);
        *v = V3(0, 0, 1);
    } else {
        *u = V3(n.y >= 0 ? -1 : 1, 0, 0);
        *v = V3(0, 0, 1);
    }
}

static void set_uvs(pl_ctx *c, int f, v3 u, v3 v, double scale, double ou, double ov) {
    mesh *m = &c->m;
    int k;
    for (k = 0; k < m->fn[f]; k++) {
        v3 p = m->co[mesh_fv(m, f, k)];
        m->cuv[2 * (m->fc[f] + k)] = v3_dot(p, u) * scale + ou;
        m->cuv[2 * (m->fc[f] + k) + 1] = v3_dot(p, v) * scale + ov;
    }
    m->fflags[f] |= FF_HAS_UV;
}

/* `center: [u, v]`: move the faces' UVs so their bounding box is centered there. */
static void uv_center(pl_ctx *c, const ivec *fs) {
    mesh *m = &c->m;
    const value *cv = opt(c, "center");
    double lo[2] = {0, 0}, hi[2] = {0, 0}, du, dv;
    int i, k, first = 1;
    if (!cv) return;
    for (i = 0; i < fs->n; i++)
        for (k = 0; k < m->fn[fs->a[i]]; k++) {
            int ci = m->fc[fs->a[i]] + k, t;
            for (t = 0; t < 2; t++) {
                double x = m->cuv[2 * ci + t];
                if (first || x < lo[t]) lo[t] = x;
                if (first || x > hi[t]) hi[t] = x;
            }
            first = 0;
        }
    du = cv->u.l->items[0].u.n - (lo[0] + hi[0]) / 2;
    dv = cv->u.l->items[1].u.n - (lo[1] + hi[1]) / 2;
    for (i = 0; i < fs->n; i++)
        for (k = 0; k < m->fn[fs->a[i]]; k++) {
            int ci = m->fc[fs->a[i]] + k;
            m->cuv[2 * ci] += du;
            m->cuv[2 * ci + 1] += dv;
        }
}

void op_uv_box(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = need_faces(c, "uv.box");
    double s = opt_num(c, "scale", 1);
    const value *off = opt(c, "offset");
    const char *along = opt_str(c, "along", NULL);
    double ou = off ? off->u.l->items[0].u.n : 0, ov = off ? off->u.l->items[1].u.n : 0;
    int i, k;
    for (i = 0; i < fs.n; i++) {
        v3 u, v, n = mesh_face_normal(m, fs.a[i]);
        box_axes(n, &u, &v);
        if (along) {
            /* u along the requested world axis when it lies in the face's projection plane */
            double ax = dm_abs(n.x), ay = dm_abs(n.y), az = dm_abs(n.z);
            int dom = (az >= ax && az >= ay) ? 2 : (ay >= ax ? 1 : 0), want = -1;
            if (!strcmp(along, "long")) {
                int a0 = (dom + 1) % 3, a1 = (dom + 2) % 3;
                double lo0 = 0, hi0 = 0, lo1 = 0, hi1 = 0;
                for (k = 0; k < m->fn[fs.a[i]]; k++) {
                    v3 p = m->co[mesh_fv(m, fs.a[i], k)];
                    double p0 = v3_comp(p, a0), p1 = v3_comp(p, a1);
                    if (!k || p0 < lo0) lo0 = p0;
                    if (!k || p0 > hi0) hi0 = p0;
                    if (!k || p1 < lo1) lo1 = p1;
                    if (!k || p1 > hi1) hi1 = p1;
                }
                want = (hi1 - lo1) > (hi0 - lo0) ? a1 : a0;
                if ((hi1 - lo1) == (hi0 - lo0)) want = -1;
            } else want = along[0] - 'x';
            if (want >= 0 && want != dom) {
                v3 nd = V3(0, 0, 0);
                v3_setcomp(&nd, dom, v3_comp(n, dom) >= 0 ? 1 : -1);
                u = V3(0, 0, 0);
                v3_setcomp(&u, want, 1);
                v = v3_cross(nd, u);
            }
        }
        set_uvs(c, fs.a[i], u, v, s, ou, ov);
    }
    uv_center(c, &fs);
}

void op_uv_planar(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = need_faces(c, "uv.planar");
    double s = opt_num(c, "scale", 1);
    const value *off = opt(c, "offset");
    const value *nv = opt(c, "normal");
    double ou = off ? off->u.l->items[0].u.n : 0, ov = off ? off->u.l->items[1].u.n : 0;
    v3 n, u, v;
    int i;
    if (nv) n = av_dir(nv);
    else {
        double x = 0, y = 0, z = 0;
        for (i = 0; i < fs.n; i++) {
            v3 w = mesh_face_newell(&c->m, fs.a[i]);
            x += w.x;
            y += w.y;
            z += w.z;
        }
        n = v3_norm(V3(x, y, z));
        if (v3_len2(n) == 0) n = V3(0, 0, 1);
    }
    /* u: horizontal in the plane (world up projected out), v = n x u; or u along a world axis */
    if (opt(c, "along")) {
        v3 ax = av_dir(opt(c, "along"));
        u = v3_norm(v3_sub(ax, v3_scale(n, v3_dot(ax, n))));
        if (v3_len2(u) == 0) pl_fail(c, "arguments", "uv.planar: 'along' is perpendicular to the projection plane");
        v = v3_cross(n, u);
    } else {
        v3 up = dm_abs(n.z) > 0.999 ? V3(0, 1, 0) : V3(0, 0, 1);
        v = v3_norm(v3_sub(up, v3_scale(n, v3_dot(up, n))));
        u = v3_cross(v, n);
    }
    for (i = 0; i < fs.n; i++) set_uvs(c, fs.a[i], u, v, s, ou, ov);
    uv_center(c, &fs);
}

void op_uv_cylinder(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = need_faces(c, "uv.cylinder");
    int axis = opt(c, "axis") ? av_axis(opt(c, "axis")) : 2, i, k;
    v3 ctr = opt_vec3(c, "center", V3(0, 0, 0));
    double radius = opt_num(c, "radius", 0);
    if (!opt(c, "center")) {
        ivec vs = sel_vert_list(m, &c->scratch);
        ctr = sel_pivot_point(c, "median", vs.a, vs.n);
    }
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i];
        double prev = 0;
        v3 fc = v3_sub(mesh_face_center(m, f), ctr);
        double ref;
        /* angle of the face center decides the branch; corners unwrap continuously around it */
        if (axis == 2) ref = dm_atan2d(fc.y, fc.x);
        else if (axis == 0) ref = dm_atan2d(fc.z, fc.y);
        else ref = dm_atan2d(fc.x, fc.z);
        for (k = 0; k < m->fn[f]; k++) {
            v3 p = v3_sub(m->co[mesh_fv(m, f, k)], ctr);
            double ang, h, r;
            if (axis == 2) { ang = dm_atan2d(p.y, p.x); h = p.z; r = dm_hypot(p.x, p.y); }
            else if (axis == 0) { ang = dm_atan2d(p.z, p.y); h = p.x; r = dm_hypot(p.y, p.z); }
            else { ang = dm_atan2d(p.x, p.z); h = p.y; r = dm_hypot(p.z, p.x); }
            if (ang - ref > 180) ang -= 360;
            if (ang - ref < -180) ang += 360;
            if (radius > 0) r = radius;
            (void)prev;
            m->cuv[2 * (m->fc[f] + k)] = ang / 360 * (2 * 3.141592653589793 * r);
            m->cuv[2 * (m->fc[f] + k) + 1] = h;
        }
        m->fflags[f] |= FF_HAS_UV;
    }
}

static ivec uv_faces(pl_ctx *c, const char *what) {
    ivec fs = need_faces(c, what);
    int i;
    for (i = 0; i < fs.n; i++)
        if (!(c->m.fflags[fs.a[i]] & FF_HAS_UV)) pl_fail(c, "uv-missing", "%s: a selected face has no UVs yet (project first)", what);
    return fs;
}

void op_uv_move(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = uv_faces(c, "uv.move");
    const value *off = opt(c, "offset");
    double du = off->u.l->items[0].u.n, dv = off->u.l->items[1].u.n;
    int i, k;
    for (i = 0; i < fs.n; i++)
        for (k = 0; k < c->m.fn[fs.a[i]]; k++) {
            int ci = c->m.fc[fs.a[i]] + k;
            c->m.cuv[2 * ci] += du;
            c->m.cuv[2 * ci + 1] += dv;
        }
}

void op_uv_scale(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = uv_faces(c, "uv.scale");
    v3 s = opt_num_or_vec(c, "factor", V3(1, 1, 1));
    int i, k;
    for (i = 0; i < fs.n; i++)
        for (k = 0; k < c->m.fn[fs.a[i]]; k++) {
            int ci = c->m.fc[fs.a[i]] + k;
            c->m.cuv[2 * ci] *= s.x;
            c->m.cuv[2 * ci + 1] *= s.y;
        }
}

void op_uv_rotate(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = uv_faces(c, "uv.rotate");
    double s, co;
    int i, k;
    dm_sincosd(opt_num(c, "degrees", 0), &s, &co);
    for (i = 0; i < fs.n; i++)
        for (k = 0; k < c->m.fn[fs.a[i]]; k++) {
            int ci = c->m.fc[fs.a[i]] + k;
            double u = c->m.cuv[2 * ci], v = c->m.cuv[2 * ci + 1];
            c->m.cuv[2 * ci] = u * co - v * s;
            c->m.cuv[2 * ci + 1] = u * s + v * co;
        }
}
