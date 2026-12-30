/* Transforms of the selection (spec/operations.md, "Transforms"). */
#include "ops.h"

/* ------------------------------------------------------------------ mirror twins, symmetry */

static int cmp_vpos(const void *ctx, int a, int b) {
    const v3 *co = (const v3 *)ctx;
    if (co[a].x != co[b].x) return co[a].x < co[b].x ? -1 : 1;
    if (co[a].y != co[b].y) return co[a].y < co[b].y ? -1 : 1;
    if (co[a].z != co[b].z) return co[a].z < co[b].z ? -1 : 1;
    return 0;
}

/* Append the vertices within 1e-6 (each coordinate) of p to out, ascending. Vertices are searched
 * through `order`, sorted by position. */
static void find_candidates(pl_arena *A, const mesh *m, const int *order, int n, v3 p, ivec *out) {
    const double eps = 1e-6;
    int lo = 0, hi = n, i, k0 = out->n, j;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (m->co[order[mid]].x < p.x - eps) lo = mid + 1;
        else hi = mid;
    }
    for (i = lo; i < n && m->co[order[i]].x <= p.x + eps; i++) {
        v3 q = m->co[order[i]];
        if (dm_abs(q.y - p.y) > eps || dm_abs(q.z - p.z) > eps) continue;
        iv_push(A, out, order[i]);
    }
    for (i = k0 + 1; i < out->n; i++) /* few: insertion sort */
        for (j = i; j > k0 && out->a[j - 1] > out->a[j]; j--) {
            int t = out->a[j];
            out->a[j] = out->a[j - 1];
            out->a[j - 1] = t;
        }
}

/* Whether island J holds a face mirroring face f: as many corners, each corner of f with a candidate
 * among them, facing the mirrored way (spec/operations.md 2.22). */
static int mirrors_face(const mesh *m, int f, int J, const int *island, const int *start, const ivec *cand, int axis) {
    int n = m->fn[f], v0 = mesh_fv(m, f, 0), k, j, c, q;
    v3 nf = mesh_face_normal(m, f);
    v3_setcomp(&nf, axis, -v3_comp(nf, axis));
    for (k = start[v0]; k < start[v0 + 1]; k++) {
        int w = cand->a[k];
        if (island[w] != J) continue;
        for (j = m->vf_off[w]; j < m->vf_off[w + 1]; j++) {
            int g = m->vf[j], all = m->fn[g] == n;
            for (c = 1; c < n && all; c++) {
                int v = mesh_fv(m, f, c), hit = 0;
                for (q = start[v]; q < start[v + 1] && !hit; q++) hit = mesh_face_corner(m, g, cand->a[q]) >= 0;
                all = hit;
            }
            if (all && v3_dot(mesh_face_normal(m, g), nf) > 0) return 1;
        }
    }
    return 0;
}

/* spec/operations.md 2.22: separately modeled parts often touch, leaving coincident vertices of
 * different parts; a vertex's twin is looked for in its own part when the part is its own mirror
 * image, else in the part that mirrors it (one with a candidate for every vertex of it), then in
 * its own part, then anywhere. */
void pl_mirror_twins(pl_ctx *c, int axis, double at, int *twin) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int *order = PL_NEW(A, int, m->nv + 1), *start = PL_NEW(A, int, m->nv + 2), *island, *mirror, *lowface, ni, i, k;
    ivec cand, *parts;
    uint8_t *begun, *self;
    memset(&cand, 0, sizeof cand);
    ni = mesh_islands(m, A, &island);
    for (i = 0; i < m->nv; i++) order[i] = i;
    pl_sort_ints(A, order, m->nv, cmp_vpos, m->co);
    for (i = 0; i < m->nv; i++) {
        v3 p = m->co[i];
        v3_setcomp(&p, axis, at + (at - v3_comp(p, axis)));
        start[i] = cand.n;
        find_candidates(A, m, order, m->nv, p, &cand);
    }
    start[m->nv] = cand.n;
    /* the islands holding a candidate for every vertex of each island so far, ascending */
    parts = PL_NEW(A, ivec, ni + 1);
    begun = PL_NEW(A, uint8_t, ni + 1);
    for (i = 0; i < m->nv; i++) {
        int I = island[i], j, n = 0;
        ivec t;
        memset(&t, 0, sizeof t);
        for (k = start[i]; k < start[i + 1]; k++) {
            int J = island[cand.a[k]], pos = t.n;
            for (j = 0; j < t.n; j++)
                if (t.a[j] >= J) {
                    pos = j;
                    break;
                }
            if (pos < t.n && t.a[pos] == J) continue;
            iv_push(A, &t, J);
            for (j = t.n - 1; j > pos; j--) t.a[j] = t.a[j - 1];
            t.a[pos] = J;
        }
        if (!begun[I]) {
            parts[I] = t;
            begun[I] = 1;
            continue;
        }
        for (j = 0, k = 0; j < parts[I].n; j++) { /* intersect, in place */
            while (k < t.n && t.a[k] < parts[I].a[j]) k++;
            if (k < t.n && t.a[k] == parts[I].a[j]) parts[I].a[n++] = parts[I].a[j];
        }
        parts[I].n = n;
    }
    /* of those, the one facing the way the island's mirror image would (its lowest face's mirror
     * among its faces), else the lowest-numbered: a plate's underside pairs with the mirrored
     * plate's underside, not with the mirrored plate at the same place */
    mirror = PL_NEW(A, int, ni + 1);
    lowface = PL_NEW(A, int, ni + 1);
    self = PL_NEW(A, uint8_t, ni + 1);
    for (i = 0; i < ni; i++)
        for (k = 0; k < parts[i].n; k++) self[i] |= parts[i].a[k] == i;
    for (i = 0; i < ni; i++) lowface[i] = -1;
    for (i = 0; i < m->nf; i++)
        if (lowface[island[mesh_fv(m, i, 0)]] < 0) lowface[island[mesh_fv(m, i, 0)]] = i;
    for (i = 0; i < ni; i++) {
        int first = -1;
        mirror[i] = -1;
        for (k = 0; k < parts[i].n; k++) {
            int J = parts[i].a[k];
            if (J == i) continue;
            if (first < 0) first = J;
            if (lowface[i] >= 0 && mirrors_face(m, lowface[i], J, island, start, &cand, axis)) {
                mirror[i] = J;
                break;
            }
        }
        if (mirror[i] < 0) mirror[i] = first;
    }
    for (i = 0; i < m->nv; i++) {
        int I = island[i], best = -1, in_own = -1, in_mirror = -1;
        for (k = start[i]; k < start[i + 1]; k++) { /* ascending: the first of each kind is the lowest */
            int v = cand.a[k];
            if (best < 0) best = v;
            if (in_own < 0 && island[v] == I) in_own = v;
            if (in_mirror < 0 && mirror[I] >= 0 && island[v] == mirror[I]) in_mirror = v;
        }
        if (in_own >= 0 && self[I]) twin[i] = in_own; /* a part that is its own mirror image */
        else twin[i] = in_mirror >= 0 ? in_mirror : in_own >= 0 ? in_own : best;
    }
}

int pl_mirror_face(mesh *m, const int *twin, int f) {
    int n = m->fn[f], k, j, w;
    for (k = 0; k < n; k++)
        if (twin[mesh_fv(m, f, k)] < 0) return -1;
    w = twin[mesh_fv(m, f, 0)];
    for (j = m->vf_off[w]; j < m->vf_off[w + 1]; j++) {
        int h = m->vf[j], all = m->fn[h] == n;
        for (k = 0; k < n && all; k++) all = mesh_face_corner(m, h, twin[mesh_fv(m, f, k)]) >= 0;
        if (all) return h;
    }
    return -1;
}

/* After a UV operation with mirror editing on: each selected face hands its UVs, at the twin
 * corners, to its mirror face when that face isn't selected itself (spec/operations.md 6.2). */
void pl_symmetry_uvs(pl_ctx *c, int axis, double at) {
    mesh *m = &c->m;
    ivec fs = c->uv_near.n ? c->uv_near : need_faces(c, "symmetry"), alone;
    int *twin = PL_NEW(&c->scratch, int, m->nv + 1), i, k;
    uint8_t *in_l = PL_NEW(&c->scratch, uint8_t, m->nf + 1), *set = PL_NEW(&c->scratch, uint8_t, m->nf + 1);
    memset(&alone, 0, sizeof alone);
    mesh_adj(m);
    pl_mirror_twins(c, axis, at, twin);
    for (i = 0; i < fs.n; i++) in_l[fs.a[i]] = 1;
    for (i = 0; i < m->nf; i++) {
        int f = i, n = m->fn[f], g;
        if (!in_l[f] || !(m->fflags[f] & FF_HAS_UV)) continue;
        g = pl_mirror_face(m, twin, f);
        if (g < 0) {
            iv_push(&c->scratch, &alone, f);
            continue;
        }
        if (g == f || in_l[g] || set[g]) continue; /* its own mirror image, mapped itself, or taken */
        for (k = 0; k < n; k++) {
            int ck = mesh_face_corner(m, g, twin[mesh_fv(m, f, k)]);
            m->cuv[2 * (m->fc[g] + ck)] = m->cuv[2 * (m->fc[f] + k)];
            m->cuv[2 * (m->fc[g] + ck) + 1] = m->cuv[2 * (m->fc[f] + k) + 1];
        }
        m->fflags[g] |= FF_HAS_UV;
        set[g] = 1;
    }
    if (alone.n) {
        plob_diag *d = pl_diag(c, PLOB_WARNING, "asymmetric",
                               "%d mapped face%s no mirror image across %c = %g, so %s UVs weren't mirrored: the mesh isn't symmetric there",
                               alone.n, alone.n == 1 ? " has" : "s have", "xyz"[axis], at, alone.n == 1 ? "its" : "their");
        pl_diag_elems(c, d, K_FACE, alone.a, alone.n);
    }
}

struct pl_symmetry {
    int axis, nv;
    double at;
    v3 *before;  /* positions before the operation */
    int *twin;   /* mirror twin across axis = at, or -1 */
};

pl_symmetry *pl_symmetry_begin(pl_ctx *c, int axis, double at) {
    mesh *m = &c->m;
    pl_symmetry *s = PL_NEW(&c->scratch, pl_symmetry, 1);
    s->axis = axis;
    s->at = at;
    s->nv = m->nv;
    s->before = PL_NEW(&c->scratch, v3, m->nv + 1);
    s->twin = PL_NEW(&c->scratch, int, m->nv + 1);
    memcpy(s->before, m->co, sizeof(v3) * (size_t)m->nv);
    pl_mirror_twins(c, axis, at, s->twin);
    return s;
}

/* Each vertex the operation moved hands its new position, mirrored, to its twin when the operation
 * left the twin alone; vertices on the plane stay on it (spec/operations.md 6.2, `symmetry`). */
void pl_symmetry_end(pl_ctx *c, pl_symmetry *s) {
    mesh *m = &c->m;
    int n = s->nv < m->nv ? s->nv : m->nv, i;
    uint8_t *moved = PL_NEW(&c->scratch, uint8_t, n + 1), *set = PL_NEW(&c->scratch, uint8_t, n + 1);
    ivec alone;
    memset(&alone, 0, sizeof alone);
    for (i = 0; i < n; i++) {
        v3 p = m->co[i], q = s->before[i];
        moved[i] = p.x != q.x || p.y != q.y || p.z != q.z;
    }
    for (i = 0; i < n; i++) {
        int t = s->twin[i];
        v3 p;
        if (!moved[i]) continue;
        if (t < 0) {
            iv_push(&c->scratch, &alone, i);
            continue;
        }
        if (t == i || dm_abs(v3_comp(s->before[i], s->axis) - s->at) <= 1e-6) { /* on the plane: stays on it */
            v3_setcomp(&m->co[i], s->axis, v3_comp(s->before[i], s->axis));
            if (t == i) continue;
        }
        if (moved[t] || set[t]) continue;
        p = m->co[i];
        v3_setcomp(&p, s->axis, s->at + (s->at - v3_comp(p, s->axis)));
        m->co[t] = p;
        set[t] = 1;
    }
    if (alone.n) {
        plob_diag *d = pl_diag(c, PLOB_WARNING, "asymmetric",
                               "%d moved vert%s no mirror image across %c = %g, so %s moved alone: the mesh isn't symmetric there",
                               alone.n, alone.n == 1 ? "ex has" : "ices have", "xyz"[s->axis], s->at, alone.n == 1 ? "it" : "they");
        pl_diag_elems(c, d, K_VERT, alone.a, alone.n);
    }
}

/* Proportional editing: weight of every vertex (1 for selected; curve(1 - d / radius) for
 * unselected vertices within `radius` of the nearest selected vertex; 0 otherwise). Returns NULL
 * when no falloff is given. */
static double *falloff_weights(pl_ctx *c, const ivec *vs) {
    mesh *m = &c->m;
    const value *fr = opt(c, "falloff");
    const char *curve = opt_str(c, "curve", "smooth");
    double *w, radius;
    uint8_t *sel;
    int i, j;
    if (!fr) return NULL;
    radius = fr->u.n;
    if (!(radius > 0)) pl_fail(c, "arguments", "'falloff' is a radius and must be greater than 0");
    w = PL_NEW(&c->scratch, double, m->nv + 1);
    sel = PL_NEW(&c->scratch, uint8_t, m->nv + 1);
    for (i = 0; i < vs->n; i++) {
        sel[vs->a[i]] = 1;
        w[vs->a[i]] = 1;
    }
    for (i = 0; i < m->nv; i++) {
        double best = -1, t;
        if (sel[i]) continue;
        for (j = 0; j < vs->n; j++) {
            double d = v3_dist(m->co[i], m->co[vs->a[j]]);
            if (best < 0 || d < best) best = d;
        }
        if (best < 0 || best >= radius) continue;
        t = 1 - best / radius;
        if (!strcmp(curve, "linear")) w[i] = t;
        else if (!strcmp(curve, "sharp")) w[i] = t * t;
        else if (!strcmp(curve, "root")) w[i] = dm_sqrt(t);
        else if (!strcmp(curve, "sphere")) w[i] = dm_sqrt(2 * t - t * t);
        else if (!strcmp(curve, "constant")) w[i] = 1;
        else w[i] = t * t * (3 - 2 * t);
    }
    return w;
}

/* Vertices the transform moves: the selection, plus (with falloff) every weighted vertex. */
static ivec moved_verts(pl_ctx *c, const ivec *vs, const double *w) {
    ivec out;
    int i;
    if (!w) return *vs;
    memset(&out, 0, sizeof out);
    for (i = 0; i < c->m.nv; i++)
        if (w[i] > 0) iv_push(&c->scratch, &out, i);
    return out;
}

/* Pivot groups: for 'individual', each connected part of the selection (connected through edges
 * whose both ends are selected) gets its own pivot; otherwise one group. group_of[v] for selected
 * vertices; pivots[g]. */
static int pivot_groups(pl_ctx *c, const ivec *vs, int **group_of, v3 **pivots) {
    mesh *m = &c->m;
    const value *pv = opt(c, "pivot");
    int *gof = PL_NEW(&c->scratch, int, m->nv + 1);
    v3 *pts;
    int i, ng = 1;
    for (i = 0; i < m->nv; i++) gof[i] = -1;
    if (pv && pv->k == V_STR && !strcmp(pv->u.s, "individual")) {
        uint8_t *sel = PL_NEW(&c->scratch, uint8_t, m->nv + 1);
        int *stack = PL_NEW(&c->scratch, int, m->nv + 1), e;
        mesh_adj(m);
        for (i = 0; i < vs->n; i++) sel[vs->a[i]] = 1;
        ng = 0;
        for (i = 0; i < vs->n; i++) {
            int sp = 0, v = vs->a[i];
            if (gof[v] >= 0) continue;
            gof[v] = ng;
            stack[sp++] = v;
            while (sp) {
                int u = stack[--sp], k;
                for (k = m->ve_off[u]; k < m->ve_off[u + 1]; k++) {
                    int o;
                    e = m->ve[k];
                    o = m->ev[2 * e] == u ? m->ev[2 * e + 1] : m->ev[2 * e];
                    if (sel[o] && gof[o] < 0) {
                        gof[o] = ng;
                        stack[sp++] = o;
                    }
                }
            }
            ng++;
        }
        pts = PL_NEW(&c->scratch, v3, ng + 1);
        {
            int gi;
            for (gi = 0; gi < ng; gi++) {
                ivec gv;
                memset(&gv, 0, sizeof gv);
                for (i = 0; i < vs->n; i++)
                    if (gof[vs->a[i]] == gi) iv_push(&c->scratch, &gv, vs->a[i]);
                pts[gi] = sel_pivot_point(c, "median", gv.a, gv.n);
            }
        }
    } else {
        pts = PL_NEW(&c->scratch, v3, 1);
        if (pv && pv->k == V_LIST) pts[0] = av_vec3(pv);
        else pts[0] = sel_pivot_point(c, pv ? pv->u.s : "median", vs->a, vs->n);
        for (i = 0; i < vs->n; i++) gof[vs->a[i]] = 0;
    }
    *group_of = gof;
    *pivots = pts;
    return ng;
}

/* Reverse the winding of faces whose vertices all moved (a mirroring transform). */
static void flip_moved_faces(pl_ctx *c, const ivec *vs) {
    mesh *m = &c->m;
    uint8_t *on = PL_NEW(&c->scratch, uint8_t, m->nv + 1);
    int i, k;
    for (i = 0; i < vs->n; i++) on[vs->a[i]] = 1;
    for (i = 0; i < m->nf; i++) {
        int all = 1, n = m->fn[i];
        for (k = 0; k < n && all; k++) all = on[mesh_fv(m, i, k)];
        if (all) {
            int *v = m->cv + m->fc[i];
            for (k = 1; k < n - k; k++) {
                int t = v[k];
                v[k] = v[n - k];
                v[n - k] = t;
                mesh_swap_corners(m, m->fc[i] + k, m->fc[i] + n - k);
            }
        }
    }
    mesh_touch(m);
}

/* What move and scale take: all of it (name), or x:, y:, z:, the axes not given left as they are (none). */
v3 opt_axes(pl_ctx *c, const char *what, const char *name, double none) {
    const value *x = opt(c, "x"), *y = opt(c, "y"), *z = opt(c, "z");
    if (!opt(c, name) == !(x || y || z)) pl_fail(c, "arguments", "%s needs its %s, or x:, y: or z:, not both", what, name);
    if (opt(c, name)) return opt_num_or_vec(c, name, V3(none, none, none));
    return V3(x ? x->u.n : none, y ? y->u.n : none, z ? z->u.n : none);
}

/* The vertices a step moves: those near: points at, or the selected ones. *item is which of the points each
 * is at (NULL without near:), *n how many values a list has: one for each point, or for each vertex. */
static ivec verts_or_near(pl_ctx *c, const char *op, int **item, int *n) {
    const value *near = opt(c, "near");
    ivec vs, of;
    if (near) vs = pl_verts_near(c, op, near, &of);
    else vs = need_verts(c, op);
    *item = near ? of.a : NULL;
    *n = near ? near->u.l->n : vs.n;
    return vs;
}

static void check_items(pl_ctx *c, const char *op, const value *each, int n, const char *values) {
    if (opt(c, "near") && each->u.l->n != n) pl_fail(c, "arguments", "%s: %d %s for %d points of near:", op, each->u.l->n, values, n);
    check_each(c, op, each, n, values, "vertices");
}

void op_move(pl_ctx *c, const value *a, const uint8_t *g) {
    int n, *item;
    ivec vs = verts_or_near(c, "move", &item, &n);
    v3 d = opt_axes(c, "move", "offset", 0);
    double *w = falloff_weights(c, &vs);
    ivec mv = moved_verts(c, &vs, w);
    int i;
    for (i = 0; i < mv.n; i++) {
        int v = mv.a[i];
        c->m.co[v] = w ? v3_add(c->m.co[v], v3_scale(d, w[v])) : v3_add(c->m.co[v], d);
    }
}

/* p' = pivot + f(p - pivot), blended by weight */
static void affine(pl_ctx *c, const char *what, int is_scale, v3 s, m3 r) {
    mesh *m = &c->m;
    ivec vs = need_verts(c, what);
    double *w = falloff_weights(c, &vs);
    ivec mv = moved_verts(c, &vs, w);
    int *gof, i;
    v3 *piv;
    pivot_groups(c, &vs, &gof, &piv);
    for (i = 0; i < mv.n; i++) {
        int v = mv.a[i];
        v3 p = m->co[v], q, rel;
        v3 pv = gof[v] >= 0 ? piv[gof[v]] : piv[0];
        rel = v3_sub(p, pv);
        q = v3_add(pv, is_scale ? v3_mul(rel, s) : m3_apply(r, rel));
        m->co[v] = w ? v3_lerp(p, q, w[v]) : q;
    }
    if (is_scale && s.x * s.y * s.z < 0 && !w) flip_moved_faces(c, &vs);
}

void op_scale(pl_ctx *c, const value *a, const uint8_t *g) {
    v3 s = opt_axes(c, "scale", "factor", 1);
    m3 r = m3_identity();
    if (c->sym_axis >= 0 && s.x * s.y * s.z < 0)
        pl_fail(c, "arguments", "scale: a mirroring factor (negative product) can't be used while symmetry is on");
    affine(c, "scale", 1, s, r);
}

/* rotate's rotation: about its axis, or about X, then Y, then Z */
m3 pl_rotation(pl_ctx *c) {
    const value *axis = opt(c, "axis"), *deg = opt(c, "degrees");
    int by_axes = opt(c, "x") || opt(c, "y") || opt(c, "z");
    if (by_axes ? axis || deg : !axis || !deg)
        pl_fail(c, "arguments", "rotate needs an axis and its degrees, or x:, y: or z:, not both");
    if (by_axes) return m3_euler_xyz(V3(opt_num(c, "x", 0), opt_num(c, "y", 0), opt_num(c, "z", 0)));
    return m3_axis_angle(av_dir(axis), deg->u.n);
}

void op_rotate(pl_ctx *c, const value *a, const uint8_t *g) {
    affine(c, "rotate", 0, V3(1, 1, 1), pl_rotation(c));
}

void op_align(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    const value *x = opt(c, "x"), *y = opt(c, "y"), *z = opt(c, "z");
    int n, i, *item;
    ivec vs = verts_or_near(c, "align", &item, &n);
    if (!x && !y && !z) pl_fail(c, "arguments", "align needs x, y or z");
    if (x && x->u.l->n > 1) check_items(c, "align x", x, n, "numbers");
    if (y && y->u.l->n > 1) check_items(c, "align y", y, n, "numbers");
    if (z && z->u.l->n > 1) check_items(c, "align z", z, n, "numbers");
    for (i = 0; i < vs.n; i++) {
        v3 *p = &m->co[vs.a[i]];
        int k = item ? item[i] : i;
        if (x) p->x = x->u.l->items[x->u.l->n > 1 ? k : 0].u.n;
        if (y) p->y = y->u.l->items[y->u.l->n > 1 ? k : 0].u.n;
        if (z) p->z = z->u.l->items[z->u.l->n > 1 ? k : 0].u.n;
    }
}

/* snap grid: each coordinate to the nearest multiple of the grid, as k / n when n steps make 1. The
 * 1e-9 makes a half in decimals (0.35 on 0.1) a half, whichever side its binary64 value is on. */
void op_snap(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec vs = need_verts(c, "snap");
    double grid = opt_num(c, "grid", 0), half = strcmp(opt_str(c, "round", "nearest"), "zero") ? 0.5 : 0, n;
    int i, k, whole;
    if (!(grid > 0)) pl_fail(c, "arguments", "snap needs a grid greater than 0");
    n = dm_round(1 / grid);
    whole = n >= 1 && dm_abs(n * grid - 1) <= 1e-12;
    for (i = 0; i < vs.n; i++) {
        double p[3];
        for (k = 0; k < 3; k++) {
            double x = v3_comp(m->co[vs.a[i]], k), s = dm_floor(dm_abs(x / grid) + half + 1e-9);
            if (x < 0) s = -s;
            p[k] = whole ? s / n : s * grid;
        }
        m->co[vs.a[i]] = V3(p[0], p[1], p[2]);
    }
}

void op_move_to(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    const value *t = opt(c, "target"), *each = opt(c, "each");
    v3 d;
    int n, i, *item;
    ivec vs = verts_or_near(c, "moveTo", &item, &n);
    if (!t == !each) pl_fail(c, "arguments", "give a target, or each: a point for every selected vertex");
    if (each) {
        if (opt(c, "pivot")) pl_fail(c, "arguments", "moveTo each: moves every vertex itself: there is no pivot:");
        check_items(c, "moveTo each", each, n, "points");
        for (i = 0; i < vs.n; i++) m->co[vs.a[i]] = av_vec3(&each->u.l->items[item ? item[i] : i]);
        return;
    }
    d = v3_sub(t->k == V_STR ? c->cursor : av_vec3(t), sel_pivot_point(c, opt_str(c, "pivot", "median"), vs.a, vs.n));
    for (i = 0; i < vs.n; i++) m->co[vs.a[i]] = v3_add(m->co[vs.a[i]], d);
}

/* drag [[p, q], ...]: the vertices at each p to its q, as moveTo near: the p's, each: the q's */
void op_drag(pl_ctx *c, const value *a, const uint8_t *g) {
    const vlist *lines = opt(c, "lines")->u.l;
    value near;
    ivec vs, of;
    int i;
    memset(&near, 0, sizeof near);
    near.k = V_LIST;
    near.u.l = PL_NEW(&c->scratch, vlist, 1);
    near.u.l->n = lines->n;
    near.u.l->items = PL_NEW(&c->scratch, value, lines->n);
    for (i = 0; i < lines->n; i++) {
        const vlist *line = lines->items[i].u.l;
        if (line->n != 2) pl_fail(c, "arguments", "drag: each corner has two points, where it is and where it goes; line %d has %d", i + 1, line->n);
        near.u.l->items[i] = line->items[0];
    }
    vs = pl_verts_near(c, "drag", &near, &of);
    for (i = 0; i < vs.n; i++) c->m.co[vs.a[i]] = av_vec3(&lines->items[of.a[i]].u.l->items[1]);
}

/* Vertex normal: the normalized sum of the unit normals of its faces, in face order. */
static v3 vert_normal(mesh *m, int v) {
    double x = 0, y = 0, z = 0;
    int k;
    for (k = m->vf_off[v]; k < m->vf_off[v + 1]; k++) {
        v3 n = mesh_face_normal(m, m->vf[k]);
        x += n.x;
        y += n.y;
        z += n.z;
    }
    return v3_norm(V3(x, y, z));
}

void op_push(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec vs = need_verts(c, "push");
    double d = opt_num(c, "distance", 0);
    v3 *n = PL_NEW(&c->scratch, v3, vs.n + 1);
    int i;
    mesh_adj(m);
    for (i = 0; i < vs.n; i++) n[i] = vert_normal(m, vs.a[i]);
    for (i = 0; i < vs.n; i++) m->co[vs.a[i]] = v3_add(m->co[vs.a[i]], v3_scale(n[i], d));
}

void op_randomize(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec vs = need_verts(c, "randomize");
    double amt = opt_num(c, "amount", 0);
    int along = opt_bool(c, "normal", 0), i;
    dm_rng rng;
    /* stream: the file's seed mixed with the operation's own seed */
    dm_rng_seed(&rng, c->seed ^ ((uint64_t)(int64_t)opt_int(c, "seed", 0) * 0x9e3779b97f4a7c15ULL));
    v3 *nrm = PL_NEW(&c->scratch, v3, vs.n + 1);
    mesh_adj(m);
    for (i = 0; i < vs.n; i++) nrm[i] = vert_normal(m, vs.a[i]); /* all before anything moves */
    for (i = 0; i < vs.n; i++) {
        int v = vs.a[i];
        if (along) {
            double t = dm_rng_unit(&rng) * 2 - 1;
            m->co[v] = v3_add(m->co[v], v3_scale(nrm[i], t * amt));
        } else {
            double x = dm_rng_unit(&rng) * 2 - 1, y = dm_rng_unit(&rng) * 2 - 1, z = dm_rng_unit(&rng) * 2 - 1;
            m->co[v] = v3_add(m->co[v], V3(x * amt, y * amt, z * amt));
        }
    }
}
