/* Cutting operations: loop cut, subdivide, bisect, Catmull-Clark subsurf. */
#include "ops.h"
#include "topo.h"

/* ------------------------------------------------------------------ quad rings */

typedef struct qring {
    int closed;
    ivec ea, eb;  /* ring edges, oriented: ea[i+1] is joined to ea[i] by a side edge */
    ivec faces;   /* faces[i] lies between edge i and edge i + 1 (mod n when closed) */
} qring;

/* In quad f containing edge {A, B}: the opposite edge, oriented to match (A', B'). */
static int quad_opposite(mesh *m, int f, int A, int B, int *A2, int *B2) {
    int k;
    if (m->fn[f] != 4) return 0;
    for (k = 0; k < 4; k++) {
        int p = mesh_fv(m, f, k), q = mesh_fv(m, f, (k + 1) % 4);
        if (p == A && q == B) {
            *A2 = mesh_fv(m, f, (k + 3) % 4);
            *B2 = mesh_fv(m, f, (k + 2) % 4);
            return 1;
        }
        if (p == B && q == A) {
            *A2 = mesh_fv(m, f, (k + 2) % 4);
            *B2 = mesh_fv(m, f, (k + 3) % 4);
            return 1;
        }
    }
    return 0;
}

static int other_face(mesh *m, int e, int f) {
    if (mesh_edge_nfaces(m, e) != 2) return -1;
    return m->ef[m->ef_off[e]] == f ? m->ef[m->ef_off[e] + 1] : m->ef[m->ef_off[e]];
}

/* Walk one direction from edge (A, B) through face f; appends edges and faces. Returns 1 when the
 * walk came back to the start edge (closed ring). */
static int ring_walk(mesh *m, pl_arena *A_, int A, int B, int f, int e0, ivec *ea, ivec *eb, ivec *faces) {
    while (f >= 0) {
        int A2, B2, e;
        if (!quad_opposite(m, f, A, B, &A2, &B2)) break;
        e = mesh_edge(m, A2, B2);
        iv_push(A_, faces, f);
        if (e == e0) return 1;
        iv_push(A_, ea, A2);
        iv_push(A_, eb, B2);
        f = other_face(m, e, f);
        A = A2;
        B = B2;
        if (ea->n > m->ne + 1) break; /* safety */
    }
    return 0;
}

static qring ring_at(mesh *m, pl_arena *A, int e0) {
    qring r;
    ivec ea2, eb2, f2;
    int a0 = m->ev[2 * e0], b0 = m->ev[2 * e0 + 1], i;
    int f0 = mesh_edge_nfaces(m, e0) > 0 ? m->ef[m->ef_off[e0]] : -1;
    int f1 = mesh_edge_nfaces(m, e0) == 2 ? m->ef[m->ef_off[e0] + 1] : -1;
    memset(&r, 0, sizeof r);
    memset(&ea2, 0, sizeof ea2);
    memset(&eb2, 0, sizeof eb2);
    memset(&f2, 0, sizeof f2);
    iv_push(A, &r.ea, a0);
    iv_push(A, &r.eb, b0);
    r.closed = ring_walk(m, A, a0, b0, f0, e0, &r.ea, &r.eb, &r.faces);
    if (r.closed || f1 < 0) return r;
    /* the other direction, then prepend it reversed */
    ring_walk(m, A, a0, b0, f1, e0, &ea2, &eb2, &f2);
    if (ea2.n == 0 && f2.n == 0) return r;
    {
        qring o;
        memset(&o, 0, sizeof o);
        for (i = ea2.n - 1; i >= 0; i--) {
            iv_push(A, &o.ea, ea2.a[i]);
            iv_push(A, &o.eb, eb2.a[i]);
        }
        /* faces: f2 has one face per step; the last one (if the walk ended in a non-quad) isn't
         * between two ring edges */
        for (i = ea2.n - 1; i >= 0; i--) iv_push(A, &o.faces, f2.a[i]);
        for (i = 0; i < r.ea.n; i++) {
            iv_push(A, &o.ea, r.ea.a[i]);
            iv_push(A, &o.eb, r.eb.a[i]);
        }
        for (i = 0; i < r.faces.n; i++) iv_push(A, &o.faces, r.faces.a[i]);
        return o;
    }
}

/* Cut a ring: params[i*ncut + j] is the j-th cut's position along ring edge i (A -> B), already
 * ascending in j. `axis` >= 0 snaps the new vertices' coordinate on that axis to `val`. New loop
 * edges are appended to `newedges` (pairs). */
static void cut_ring(pl_ctx *c, const qring *r, const double *params, int ncut, int axis, double val, ivec *newedges) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int ne = r->ea.n, i, j;
    int *pts = PL_NEW(A, int, ne * ncut + 1);
    int nfaces = r->closed ? ne : ne - 1;
    for (i = 0; i < ne; i++) {
        v3 pa = m->co[r->ea.a[i]], pb = m->co[r->eb.a[i]];
        for (j = 0; j < ncut; j++) {
            v3 p = v3_lerp(pa, pb, params[i * ncut + j]);
            if (axis >= 0) v3_setcomp(&p, axis, val);
            pts[i * ncut + j] = mesh_add_vert(m, p);
        }
    }
    for (i = 0; i < ne; i++) mesh_insert_edge_verts(m, A, r->ea.a[i], r->eb.a[i], pts + i * ncut, params + i * ncut, ncut);
    for (i = 0; i < nfaces && i < r->faces.n; i++) {
        int f = r->faces.a[i];
        ivec fam;
        memset(&fam, 0, sizeof fam);
        iv_push(A, &fam, f);
        for (j = 0; j < ncut; j++) {
            int u = pts[i * ncut + j], w = pts[((i + 1) % ne) * ncut + j], t, done = 0;
            for (t = 0; t < fam.n && !done; t++) {
                int g = fam.a[t], ku = mesh_face_corner(m, g, u), kw = mesh_face_corner(m, g, w);
                if (ku >= 0 && kw >= 0) {
                    iv_push(A, &fam, mesh_split_face(m, A, g, ku, kw));
                    done = 1;
                }
            }
            if (!done) pl_fail(c, "topology", "loopCut: internal error (no face to split)");
            iv_push(A, newedges, u);
            iv_push(A, newedges, w);
        }
    }
}

/* Vertices of the parts (islands) containing the given vertices. */
static uint8_t *loop_scope(pl_ctx *c, const ivec *vs) {
    mesh *m = &c->m;
    int *isl, n = vert_islands(c, &isl), i;
    uint8_t *on = PL_NEW(&c->scratch, uint8_t, n + 1), *scope = PL_NEW(&c->scratch, uint8_t, m->nv + 1);
    for (i = 0; i < vs->n; i++) on[isl[vs->a[i]]] = 1;
    for (i = 0; i < m->nv; i++) scope[i] = on[isl[i]];
    return scope;
}

void op_loop_cut(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    const value *planes[3], *near = opt(c, "near");
    int axis = -1, k, i, only_sel = opt_bool(c, "selected", 0);
    ivec newedges;
    uint8_t *scope = NULL;
    memset(&newedges, 0, sizeof newedges);
    planes[0] = opt(c, "x");
    planes[1] = opt(c, "y");
    planes[2] = opt(c, "z");
    for (k = 0; k < 3; k++)
        if (planes[k]) {
            if (axis >= 0) pl_fail(c, "arguments", "loopCut takes plane positions for one axis per step");
            axis = k;
        }
    ivec selvs;
    memset(&selvs, 0, sizeof selvs);
    if (only_sel) {
        selvs = need_verts(c, "loopCut selected: true");
        scope = loop_scope(c, &selvs);
    }
    mesh_adj(m);
    if (axis < 0) {
        int cuts = opt_int(c, "cuts", 1), e, best = -1;
        double bd = 0, *params;
        v3 p;
        qring r;
        if (!near) pl_fail(c, "arguments", "loopCut needs plane positions (x:, y: or z:) or `near` to pick a ring");
        if (cuts < 1 || cuts > 100) pl_fail(c, "arguments", "cuts must be 1..100");
        p = av_vec3(near);
        for (e = 0; e < m->ne; e++) {
            double d;
            v3 pa = m->co[m->ev[2 * e]], pb = m->co[m->ev[2 * e + 1]], ab = v3_sub(pb, pa);
            double l2 = v3_len2(ab), t = l2 > 0 ? v3_dot(v3_sub(p, pa), ab) / l2 : 0;
            if (mesh_edge_nfaces(m, e) == 0) continue;
            if (scope && !(scope[m->ev[2 * e]] && scope[m->ev[2 * e + 1]])) continue;
            if (t < 0) t = 0;
            if (t > 1) t = 1;
            d = v3_len2(v3_sub(p, v3_lerp(pa, pb, t)));
            if (best < 0 || d < bd) {
                bd = d;
                best = e;
            }
        }
        if (best < 0) pl_fail(c, "topology", "loopCut: no edge to cut");
        r = ring_at(m, A, best);
        params = PL_NEW(A, double, r.ea.n * cuts + 1);
        for (i = 0; i < r.ea.n; i++)
            for (k = 0; k < cuts; k++) params[i * cuts + k] = (double)(k + 1) / (cuts + 1);
        cut_ring(c, &r, params, cuts, -1, 0, &newedges);
    } else {
        const value *vals = planes[axis];
        double *vs = PL_NEW(A, double, vals->u.l->n + 1);
        int nvals = vals->u.l->n, vi;
        /* ascending */
        for (i = 0; i < nvals; i++) vs[i] = vals->u.l->items[i].u.n;
        for (i = 1; i < nvals; i++) {
            double x = vs[i];
            k = i - 1;
            while (k >= 0 && vs[k] > x) {
                vs[k + 1] = vs[k];
                k--;
            }
            vs[k + 1] = x;
        }
        for (vi = 0; vi < nvals; vi++) {
            double val = vs[vi];
            uint8_t *cand, *visited;
            int e, nr = 0, nc = 0;
            qring *rings;
            mesh_adj(m);
            if (only_sel) scope = loop_scope(c, &selvs); /* earlier cuts added vertices */
            cand = PL_NEW(A, uint8_t, m->ne + 1);
            visited = PL_NEW(A, uint8_t, m->ne + 1);
            for (e = 0; e < m->ne; e++) {
                double ca = v3_comp(m->co[m->ev[2 * e]], axis), cb = v3_comp(m->co[m->ev[2 * e + 1]], axis);
                if (mesh_edge_nfaces(m, e) == 0) continue;
                if (scope && !(scope[m->ev[2 * e]] && scope[m->ev[2 * e + 1]])) continue;
                if ((ca < val && cb > val) || (ca > val && cb < val)) {
                    cand[e] = 1;
                    nc++;
                }
            }
            if (near && nc) {
                v3 p = av_vec3(near);
                int best = -1;
                double bd = 0;
                for (e = 0; e < m->ne; e++) {
                    double d;
                    if (!cand[e]) continue;
                    {
                        v3 pa = m->co[m->ev[2 * e]], pb = m->co[m->ev[2 * e + 1]], ab = v3_sub(pb, pa);
                        double l2 = v3_len2(ab), t = l2 > 0 ? v3_dot(v3_sub(p, pa), ab) / l2 : 0;
                        if (t < 0) t = 0;
                        if (t > 1) t = 1;
                        d = v3_len2(v3_sub(p, v3_lerp(pa, pb, t)));
                    }
                    if (best < 0 || d < bd) {
                        bd = d;
                        best = e;
                    }
                }
                for (e = 0; e < m->ne; e++) cand[e] = 0;
                {
                    qring r = ring_at(m, A, best);
                    for (i = 0; i < r.ea.n; i++) cand[mesh_edge(m, r.ea.a[i], r.eb.a[i])] = 1;
                }
            }
            if (!nc) {
                char buf[32];
                dm_format(val, buf);
                pl_fail(c, "topology", "loopCut: no edges cross %c = %s", "xyz"[axis], buf);
            }
            rings = PL_NEW(A, qring, nc + 1);
            for (e = 0; e < m->ne; e++) {
                qring r;
                if (!cand[e] || visited[e]) continue;
                r = ring_at(m, A, e);
                for (i = 0; i < r.ea.n; i++) {
                    int re = mesh_edge(m, r.ea.a[i], r.eb.a[i]);
                    double ca = v3_comp(m->co[r.ea.a[i]], axis), cb = v3_comp(m->co[r.eb.a[i]], axis);
                    if (!((ca < val && cb > val) || (ca > val && cb < val))) {
                        char buf[32];
                        plob_diag *d;
                        int pair[2];
                        dm_format(val, buf);
                        d = pl_diag(c, PLOB_ERROR, "topology",
                                    "loopCut: the quad ring that crosses %c = %s leaves the plane (an edge of the ring doesn't cross it); "
                                    "use `near` to cut one ring, or `selected: true` to cut one part",
                                    "xyz"[axis], buf);
                        pair[0] = r.ea.a[i];
                        pair[1] = r.eb.a[i];
                        pl_diag_elems(c, d, K_EDGE, pair, 1);
                        longjmp(c->jb, 1);
                    }
                    visited[re] = 1;
                }
                rings[nr++] = r;
            }
            for (k = 0; k < nr; k++) {
                double *params = PL_NEW(A, double, rings[k].ea.n + 1);
                for (i = 0; i < rings[k].ea.n; i++) {
                    double ca = v3_comp(m->co[rings[k].ea.a[i]], axis), cb = v3_comp(m->co[rings[k].eb.a[i]], axis);
                    params[i] = (val - ca) / (cb - ca);
                }
                cut_ring(c, &rings[k], params, 1, axis, val, &newedges);
            }
        }
    }
    pl_set_group(c, "edges", K_EDGE, newedges.a, newedges.n / 2);
    sel_edges(m, A, newedges.a, newedges.n / 2);
}

/* ------------------------------------------------------------------ subdivide */

/* Where the points of `cuts` even cuts lie along an edge: k / (cuts + 1) */
static double *cut_params(pl_arena *A, int cuts) {
    double *ts = PL_NEW(A, double, cuts + 1);
    int k;
    for (k = 1; k <= cuts; k++) ts[k - 1] = (double)k / (cuts + 1);
    return ts;
}

/* subdivide with an edge selection: the edges' points, inserted into every face on them */
static void subdivide_edges(pl_ctx *c, int cuts) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec es = sel_edge_list(m, A);
    int n = cuts + 1, i, k, *pairs, *pts;
    double *ts = cut_params(A, cuts);
    if (es.n == 0) pl_fail(c, "selection", "subdivide: no edges selected");
    /* the edges by their vertices: inserting changes the adjacency */
    pairs = PL_NEW(A, int, 2 * es.n);
    pts = PL_NEW(A, int, es.n * cuts);
    for (i = 0; i < es.n; i++) {
        int a0 = m->ev[2 * es.a[i]], b0 = m->ev[2 * es.a[i] + 1];
        pairs[2 * i] = a0;
        pairs[2 * i + 1] = b0;
        for (k = 1; k <= cuts; k++) pts[i * cuts + k - 1] = mesh_add_vert(m, v3_lerp(m->co[a0], m->co[b0], (double)k / n));
    }
    for (i = 0; i < es.n; i++) mesh_insert_edge_verts(m, A, pairs[2 * i], pairs[2 * i + 1], pts + i * cuts, ts, cuts);
    sel_verts(m, A, pts, es.n * cuts);
}

void op_subdivide(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec fs, out;
    int cuts = opt_int(c, "cuts", 1), n, i, k, e, nfs;
    int *epts, *ef;
    int *edges_of_faces;
    imap eidx;
    memset(&out, 0, sizeof out);
    if (cuts < 1 || cuts > 64) pl_fail(c, "arguments", "cuts must be 1..64");
    if (m->selkind == K_EDGE) {
        subdivide_edges(c, cuts);
        return;
    }
    fs = need_faces(c, "subdivide");
    n = cuts + 1;
    for (i = 0; i < fs.n; i++)
        if (m->fn[fs.a[i]] > 4) pl_fail(c, "topology", "subdivide works on quads and triangles; a selected face has %d sides", m->fn[fs.a[i]]);
    mesh_adj(m);
    /* edges of the selected faces in edge order, each cut once (vertices from the lower end) */
    ef = PL_NEW(A, int, m->ne + 1);
    for (i = 0; i < fs.n; i++)
        for (k = 0; k < m->fn[fs.a[i]]; k++) ef[m->cedge[m->fc[fs.a[i]] + k]] = 1;
    imap_init(A, &eidx, 64);
    epts = PL_NEW(A, int, m->ne * cuts + 1);
    edges_of_faces = PL_NEW(A, int, 2 * m->ne + 2);
    nfs = 0;
    for (e = 0; e < m->ne; e++) {
        int a0, b0;
        if (!ef[e]) continue;
        a0 = m->ev[2 * e];
        b0 = m->ev[2 * e + 1];
        for (k = 1; k <= cuts; k++) epts[e * cuts + k - 1] = mesh_add_vert(m, v3_lerp(m->co[a0], m->co[b0], (double)k / n));
        imap_put(A, &eidx, pl_pair_key(a0, b0), e);
        edges_of_faces[2 * nfs] = a0;
        edges_of_faces[2 * nfs + 1] = b0;
        nfs++;
    }
    {
        /* grids before the edges change */
        int **grid = PL_NEW(A, int *, fs.n + 1), *nsides = PL_NEW(A, int, fs.n + 1);
        cattrs *attrs = PL_NEW(A, cattrs, fs.n + 1); /* corners 0 .. 3 the face's, 4 + j (n + 1) + i the grid's */
        for (i = 0; i < fs.n; i++) {
            int f = fs.a[i], sides = m->fn[f], q[4], s, ii, jj; /* a triangle's grid is the half with i + j <= n */
            int *G = PL_NEW(A, int, (n + 1) * (n + 1));
            v3 p[4];
            cattrs s4 = mesh_save_cattrs(m, A, f), at = cattrs_grow(A, &s4, 4 + (n + 1) * (n + 1) + 2);
            for (k = 0; k < sides; k++) {
                q[k] = mesh_fv(m, f, k);
                p[k] = m->co[q[k]];
            }
            cattrs_lerp(&at, 4, 0, 0, 0);
            cattrs_lerp(&at, 4 + n, 1, 1, 0);
            cattrs_lerp(&at, 4 + n * (n + 1), sides - 1, sides - 1, 0);
            G[0] = q[0];
            G[n] = q[1];
            G[n * (n + 1)] = q[sides - 1];
            if (sides == 4) {
                cattrs_lerp(&at, 4 + n * (n + 1) + n, 2, 2, 0);
                G[n * (n + 1) + n] = q[2];
            }
            /* sides: (corner from, corner to, start index, step) */
            for (s = 0; s < sides; s++) {
                int from = q[s], to = q[(s + 1) % sides];
                int ed = imap_get(&eidx, pl_pair_key(from, to), -1), t;
                for (t = 1; t <= cuts; t++) {
                    int low = from == m->ev[2 * ed], vid = low ? epts[ed * cuts + t - 1] : epts[ed * cuts + cuts - t];
                    int gi, gj;
                    if (s == 0) { gi = t; gj = 0; }
                    else if (s == 1) { gi = sides == 4 ? n : n - t; gj = t; }
                    else if (s == 2 && sides == 4) { gi = n - t; gj = n; }
                    else { gi = 0; gj = n - t; }
                    G[gj * (n + 1) + gi] = vid;
                    if (low) cattrs_lerp(&at, 4 + gj * (n + 1) + gi, s, (s + 1) % sides, (double)t / n);
                    else cattrs_lerp(&at, 4 + gj * (n + 1) + gi, (s + 1) % sides, s, (double)(n - t) / n); /* as the point: from the lower end */
                }
            }
            for (jj = 1; jj < n && sides == 3; jj++)
                for (ii = 1; ii < n - jj; ii++) {
                    double sx = (double)ii / (n - jj), ty = (double)jj / n;
                    v3 pp = v3_lerp(v3_lerp(p[0], p[2], ty), v3_lerp(p[1], p[2], ty), sx);
                    int e2 = 4 + (n + 1) * (n + 1);
                    G[jj * (n + 1) + ii] = mesh_add_vert(m, pp);
                    cattrs_lerp(&at, e2, 0, 2, ty);
                    cattrs_lerp(&at, e2 + 1, 1, 2, ty);
                    cattrs_lerp(&at, 4 + jj * (n + 1) + ii, e2, e2 + 1, sx);
                }
            for (jj = 1; jj < n && sides == 4; jj++)
                for (ii = 1; ii < n; ii++) {
                    double sx = (double)ii / n, ty = (double)jj / n;
                    v3 pp = v3_lerp(v3_lerp(p[0], p[1], sx), v3_lerp(p[3], p[2], sx), ty);
                    int e2 = 4 + (n + 1) * (n + 1);
                    G[jj * (n + 1) + ii] = mesh_add_vert(m, pp);
                    cattrs_lerp(&at, e2, 0, 1, sx);
                    cattrs_lerp(&at, e2 + 1, 3, 2, sx);
                    cattrs_lerp(&at, 4 + jj * (n + 1) + ii, e2, e2 + 1, ty);
                }
            grid[i] = G;
            nsides[i] = sides;
            attrs[i] = at;
        }
        for (i = 0; i < nfs; i++) {
            int a0 = edges_of_faces[2 * i], b0 = edges_of_faces[2 * i + 1];
            int ed = imap_get(&eidx, pl_pair_key(a0, b0), -1);
            mesh_insert_edge_verts(m, A, a0, b0, epts + ed * cuts, cut_params(A, cuts), cuts);
        }
        for (i = 0; i < fs.n; i++) {
            int *G = grid[i], ii, jj, first = 1;
            for (jj = 0; jj < n && nsides[i] == 3; jj++)
                for (ii = 0; ii < 2 * (n - jj) - 1; ii++) { /* the row's triangles, one up and one down by turns */
                    int q[3], src[3], f = fs.a[i], at = jj * (n + 1) + ii / 2;
                    src[0] = ii % 2 ? at + 1 : at;
                    src[1] = ii % 2 ? at + n + 2 : at + 1;
                    src[2] = at + n + 1;
                    for (k = 0; k < 3; k++) {
                        q[k] = G[src[k]];
                        src[k] += 4;
                    }
                    if (first) mesh_set_face_verts(m, f, q, 3);
                    else f = mesh_add_face(m, q, 3, fs.a[i]);
                    mesh_put_cattrs(m, f, &attrs[i], src);
                    iv_push(A, &out, f);
                    first = 0;
                }
            for (jj = 0; jj < n && nsides[i] == 4; jj++)
                for (ii = 0; ii < n; ii++) {
                    int q[4], src[4], f = fs.a[i];
                    src[0] = jj * (n + 1) + ii;
                    src[1] = jj * (n + 1) + ii + 1;
                    src[2] = (jj + 1) * (n + 1) + ii + 1;
                    src[3] = (jj + 1) * (n + 1) + ii;
                    for (k = 0; k < 4; k++) {
                        q[k] = G[src[k]];
                        src[k] += 4;
                    }
                    if (first) mesh_set_face_verts(m, f, q, 4);
                    else f = mesh_add_face(m, q, 4, fs.a[i]);
                    mesh_put_cattrs(m, f, &attrs[i], src);
                    iv_push(A, &out, f);
                    first = 0;
                }
        }
    }
    pl_sort_ints_asc(A, out.a, out.n);
    sel_faces(m, A, out.a, out.n);
}

/* ------------------------------------------------------------------ bisect */

void op_bisect(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec fs = need_faces(c, "bisect");
    const char *clear = opt_str(c, "clear", "none");
    int np = 0, pi, i, k, total = 1, nv_start = m->nv;
    v3 *pp, *pn;
    int *paxis;
    const char *ax = "xyz";
    uint8_t *cand = PL_NEW(A, uint8_t, m->nv + 1);
    for (k = 0; k < 3; k++) {
        char nm[2];
        nm[0] = ax[k];
        nm[1] = 0;
        if (opt(c, nm)) total += opt(c, nm)->u.l->n;
    }
    pp = PL_NEW(A, v3, total);
    pn = PL_NEW(A, v3, total);
    paxis = PL_NEW(A, int, total);
    for (i = 0; i < fs.n; i++)
        for (k = 0; k < m->fn[fs.a[i]]; k++) cand[mesh_fv(m, fs.a[i], k)] = 1;
    for (k = 0; k < 3; k++) {
        char nm[2];
        const value *v;
        nm[0] = ax[k];
        nm[1] = 0;
        v = opt(c, nm);
        if (!v) continue;
        for (i = 0; i < v->u.l->n; i++) {
            pp[np] = V3(0, 0, 0);
            v3_setcomp(&pp[np], k, v->u.l->items[i].u.n);
            pn[np] = V3(0, 0, 0);
            v3_setcomp(&pn[np], k, 1);
            paxis[np] = k;
            np++;
        }
    }
    if (opt(c, "normal") || opt(c, "at")) {
        pp[np] = opt_vec3(c, "at", V3(0, 0, 0));
        pn[np] = opt(c, "normal") ? av_dir(opt(c, "normal")) : V3(0, 0, 1);
        paxis[np] = -1;
        np++;
    }
    if (!np) pl_fail(c, "arguments", "bisect needs planes: x:, y:, z: positions, or at: and normal:");
    {
        uint8_t *insel = PL_NEW(A, uint8_t, m->nf + 1);
        for (i = 0; i < fs.n; i++) insel[fs.a[i]] = 1;
        for (pi = 0; pi < np; pi++) {
            double *d = PL_NEW(A, double, m->nv + 1);
            int e, nf0 = m->nf;
            uint8_t *eon;
            mesh_adj(m);
            for (i = 0; i < m->nv; i++) {
                d[i] = v3_dot(v3_sub(m->co[i], pp[pi]), pn[pi]);
                if (dm_abs(d[i]) < 1e-9) d[i] = 0;
            }
            eon = PL_NEW(A, uint8_t, m->ne + 1);
            for (i = 0; i < m->nf; i++)
                if (insel[i])
                    for (k = 0; k < m->fn[i]; k++) eon[m->cedge[m->fc[i] + k]] = 1;
            {
                /* cut crossing edges (edge order); new vertices land exactly on axis planes */
                int ne = m->ne, *ea = PL_NEW(A, int, 2 * ne + 2), *nvv = PL_NEW(A, int, ne + 1), cnt = 0;
                double *ts = PL_NEW(A, double, ne + 1);
                for (e = 0; e < ne; e++) {
                    int a0 = m->ev[2 * e], b0 = m->ev[2 * e + 1];
                    if (!eon[e] || !((d[a0] < 0 && d[b0] > 0) || (d[a0] > 0 && d[b0] < 0))) continue;
                    {
                        double t = d[a0] / (d[a0] - d[b0]);
                        v3 p = v3_lerp(m->co[a0], m->co[b0], t);
                        if (paxis[pi] >= 0) v3_setcomp(&p, paxis[pi], v3_comp(pp[pi], paxis[pi]));
                        ea[2 * cnt] = a0;
                        ea[2 * cnt + 1] = b0;
                        ts[cnt] = t;
                        nvv[cnt] = mesh_add_vert(m, p);
                        cnt++;
                    }
                }
                {
                    double *nd = PL_NEW(A, double, m->nv + 1);
                    memcpy(nd, d, sizeof(double) * (size_t)(m->nv - cnt));
                    for (i = m->nv - cnt; i < m->nv; i++) nd[i] = 0;
                    d = nd;
                }
                for (i = 0; i < cnt; i++) mesh_insert_edge_verts(m, A, ea[2 * i], ea[2 * i + 1], &nvv[i], &ts[i], 1);
            }
            /* split selected faces between their two on-plane, non-adjacent corners */
            {
                uint8_t *ins2 = PL_NEW(A, uint8_t, 2 * m->nf + 1); /* each face splits at most once */
                memcpy(ins2, insel, (size_t)nf0);
                for (i = 0; i < nf0; i++) {
                    int n, on[64], non = 0, sideP = 0, sideN = 0;
                    if (!insel[i]) continue;
                    n = m->fn[i];
                    for (k = 0; k < n; k++) {
                        double dv = d[mesh_fv(m, i, k)];
                        if (dv == 0 && non < 64) on[non++] = k;
                        if (dv > 0) sideP = 1;
                        if (dv < 0) sideN = 1;
                    }
                    if (!(sideP && sideN)) continue;
                    if (non != 2) pl_fail(c, "topology", "bisect: a face crosses the plane more than once (concave face); triangulate it first");
                    if ((on[1] - on[0]) == 1 || (on[0] == 0 && on[1] == n - 1)) continue;
                    ins2[mesh_split_face(m, A, i, on[0], on[1])] = 1;
                }
                insel = ins2;
            }
            if (strcmp(clear, "none") != 0) {
                uint8_t *fdead = PL_NEW(A, uint8_t, m->nf + 1);
                int any = 0;
                for (i = 0; i < m->nf; i++) {
                    int pos = 0, neg = 0;
                    if (!insel[i]) continue;
                    for (k = 0; k < m->fn[i]; k++) {
                        double dv = d[mesh_fv(m, i, k)];
                        if (dv > 0) pos = 1;
                        if (dv < 0) neg = 1;
                    }
                    if ((!strcmp(clear, "outer") && pos && !neg) || (!strcmp(clear, "inner") && neg && !pos)) {
                        fdead[i] = 1;
                        any = 1;
                    }
                }
                if (any) {
                    int *fmap = PL_NEW(A, int, m->nf + 1);
                    uint8_t *ins3;
                    int nfold = m->nf;
                    mesh_delete(m, A, NULL, fdead, NULL, NULL, fmap);
                    ins3 = PL_NEW(A, uint8_t, m->nf + 1);
                    for (i = 0; i < nfold; i++)
                        if (fmap[i] >= 0) ins3[fmap[i]] = insel[i];
                    insel = ins3;
                }
            }
        }
        /* the selection: edges of the (remaining) bisected faces whose both ends lie on one of
         * the planes; vertex indices are still the same here */
        {
            ivec sel;
            int e;
            uint8_t *eon;
            memset(&sel, 0, sizeof sel);
            mesh_adj(m);
            eon = PL_NEW(A, uint8_t, m->ne + 1);
            for (i = 0; i < m->nf; i++)
                if (insel[i])
                    for (k = 0; k < m->fn[i]; k++) eon[m->cedge[m->fc[i] + k]] = 1;
            for (e = 0; e < m->ne; e++) {
                int pl;
                if (!eon[e]) continue;
            for (pl = 0; pl < np; pl++) {
                double da = v3_dot(v3_sub(m->co[m->ev[2 * e]], pp[pl]), pn[pl]);
                double db = v3_dot(v3_sub(m->co[m->ev[2 * e + 1]], pp[pl]), pn[pl]);
                    if (dm_abs(da) < 1e-9 && dm_abs(db) < 1e-9) {
                        iv_push(A, &sel, m->ev[2 * e]);
                        iv_push(A, &sel, m->ev[2 * e + 1]);
                        break;
                    }
                }
            }
            sel_edges(m, A, sel.a, sel.n / 2);
        }
        {
            /* vertices of deleted faces that nothing uses go away (the selection is remapped) */
            uint8_t *c2 = PL_NEW(A, uint8_t, m->nv + 1);
            for (i = 0; i < m->nv; i++) c2[i] = i < nv_start ? cand[i] : 1; /* plus the cut's new vertices */
            mesh_drop_unused_in(m, A, c2);
        }
    }
}

/* ------------------------------------------------------------------ subsurf */

static void subsurf_once(pl_ctx *c, const uint8_t *fin) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int nv = m->nv, nf = m->nf, ne, i, k, e;
    v3 *fp, *ep, *vp;
    int *eid, *fid;
    uint8_t *vin, *ein, *hard;
    mesh_adj(m);
    ne = m->ne;
    fp = PL_NEW(A, v3, nf + 1);
    ep = PL_NEW(A, v3, ne + 1);
    vp = PL_NEW(A, v3, nv + 1);
    eid = PL_NEW(A, int, ne + 1);
    fid = PL_NEW(A, int, nf + 1);
    vin = PL_NEW(A, uint8_t, nv + 1);
    ein = PL_NEW(A, uint8_t, ne + 1);
    hard = PL_NEW(A, uint8_t, ne + 1);
    for (i = 0; i < nf; i++) {
        if (!fin[i]) continue;
        fp[i] = mesh_face_center(m, i);
        for (k = 0; k < m->fn[i]; k++) {
            vin[mesh_fv(m, i, k)] = 1;
            ein[m->cedge[m->fc[i] + k]] = 1;
        }
    }
    for (e = 0; e < ne; e++) {
        int a0 = m->ev[2 * e], b0 = m->ev[2 * e + 1];
        if (!ein[e]) continue;
        hard[e] = mesh_edge_nfaces(m, e) != 2 || (mesh_edge_flags(m, a0, b0) & EA_CREASE);
        if (hard[e]) ep[e] = v3_mid(m->co[a0], m->co[b0]);
        else {
            int f0 = m->ef[m->ef_off[e]], f1 = m->ef[m->ef_off[e] + 1];
            v3 s = v3_add(v3_add(m->co[a0], m->co[b0]), v3_add(fp[f0], fp[f1]));
            ep[e] = v3_scale(s, 0.25);
        }
    }
    for (i = 0; i < nv; i++) {
        int nhard = 0, ve = m->ve_off[i + 1] - m->ve_off[i], h[2] = {-1, -1};
        v3 P = m->co[i];
        if (!vin[i]) {
            vp[i] = P;
            continue;
        }
        for (k = m->ve_off[i]; k < m->ve_off[i + 1]; k++)
            if (hard[m->ve[k]]) {
                if (nhard < 2) h[nhard] = m->ve[k];
                nhard++;
            }
        if (nhard == 0) {
            double n = ve;
            v3 Q = V3(0, 0, 0), R = V3(0, 0, 0);
            int nfc = m->vf_off[i + 1] - m->vf_off[i];
            for (k = m->vf_off[i]; k < m->vf_off[i + 1]; k++) Q = v3_add(Q, fp[m->vf[k]]);
            Q = v3_scale(Q, 1.0 / nfc);
            for (k = m->ve_off[i]; k < m->ve_off[i + 1]; k++) {
                int ed = m->ve[k];
                R = v3_add(R, v3_mid(m->co[m->ev[2 * ed]], m->co[m->ev[2 * ed + 1]]));
            }
            R = v3_scale(R, 1.0 / n);
            vp[i] = v3_scale(v3_add(v3_add(Q, v3_scale(R, 2)), v3_scale(P, n - 3)), 1.0 / n);
        } else if (nhard == 2) {
            int o0 = m->ev[2 * h[0]] == i ? m->ev[2 * h[0] + 1] : m->ev[2 * h[0]];
            int o1 = m->ev[2 * h[1]] == i ? m->ev[2 * h[1] + 1] : m->ev[2 * h[1]];
            vp[i] = v3_scale(v3_add(v3_scale(P, 6), v3_add(m->co[o0], m->co[o1])), 0.125);
        } else {
            vp[i] = P;
        }
    }
    /* new vertices: edge points (edge order), then face points (face order) */
    for (e = 0; e < ne; e++) eid[e] = ein[e] ? mesh_add_vert(m, ep[e]) : -1;
    for (i = 0; i < nf; i++) fid[i] = fin[i] ? mesh_add_vert(m, fp[i]) : -1;
    for (i = 0; i < nv; i++) m->co[i] = vp[i];
    /* edge flags carry to both halves */
    {
        int n0 = m->nea;
        edge_attr *old = PL_NEW(A, edge_attr, n0 + 1);
        if (n0 > 0) memcpy(old, m->ea, sizeof(edge_attr) * (size_t)n0);
        for (i = 0; i < n0; i++) {
            int ed = mesh_edge(m, old[i].a, old[i].b);
            if (ed < 0 || ed >= ne || eid[ed] < 0) continue;
            mesh_set_edge_flags(m, old[i].a, old[i].b, 0, old[i].flags);
            mesh_set_edge_flags(m, old[i].a, eid[ed], old[i].flags, 0);
            mesh_set_edge_flags(m, eid[ed], old[i].b, old[i].flags, 0);
        }
    }
    {
        /* corner lists before faces change */
        int **corners = PL_NEW(A, int *, nf + 1), **cedges = PL_NEW(A, int *, nf + 1);
        for (i = 0; i < nf; i++) {
            if (!fin[i]) continue;
            corners[i] = PL_NEW(A, int, m->fn[i]);
            cedges[i] = PL_NEW(A, int, m->fn[i]);
            for (k = 0; k < m->fn[i]; k++) {
                corners[i][k] = mesh_fv(m, i, k);
                cedges[i][k] = m->cedge[m->fc[i] + k];
            }
        }
        for (i = 0; i < nf; i++) {
            int n = m->fn[i];
            cattrs s;
            if (!fin[i]) continue;
            /* UVs and colors stay even: corners, then edges' middles, then the face's */
            s = mesh_save_cattrs(m, A, i);
            s = cattrs_grow(A, &s, 2 * n + 1);
            for (k = 0; k < n; k++) cattrs_lerp(&s, n + k, k, (k + 1) % n, 0.5);
            cattrs_mean(&s, 2 * n, n);
            for (k = 0; k < n; k++) {
                int q[4], src[4], f = i;
                q[0] = corners[i][k];
                q[1] = eid[cedges[i][k]];
                q[2] = fid[i];
                q[3] = eid[cedges[i][(k + n - 1) % n]];
                src[0] = k;
                src[1] = n + k;
                src[2] = 2 * n;
                src[3] = n + (k + n - 1) % n;
                if (k == 0) mesh_set_face_verts(m, i, q, 4);
                else f = mesh_add_face(m, q, 4, i);
                mesh_put_cattrs(m, f, &s, src);
            }
        }
    }
    mesh_clean_wires(m, A);
}

void op_subsurf(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int levels = opt_int(c, "levels", 1), l, i;
    if (levels < 1 || levels > 4) pl_fail(c, "arguments", "levels must be 1..4");
    for (l = 0; l < levels; l++) {
        uint8_t *fin = PL_NEW(A, uint8_t, m->nf + 1);
        if (sel_count(m) == 0) {
            for (i = 0; i < m->nf; i++) fin[i] = 1;
        } else {
            int *isl;
            ivec vs = sel_vert_list(m, A);
            int n = vert_islands(c, &isl);
            uint8_t *on = PL_NEW(A, uint8_t, n + 1);
            for (i = 0; i < vs.n; i++) on[isl[vs.a[i]]] = 1;
            for (i = 0; i < m->nf; i++) fin[i] = on[isl[mesh_fv(m, i, 0)]];
        }
        {
            int f0 = m->nf, *keep = PL_NEW(A, int, m->nf + 1), nk = 0;
            for (i = 0; i < m->nf; i++)
                if (fin[i]) keep[nk++] = i;
            subsurf_once(c, fin);
            /* select the subdivided parts */
            sel_clear(m, K_FACE);
            for (i = 0; i < nk; i++) m->fsel[keep[i]] = 1;
            for (i = f0; i < m->nf; i++) m->fsel[i] = 1;
        }
    }
}

/* ------------------------------------------------------------------ knife (spec/operations.md) */

#define KNIFE_TOL 0.001

typedef struct knife {
    pl_ctx *c;
    ivec cand;    /* by face: may be cut */
    ivec from;    /* by face: the one it was before the step */
    ivec seg;     /* the lines' edges so far, vertex pairs */
    facepic *pic; /* the faces' pictures before the step, when the lines can have points inside a face */
    v3 *left;     /* the pieces of the lines that wait for others, pairs of points */
    int nleft, capleft;
} knife;

/* Where p is on the border of face f: at its corner *k (1) or on its edge from corner *k (2), the
 * nearest; 0 when it isn't. */
static int knife_on(const mesh *m, int f, v3 p, int *k) {
    int i, n = m->fn[f], best = -1;
    double bd = 0;
    for (i = 0; i < n; i++) {
        v3 d = v3_sub(m->co[mesh_fv(m, f, i)], p);
        if (dm_abs(d.x) > KNIFE_TOL || dm_abs(d.y) > KNIFE_TOL || dm_abs(d.z) > KNIFE_TOL) continue;
        *k = i;
        return 1;
    }
    for (i = 0; i < n; i++) {
        double d = point_seg_dist2(p, m->co[mesh_fv(m, f, i)], m->co[mesh_fv(m, f, (i + 1) % n)]);
        if (d > KNIFE_TOL * KNIFE_TOL || (best >= 0 && d >= bd)) continue;
        best = i;
        bd = d;
    }
    *k = best;
    return best >= 0 ? 2 : 0;
}

/* Whether two places on the border of a face of n corners are on one edge of it. */
static int knife_along(int a, int ka, int b, int kb, int n) {
    if (a == 1 && b == 1) return ka == kb || (ka + 1) % n == kb || (kb + 1) % n == ka;
    if (a == 2 && b == 2) return ka == kb;
    if (a == 1) return ka == kb || ka == (kb + 1) % n;
    return kb == ka || kb == (ka + 1) % n;
}

/* How far along the line from p along d1 (of length len) the point a is: 1 when it is on it, past its start. */
static int knife_passes(v3 p, v3 d1, double len, v3 a, double *s) {
    v3 r = v3_sub(a, p);
    *s = v3_dot(r, d1) / (len * len);
    return *s * len > KNIFE_TOL && *s <= 1 && v3_len2(v3_sub(r, v3_scale(d1, *s))) <= KNIFE_TOL * KNIFE_TOL;
}

/* Where the line from p along d1 (of length len) meets the edge from pa to pb: 1 when it does, past
 * its start and before its end; *s is how far on it, *t how far along the edge, both 0 to 1. An edge
 * that lies along the line is met at the first of its ends that the line comes to. */
static int knife_meets(v3 p, v3 d1, double len, v3 pa, v3 pb, double *s, double *t) {
    v3 d2 = v3_sub(pb, pa), r = v3_sub(pa, p), n = v3_cross(d1, d2);
    double n2 = v3_len2(n), l2 = v3_len2(d2), gap, tol;
    if (n2 <= 1e-12 * v3_len2(d1) * l2) {
        double sb;
        int a = knife_passes(p, d1, len, pa, s), b = knife_passes(p, d1, len, pb, &sb);
        *t = 0;
        if (b && (!a || sb < *s)) *s = sb, *t = 1;
        return a || b;
    }
    *s = v3_dot(v3_cross(r, d2), n) / n2;
    *t = v3_dot(v3_cross(r, d1), n) / n2;
    tol = KNIFE_TOL / v3_len(d2);
    gap = v3_dot(r, n);
    return *s * len > KNIFE_TOL && *s <= 1 && *t >= -tol && *t <= 1 + tol && gap * gap <= KNIFE_TOL * KNIFE_TOL * n2;
}

/* Whether the line from p to q, both on the border of face f, runs inside it: past none of its corners and
 * other edges, and with its middle inside, seen along the face's normal. */
static int knife_inside(const mesh *m, int f, v3 p, int a, int ka, v3 q, int b, int kb) {
    v3 d = v3_sub(q, p), n = mesh_face_normal(m, f), mid = v3_mid(p, q);
    double len = v3_len(d), s, t;
    int i, fn = m->fn[f], in = 0, u, v;
    if (dm_abs(n.z) >= dm_abs(n.x) && dm_abs(n.z) >= dm_abs(n.y)) u = 0, v = 1;
    else if (dm_abs(n.y) >= dm_abs(n.x)) u = 0, v = 2;
    else u = 1, v = 2;
    for (i = 0; i < fn; i++) {
        int j = (i + 1) % fn;
        v3 pa = m->co[mesh_fv(m, f, i)], pb = m->co[mesh_fv(m, f, j)];
        double au = v3_comp(pa, u), av = v3_comp(pa, v), bu = v3_comp(pb, u), bv = v3_comp(pb, v), mu = v3_comp(mid, u), mv = v3_comp(mid, v);
        if ((av > mv) != (bv > mv) && mu < (bu - au) * (mv - av) / (bv - av) + au) in = !in;
        if (knife_passes(p, d, len, pa, &s) && (1 - s) * len > KNIFE_TOL) return 0;
        if (i == ka || i == kb || (a == 1 && j == ka) || (b == 1 && j == kb)) continue;
        if (knife_meets(p, d, len, pa, pb, &s, &t) && (1 - s) * len > KNIFE_TOL) return 0;
    }
    return in;
}

/* The corner of face f at p: one put into its edge, and so into every face with that edge, when there
 * is none. */
static int knife_corner(knife *k, int f, v3 p) {
    mesh *m = &k->c->m;
    int at, i, a, b, v;
    double t;
    v3 ab;
    if (knife_on(m, f, p, &at) == 1) return at;
    a = mesh_fv(m, f, at);
    b = mesh_fv(m, f, (at + 1) % m->fn[f]);
    if (a > b) {
        v = a;
        a = b;
        b = v;
    }
    ab = v3_sub(m->co[b], m->co[a]);
    t = v3_dot(v3_sub(p, m->co[a]), ab) / v3_len2(ab);
    v = mesh_add_vert(m, p);
    mesh_insert_edge_verts(m, &k->c->scratch, a, b, &v, &t, 1);
    for (i = 0; i + 1 < k->seg.n; i += 2) /* an earlier line's edge, in two now */
        if ((k->seg.a[i] == a && k->seg.a[i + 1] == b) || (k->seg.a[i] == b && k->seg.a[i + 1] == a)) {
            k->seg.a[i] = a;
            k->seg.a[i + 1] = v;
            iv_push(&k->c->scratch, &k->seg, v);
            iv_push(&k->c->scratch, &k->seg, b);
            break;
        }
    knife_on(m, f, p, &at);
    return at;
}

/* Whether face f has the whole line from p to q by way of the n points mid: all of them, and no part of it
 * leaves the face and comes back, as it can where the face is hollow. */
static int knife_within(knife *k, int f, v3 p, v3 q, const v3 *mid, int n) {
    const mesh *m = &k->c->m;
    int i, j, fn = m->fn[f];
    for (i = 0; i < n; i++)
        if (point_face_dist2(k->c, mid[i], f) > KNIFE_TOL * KNIFE_TOL) return 0;
    for (i = 0; i <= n; i++) {
        v3 u = i ? mid[i - 1] : p, d1 = v3_sub(i < n ? mid[i] : q, u);
        double len = v3_len(d1), s, t;
        for (j = 0; j < fn; j++)
            if (knife_meets(u, d1, len, m->co[mesh_fv(m, f, j)], m->co[mesh_fv(m, f, (j + 1) % fn)], &s, &t) && (1 - s) * len > KNIFE_TOL) return 0;
    }
    return 1;
}

/* Cuts every candidate face with p and q on its border, and the line between them by way of the points
 * mid inside it, along that. 0 when there is none; a face with p and q on one edge has the line already. */
static int knife_cut(knife *k, v3 p, v3 q, const v3 *mid, int n) {
    pl_ctx *c = k->c;
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int *vs = PL_NEW(A, int, n + 1), nf0 = m->nf, f, i, hit = 0;
    for (f = 0; f < nf0; f++) {
        int ku, kw, a, b;
        if (!k->cand.a[f]) continue;
        a = knife_on(m, f, p, &ku);
        if (!a) continue;
        b = knife_on(m, f, q, &kw);
        if (!b) continue;
        if (n && !knife_within(k, f, p, q, mid, n)) continue;
        if (!n) {
            if (knife_along(a, ku, b, kw, m->fn[f])) {
                hit = 1;
                continue;
            }
            if (!knife_inside(m, f, p, a, ku, q, b, kw)) continue;
        }
        hit = 1;
        knife_corner(k, f, p);
        kw = knife_corner(k, f, q);
        ku = knife_corner(k, f, p); /* q's may have come before it */
        for (i = 0; i < n; i++) vs[i] = mesh_add_vert(m, mid[i]);
        for (i = 0; i <= n; i++) {
            iv_push(A, &k->seg, i ? vs[i - 1] : mesh_fv(m, f, ku));
            iv_push(A, &k->seg, i < n ? vs[i] : mesh_fv(m, f, kw));
        }
        if (n) mesh_split_face_by(m, A, f, ku, kw, vs, n, &k->pic[k->from.a[f]]);
        else mesh_split_face(m, A, f, ku < kw ? ku : kw, ku < kw ? kw : ku);
        iv_push(A, &k->cand, 1);
        iv_push(A, &k->from, k->from.a[f]);
    }
    return hit;
}

/* Where the straight line from p to q first crosses an edge of a candidate face with p on its border;
 * 0 when it leaves the faces. */
static int knife_cross(knife *k, v3 p, v3 q, v3 *out) {
    mesh *m = &k->c->m;
    v3 d1 = v3_sub(q, p);
    double len = v3_len(d1), bs = 0;
    int f, i, found = 0;
    for (f = 0; f < m->nf; f++) {
        int fn = m->fn[f], on, kp;
        if (!k->cand.a[f]) continue;
        on = knife_on(m, f, p, &kp);
        if (!on) continue;
        for (i = 0; i < fn; i++) {
            v3 pa = m->co[mesh_fv(m, f, i)], pb = m->co[mesh_fv(m, f, (i + 1) % fn)];
            double s, t, tol = KNIFE_TOL / v3_dist(pa, pb);
            if (i == kp || (on == 1 && (i + 1) % fn == kp) || !knife_meets(p, d1, len, pa, pb, &s, &t)) continue;
            if (found && s >= bs) continue;
            found = 1;
            bs = s;
            *out = t <= tol ? pa : t >= 1 - tol ? pb : v3_lerp(pa, pb, t);
        }
    }
    return found;
}

static int knife_anywhere(const knife *k, v3 p) {
    const mesh *m = &k->c->m;
    int f, at;
    for (f = 0; f < m->nf; f++)
        if (k->cand.a[f] && knife_on(m, f, p, &at)) return 1;
    return 0;
}

static int knife_same(v3 p, v3 q) { return v3_len2(v3_sub(q, p)) <= KNIFE_TOL * KNIFE_TOL; }

/* Whether a candidate face has both points, on its border or inside it. */
static int knife_both(const knife *k, v3 p, v3 q) {
    double tol2 = KNIFE_TOL * KNIFE_TOL;
    int f;
    for (f = 0; f < k->c->m.nf; f++)
        if (k->cand.a[f] && point_face_dist2(k->c, p, f) <= tol2 && point_face_dist2(k->c, q, f) <= tol2) return 1;
    return 0;
}

/* Puts between two points of a line, one of them or both inside a face and no face with both, the points
 * where the line crosses edges on its way from the one to the other. */
static void knife_between(knife *k, v3 u, v3 w, v3 **pt, int *n, int *cap) {
    mesh *m = &k->c->m;
    double tol2 = KNIFE_TOL * KNIFE_TOL;
    while (!knife_both(k, u, w)) {
        v3 d1 = v3_sub(w, u), x = u;
        double len = v3_len(d1), bs = 0;
        int f, i, found = 0;
        for (f = 0; f < m->nf; f++) {
            int fn = m->fn[f];
            if (!k->cand.a[f] || point_face_dist2(k->c, u, f) > tol2) continue;
            for (i = 0; i < fn; i++) {
                v3 pa = m->co[mesh_fv(m, f, i)], pb = m->co[mesh_fv(m, f, (i + 1) % fn)];
                double s, t, tol = KNIFE_TOL / v3_dist(pa, pb);
                if (point_seg_dist2(u, pa, pb) <= tol2 || !knife_meets(u, d1, len, pa, pb, &s, &t)) continue;
                if ((1 - s) * len <= KNIFE_TOL || (found && s >= bs)) continue;
                found = 1;
                bs = s;
                x = t <= tol ? pa : t >= 1 - tol ? pb : v3_lerp(pa, pb, t);
            }
        }
        if (!found) return;
        PL_ARENA_RESERVE(&k->c->scratch, v3, *pt, *cap, *n + 1);
        (*pt)[(*n)++] = x;
        u = x;
    }
}

/* Cuts the line from p to q, both on borders, by way of the n points mid inside a face, or, without
 * any, straight on across as many faces as there are. */
static void knife_stretch(knife *k, v3 p, v3 q, const v3 *mid, int n) {
    pl_ctx *c = k->c;
    v3 at = p, x;
    if (knife_same(p, q)) pl_fail(c, "topology", "the line comes back to [%g, %g, %g], where it was", q.x, q.y, q.z);
    while (!knife_cut(k, at, q, mid, n)) {
        if (n) pl_fail(c, "topology", "no face has the line's points from [%g, %g, %g] to [%g, %g, %g]: where it crosses an edge it has to lie on both faces", p.x, p.y, p.z, q.x, q.y, q.z);
        if (!knife_cross(k, at, q, &x) || !knife_cut(k, at, x, NULL, 0)) pl_fail(c, "topology", "the line from [%g, %g, %g] to [%g, %g, %g] leaves the faces", p.x, p.y, p.z, q.x, q.y, q.z);
        at = x;
    }
}

/* The pieces of a line from its point a to its point b wait until the others are cut. */
static void knife_leave(knife *k, const v3 *pt, int a, int b) {
    for (; a < b; a++) {
        PL_ARENA_RESERVE(&k->c->scratch, v3, k->left, k->capleft, 2 * k->nleft + 2);
        k->left[2 * k->nleft] = pt[a];
        k->left[2 * k->nleft++ + 1] = pt[a + 1];
    }
}

/* Whether the line from u to w meets the one from a to b, before its own end: nearer than at *s? Then
 * *s is where, and *x the point. */
static int knife_nearer(v3 u, v3 w, v3 a, v3 b, double *s, v3 *x) {
    v3 d1 = v3_sub(w, u);
    double len = v3_len(d1), at, t, tol = KNIFE_TOL / v3_dist(a, b);
    if (!knife_meets(u, d1, len, a, b, &at, &t) || (1 - at) * len <= KNIFE_TOL || at >= *s) return 0;
    *s = at;
    *x = t <= tol ? a : t >= 1 - tol ? b : v3_lerp(a, b, t);
    return 1;
}

/* Splits the waiting pieces where they meet edges and each other. */
static void knife_split(knife *k) {
    mesh *m = &k->c->m;
    int e, f, i, j;
    for (e = 0; e < k->nleft; e++) {
        v3 u = k->left[2 * e], w = k->left[2 * e + 1], x = u;
        double s = 1;
        for (f = 0; f < m->nf; f++)
            for (i = 0; k->cand.a[f] && i < m->fn[f]; i++)
                knife_nearer(u, w, m->co[mesh_fv(m, f, i)], m->co[mesh_fv(m, f, (i + 1) % m->fn[f])], &s, &x);
        for (i = 0; i < k->nleft; i++)
            if (i != e) knife_nearer(u, w, k->left[2 * i], k->left[2 * i + 1], &s, &x);
        if (s >= 1) continue;
        PL_ARENA_RESERVE(&k->c->scratch, v3, k->left, k->capleft, 2 * k->nleft + 2);
        for (j = 2 * k->nleft - 1; j > 2 * e; j--) k->left[j + 2] = k->left[j];
        k->left[2 * e + 1] = k->left[2 * e + 2] = x;
        k->nleft++;
    }
}

/* Whether the line through the n points pt meets itself on its way, or comes back to where it was. */
static int knife_knot(const v3 *pt, int n) {
    int i, j;
    for (i = 0; i < n; i++)
        for (j = i + 1; j < n; j++)
            if (knife_same(pt[i], pt[j])) return 1;
    for (i = 0; i + 1 < n; i++)
        for (j = 0; j + 1 < n; j++) {
            double s = 1;
            v3 x;
            if ((j < i - 1 || j > i + 1) && knife_nearer(pt[i], pt[i + 1], pt[j], pt[j + 1], &s, &x)) return 1;
        }
    return 0;
}

/* Cuts along the first way the waiting pieces make from a place on a border to another: from the first
 * end of one that is on a border, the shortest in pieces, those drawn first first. */
static void knife_join(knife *k) {
    pl_arena *A = &k->c->scratch;
    int n = k->nleft, e, i, j, w, *from = PL_NEW(A, int, 2 * n + 1), *queue = PL_NEW(A, int, 2 * n + 1);
    int *border = PL_NEW(A, int, 2 * n + 1), some = -1;
    for (e = 0; e < 2 * n; e++) {
        border[e] = knife_anywhere(k, k->left[e]);
        if (border[e] && some < 0) some = e;
    }
    for (e = 0; e < 2 * n; e++) { /* e: an end of a piece; its other end is e ^ 1 */
        int head = 0, tail = 0;
        if (!border[e]) continue;
        for (i = 0; i < 2 * n; i++) from[i] = -1; /* by end: the end the way goes on from there, reached at i ^ 1 */
        queue[tail++] = e ^ 1;
        from[e ^ 1] = -2;
        while (head < tail) {
            int at = queue[head++];
            if (border[at]) {
                v3 *way;
                if (knife_same(k->left[at], k->left[e])) continue;
                for (w = 0, i = at; i != -2; i = from[i]) w++;
                way = PL_NEW(A, v3, w + 1);
                way[0] = k->left[e];
                for (j = w, i = at; i != -2; i = from[i]) way[j--] = k->left[i];
                knife_stretch(k, way[0], way[w], way + 1, w - 1);
                for (i = 0; i < n; i++) queue[i] = 1;
                for (i = at; i != -2; i = from[i]) queue[i / 2] = 0;
                for (i = j = 0; i < n; i++)
                    if (queue[i]) {
                        k->left[2 * j] = k->left[2 * i];
                        k->left[2 * j++ + 1] = k->left[2 * i + 1];
                    }
                k->nleft = j;
                return;
            }
            for (i = 0; i < 2 * n; i++) {
                if (from[i ^ 1] != -1 || from[i] != -1 || !knife_same(k->left[i], k->left[at])) continue;
                from[i ^ 1] = at;
                queue[tail++] = i ^ 1;
            }
        }
    }
    {
        v3 p = k->left[some < 0 ? 0 : some];
        pl_fail(k->c, "topology", some < 0 ? "a line reaches a corner or an edge of a face, by itself or by another: the one from [%g, %g, %g] doesn't"
                                           : "a line reaches a corner or an edge of a face at both ends: the one from [%g, %g, %g] ends inside a face, or comes back", p.x, p.y, p.z);
    }
}

void op_knife(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    const value *lines = opt(c, "path");
    int selected = opt_bool(c, "selected", 0), l, i = 0, f;
    knife k;
    memset(&k, 0, sizeof k);
    k.c = c;
    for (f = 0; f < m->nf; f++) {
        iv_push(A, &k.cand, !selected);
        iv_push(A, &k.from, f);
    }
    if (selected) {
        ivec fs = need_faces(c, "knife");
        for (f = 0; f < fs.n; f++) k.cand.a[fs.a[f]] = 1;
    }
    for (l = 0; l < lines->u.l->n && !k.pic; l++) {
        if (lines->u.l->items[l].u.l->n < 3 && lines->u.l->n == 1) continue;
        k.pic = PL_NEW(A, facepic, m->nf + 1);
        for (f = 0; f < m->nf; f++)
            if (k.cand.a[f]) facepic_take(m, A, f, &k.pic[f]);
    }
    for (l = 0; l < lines->u.l->n; l++) {
        const vlist *line = lines->u.l->items[l].u.l;
        v3 *pt = NULL;
        int n = 0, cap = 0, last = -1; /* last: of its points so far, the one that was on a face's border */
        for (i = 0; i < line->n; i++) {
            v3 p = av_vec3(&line->items[i]);
            if (n && (n > 1 || i + 1 < line->n) && knife_same(pt[n - 1], p)) continue; /* the same point again */
            if (i && !(knife_anywhere(&k, p) && knife_anywhere(&k, pt[n - 1]))) knife_between(&k, pt[n - 1], p, &pt, &n, &cap);
            PL_ARENA_RESERVE(A, v3, pt, cap, n + 1);
            pt[n++] = p;
        }
        for (i = 0; i < n; i++) {
            if (!knife_anywhere(&k, pt[i])) continue;
            if (last < 0 || (i > last + 1 && knife_knot(pt + last, i - last + 1))) knife_leave(&k, pt, last < 0 ? 0 : last, i);
            else if (i == last + 1) knife_stretch(&k, pt[last], pt[i], NULL, 0);
            /* no face has it all: it crosses what was cut since */
            else if (!knife_cut(&k, pt[last], pt[i], pt + last + 1, i - last - 1)) knife_leave(&k, pt, last, i);
            last = i;
        }
        knife_leave(&k, pt, last < 0 ? 0 : last, n - 1);
    }
    while (k.nleft > 0) {
        knife_split(&k);
        knife_join(&k);
    }
    if (!k.seg.n) pl_fail(c, "topology", "the lines run along edges: there is nothing to cut");
    sel_edges(m, A, k.seg.a, k.seg.n / 2);
}
