/* Transforms of the selection (spec/operations.md, "Transforms"). */
#include "ops.h"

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
            double *uv = m->cuv + 2 * m->fc[i];
            for (k = 1; k < n - k; k++) {
                int t = v[k];
                double t0 = uv[2 * k], t1 = uv[2 * k + 1];
                v[k] = v[n - k];
                v[n - k] = t;
                uv[2 * k] = uv[2 * (n - k)];
                uv[2 * k + 1] = uv[2 * (n - k) + 1];
                uv[2 * (n - k)] = t0;
                uv[2 * (n - k) + 1] = t1;
            }
        }
    }
    mesh_touch(m);
}

void op_move(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec vs = need_verts(c, "move");
    v3 d = opt_vec3(c, "offset", V3(0, 0, 0));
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
    v3 s = opt_num_or_vec(c, "factor", V3(1, 1, 1));
    m3 r = m3_identity();
    affine(c, "scale", 1, s, r);
}

void op_rotate(pl_ctx *c, const value *a, const uint8_t *g) {
    v3 axis = av_dir(opt(c, "axis"));
    m3 r = m3_axis_angle(axis, opt_num(c, "degrees", 0));
    affine(c, "rotate", 0, V3(1, 1, 1), r);
}

void op_align(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec vs = need_verts(c, "align");
    const value *x = opt(c, "x"), *y = opt(c, "y"), *z = opt(c, "z");
    int i;
    if (!x && !y && !z) pl_fail(c, "arguments", "align needs x, y or z");
    for (i = 0; i < vs.n; i++) {
        v3 *p = &m->co[vs.a[i]];
        if (x) p->x = x->u.n;
        if (y) p->y = y->u.n;
        if (z) p->z = z->u.n;
    }
}

void op_move_to(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec vs = need_verts(c, "moveTo");
    const value *t = opt(c, "target");
    v3 target = t->k == V_STR ? c->cursor : av_vec3(t);
    v3 pv = sel_pivot_point(c, opt_str(c, "pivot", "median"), vs.a, vs.n), d = v3_sub(target, pv);
    int i;
    for (i = 0; i < vs.n; i++) m->co[vs.a[i]] = v3_add(m->co[vs.a[i]], d);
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
