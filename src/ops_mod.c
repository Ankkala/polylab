/* Modifiers (applied at once) and the remaining edit operations: mirror, symmetrize, array, solidify,
 * twist, taper, bend, spin, circularize, bridge, dissolve. */
#include "ops.h"
#include "topo.h"

#include <stdio.h>

/* Faces of the parts (islands) the selection touches, or every face when nothing is selected. */
static ivec part_faces(pl_ctx *c, int whole_if_empty) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec out;
    int i;
    memset(&out, 0, sizeof out);
    if (sel_count(m) == 0) {
        if (whole_if_empty)
            for (i = 0; i < m->nf; i++) iv_push(A, &out, i);
        return out;
    }
    {
        int *isl, n = vert_islands(c, &isl);
        ivec vs = sel_vert_list(m, A);
        uint8_t *on = PL_NEW(A, uint8_t, n + 1);
        for (i = 0; i < vs.n; i++) on[isl[vs.a[i]]] = 1;
        for (i = 0; i < m->nf; i++)
            if (on[isl[mesh_fv(m, i, 0)]]) iv_push(A, &out, i);
    }
    return out;
}

/* Copy faces with a vertex mapping; reversed winding when `flip`. Returns the first new face. */
static int copy_faces(mesh *m, pl_arena *A, const int *faces, int n, const int *vmap, int flip) {
    int f0 = m->nf, i, k;
    for (i = 0; i < n; i++) {
        int f = faces[i], fn = m->fn[f], nf;
        int *vs = PL_NEW(A, int, fn);
        for (k = 0; k < fn; k++) vs[k] = vmap[mesh_fv(m, f, flip ? (fn - k) % fn : k)];
        nf = mesh_add_face(m, vs, fn, f);
        {
            cattrs s = mesh_save_cattrs(m, A, f);
            int *src = PL_NEW(A, int, fn);
            for (k = 0; k < fn; k++) src[k] = flip ? (fn - k) % fn : k;
            mesh_put_cattrs(m, nf, &s, src);
        }
    }
    return f0;
}

static void copy_edge_flags(mesh *m, pl_arena *A, const int *vmap, int nvmap) {
    int n = m->nea, i;
    edge_attr *old = PL_NEW(A, edge_attr, n + 1);
    if (n > 0) memcpy(old, m->ea, sizeof(edge_attr) * (size_t)n);
    for (i = 0; i < n; i++) {
        if (old[i].a >= nvmap || old[i].b >= nvmap) continue;
        if (vmap[old[i].a] < 0 || vmap[old[i].b] < 0) continue;
        if (vmap[old[i].a] == old[i].a && vmap[old[i].b] == old[i].b) continue;
        mesh_set_edge_flags(m, vmap[old[i].a], vmap[old[i].b], old[i].flags, 0);
    }
}

/* ------------------------------------------------------------------ mirror */

void op_mirror(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int axis = opt(c, "axis") ? av_axis(opt(c, "axis")) : 0, i, k;
    double at = opt_num(c, "at", c->sym_axis == axis ? c->sym_at : 0), merge = opt_num(c, "merge", 0.001); /* the mirror editing plane's, on its axis */
    int sel = opt_bool(c, "selected", 0);
    ivec fs = part_faces(c, 1);
    int nv0 = m->nv, nw0 = m->nw, f0;
    int *vmap = PL_NEW(A, int, nv0 + 1);
    uint8_t *used = PL_NEW(A, uint8_t, nv0 + 1);
    if (!sel) {
        fs.n = 0;
        for (i = 0; i < m->nf; i++) iv_push(A, &fs, i);
    }
    if (merge < 0) pl_fail(c, "arguments", "merge can't be negative");
    for (i = 0; i < fs.n; i++)
        for (k = 0; k < m->fn[fs.a[i]]; k++) used[mesh_fv(m, fs.a[i], k)] = 1;
    if (!sel)
        for (i = 0; i < nw0; i++) used[m->wire[2 * i]] = used[m->wire[2 * i + 1]] = 1;
    if (fs.n == 0 && !sel && nw0 == 0) pl_fail(c, "topology", "mirror: there is nothing to mirror");
    for (i = 0; i < nv0; i++) {
        double x;
        vmap[i] = -1;
        if (!used[i]) continue;
        x = v3_comp(m->co[i], axis);
        if (dm_abs(x - at) <= merge) {
            v3_setcomp(&m->co[i], axis, at); /* on the plane: shared, snapped exactly onto it */
            vmap[i] = i;
        } else {
            v3 p = m->co[i];
            v3_setcomp(&p, axis, at + (at - x));
            vmap[i] = mesh_add_vert(m, p);
        }
    }
    f0 = copy_faces(m, A, fs.a, fs.n, vmap, 1);
    if (!sel)
        for (i = 0; i < nw0; i++) {
            int wa = vmap[m->wire[2 * i]], wb = vmap[m->wire[2 * i + 1]];
            if (wa != m->wire[2 * i] || wb != m->wire[2 * i + 1]) mesh_add_wire(m, wa, wb);
        }
    copy_edge_flags(m, A, vmap, nv0);
    mesh_clean_wires(m, A);
    sel_clear(m, K_FACE);
    for (i = 0; i < fs.n; i++) m->fsel[fs.a[i]] = 1;
    for (i = f0; i < m->nf; i++) m->fsel[i] = 1;
}

/* ------------------------------------------------------------------ symmetrize */

static double sym_side(const mesh *m, int v, int axis, double at, int neg) { /* > 0 on the side that stays */
    double x = v3_comp(m->co[v], axis) - at;
    return neg ? -x : x;
}

static v3 mirrored(v3 p, int axis, double at) {
    v3_setcomp(&p, axis, at + (at - v3_comp(p, axis)));
    return p;
}

void op_symmetrize(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    const char *side = opt_str(c, "side", "-x");
    int neg = side[0] == '-', axis = side[1] - 'x', nv0, nf0, i, k, any = 0;
    double at = opt_num(c, "at", c->sym_axis == axis ? c->sym_at : 0), merge = opt_num(c, "merge", 0.001), *d;
    ivec fs = part_faces(c, 1), keep;
    int *twin, *vmap, *fmap;
    uint8_t *used, *drop, *in, *cut, *whole, *dead;
    v3 o = V3(0, 0, 0), n = V3(0, 0, 0);
    if (merge < 0) pl_fail(c, "arguments", "merge can't be negative");
    if (!opt_bool(c, "selected", 0)) {
        fs.n = 0;
        for (i = 0; i < m->nf; i++) iv_push(A, &fs, i);
    }
    nv0 = m->nv;
    used = PL_NEW(A, uint8_t, nv0 + 1);
    for (i = 0; i < fs.n; i++)
        for (k = 0; k < m->fn[fs.a[i]]; k++) used[mesh_fv(m, fs.a[i], k)] = 1;
    for (i = 0; i < nv0; i++)
        if (used[i] && dm_abs(v3_comp(m->co[i], axis) - at) <= dm_max(merge, 1e-9)) v3_setcomp(&m->co[i], axis, at);
    /* the faces across the plane that are their own mirror images: they stay, exactly symmetric */
    twin = PL_NEW(A, int, nv0 + 1);
    vmap = PL_NEW(A, int, nv0 + 1);
    for (i = 0; i < nv0; i++) vmap[i] = -1;
    mesh_adj(m);
    pl_mirror_twins(c, axis, at, twin);
    in = PL_NEW(A, uint8_t, m->nf + 1);
    whole = PL_NEW(A, uint8_t, 2 * m->nf + 1);
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i], here = 0, there = 0;
        for (k = 0; k < m->fn[f]; k++) {
            double s = sym_side(m, mesh_fv(m, f, k), axis, at, neg);
            if (s > 0) here = 1;
            if (s < 0) there = 1;
        }
        whole[f] = here && there && pl_mirror_face(m, twin, f) == f;
        in[f] = !whole[f];
    }
    for (i = 0; i < fs.n; i++)
        for (k = 0; k < m->fn[fs.a[i]] && whole[fs.a[i]]; k++) {
            int v = mesh_fv(m, fs.a[i], k);
            if (sym_side(m, v, axis, at, neg) <= 0) continue;
            vmap[v] = twin[v];
            m->co[twin[v]] = mirrored(m->co[v], axis, at);
        }
    /* the rest is cut at the plane, and its other side goes */
    v3_setcomp(&o, axis, at);
    v3_setcomp(&n, axis, 1);
    cut = pl_cut_by_plane(c, in, o, n, axis, "symmetrize", &d);
    nf0 = m->nf;
    dead = PL_NEW(A, uint8_t, nf0 + 1);
    for (i = 0; i < nf0; i++) {
        if (cut[i])
            for (k = 0; k < m->fn[i]; k++) dead[i] |= sym_side(m, mesh_fv(m, i, k), axis, at, neg) < 0;
        any |= !dead[i] && (cut[i] || whole[i]);
    }
    if (!any) pl_fail(c, "topology", "symmetrize: there is nothing on the %s side to mirror", side);
    fmap = PL_NEW(A, int, nf0 + 1);
    mesh_delete(m, A, NULL, dead, NULL, NULL, fmap);
    memset(&keep, 0, sizeof keep);
    fs.n = 0;
    for (i = 0; i < nf0; i++) {
        int here = 0;
        if (dead[i] || !(cut[i] || whole[i])) continue;
        iv_push(A, &fs, fmap[i]);
        for (k = 0; k < m->fn[fmap[i]]; k++) here |= sym_side(m, mesh_fv(m, fmap[i], k), axis, at, neg) > 0;
        if (cut[i] && here) iv_push(A, &keep, fmap[i]);
    }
    /* and is made anew from this side */
    {
        int nv1 = m->nv, nea = m->nea, *vm = PL_NEW(A, int, nv1 + 1), f0;
        uint8_t *kv = PL_NEW(A, uint8_t, nv1 + 1);
        edge_attr *ea = PL_NEW(A, edge_attr, nea + 1);
        for (i = 0; i < nv1; i++) vm[i] = i < nv0 ? vmap[i] : -1;
        for (i = 0; i < keep.n; i++)
            for (k = 0; k < m->fn[keep.a[i]]; k++) kv[mesh_fv(m, keep.a[i], k)] = 1;
        for (i = 0; i < nv1; i++)
            if (kv[i] && vm[i] < 0)
                vm[i] = sym_side(m, i, axis, at, neg) == 0 ? i : mesh_add_vert(m, mirrored(m->co[i], axis, at));
        if (nea > 0) memcpy(ea, m->ea, sizeof(edge_attr) * (size_t)nea);
        for (i = 0; i < nea; i++) {
            double sa, sb;
            if (ea[i].a >= nv0 || ea[i].b >= nv0 || !used[ea[i].a] || !used[ea[i].b]) continue;
            sa = sym_side(m, ea[i].a, axis, at, neg);
            sb = sym_side(m, ea[i].b, axis, at, neg);
            if (sa <= 0 && sb <= 0 && (sa < 0 || sb < 0)) mesh_set_edge_flags(m, ea[i].a, ea[i].b, 0, ea[i].flags);
        }
        f0 = copy_faces(m, A, keep.a, keep.n, vm, 1);
        copy_edge_flags(m, A, vm, nv1);
        for (i = f0; i < m->nf; i++) iv_push(A, &fs, i);
        sel_faces(m, A, fs.a, fs.n);
        drop = PL_NEW(A, uint8_t, m->nv + 1);
        for (i = 0; i < m->nv; i++) drop[i] = i < nv0 ? used[i] : 1;
        mesh_drop_unused_in(m, A, drop);
    }
}

/* ------------------------------------------------------------------ array */

static int is_vec3(const value *v) {
    int i;
    if (v->k != V_LIST || v->u.l->n != 3) return 0;
    for (i = 0; i < 3; i++)
        if (v->u.l->items[i].k != V_NUM) return 0;
    return 1;
}

static const value *rec_field(const value *r, const char *name) {
    int i;
    for (i = 0; i < r->u.r->n; i++)
        if (!strcmp(r->u.r->keys[i], name)) return &r->u.r->vals[i];
    return NULL;
}

/* Merge vertices of `vs` (ascending) closer than d, earlier index wins. */
static void weld_list(pl_ctx *c, const int *vs, int n, double d) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int *target = PL_NEW(A, int, m->nv + 1), i, j, any = 0;
    double d2 = d * d;
    for (i = 0; i < m->nv; i++) target[i] = i;
    for (i = 0; i < n; i++) {
        if (target[vs[i]] != vs[i]) continue;
        for (j = i + 1; j < n; j++)
            if (target[vs[j]] == vs[j] && v3_len2(v3_sub(m->co[vs[j]], m->co[vs[i]])) <= d2) {
                target[vs[j]] = vs[i];
                any = 1;
            }
    }
    if (any) mesh_remap_verts(m, A, target);
}

void op_array(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec fs = need_faces(c, "array"), srcv, all;
    int count = opt_int(c, "count", 2), i, k, cp;
    v3 off = opt_vec3(c, "offset", V3(0, 0, 0)), s = opt_num_or_vec(c, "scale", V3(1, 1, 1)), pivot = V3(0, 0, 0);
    const value *rot = opt(c, "rotate");
    m3 R = m3_identity();
    int *vmap;
    if (count < 1 || count > 1000) pl_fail(c, "arguments", "count must be 1..1000");
    if (opt(c, "merge") && opt_num(c, "merge", 0) < 0) pl_fail(c, "arguments", "merge can't be negative");
    if (rot) {
        const value *ax = rec_field(rot, "axis"), *deg = rec_field(rot, "degrees"), *pv = rec_field(rot, "pivot");
        v3 axis;
        for (i = 0; i < rot->u.r->n; i++)
            if (strcmp(rot->u.r->keys[i], "axis") && strcmp(rot->u.r->keys[i], "degrees") && strcmp(rot->u.r->keys[i], "pivot"))
                pl_fail(c, "arguments", "array's rotate record has axis, degrees and pivot, not '%s'", rot->u.r->keys[i]);
        if (!deg || deg->k != V_NUM) pl_fail(c, "arguments", "array's rotate needs degrees: a number");
        if (ax && ax->k == V_STR) {
            if (!pl_parse_dir(ax->u.s, &axis)) pl_fail(c, "arguments", "array's rotate axis '%s' is not a direction", ax->u.s);
        } else if (ax && is_vec3(ax)) {
            axis = v3_norm(av_vec3(ax));
            if (v3_len2(axis) == 0) pl_fail(c, "arguments", "array's rotate axis can't be a zero vector");
        } else if (!ax) axis = V3(0, 0, 1);
        else pl_fail(c, "arguments", "array's rotate axis is a direction like 'z' or a vector [x, y, z]");
        if (pv) {
            if (!is_vec3(pv)) pl_fail(c, "arguments", "array's rotate pivot is a point [x, y, z]");
            pivot = av_vec3(pv);
        }
        R = m3_axis_angle(axis, deg->u.n);
    }
    memset(&srcv, 0, sizeof srcv);
    memset(&all, 0, sizeof all);
    {
        uint8_t *on = PL_NEW(A, uint8_t, m->nv + 1);
        for (i = 0; i < fs.n; i++)
            for (k = 0; k < m->fn[fs.a[i]]; k++) on[mesh_fv(m, fs.a[i], k)] = 1;
        for (i = 0; i < m->nv; i++)
            if (on[i]) iv_push(A, &srcv, i);
    }
    vmap = PL_NEW(A, int, m->nv + 1);
    for (i = 0; i < m->nv; i++) vmap[i] = -1;
    {
        int nv0 = m->nv;
        int *prev = PL_NEW(A, int, nv0 + 1);
        for (i = 0; i < srcv.n; i++) {
            prev[srcv.a[i]] = srcv.a[i];
            iv_push(A, &all, srcv.a[i]);
        }
        for (cp = 1; cp < count; cp++) {
            int fstart = m->nf;
            for (i = 0; i < srcv.n; i++) {
                int v = srcv.a[i];
                v3 p = v3_sub(m->co[prev[v]], pivot);
                p = v3_add(v3_add(m3_apply(R, v3_mul(p, s)), pivot), off);
                vmap[v] = mesh_add_vert(m, p);
                prev[v] = vmap[v];
                iv_push(A, &all, vmap[v]);
            }
            /* copy k is mirrored when the scale is, an odd number of times */
            copy_faces(m, A, fs.a, fs.n, vmap, s.x * s.y * s.z < 0 && cp % 2 == 1);
            copy_edge_flags(m, A, vmap, nv0);
            (void)fstart;
        }
    }
    {
        /* select the source and every copy */
        int nf_src = fs.n, total = m->nf;
        uint8_t *fl = PL_NEW(A, uint8_t, total + 1);
        for (i = 0; i < nf_src; i++) fl[fs.a[i]] = 1;
        for (i = total - (count - 1) * nf_src; i < total; i++) fl[i] = 1;
        sel_clear(m, K_FACE);
        for (i = 0; i < total; i++) m->fsel[i] = fl[i];
    }
    if (opt(c, "merge")) {
        pl_sort_ints_asc(A, all.a, all.n);
        weld_list(c, all.a, all.n, opt_num(c, "merge", 0.0001));
    }
}

/* ------------------------------------------------------------------ solidify */

void op_solidify(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    double t = opt_num(c, "thickness", 0), o = opt_num(c, "offset", -1);
    ivec fs;
    v3 *dirs;
    uint8_t *in, *on;
    bedge *bd;
    int nb, i, k, *inner, nv0 = m->nv, f0;
    if (sel_count(m) == 0) {
        memset(&fs, 0, sizeof fs);
        for (i = 0; i < m->nf; i++) iv_push(A, &fs, i);
    } else fs = need_faces(c, "solidify");
    if (o < -1 || o > 1) pl_fail(c, "arguments", "offset must be within -1..1");
    dirs = PL_NEW(A, v3, m->nv + 1);
    even_normals(m, A, fs.a, fs.n, dirs);
    in = PL_NEW(A, uint8_t, m->nf + 1);
    on = PL_NEW(A, uint8_t, m->nv + 1);
    for (i = 0; i < fs.n; i++) {
        in[fs.a[i]] = 1;
        for (k = 0; k < m->fn[fs.a[i]]; k++) on[mesh_fv(m, fs.a[i], k)] = 1;
    }
    nb = region_boundary(m, A, in, fs.a, fs.n, &bd);
    inner = PL_NEW(A, int, nv0 + 1);
    for (i = 0; i < nv0; i++) {
        inner[i] = -1;
        if (!on[i]) continue;
        inner[i] = mesh_add_vert(m, v3_sub(m->co[i], v3_scale(dirs[i], t * (1 - o) / 2)));
    }
    for (i = 0; i < nv0; i++)
        if (on[i]) m->co[i] = v3_add(m->co[i], v3_scale(dirs[i], t * (1 + o) / 2));
    f0 = copy_faces(m, A, fs.a, fs.n, inner, 1);
    {
        ivec innerf, rim;
        memset(&innerf, 0, sizeof innerf);
        memset(&rim, 0, sizeof rim);
        for (i = f0; i < m->nf; i++) iv_push(A, &innerf, i);
        for (i = 0; i < nb; i++) {
            int q[4];
            q[0] = bd[i].b;
            q[1] = bd[i].a;
            q[2] = inner[bd[i].a];
            q[3] = inner[bd[i].b];
            iv_push(A, &rim, mesh_add_face(m, q, 4, bd[i].f));
        }
        pl_set_group(c, "outer", K_FACE, fs.a, fs.n);
        pl_set_group(c, "inner", K_FACE, innerf.a, innerf.n);
        pl_set_group(c, "rim", K_FACE, rim.a, rim.n);
    }
    copy_edge_flags(m, A, inner, nv0);
    sel_clear(m, K_FACE);
    for (i = 0; i < fs.n; i++) m->fsel[fs.a[i]] = 1;
    for (i = f0; i < m->nf; i++) m->fsel[i] = 1;
}

/* ------------------------------------------------------------------ deformers */

typedef struct deform {
    ivec vs;
    int axis;
    double from, to;
    v3 pivot;
} deform;

static deform deform_setup(pl_ctx *c, const char *what) {
    mesh *m = &c->m;
    deform d;
    int i;
    memset(&d, 0, sizeof d);
    d.vs = sel_vert_list(m, &c->scratch);
    if (d.vs.n == 0)
        for (i = 0; i < m->nv; i++) iv_push(&c->scratch, &d.vs, i);
    if (d.vs.n == 0) pl_fail(c, "topology", "%s: there is nothing to deform", what);
    d.axis = opt(c, "axis") ? av_axis(opt(c, "axis")) : 2;
    d.from = d.to = v3_comp(m->co[d.vs.a[0]], d.axis);
    for (i = 1; i < d.vs.n; i++) {
        double x = v3_comp(m->co[d.vs.a[i]], d.axis);
        if (x < d.from) d.from = x;
        if (x > d.to) d.to = x;
    }
    d.from = opt_num(c, "from", d.from);
    d.to = opt_num(c, "to", d.to);
    if (!(d.to > d.from)) pl_fail(c, "arguments", "%s: 'to' must be greater than 'from'", what);
    /* default pivot: the center of the affected vertices' bounding box */
    {
        v3 lo = m->co[d.vs.a[0]], hi = lo;
        for (i = 1; i < d.vs.n; i++) {
            v3 p = m->co[d.vs.a[i]];
            if (p.x < lo.x) lo.x = p.x;
            if (p.y < lo.y) lo.y = p.y;
            if (p.z < lo.z) lo.z = p.z;
            if (p.x > hi.x) hi.x = p.x;
            if (p.y > hi.y) hi.y = p.y;
            if (p.z > hi.z) hi.z = p.z;
        }
        d.pivot = opt_vec3(c, "pivot", v3_mid(lo, hi));
    }
    return d;
}

static double clamp01(double t) { return t < 0 ? 0 : t > 1 ? 1 : t; }

void op_twist(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    deform d = deform_setup(c, "twist");
    double deg = opt_num(c, "degrees", 0);
    v3 ax = V3(0, 0, 0);
    int i;
    v3_setcomp(&ax, d.axis, 1);
    for (i = 0; i < d.vs.n; i++) {
        v3 *p = &m->co[d.vs.a[i]];
        double t = clamp01((v3_comp(*p, d.axis) - d.from) / (d.to - d.from));
        m3 r = m3_axis_angle(ax, deg * t);
        *p = v3_add(d.pivot, m3_apply(r, v3_sub(*p, d.pivot)));
    }
}

void op_taper(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    deform d = deform_setup(c, "taper");
    double f = opt_num(c, "factor", 1);
    int i, k;
    for (i = 0; i < d.vs.n; i++) {
        v3 *p = &m->co[d.vs.a[i]];
        double t = clamp01((v3_comp(*p, d.axis) - d.from) / (d.to - d.from)), s = 1 + (f - 1) * t;
        for (k = 0; k < 3; k++)
            if (k != d.axis) v3_setcomp(p, k, v3_comp(d.pivot, k) + (v3_comp(*p, k) - v3_comp(d.pivot, k)) * s);
    }
}

/* Bend the part between from and to into an arc of `degrees` toward `toward` (perpendicular to
 * the axis); beyond `to` it continues straight along the arc's end tangent. */
void op_bend(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    deform d = deform_setup(c, "bend");
    double deg = opt_num(c, "degrees", 0), L = d.to - d.from, R;
    v3 u = V3(0, 0, 0), w = av_dir(opt(c, "toward"));
    int i;
    v3_setcomp(&u, d.axis, 1);
    w = v3_norm(v3_sub(w, v3_scale(u, v3_dot(w, u))));
    if (v3_len2(w) == 0) pl_fail(c, "arguments", "bend: 'toward' must not be along the axis");
    if (deg == 0) return;
    R = L / (deg * (3.141592653589793 / 180));
    for (i = 0; i < d.vs.n; i++) {
        v3 *p = &m->co[d.vs.a[i]];
        v3 rel = v3_sub(*p, d.pivot);
        double h = v3_comp(*p, d.axis), dd = v3_dot(rel, w), hc = h < d.from ? d.from : h > d.to ? d.to : h;
        double phi = deg * (hc - d.from) / L, s, co, nu, nw;
        v3 base;
        if (h < d.from) continue;
        dm_sincosd(phi, &s, &co);
        nu = d.from + (R - dd) * s + (h - hc) * co;
        nw = R - (R - dd) * co + (h - hc) * s;
        base = v3_sub(rel, v3_add(v3_scale(u, v3_dot(rel, u)), v3_scale(w, dd)));
        *p = v3_add(d.pivot, v3_add(base, v3_add(v3_scale(u, nu - v3_comp(d.pivot, d.axis)), v3_scale(w, nw))));
    }
}

/* ------------------------------------------------------------------ spin */

void op_spin(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec es = sel_edge_list(m, A), made;
    v3 axis = av_dir(opt(c, "axis"));
    double deg = opt_num(c, "degrees", 360);
    int steps = opt_int(c, "steps", 12), full = dm_abs(deg) >= 360, i, k, nch, s;
    const value *cv = opt(c, "center");
    v3 ctr = cv ? (cv->k == V_STR ? c->cursor : av_vec3(cv)) : c->cursor;
    int *pairs = PL_NEW(A, int, 2 * es.n + 2);
    chain *ch;
    memset(&made, 0, sizeof made);
    if (es.n == 0) pl_fail(c, "selection", "spin needs selected edges (a profile)");
    if (steps < 1 || steps > 1024) pl_fail(c, "arguments", "steps must be 1..1024");
    for (i = 0; i < es.n; i++) {
        pairs[2 * i] = m->ev[2 * es.a[i]];
        pairs[2 * i + 1] = m->ev[2 * es.a[i] + 1];
    }
    nch = chains_from_edges(A, pairs, es.n, &ch);
    if (nch < 0) pl_fail(c, "topology", "spin: the profile branches");
    for (k = 0; k < nch; k++) {
        int n = ch[k].verts.n, rings = full ? steps : steps + 1;
        int *id = PL_NEW(A, int, n * rings + 1), segs = ch[k].closed ? n : n - 1, flip = 0;
        for (i = 0; i < n; i++) {
            int v = ch[k].verts.a[i];
            v3 rel = v3_sub(m->co[v], ctr);
            int on_axis = v3_len2(v3_sub(rel, v3_scale(axis, v3_dot(rel, axis)))) < 1e-18;
            id[i] = v;
            for (s = 1; s < rings; s++) {
                m3 r = m3_axis_angle(axis, deg * s / steps);
                id[s * n + i] = on_axis ? v : mesh_add_vert(m, v3_add(ctr, m3_apply(r, rel)));
            }
        }
        /* orientation: faces should point away from the axis */
        {
            int a0 = id[0], b0 = id[1 % n], c0 = id[(1 % rings) * n + 1 % n];
            v3 nrm = v3_cross(v3_sub(m->co[b0], m->co[a0]), v3_sub(m->co[c0], m->co[b0]));
            v3 mid = v3_sub(v3_mid(m->co[a0], m->co[c0]), ctr);
            v3 radial = v3_sub(mid, v3_scale(axis, v3_dot(mid, axis)));
            flip = v3_dot(nrm, radial) < 0;
        }
        for (s = 0; s < steps; s++) {
            int r0 = s, r1 = (s + 1) % rings;
            for (i = 0; i < segs; i++) {
                int i1 = (i + 1) % n, q[4], nq = 0, t;
                int cand[4];
                cand[0] = id[r0 * n + i];
                cand[1] = id[r0 * n + i1];
                cand[2] = id[r1 * n + i1];
                cand[3] = id[r1 * n + i];
                if (flip) {
                    int tmp = cand[1];
                    cand[1] = cand[3];
                    cand[3] = tmp;
                }
                for (t = 0; t < 4; t++)
                    if (nq == 0 || (q[nq - 1] != cand[t] && !(t == 3 && cand[t] == q[0]))) q[nq++] = cand[t];
                if (nq >= 3) iv_push(A, &made, mesh_add_face(m, q, nq, -1));
            }
        }
    }
    mesh_clean_wires(m, A);
    sel_faces(m, A, made.a, made.n);
}

/* ------------------------------------------------------------------ circularize */

void op_circularize(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int nch, k, i;
    chain *ch;
    int *pairs, np = 0;
    const value *rad = opt(c, "radius");
    if (m->selkind == K_FACE) {
        ivec fs = need_faces(c, "circularize");
        uint8_t *in = PL_NEW(A, uint8_t, m->nf + 1);
        bedge *bd;
        int nb;
        for (i = 0; i < fs.n; i++) in[fs.a[i]] = 1;
        nb = region_boundary(m, A, in, fs.a, fs.n, &bd);
        pairs = PL_NEW(A, int, 2 * nb + 2);
        for (i = 0; i < nb; i++) {
            pairs[2 * np] = bd[i].a;
            pairs[2 * np + 1] = bd[i].b;
            np++;
        }
    } else {
        ivec es = sel_edge_list(m, A);
        pairs = PL_NEW(A, int, 2 * es.n + 2);
        for (i = 0; i < es.n; i++) {
            pairs[2 * np] = m->ev[2 * es.a[i]];
            pairs[2 * np + 1] = m->ev[2 * es.a[i] + 1];
            np++;
        }
    }
    if (!np) pl_fail(c, "selection", "circularize needs selected edge loops or faces");
    nch = chains_from_edges(A, pairs, np, &ch);
    if (nch < 0) pl_fail(c, "topology", "circularize: the selected edges branch");
    for (k = 0; k < nch; k++) {
        int n = ch[k].verts.n, *vs = ch[k].verts.a;
        v3 *pts = PL_NEW(A, v3, n), ctr, nrm, u, w;
        double r = 0, x = 0, y = 0, z = 0;
        if (!ch[k].closed) pl_fail(c, "topology", "circularize works on closed loops");
        for (i = 0; i < n; i++) {
            pts[i] = m->co[vs[i]];
            x += pts[i].x;
            y += pts[i].y;
            z += pts[i].z;
        }
        ctr = V3(x / n, y / n, z / n);
        nrm = v3_norm(newell_of(pts, n));
        for (i = 0; i < n; i++) r += v3_dist(pts[i], ctr);
        r = rad ? rad->u.n : r / n;
        u = v3_sub(pts[0], ctr);
        u = v3_norm(v3_sub(u, v3_scale(nrm, v3_dot(u, nrm))));
        w = v3_cross(nrm, u);
        for (i = 0; i < n; i++) {
            double s, co;
            dm_sincosd(360.0 * i / n, &s, &co);
            m->co[vs[i]] = v3_add(ctr, v3_add(v3_scale(u, r * co), v3_scale(w, r * s)));
        }
    }
}

/* ------------------------------------------------------------------ bridge */

/* Orient a loop as the face on its edges runs it; `free` when no edge has a face. */
static int orient_loop(pl_ctx *c, int *vs, int n, int closed, int *free_) {
    mesh *m = &c->m;
    int i, segs = closed ? n : n - 1;
    *free_ = 1;
    for (i = 0; i < segs; i++) {
        int a0 = vs[i], b0 = vs[(i + 1) % n], e = mesh_edge(m, a0, b0);
        if (e < 0) pl_fail(c, "topology", "bridge: internal error (missing edge)");
        if (mesh_edge_nfaces(m, e) > 1) pl_fail(c, "topology", "bridge: a selected edge already has two faces (bridge border edges)");
        if (mesh_edge_nfaces(m, e) == 1) {
            *free_ = 0;
            if (!mesh_face_has_directed(m, m->ef[m->ef_off[e]], a0, b0)) {
                int k;
                for (k = 0; k < n / 2; k++) {
                    int t = vs[k];
                    vs[k] = vs[n - 1 - k];
                    vs[n - 1 - k] = t;
                }
            }
            return m->ef[m->ef_off[e]];
        }
    }
    return -1;
}

/* A face region's border loop, turned to run against the region's border (2.2) as the faces
 * around it run it: known from the region's own faces, so it works where none are around. */
static void orient_by_region(int *vs, int n, const int *pairs, int np) {
    int i, k;
    for (i = 0; i < np; i++)
        if (pairs[2 * i] == vs[0] && pairs[2 * i + 1] == vs[1 % n]) {
            for (k = 0; k < n / 2; k++) {
                int t = vs[k];
                vs[k] = vs[n - 1 - k];
                vs[n - 1 - k] = t;
            }
            return;
        }
}

void op_bridge(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int *pairs = NULL, np = 0, i, k, nch, like = -1;
    chain *ch;
    ivec made;
    memset(&made, 0, sizeof made);
    if (m->selkind == K_FACE) {
        ivec fs = need_faces(c, "bridge");
        int *rid, nr = mesh_find_regions(m, A, fs.a, fs.n, &rid), r;
        uint8_t *fdead = PL_NEW(A, uint8_t, m->nf + 1);
        if (nr != 2) pl_fail(c, "selection", "bridge: select two separate face regions (found %d)", nr);
        pairs = PL_NEW(A, int, 2 * m->nc + 2);
        for (r = 0; r < 2; r++) {
            ivec reg;
            uint8_t *in = PL_NEW(A, uint8_t, m->nf + 1);
            bedge *bd;
            int nb;
            memset(&reg, 0, sizeof reg);
            for (i = 0; i < fs.n; i++)
                if (rid[fs.a[i]] == r) {
                    iv_push(A, &reg, fs.a[i]);
                    in[fs.a[i]] = 1;
                }
            nb = region_boundary(m, A, in, reg.a, reg.n, &bd);
            for (i = 0; i < nb; i++) {
                pairs[2 * np] = bd[i].a;
                pairs[2 * np + 1] = bd[i].b;
                np++;
            }
            if (like < 0) like = reg.a[0];
        }
        for (i = 0; i < fs.n; i++) fdead[fs.a[i]] = 1;
        /* keep vertices for now (indices stay valid); unused ones are dropped at the end */
        {
            /* `like` must survive deletion: copy its attributes into a template face later */
            int lf = like;
            uint32_t lflags = m->fflags[lf];
            int lmat = m->fmat[lf];
            int tw = m->tagw, t;
            uint64_t *ltags = PL_NEW(A, uint64_t, tw + 1);
            uint8_t *cand = PL_NEW(A, uint8_t, m->nv + 1);
            for (t = 0; t < tw; t++) ltags[t] = m->ftags[lf * m->tagw + t];
            for (i = 0; i < fs.n; i++)
                for (k = 0; k < m->fn[fs.a[i]]; k++) cand[mesh_fv(m, fs.a[i], k)] = 1;
            mesh_delete(m, A, NULL, fdead, NULL, NULL, NULL);
            mesh_adj(m);
            nch = chains_from_edges(A, pairs, np, &ch);
            if (nch != 2) pl_fail(c, "topology", "bridge: each face region must have one border loop");
            like = -2;
            /* build below with template attributes */
            {
                int *va = ch[0].verts.a, *vb = ch[1].verts.a, n = ch[0].verts.n, best = 0, rot;
                double bd2 = -1;
                if (ch[0].verts.n != ch[1].verts.n)
                    pl_fail(c, "topology", "bridge: the borders have different vertex counts (%d and %d)", ch[0].verts.n, ch[1].verts.n);
                orient_by_region(va, n, pairs, np);
                orient_by_region(vb, n, pairs, np);
                /* the second loop runs opposite to the first */
                for (k = 0; k < n / 2; k++) {
                    int t2 = vb[k];
                    vb[k] = vb[n - 1 - k];
                    vb[n - 1 - k] = t2;
                }
                for (rot = 0; rot < n; rot++) {
                    double d = 0;
                    for (i = 0; i < n; i++) d += v3_len2(v3_sub(m->co[va[i]], m->co[vb[(i + rot) % n]]));
                    if (bd2 < 0 || d < bd2 - 1e-12) {
                        bd2 = d;
                        best = rot;
                    }
                }
                for (i = 0; i < n; i++) {
                    int j = (i + 1) % n, q[4], f;
                    q[0] = va[j];
                    q[1] = va[i];
                    q[2] = vb[(i + best) % n];
                    q[3] = vb[(j + best) % n];
                    f = mesh_add_face(m, q, 4, -1);
                    m->fmat[f] = lmat;
                    m->fflags[f] = lflags & ~(uint32_t)FF_LIST;
                    for (t = 0; t < tw; t++) m->ftags[f * m->tagw + t] = ltags[t];
                    iv_push(A, &made, f);
                }
            }
            mesh_drop_unused_in(m, A, cand);
        }
        {
            int nf = m->nf, cnt = made.n;
            sel_clear(m, K_FACE);
            for (i = nf - cnt; i < nf; i++) {
                m->fsel[i] = 1;
                made.a[i - (nf - cnt)] = i;
            }
            pl_set_group(c, "bridge", K_FACE, made.a, cnt);
        }
        return;
    }
    {
        ivec es = sel_edge_list(m, A);
        pairs = PL_NEW(A, int, 2 * es.n + 2);
        for (i = 0; i < es.n; i++) {
            pairs[2 * np] = m->ev[2 * es.a[i]];
            pairs[2 * np + 1] = m->ev[2 * es.a[i] + 1];
            np++;
        }
    }
    nch = chains_from_edges(A, pairs, np, &ch);
    if (nch != 2) pl_fail(c, "topology", "bridge: select exactly two edge loops or chains (found %d)", nch < 0 ? 0 : nch);
    if (ch[0].closed != ch[1].closed) pl_fail(c, "topology", "bridge: can't bridge a closed loop with an open chain");
    if (ch[0].verts.n != ch[1].verts.n)
        pl_fail(c, "topology", "bridge: the loops have different vertex counts (%d and %d); add or remove cuts so they match",
                ch[0].verts.n, ch[1].verts.n);
    {
        int n = ch[0].verts.n, closed = ch[0].closed, fa, fb, o, rot, segs = closed ? n : n - 1;
        int *va = ch[0].verts.a, *vb = ch[1].verts.a, *best = NULL, *cand = PL_NEW(A, int, n);
        int la = orient_loop(c, va, n, closed, &fa), lb = orient_loop(c, vb, n, closed, &fb);
        double bd2 = -1;
        if (fa && !fb) { /* a loop with faces leads; the free one comes second */
            int *t = va;
            va = vb;
            vb = t;
            la = lb;
            fb = 1;
        }
        like = la;
        /* candidates for the second loop: reversed (always), as is (only when it has no faces to
         * fix its direction); every rotation of a closed loop. The first closest one wins. */
        for (o = 0; o < 2; o++) {
            if (o == 1 && !fb) continue;
            for (rot = 0; rot < (closed ? n : 1); rot++) {
                double d = 0;
                for (i = 0; i < n; i++) {
                    int src = o == 0 ? n - 1 - i : i;
                    cand[i] = vb[(src + rot) % n];
                    d += v3_len2(v3_sub(m->co[va[i]], m->co[cand[i]]));
                }
                if (bd2 < 0 || d < bd2 - 1e-12) {
                    bd2 = d;
                    best = PL_NEW(A, int, n);
                    memcpy(best, cand, sizeof(int) * (size_t)n);
                }
            }
        }
        for (i = 0; i < segs; i++) {
            int j = (i + 1) % n, q[4];
            q[0] = va[j];
            q[1] = va[i];
            q[2] = best[i];
            q[3] = best[j];
            iv_push(A, &made, mesh_add_face(m, q, 4, like));
        }
    }
    mesh_clean_wires(m, A);
    pl_set_group(c, "bridge", K_FACE, made.a, made.n);
    sel_faces(m, A, made.a, made.n);
}

/* ------------------------------------------------------------------ dissolve */

/* Which of the corner attributes the faces agree on: FF_HAS_UV if all have UVs, in the same layers
 * and the same at the corners they share, FF_HAS_COLOR likewise. at[v], -1 before, becomes a corner
 * (in the pool) of v. */
static uint32_t shared_attrs(const mesh *m, const int *faces, int n, int *at) {
    uint32_t has = FF_CORNER;
    int i, k, j;
    for (i = 0; i < n; i++) {
        int f = faces[i];
        has &= m->fflags[f];
        if (m->fuvl[f] != m->fuvl[faces[0]]) has &= ~(uint32_t)FF_HAS_UV;
        for (k = 0; k < m->fn[f]; k++) {
            int v = mesh_fv(m, f, k), x = m->fc[f] + k, y = at[v];
            if (y < 0) {
                at[v] = x;
                continue;
            }
            for (j = 0; j < 2; j++)
                if (m->cuv[2 * x + j] != m->cuv[2 * y + j]) has &= ~(uint32_t)FF_HAS_UV;
            for (j = 2; j < 2 * m->nuvl; j++)
                if (m->luv[j / 2][2 * x + j % 2] != m->luv[j / 2][2 * y + j % 2]) has &= ~(uint32_t)FF_HAS_UV;
            for (j = 0; j < 4; j++)
                if (m->ccol[4 * x + j] != m->ccol[4 * y + j]) has &= ~(uint32_t)FF_HAS_COLOR;
        }
    }
    return has;
}

/* Replace a face set by one face along its border (which must be a single loop). */
static int merge_faces(pl_ctx *c, const int *faces, int n, uint8_t *fdead) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    uint8_t *in = PL_NEW(A, uint8_t, m->nf + 1);
    bedge *bd;
    int nb, i, *next, *loop, cnt = 0, cur, keep = faces[0];
    for (i = 0; i < n; i++) in[faces[i]] = 1;
    nb = region_boundary(m, A, in, faces, n, &bd);
    if (nb < 3) pl_fail(c, "topology", "dissolve: the faces have no border to keep");
    next = PL_NEW(A, int, m->nv + 1);
    for (i = 0; i < m->nv; i++) next[i] = -1;
    for (i = 0; i < nb; i++) {
        if (next[bd[i].a] >= 0) pl_fail(c, "topology", "dissolve: the merged face's border touches itself");
        next[bd[i].a] = bd[i].b;
    }
    loop = PL_NEW(A, int, nb + 1);
    cur = bd[0].a;
    do {
        loop[cnt++] = cur;
        cur = next[cur];
    } while (cur >= 0 && cur != bd[0].a && cnt <= nb);
    if (cnt != nb) pl_fail(c, "topology", "dissolve: the faces' border is more than one loop (a hole); can't make one face");
    /* start the loop where the kept face's first corner is, when it is on the border */
    {
        int s = 0, f0v = mesh_fv(m, keep, 0), *rl = PL_NEW(A, int, cnt);
        for (i = 0; i < cnt; i++)
            if (loop[i] == f0v) s = i;
        for (i = 0; i < cnt; i++) rl[i] = loop[(s + i) % cnt];
        /* the corners as they were, each vertex's: saved before the face takes its new list */
        {
            int *at = PL_NEW(A, int, m->nv + 1), j;
            uint32_t has, layers = m->fuvl[keep];
            double *uv = PL_NEW(A, double, 2 * cnt * (m->nuvl > 1 ? m->nuvl : 1)), *col = PL_NEW(A, double, 4 * cnt);
            for (i = 0; i < m->nv; i++) at[i] = -1;
            has = shared_attrs(m, faces, n, at);
            for (i = 0; i < cnt; i++) {
                int x = at[rl[i]];
                for (j = 0; j < 2; j++) uv[2 * i + j] = m->cuv[2 * x + j];
                for (j = 2; j < 2 * m->nuvl; j++) uv[2 * cnt * (j / 2) + 2 * i + j % 2] = m->luv[j / 2][2 * x + j % 2];
                for (j = 0; j < 4; j++) col[4 * i + j] = m->ccol[4 * x + j];
            }
            mesh_set_face_verts(m, keep, rl, cnt);
            for (i = 0; i < cnt; i++) {
                int x = m->fc[keep] + i;
                for (j = 0; j < 2; j++) m->cuv[2 * x + j] = uv[2 * i + j];
                for (j = 2; j < 2 * m->nuvl; j++) m->luv[j / 2][2 * x + j % 2] = uv[2 * cnt * (j / 2) + 2 * i + j % 2];
                for (j = 0; j < 4; j++) m->ccol[4 * x + j] = col[4 * i + j];
            }
            m->fflags[keep] = (m->fflags[keep] & ~(uint32_t)FF_CORNER) | has;
            m->fuvl[keep] = has & FF_HAS_UV ? layers : 0;
        }
    }
    for (i = 1; i < n; i++) fdead[faces[i]] = 1;
    return keep;
}

/* Take the vertices of drop out of a face, the other corners keeping their UVs and colors. */
static void drop_corners(mesh *m, pl_arena *A, int f, const uint8_t *drop, uint8_t *fdead) {
    int n = m->fn[f], k, w = 0, *nv = PL_NEW(A, int, n), *src = PL_NEW(A, int, n);
    cattrs s;
    for (k = 0; k < n; k++)
        if (!drop[mesh_fv(m, f, k)]) {
            src[w] = k;
            nv[w++] = mesh_fv(m, f, k);
        }
    if (w == n) return;
    if (w < 3) {
        fdead[f] = 1;
        return;
    }
    s = mesh_save_cattrs(m, A, f);
    mesh_set_face_verts(m, f, nv, w);
    mesh_put_cattrs(m, f, &s, src);
}

/* Whether a vertex with two edges lies on the straight line between its neighbours. */
static int straight_at(const mesh *m, int v) {
    int e0, e1, a, b;
    v3 p, q;
    if (m->ve_off[v + 1] - m->ve_off[v] != 2) return 0;
    e0 = m->ve[m->ve_off[v]];
    e1 = m->ve[m->ve_off[v] + 1];
    a = m->ev[2 * e0] == v ? m->ev[2 * e0 + 1] : m->ev[2 * e0];
    b = m->ev[2 * e1] == v ? m->ev[2 * e1 + 1] : m->ev[2 * e1];
    p = v3_sub(m->co[v], m->co[a]);
    q = v3_sub(m->co[b], m->co[v]);
    return v3_dot(p, q) > 0 && v3_len(v3_cross(p, q)) <= 0.000001 * v3_len(p) * v3_len(q);
}

void op_dissolve(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int i, k;
    uint8_t *cand;
    mesh_adj(m);
    cand = PL_NEW(A, uint8_t, m->nv + 1);
    if (m->selkind == K_FACE) {
        ivec fs = need_faces(c, "dissolve"), kept;
        int *rid, nr = mesh_find_regions(m, A, fs.a, fs.n, &rid), r;
        uint8_t *fdead = PL_NEW(A, uint8_t, m->nf + 1);
        memset(&kept, 0, sizeof kept);
        for (i = 0; i < fs.n; i++)
            for (k = 0; k < m->fn[fs.a[i]]; k++) cand[mesh_fv(m, fs.a[i], k)] = 1;
        for (r = 0; r < nr; r++) {
            ivec reg;
            memset(&reg, 0, sizeof reg);
            for (i = 0; i < fs.n; i++)
                if (rid[fs.a[i]] == r) iv_push(A, &reg, fs.a[i]);
            iv_push(A, &kept, merge_faces(c, reg.a, reg.n, fdead));
            mesh_adj(m);
        }
        {
            int *fmap = PL_NEW(A, int, m->nf + 1), nk = 0;
            mesh_delete(m, A, NULL, fdead, NULL, NULL, fmap);
            for (i = 0; i < kept.n; i++) kept.a[nk++] = fmap[kept.a[i]];
            sel_faces(m, A, kept.a, nk);
            mesh_drop_unused_in(m, A, cand);
        }
        return;
    }
    if (m->selkind == K_EDGE) {
        ivec es = sel_edge_list(m, A);
        int *uf = PL_NEW(A, int, m->nf + 1), e;
        uint8_t *fdead = PL_NEW(A, uint8_t, m->nf + 1), *touched = PL_NEW(A, uint8_t, m->nf + 1);
        uint8_t *mid = PL_NEW(A, uint8_t, m->nv + 1);
        if (es.n == 0) pl_fail(c, "selection", "dissolve: nothing selected");
        for (i = 0; i < m->nf; i++) uf[i] = i;
        for (i = 0; i < es.n; i++) {
            e = es.a[i];
            cand[m->ev[2 * e]] = cand[m->ev[2 * e + 1]] = 1;
            if (mesh_edge_nfaces(m, e) != 2) continue;
            mid[m->ev[2 * e]] = mid[m->ev[2 * e + 1]] = 1;
            {
                int f0 = m->ef[m->ef_off[e]], f1 = m->ef[m->ef_off[e] + 1];
                while (uf[f0] != f0) f0 = uf[f0];
                while (uf[f1] != f1) f1 = uf[f1];
                if (f0 != f1) {
                    if (f0 < f1) uf[f1] = f0;
                    else uf[f0] = f1;
                }
                touched[m->ef[m->ef_off[e]]] = touched[m->ef[m->ef_off[e] + 1]] = 1;
            }
        }
        for (i = 0; i < m->nf; i++) {
            int root = i;
            ivec grp;
            if (!touched[i]) continue;
            while (uf[root] != root) root = uf[root];
            if (root != i) continue;
            memset(&grp, 0, sizeof grp);
            for (k = i; k < m->nf; k++) {
                int r2 = k;
                if (!touched[k]) continue;
                while (uf[r2] != r2) r2 = uf[r2];
                if (r2 == i) iv_push(A, &grp, k);
            }
            if (grp.n > 1) merge_faces(c, grp.a, grp.n, fdead);
        }
        mesh_delete(m, A, NULL, fdead, NULL, NULL, NULL);
        /* the corners the edges leave in the middle of a straight side */
        mesh_adj(m);
        for (i = 0; i < m->nv; i++) mid[i] = (uint8_t)(mid[i] && straight_at(m, i));
        memset(fdead, 0, (size_t)m->nf + 1);
        for (i = 0; i < m->nf; i++) drop_corners(m, A, i, mid, fdead);
        mesh_delete(m, A, NULL, fdead, NULL, NULL, NULL);
        mesh_drop_unused_in(m, A, cand);
        sel_clear(m, K_EDGE);
        return;
    }
    {
        /* vertices, in descending order (deleting a vertex renumbers only higher ones): a vertex
         * on one face or with two edges leaves its faces; otherwise the faces around it merge
         * into one, and it leaves that too if it is on its border. Faces left with fewer than 3
         * corners are deleted. */
        ivec vs = sel_vert_list(m, A);
        if (vs.n == 0) pl_fail(c, "selection", "dissolve: nothing selected");
        for (i = vs.n - 1; i >= 0; i--) {
            int v = vs.a[i], j, nfv, *fl;
            uint8_t *fdead, *one;
            mesh_adj(m);
            nfv = m->vf_off[v + 1] - m->vf_off[v];
            if (nfv == 0) continue;
            fdead = PL_NEW(A, uint8_t, m->nf + 1);
            one = PL_NEW(A, uint8_t, m->nv + 1);
            one[v] = 1;
            fl = PL_NEW(A, int, nfv);
            memcpy(fl, m->vf + m->vf_off[v], sizeof(int) * (size_t)nfv);
            if (nfv > 1 && m->ve_off[v + 1] - m->ve_off[v] != 2) {
                fl[0] = merge_faces(c, fl, nfv, fdead);
                nfv = 1;
            }
            for (j = 0; j < nfv; j++) drop_corners(m, A, fl[j], one, fdead);
            mesh_delete(m, A, NULL, fdead, NULL, NULL, NULL);
            mesh_drop_unused_in(m, A, one);
        }
        sel_clear(m, K_VERT);
    }
}
