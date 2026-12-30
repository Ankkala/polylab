/* Selection operations (spec/operations.md, "Selection"). */
#include "ops.h"
#include "topo.h"

#include <stdio.h>

static const char *kind_name(int kind, int n) {
    if (kind == K_FACE) return n == 1 ? "face" : "faces";
    if (kind == K_EDGE) return n == 1 ? "edge" : "edges";
    return n == 1 ? "vertex" : "vertices";
}

/* Current selection converted to `kind`, as a flag array over that kind's elements (edges are
 * adjacency edge indices). */
static uint8_t *current_as(pl_ctx *c, int kind) {
    mesh *m = &c->m;
    int n = kind == K_FACE ? m->nf : kind == K_VERT ? m->nv : m->ne, i;
    uint8_t *on = PL_NEW(&c->scratch, uint8_t, n + 1);
    ivec l;
    mesh_adj(m);
    if (kind == K_FACE) l = sel_face_list(m, &c->scratch);
    else if (kind == K_VERT) l = sel_vert_list(m, &c->scratch);
    else l = sel_edge_list(m, &c->scratch);
    for (i = 0; i < l.n; i++) on[l.a[i]] = 1;
    return on;
}

/* Apply a computed set with add/sub/and/expect/allowEmpty, and make it the selection. */
static void commit(pl_ctx *c, int kind, uint8_t *hit, const char *what) {
    mesh *m = &c->m;
    int n = kind == K_FACE ? m->nf : kind == K_VERT ? m->nv : m->ne, i, cnt = 0;
    const value *add = opt(c, "add"), *sub = NULL, *and_ = NULL, *ex = opt(c, "expect"), *ae = NULL;
    int nops, pi;
    const opdef *d = &ops_table(&nops)[c->cur->op];
    pi = op_param_index(d, "sub");
    if (pi >= 0) sub = opt(c, "sub");
    pi = op_param_index(d, "and");
    if (pi >= 0) and_ = opt(c, "and");
    pi = op_param_index(d, "allowEmpty");
    if (pi >= 0) ae = opt(c, "allowEmpty");
    if ((add && add->u.b) + (sub && sub->u.b) + (and_ && and_->u.b) > 1)
        pl_fail(c, "arguments", "use only one of add, sub and and");
    if ((add && add->u.b) || (sub && sub->u.b) || (and_ && and_->u.b)) {
        uint8_t *cur = current_as(c, kind);
        for (i = 0; i < n; i++) {
            if (add && add->u.b) hit[i] = hit[i] || cur[i];
            else if (sub && sub->u.b) hit[i] = cur[i] && !hit[i];
            else hit[i] = cur[i] && hit[i];
        }
    }
    for (i = 0; i < n; i++) cnt += hit[i] != 0;
    if (ex && cnt != (int)ex->u.n) {
        int *items = PL_NEW(&c->scratch, int, 2 * cnt + 2), k = 0;
        plob_diag *dg;
        for (i = 0; i < n; i++)
            if (hit[i]) {
                if (kind == K_EDGE) {
                    items[2 * k] = m->ev[2 * i];
                    items[2 * k + 1] = m->ev[2 * i + 1];
                } else items[k] = i;
                k++;
            }
        dg = pl_diag(c, PLOB_ERROR, "expect", "%s expected %d %s and found %d", what, (int)ex->u.n,
                     kind_name(kind, (int)ex->u.n), cnt);
        pl_diag_elems(c, dg, kind, items, k);
        /* leave the found set selected so the render shows it */
        sel_clear(m, kind);
        if (kind == K_EDGE) sel_edges(m, &c->scratch, items, k);
        else
            for (i = 0; i < k; i++) {
                if (kind == K_FACE) m->fsel[items[i]] = 1;
                else m->vsel[items[i]] = 1;
            }
        longjmp(c->jb, 1);
    }
    if (cnt == 0 && !(ae && ae->u.b) && !(sub && sub->u.b))
        pl_fail(c, "empty-selection", "%s selected nothing (allowEmpty: true if that is intended)", what);
    sel_clear(m, kind);
    if (kind == K_EDGE) {
        int *pairs = PL_NEW(&c->scratch, int, 2 * cnt + 2), k = 0;
        for (i = 0; i < n; i++)
            if (hit[i]) {
                pairs[2 * k] = m->ev[2 * i];
                pairs[2 * k + 1] = m->ev[2 * i + 1];
                k++;
            }
        sel_edges(m, &c->scratch, pairs, k);
    } else {
        for (i = 0; i < n; i++)
            if (hit[i]) {
                if (kind == K_FACE) m->fsel[i] = 1;
                else m->vsel[i] = 1;
            }
    }
}

/* ------------------------------------------------------------------ distances for `near` */

double point_seg_dist2(v3 p, v3 a, v3 b) {
    v3 ab = v3_sub(b, a);
    double l2 = v3_len2(ab), t;
    if (l2 == 0) return v3_len2(v3_sub(p, a));
    t = v3_dot(v3_sub(p, a), ab) / l2;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    return v3_len2(v3_sub(p, v3_lerp(a, b, t)));
}

/* Squared distance from p to triangle abc (closest point by regions). */
double point_tri_dist2(v3 p, v3 a, v3 b, v3 c) {
    v3 ab = v3_sub(b, a), ac = v3_sub(c, a), n = v3_cross(ab, ac);
    double nl2 = v3_len2(n);
    /* one with its corners in a row, as a face with three on a side can be split into, has no inside:
     * rounding gives it a normal, and all of its line would count as in it */
    if (nl2 > 1e-12 * v3_len2(ab) * v3_len2(ac)) {
        /* inside test via barycentric signs of the projection */
        v3 ap = v3_sub(p, a), bp = v3_sub(p, b), cp = v3_sub(p, c);
        double s0 = v3_dot(v3_cross(v3_sub(b, a), ap), n);
        double s1 = v3_dot(v3_cross(v3_sub(c, b), bp), n);
        double s2 = v3_dot(v3_cross(v3_sub(a, c), cp), n);
        if (s0 >= 0 && s1 >= 0 && s2 >= 0) {
            double d = v3_dot(ap, n);
            return d * d / nl2;
        }
    }
    {
        double d0 = point_seg_dist2(p, a, b), d1 = point_seg_dist2(p, b, c), d2 = point_seg_dist2(p, c, a);
        double d = d0 < d1 ? d0 : d1;
        return d < d2 ? d : d2;
    }
}

double point_face_dist2(pl_ctx *c, v3 p, int f) {
    mesh *m = &c->m;
    int *t = PL_NEW(&c->scratch, int, 3 * m->fn[f]);
    int nt = triangulate_face(m, f, t, &c->scratch), i;
    double best = -1;
    for (i = 0; i < nt; i++) {
        double d = point_tri_dist2(p, m->co[mesh_fv(m, f, t[3 * i])], m->co[mesh_fv(m, f, t[3 * i + 1])],
                                   m->co[mesh_fv(m, f, t[3 * i + 2])]);
        if (best < 0 || d < best) best = d;
    }
    return best < 0 ? v3_len2(v3_sub(p, mesh_face_center(m, f))) : best;
}

static double elem_dist2(pl_ctx *c, int kind, int i, v3 p) {
    mesh *m = &c->m;
    if (kind == K_VERT) return v3_len2(v3_sub(p, m->co[i]));
    if (kind == K_EDGE) return point_seg_dist2(p, m->co[m->ev[2 * i]], m->co[m->ev[2 * i + 1]]);
    return point_face_dist2(c, p, i);
}

/* For each point, the nearest candidate joins `out`: the lowest index on ties, or with all_ties
 * every candidate as near as the nearest (2.18, NearestAll). */
static void nearest(pl_ctx *c, int kind, const uint8_t *cand, int n, const value *pts, uint8_t *out, int all_ties) {
    pl_arena *A = &c->scratch;
    pl_mark mk = pl_arena_mark(A);
    double *d = PL_NEW(A, double, n + 1);
    int k, i;
    for (k = 0; k < pts->u.l->n; k++) {
        v3 p = av_vec3(&pts->u.l->items[k]);
        double best = -1;
        int bi = -1;
        for (i = 0; i < n; i++) {
            if (!cand[i]) continue;
            d[i] = elem_dist2(c, kind, i, p);
            if (bi < 0 || d[i] < best) {
                best = d[i];
                bi = i;
            }
        }
        if (bi < 0) continue;
        if (!all_ties) {
            out[bi] = 1;
            continue;
        }
        for (i = 0; i < n; i++)
            if (cand[i] && d[i] <= best * (1 + 1e-9) + 1e-12) out[i] = 1;
    }
    pl_arena_reset(A, mk);
}

/* When p is on an element that isn't a candidate, and off the nearest of those: a mistake more often than not. */
static void warn_unselected(pl_ctx *c, const char *op, int kind, const uint8_t *cand, const uint8_t *hit, int n, v3 p) {
    int i, on = -1;
    double d = -1;
    plob_diag *w;
    for (i = 0; i < n && d < 0; i++)
        if (hit[i]) d = elem_dist2(c, kind, i, p);
    if (d <= 1e-12) return;
    for (i = 0; i < n && on < 0; i++)
        if (!cand[i] && elem_dist2(c, kind, i, p) <= 1e-12) on = i;
    if (on < 0) return;
    w = pl_diag(c, PLOB_WARNING, "near-unselected",
                "%s near: the %s at [%g, %g, %g] isn't selected; this works on the nearest selected one, %.3g away (select.none for any)", op,
                kind == K_VERT ? "vertex" : "face", p.x, p.y, p.z, dm_sqrt(d));
    pl_diag_elems(c, w, kind, &on, 1);
}

/* The faces or vertices of `el` nearest each of the points, one point's after another's, and in `of`
 * whose each is; one can't be nearest to two of them. */
ivec pl_near_each(pl_ctx *c, const char *op, int kind, const ivec *el, const value *pts, ivec *of) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int n = kind == K_VERT ? m->nv : m->nf, *taken = PL_NEW(A, int, n + 1), i, k;
    uint8_t *cand = PL_NEW(A, uint8_t, n + 1);
    ivec out;
    memset(&out, 0, sizeof out);
    memset(of, 0, sizeof *of);
    for (i = 0; i < el->n; i++) cand[el->a[i]] = 1;
    for (k = 0; k < pts->u.l->n; k++) {
        uint8_t *hit = PL_NEW(A, uint8_t, n + 1);
        value one = *pts;
        vlist l = *pts->u.l;
        l.items = pts->u.l->items + k;
        l.n = 1;
        one.u.l = &l;
        nearest(c, kind, cand, n, &one, hit, 1);
        warn_unselected(c, op, kind, cand, hit, n, av_vec3(&l.items[0]));
        for (i = 0; i < n; i++) {
            if (!hit[i]) continue;
            if (taken[i]) {
                plob_diag *d = pl_diag(c, PLOB_ERROR, "arguments", "%s near: points %d and %d are nearest to the same %s", op, taken[i], k + 1,
                                       kind == K_VERT ? "vertex" : "face");
                pl_diag_elems(c, d, kind, &i, 1);
                longjmp(c->jb, 1);
            }
            taken[i] = k + 1;
            iv_push(A, &out, i);
            iv_push(A, of, k);
        }
    }
    return out;
}

/* The vertices a step with near: works on: of the selected vertices, or of all when no vertices are. */
ivec pl_verts_near(pl_ctx *c, const char *op, const value *pts, ivec *of) {
    ivec vs;
    int i;
    if (c->m.selkind == K_VERT && sel_count(&c->m) > 0) {
        vs = need_verts(c, op);
    } else {
        memset(&vs, 0, sizeof vs);
        for (i = 0; i < c->m.nv; i++) iv_push(&c->scratch, &vs, i);
    }
    return pl_near_each(c, op, K_VERT, &vs, pts, of);
}

/* ------------------------------------------------------------------ query selections */

/* Drops the candidates the step's where: predicate doesn't hold for: elements of a kind, or with `uv` texels,
 * two numbers each. */
void pl_run_where(pl_ctx *c, int kind, uint8_t *cand, int n, const double *uv) {
    const value *w = opt(c, "where");
    jmp_buf jb;
    char err[1024];
    pl_eval E;
    int i;
    volatile int vi = 0;
    if (!w) return;
    E = pl_run_eval(c, &jb, err);
    if (setjmp(jb) != 0) {
        plob_diag *d;
        E.err_line = E.err_line ? E.err_line : c->cur->line;
        d = pl_diag(c, PLOB_ERROR, E.err_code ? E.err_code : "type", "%s", E.err);
        if (E.err_line) {
            d->line = E.err_line;
            d->col = E.err_col;
        }
        longjmp(c->jb, 1);
    }
    for (i = vi; i < n; i++) {
        pl_mark mk;
        vi = i;
        if (!cand[i]) continue;
        mk = pl_arena_mark(&c->scratch);
        if (uv) cand[i] = (uint8_t)pl_truthy_texel(&E, *w, uv[2 * i], uv[2 * i + 1], c->cur->line, c->cur->col);
        else cand[i] = (uint8_t)pl_truthy_pred(&E, *w, kind, i, c->cur->line, c->cur->col);
        pl_arena_reset(&c->scratch, mk);
    }
}

/* The faces with any of the tags in a list of names, as a mask. */
static uint8_t *tagged_faces(pl_ctx *c, const value *names) {
    const mesh *m = &c->m;
    uint8_t *has = PL_NEW(&c->scratch, uint8_t, m->nf + 1);
    int i, f;
    for (i = 0; i < names->u.l->n; i++) {
        const char *name = names->u.l->items[i].u.s;
        int t = pl_tag(c, name, 0);
        if (t < 0) pl_fail(c, "unknown-tag", "no face has ever been tagged '%s'", name);
        for (f = 0; f < m->nf; f++) has[f] |= (uint8_t)mesh_face_has_tag(m, f, t);
    }
    return has;
}

void op_select_faces(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    uint8_t *cand = PL_NEW(&c->scratch, uint8_t, m->nf + 1);
    const value *nv = opt(c, "normal"), *tag = opt(c, "tag"), *mat = opt(c, "material"), *sides = opt(c, "sides");
    const value *near = opt(c, "near");
    int i;
    double cs = dm_cosd(opt_num(c, "tol", 5));
    const uint8_t *tagged = tag ? tagged_faces(c, tag) : NULL;
    int mi = -1;
    if (mat) {
        for (i = 0; i < c->nmats; i++)
            if (!strcmp(c->mats[i], mat->u.s)) mi = i;
        if (mi < 0) pl_fail(c, "unknown-material", "no material '%s' has been used or defined", mat->u.s);
    }
    mesh_adj(m);
    for (i = 0; i < m->nf; i++) {
        int ok = 1;
        if (nv) { /* any of the directions */
            v3 fn = mesh_face_normal(m, i);
            int k;
            for (k = 0, ok = 0; k < nv->u.l->n && !ok; k++) ok = !(v3_dot(fn, av_dir(&nv->u.l->items[k])) < cs);
        }
        if (ok && tag && !tagged[i]) ok = 0;
        if (ok && mat && m->fmat[i] != mi) ok = 0;
        if (ok && sides && m->fn[i] != (int)sides->u.n) ok = 0;
        cand[i] = (uint8_t)ok;
    }
    pl_run_where(c, K_FACE, cand, m->nf, NULL);
    if (near) {
        uint8_t *hit = PL_NEW(&c->scratch, uint8_t, m->nf + 1);
        nearest(c, K_FACE, cand, m->nf, near, hit, 1);
        cand = hit;
    }
    commit(c, K_FACE, cand, "select.faces");
}

void op_select_edges(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    uint8_t *cand;
    const value *axis = opt(c, "axis"), *bd = opt(c, "boundary"), *sharp = opt(c, "sharp"), *ang = opt(c, "angle");
    const value *tag = opt(c, "tag"), *near = opt(c, "near");
    const uint8_t *tagged = tag ? tagged_faces(c, tag) : NULL;
    int e;
    mesh_adj(m);
    cand = PL_NEW(&c->scratch, uint8_t, m->ne + 1);
    for (e = 0; e < m->ne; e++) {
        int a0 = m->ev[2 * e], b0 = m->ev[2 * e + 1], ok = 1, nf = mesh_edge_nfaces(m, e), k;
        if (axis) {
            v3 dd = v3_norm(v3_sub(m->co[b0], m->co[a0]));
            int ax = av_axis(axis);
            if (dm_abs(v3_comp(dd, ax)) < 0.9998477) ok = 0; /* within 1 degree */
        }
        if (ok && bd && (nf == 1) != bd->u.b) ok = 0;
        if (ok && sharp && ((mesh_edge_flags(m, a0, b0) & EA_SHARP) != 0) != sharp->u.b) ok = 0;
        if (ok && ang) {
            if (nf != 2) ok = 0;
            else {
                double dd = v3_dot(mesh_face_normal(m, m->ef[m->ef_off[e]]), mesh_face_normal(m, m->ef[m->ef_off[e] + 1]));
                if (dd > 1) dd = 1;
                if (dd < -1) dd = -1;
                if (!(dm_acosd(dd) > ang->u.n)) ok = 0;
            }
        }
        if (ok && tag) {
            int any = 0;
            for (k = m->ef_off[e]; k < m->ef_off[e + 1]; k++) any |= tagged[m->ef[k]];
            ok = any;
        }
        cand[e] = (uint8_t)ok;
    }
    pl_run_where(c, K_EDGE, cand, m->ne, NULL);
    if (near) {
        uint8_t *hit = PL_NEW(&c->scratch, uint8_t, m->ne + 1);
        nearest(c, K_EDGE, cand, m->ne, near, hit, 1);
        cand = hit;
    }
    commit(c, K_EDGE, cand, "select.edges");
}

void op_select_verts(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    uint8_t *cand = PL_NEW(&c->scratch, uint8_t, m->nv + 1);
    const value *tag = opt(c, "tag"), *near = opt(c, "near");
    const uint8_t *tagged = tag ? tagged_faces(c, tag) : NULL;
    int v, k;
    mesh_adj(m);
    for (v = 0; v < m->nv; v++) {
        int ok = 1;
        if (tag) {
            int any = 0;
            for (k = m->vf_off[v]; k < m->vf_off[v + 1]; k++) any |= tagged[m->vf[k]];
            ok = any;
        }
        cand[v] = (uint8_t)ok;
    }
    pl_run_where(c, K_VERT, cand, m->nv, NULL);
    if (near) {
        uint8_t *hit = PL_NEW(&c->scratch, uint8_t, m->nv + 1);
        nearest(c, K_VERT, cand, m->nv, near, hit, 1);
        cand = hit;
    }
    commit(c, K_VERT, cand, "select.verts");
}

void op_select_tagged(pl_ctx *c, const value *a, const uint8_t *g) {
    commit(c, K_FACE, tagged_faces(c, &a[0]), "select.tagged");
}

void op_select_last(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    const char *name = opt_str(c, "group", "");
    int i, k;
    for (i = 0; i < c->ngroups; i++)
        if (!strcmp(c->groups[i].name, name)) break;
    if (i == c->ngroups) {
        char buf[300];
        size_t len = 0;
        buf[0] = 0;
        for (k = 0; k < c->ngroups; k++) len += (size_t)snprintf(buf + len, sizeof buf - len, "%s'%s'", k ? ", " : "", c->groups[k].name);
        if (c->ngroups) pl_fail(c, "unknown-group", "the previous operation made no group '%s' (it made %s)", name, buf);
        pl_fail(c, "unknown-group", "no group '%s': select.last reads groups made by the last modeling operation", name);
    }
    {
        group *gr = &c->groups[i];
        mesh_adj(m);
        if (gr->kind == K_EDGE) {
            uint8_t *hit = PL_NEW(&c->scratch, uint8_t, m->ne + 1);
            for (k = 0; k < gr->items.n / 2; k++) {
                int e = mesh_edge(m, gr->items.a[2 * k], gr->items.a[2 * k + 1]);
                if (e >= 0) hit[e] = 1;
            }
            commit(c, K_EDGE, hit, "select.last");
        } else {
            int n = gr->kind == K_FACE ? m->nf : m->nv;
            uint8_t *hit = PL_NEW(&c->scratch, uint8_t, n + 1);
            for (k = 0; k < gr->items.n; k++)
                if (gr->items.a[k] < n) hit[gr->items.a[k]] = 1;
            commit(c, gr->kind, hit, "select.last");
        }
    }
}

void op_select_all(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    const char *mode = opt_str(c, "mode", "face");
    int i;
    mesh_adj(m);
    if (!strcmp(mode, "face")) {
        sel_clear(m, K_FACE);
        for (i = 0; i < m->nf; i++) m->fsel[i] = 1;
    } else if (!strcmp(mode, "vert")) {
        sel_clear(m, K_VERT);
        for (i = 0; i < m->nv; i++) m->vsel[i] = 1;
    } else {
        int *pairs = PL_NEW(&c->scratch, int, 2 * m->ne + 2);
        for (i = 0; i < 2 * m->ne; i++) pairs[i] = m->ev[i];
        sel_edges(m, &c->scratch, pairs, m->ne);
    }
}

void op_select_none(pl_ctx *c, const value *a, const uint8_t *g) {
    sel_clear(&c->m, c->m.selkind);
}

void op_select_invert(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    int kind = m->selkind, i;
    uint8_t *cur = current_as(c, kind);
    int n = kind == K_FACE ? m->nf : kind == K_VERT ? m->nv : m->ne;
    for (i = 0; i < n; i++) cur[i] = !cur[i];
    sel_clear(m, kind);
    if (kind == K_EDGE) {
        int *pairs = PL_NEW(&c->scratch, int, 2 * n + 2), k = 0;
        for (i = 0; i < n; i++)
            if (cur[i]) {
                pairs[2 * k] = m->ev[2 * i];
                pairs[2 * k + 1] = m->ev[2 * i + 1];
                k++;
            }
        sel_edges(m, &c->scratch, pairs, k);
    } else
        for (i = 0; i < n; i++)
            if (cur[i]) {
                if (kind == K_FACE) m->fsel[i] = 1;
                else m->vsel[i] = 1;
            }
}

static void set_kind_flags(pl_ctx *c, int kind, const uint8_t *on) {
    mesh *m = &c->m;
    int i, n = kind == K_FACE ? m->nf : kind == K_VERT ? m->nv : m->ne;
    sel_clear(m, kind);
    if (kind == K_EDGE) {
        int *pairs = PL_NEW(&c->scratch, int, 2 * n + 2), k = 0;
        for (i = 0; i < n; i++)
            if (on[i]) {
                pairs[2 * k] = m->ev[2 * i];
                pairs[2 * k + 1] = m->ev[2 * i + 1];
                k++;
            }
        sel_edges(m, &c->scratch, pairs, k);
        return;
    }
    for (i = 0; i < n; i++)
        if (on[i]) {
            if (kind == K_FACE) m->fsel[i] = 1;
            else m->vsel[i] = 1;
        }
}

void op_select_mode(pl_ctx *c, const value *a, const uint8_t *g) {
    const char *mode = opt_str(c, "mode", "face");
    int kind = !strcmp(mode, "face") ? K_FACE : !strcmp(mode, "edge") ? K_EDGE : K_VERT;
    uint8_t *on = current_as(c, kind);
    set_kind_flags(c, kind, on);
}

/* Linked: everything connected (through edges) to the selection, in the selection's kind. */
void op_select_linked(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    int *island, i, kind = m->selkind, k;
    ivec vs = sel_vert_list(m, &c->scratch);
    int n = vert_islands(c, &island);
    uint8_t *isl = PL_NEW(&c->scratch, uint8_t, n + 1), *on;
    if (vs.n == 0) pl_fail(c, "selection", "select.linked needs a selection to grow from");
    for (i = 0; i < vs.n; i++) isl[island[vs.a[i]]] = 1;
    mesh_adj(m);
    if (kind == K_FACE) {
        on = PL_NEW(&c->scratch, uint8_t, m->nf + 1);
        for (i = 0; i < m->nf; i++) on[i] = isl[island[mesh_fv(m, i, 0)]];
    } else if (kind == K_VERT) {
        on = PL_NEW(&c->scratch, uint8_t, m->nv + 1);
        for (i = 0; i < m->nv; i++) on[i] = isl[island[i]];
    } else {
        on = PL_NEW(&c->scratch, uint8_t, m->ne + 1);
        for (i = 0; i < m->ne; i++) on[i] = isl[island[m->ev[2 * i]]];
    }
    (void)k;
    set_kind_flags(c, kind, on);
}

/* Grow / shrink by one ring of neighbours per step (faces and edges through shared vertices). */
static void grow(pl_ctx *c, int steps, int shrink) {
    mesh *m = &c->m;
    int kind = m->selkind, s, i, k;
    mesh_adj(m);
    for (s = 0; s < steps; s++) {
        uint8_t *cur = current_as(c, kind);
        uint8_t *vin = PL_NEW(&c->scratch, uint8_t, m->nv + 1);   /* vertex touched by selection */
        uint8_t *vout = PL_NEW(&c->scratch, uint8_t, m->nv + 1);  /* vertex touched by unselected */
        int n = kind == K_FACE ? m->nf : kind == K_VERT ? m->nv : m->ne;
        uint8_t *next = PL_NEW(&c->scratch, uint8_t, n + 1);
        if (kind == K_FACE) {
            for (i = 0; i < m->nf; i++)
                for (k = 0; k < m->fn[i]; k++) (cur[i] ? vin : vout)[mesh_fv(m, i, k)] = 1;
            for (i = 0; i < m->nf; i++) {
                int touch_in = 0, touch_out = 0;
                for (k = 0; k < m->fn[i]; k++) {
                    touch_in |= vin[mesh_fv(m, i, k)];
                    touch_out |= vout[mesh_fv(m, i, k)];
                }
                next[i] = shrink ? (cur[i] && !touch_out) : (cur[i] || touch_in);
            }
        } else if (kind == K_VERT) {
            for (i = 0; i < m->ne; i++) {
                int a0 = m->ev[2 * i], b0 = m->ev[2 * i + 1];
                if (cur[a0] && !cur[b0]) {
                    vin[b0] = 1;
                    vout[a0] = 1;
                }
                if (cur[b0] && !cur[a0]) {
                    vin[a0] = 1;
                    vout[b0] = 1;
                }
            }
            for (i = 0; i < m->nv; i++) next[i] = shrink ? (cur[i] && !vout[i]) : (cur[i] || vin[i]);
        } else {
            for (i = 0; i < m->ne; i++) (cur[i] ? vin : vout)[m->ev[2 * i]] = (cur[i] ? vin : vout)[m->ev[2 * i + 1]] = 1;
            for (i = 0; i < m->ne; i++) {
                int a0 = m->ev[2 * i], b0 = m->ev[2 * i + 1];
                next[i] = shrink ? (cur[i] && !vout[a0] && !vout[b0]) : (cur[i] || vin[a0] || vin[b0]);
            }
        }
        set_kind_flags(c, kind, next);
    }
}

void op_select_grow(pl_ctx *c, const value *a, const uint8_t *g) {
    int steps = opt_int(c, "steps", 1);
    if (steps < 1) pl_fail(c, "arguments", "steps must be at least 1");
    if (sel_count(&c->m) == 0) pl_fail(c, "selection", "select.grow needs a selection to grow");
    grow(c, steps, 0);
}

void op_select_shrink(pl_ctx *c, const value *a, const uint8_t *g) {
    int steps = opt_int(c, "steps", 1);
    if (steps < 1) pl_fail(c, "arguments", "steps must be at least 1");
    if (sel_count(&c->m) == 0) pl_fail(c, "selection", "select.shrink needs a selection");
    grow(c, steps, 1);
}

/* Border edges of the selected face regions: edges with exactly one selected face. */
void op_select_boundary(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = need_faces(c, "select.boundary");
    uint8_t *fon = PL_NEW(&c->scratch, uint8_t, m->nf + 1), *on;
    int i, e, k;
    for (i = 0; i < fs.n; i++) fon[fs.a[i]] = 1;
    mesh_adj(m);
    on = PL_NEW(&c->scratch, uint8_t, m->ne + 1);
    for (e = 0; e < m->ne; e++) {
        int cnt = 0;
        for (k = m->ef_off[e]; k < m->ef_off[e + 1]; k++) cnt += fon[m->ef[k]];
        on[e] = cnt == 1;
    }
    set_kind_flags(c, K_EDGE, on);
}

/* ------------------------------------------------------------------ loops and rings */

/* The edge across a quad from edge e (sharing no vertex), or -1. */
static int opposite_in_quad(mesh *m, int f, int e) {
    int k, a0 = m->ev[2 * e], b0 = m->ev[2 * e + 1];
    if (m->fn[f] != 4) return -1;
    for (k = 0; k < 4; k++) {
        int p = mesh_fv(m, f, k), q = mesh_fv(m, f, (k + 1) % 4);
        if (p != a0 && p != b0 && q != a0 && q != b0) return mesh_edge(m, p, q);
    }
    return -1;
}

static void walk_ring(mesh *m, int e0, uint8_t *on) {
    int dir;
    on[e0] = 1;
    for (dir = 0; dir < 2; dir++) {
        int e = e0, prevf = -1;
        if (mesh_edge_nfaces(m, e0) <= dir) continue;
        prevf = -1;
        {
            int f = m->ef[m->ef_off[e0] + dir];
            for (;;) {
                int o = opposite_in_quad(m, f, e), k, nf = -1;
                if (o < 0 || on[o]) break;
                on[o] = 1;
                for (k = m->ef_off[o]; k < m->ef_off[o + 1]; k++)
                    if (m->ef[k] != f) nf = m->ef[k];
                if (nf < 0 || mesh_edge_nfaces(m, o) != 2) break;
                prevf = f;
                f = nf;
                e = o;
            }
        }
        (void)prevf;
    }
}

/* At vertex v reached through edge e: for a border edge e, the one other border edge at v (when
 * there is exactly one); otherwise, at a vertex with exactly 4 edges, the one edge that shares
 * no face with e. */
static int loop_next(mesh *m, int v, int e) {
    int nve = m->ve_off[v + 1] - m->ve_off[v], k, j;
    if (mesh_edge_nfaces(m, e) == 1) {
        int found = -1, cnt = 0;
        for (k = m->ve_off[v]; k < m->ve_off[v + 1]; k++) {
            int o = m->ve[k];
            if (o != e && mesh_edge_nfaces(m, o) == 1) {
                found = o;
                cnt++;
            }
        }
        return cnt == 1 ? found : -1;
    }
    if (nve != 4) return -1;
    for (k = m->ve_off[v]; k < m->ve_off[v + 1]; k++) {
        int o = m->ve[k], shares = 0;
        if (o == e) continue;
        for (j = m->ef_off[o]; j < m->ef_off[o + 1]; j++) {
            int i2;
            for (i2 = m->ef_off[e]; i2 < m->ef_off[e + 1]; i2++)
                if (m->ef[j] == m->ef[i2]) shares = 1;
        }
        if (!shares) return o;
    }
    return -1;
}

static void walk_loop(mesh *m, int e0, uint8_t *on) {
    int end;
    on[e0] = 1;
    for (end = 0; end < 2; end++) {
        int e = e0, v = m->ev[2 * e0 + end];
        for (;;) {
            int o = loop_next(m, v, e);
            if (o < 0 || on[o]) break;
            on[o] = 1;
            v = m->ev[2 * o] == v ? m->ev[2 * o + 1] : m->ev[2 * o];
            e = o;
        }
    }
}

static void loop_or_ring(pl_ctx *c, int ring) {
    mesh *m = &c->m;
    const value *near = opt(c, "near");
    uint8_t *all = PL_NEW(&c->scratch, uint8_t, m->ne + 1), *pick, *on;
    int k, e;
    mesh_adj(m);
    if (m->ne == 0) pl_fail(c, "selection", "the mesh has no edges");
    for (e = 0; e < m->ne; e++) all[e] = 1;
    pick = PL_NEW(&c->scratch, uint8_t, m->ne + 1);
    nearest(c, K_EDGE, all, m->ne, near, pick, 0);
    on = PL_NEW(&c->scratch, uint8_t, m->ne + 1);
    for (k = 0; k < m->ne; k++)
        if (pick[k]) {
            if (ring) walk_ring(m, k, on);
            else walk_loop(m, k, on);
        }
    commit(c, K_EDGE, on, ring ? "select.ring" : "select.loop");
}

void op_select_loop(pl_ctx *c, const value *a, const uint8_t *g) { loop_or_ring(c, 0); }
void op_select_ring(pl_ctx *c, const value *a, const uint8_t *g) { loop_or_ring(c, 1); }
