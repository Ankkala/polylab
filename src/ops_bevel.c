/* Edge bevel: chamfer, or round with segments > 1 (spec/operations.md, "bevel").
 *
 * Every vertex touching a beveled edge is replaced by new points: a "miter" point inside each
 * face lying between two beveled edges, and a "slide" point on each unbeveled edge next to a
 * beveled one. Each beveled edge becomes a strip of quads; where three or more points surround a
 * vertex a patch polygon closes the corner (a triangle for a cube corner). */
#include "ops.h"
#include "topo.h"

#include <stdio.h>

typedef struct bv {
    pl_ctx *c;
    mesh *m;
    pl_arena *A;
    double width;
    int segments;
    uint8_t *bev;        /* per adjacency edge, valid before the mesh changes */
    imap bevpairs;       /* beveled edges as vertex pairs: valid throughout */
    imap corner;         /* (face, vertex) -> index into cpts */
    int *cp0, *cpn;      /* corner points: start in pts pool, count (1 or 2) */
    ivec pool;
    int ncorners;
    imap slide;          /* ordered (v, w) -> slide vertex */
    /* arcs: (v, p, q) -> verts */
    imap arcmap;
    ivec arc_v, arc_p, arc_q, arc_start, arc_next;
    ivec arcpool;
    uint8_t *isarc;      /* per vertex, sized generously */
    int isarc_cap;
} bv;

static uint64_t okey(int a, int b) { return ((uint64_t)(uint32_t)a << 32) | (uint32_t)b; }

/* Never through the adjacency: it would be rebuilt from the half-edited mesh. */
static int is_bev(bv *B, int a, int b) {
    return imap_get(&B->bevpairs, pl_pair_key(a, b), 0) != 0;
}

/* ------------------------------------------------------------------ fans */

typedef struct fan {
    int closed;
    ivec faces;
    ivec prevs, nexts; /* the neighbours of v in each face */
} fan;

static fan fan_of(bv *B, int v) {
    mesh *m = B->m;
    fan F;
    int i, nf = m->vf_off[v + 1] - m->vf_off[v], start = -1, cur;
    int *fl = m->vf + m->vf_off[v];
    int *pv = PL_NEW(B->A, int, nf + 1), *nv = PL_NEW(B->A, int, nf + 1);
    uint8_t *used = PL_NEW(B->A, uint8_t, nf + 1);
    memset(&F, 0, sizeof F);
    for (i = 0; i < nf; i++) {
        int f = fl[i], k = mesh_face_corner(m, f, v), n = m->fn[f], j;
        pv[i] = mesh_fv(m, f, (k + n - 1) % n);
        nv[i] = mesh_fv(m, f, (k + 1) % n);
        for (j = 0; j < i; j++)
            if (pv[j] == pv[i]) pl_fail(B->c, "topology", "bevel: a vertex at a beveled edge is non-manifold");
    }
    /* open fans start at the face whose previous edge has no face before it */
    for (i = 0; i < nf && start < 0; i++) {
        int j, found = 0;
        for (j = 0; j < nf; j++)
            if (nv[j] == pv[i]) found = 1;
        if (!found) start = i;
    }
    F.closed = start < 0;
    if (start < 0) start = 0;
    cur = start;
    while (cur >= 0 && !used[cur]) {
        int j, nx = -1;
        used[cur] = 1;
        iv_push(B->A, &F.faces, fl[cur]);
        iv_push(B->A, &F.prevs, pv[cur]);
        iv_push(B->A, &F.nexts, nv[cur]);
        for (j = 0; j < nf; j++)
            if (pv[j] == nv[cur]) nx = j;
        cur = nx;
    }
    if (F.faces.n != nf) pl_fail(B->c, "topology", "bevel: a vertex at a beveled edge joins separate fans of faces");
    return F;
}

/* ------------------------------------------------------------------ corner points and arcs */

static void set_corner(bv *B, int f, int v, int p0, int p1) {
    int idx = B->ncorners++;
    imap_put(B->A, &B->corner, okey(f, v), idx);
    B->cp0[idx] = B->pool.n;
    iv_push(B->A, &B->pool, p0);
    if (p1 >= 0 && p1 != p0) {
        iv_push(B->A, &B->pool, p1);
        B->cpn[idx] = 2;
    } else B->cpn[idx] = 1;
}

static int corner_n(bv *B, int f, int v) {
    int i = imap_get(&B->corner, okey(f, v), -1);
    return i < 0 ? 0 : B->cpn[i];
}

static int corner_pt(bv *B, int f, int v, int j) {
    int i = imap_get(&B->corner, okey(f, v), -1);
    if (j < 0) j = B->cpn[i] - 1;
    return B->pool.a[B->cp0[i] + j];
}

static void mark_arc(bv *B, int vtx) {
    if (vtx >= B->isarc_cap) {
        int nc = pl_newcap(B->isarc_cap, vtx + 1);
        uint8_t *n = PL_NEW(B->A, uint8_t, nc);
        if (B->isarc_cap) memcpy(n, B->isarc, (size_t)B->isarc_cap);
        B->isarc = n;
        B->isarc_cap = nc;
    }
    B->isarc[vtx] = 1;
}

static int is_arc(bv *B, int vtx) { return vtx < B->isarc_cap && B->isarc[vtx]; }

static uint64_t arc_hash(int v, int p, int q) {
    pl_hash h;
    ph_init(&h);
    ph_u32(&h, (uint32_t)v);
    ph_u32(&h, (uint32_t)p);
    ph_u32(&h, (uint32_t)q);
    return h.h;
}

static int find_arc(bv *B, int v, int p, int q) {
    int i = imap_get(&B->arcmap, arc_hash(v, p, q), -1);
    for (; i >= 0; i = B->arc_next.a[i])
        if (B->arc_v.a[i] == v && B->arc_p.a[i] == p && B->arc_q.a[i] == q) return i;
    return -1;
}

/* The inner points of the round profile from p to q around vertex v (segments - 1 points),
 * appended to `out` in order p -> q. `e` (unit, from v along the beveled edge; zero when none)
 * puts the profile's corner level with p and q on the edge. */
static void arc(bv *B, int v, int p, int q, v3 e, ivec *out) {
    mesh *m = B->m;
    int i, a, s = B->segments;
    if (s == 1 || p == q) return;
    a = find_arc(B, v, p, q);
    if (a >= 0) {
        for (i = 0; i < s - 1; i++) iv_push(B->A, out, B->arcpool.a[B->arc_start.a[a] + i]);
        return;
    }
    a = find_arc(B, v, q, p);
    if (a >= 0) {
        for (i = s - 2; i >= 0; i--) iv_push(B->A, out, B->arcpool.a[B->arc_start.a[a] + i]);
        return;
    }
    {
        v3 corner = m->co[v], ap, bq;
        int idx = B->arc_v.n, prevhead;
        uint64_t h = arc_hash(v, p, q);
        if (v3_len2(e) > 0) {
            double t = (v3_dot(v3_sub(m->co[p], m->co[v]), e) + v3_dot(v3_sub(m->co[q], m->co[v]), e)) / 2;
            corner = v3_add(m->co[v], v3_scale(e, t));
        }
        ap = v3_sub(m->co[p], corner);
        bq = v3_sub(m->co[q], corner);
        iv_push(B->A, &B->arc_v, v);
        iv_push(B->A, &B->arc_p, p);
        iv_push(B->A, &B->arc_q, q);
        iv_push(B->A, &B->arc_start, B->arcpool.n);
        prevhead = imap_get(&B->arcmap, h, -1);
        iv_push(B->A, &B->arc_next, prevhead);
        imap_put(B->A, &B->arcmap, h, idx);
        for (i = 1; i < s; i++) {
            double sn, cs;
            int nv;
            dm_sincosd(90.0 * i / s, &sn, &cs);
            nv = mesh_add_vert(m, v3_add(v3_add(corner, v3_scale(ap, 1 - sn)), v3_scale(bq, 1 - cs)));
            mark_arc(B, nv);
            iv_push(B->A, &B->arcpool, nv);
            iv_push(B->A, out, nv);
        }
    }
}

/* Drop consecutive duplicates and out-and-back spurs (... a, x, a ...) from a closed ring. */
static void remove_spurs(ivec *r) {
    int changed = 1, i;
    while (changed && r->n >= 2) {
        int n = r->n;
        changed = 0;
        for (i = 0; i < n; i++) {
            if (r->a[i] == r->a[(i + 1) % n]) {
                memmove(r->a + i, r->a + i + 1, sizeof(int) * (size_t)(n - i - 1));
                r->n--;
                changed = 1;
                break;
            }
            if (n >= 3 && r->a[(i + n - 1) % n] == r->a[(i + 1) % n]) {
                int j = (i + 1) % n, k, w = 0;
                for (k = 0; k < n; k++)
                    if (k != i && k != j) r->a[w++] = r->a[k];
                r->n = w;
                changed = 1;
                break;
            }
        }
    }
}

/* ------------------------------------------------------------------ the operation */

typedef struct strip {
    int like;
    ivec q; /* quads, 4 ints each; a corner fold may insert a vertex into one: kept as lists */
    ivec qn; /* corner count of each quad */
} strip;

void op_bevel(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    bv B;
    ivec es, verts, made;
    const value *angle = opt(c, "angle");
    int i, k, e, nbev = 0, overlaps = 0, nv0;
    uint8_t *isv;
    fan *fans;
    strip *strips;
    v3 overlap_at = V3(0, 0, 0);
    memset(&B, 0, sizeof B);
    memset(&verts, 0, sizeof verts);
    memset(&made, 0, sizeof made);
    B.c = c;
    B.m = m;
    B.A = A;
    B.width = opt_num(c, "width", 0);
    B.segments = opt_int(c, "segments", 1);
    if (!(B.width > 0)) pl_fail(c, "arguments", "bevel: width must be greater than 0");
    if (B.segments < 1 || B.segments > 64) pl_fail(c, "arguments", "bevel: segments must be 1..64");
    mesh_adj(m);
    es = sel_edge_list(m, A);
    if (es.n == 0) pl_fail(c, "selection", "bevel needs selected edges (or faces, whose edges are used)");
    B.bev = PL_NEW(A, uint8_t, m->ne + 1);
    for (i = 0; i < es.n; i++) {
        e = es.a[i];
        if (mesh_edge_nfaces(m, e) != 2) {
            if (m->selkind == K_FACE) continue; /* a face selection's open borders are skipped */
            {
                plob_diag *d = pl_diag(c, PLOB_ERROR, "topology", "bevel: an edge isn't between two faces (border and loose edges can't be beveled)");
                pl_diag_elems(c, d, K_EDGE, m->ev + 2 * e, 1);
                longjmp(c->jb, 1);
            }
        }
        if (angle) {
            double dd = v3_dot(mesh_face_normal(m, m->ef[m->ef_off[e]]), mesh_face_normal(m, m->ef[m->ef_off[e] + 1]));
            if (dd > 1) dd = 1;
            if (dd < -1) dd = -1;
            if (!(dm_acosd(dd) > angle->u.n)) continue;
        }
        B.bev[e] = 1;
        nbev++;
    }
    if (!nbev) {
        if (angle) pl_fail(c, "selection", "bevel: no selected edge is sharper than %g degrees", angle->u.n);
        pl_fail(c, "selection", "bevel: no edge to bevel");
    }
    isv = PL_NEW(A, uint8_t, m->nv + 1);
    imap_init(A, &B.bevpairs, nbev);
    for (e = 0; e < m->ne; e++)
        if (B.bev[e]) {
            isv[m->ev[2 * e]] = isv[m->ev[2 * e + 1]] = 1;
            imap_put(A, &B.bevpairs, pl_pair_key(m->ev[2 * e], m->ev[2 * e + 1]), 1);
        }
    for (i = 0; i < m->nv; i++)
        if (isv[i]) iv_push(A, &verts, i);
    nv0 = m->nv;
    imap_init(A, &B.corner, 64);
    imap_init(A, &B.slide, 64);
    imap_init(A, &B.arcmap, 64);
    B.cp0 = PL_NEW(A, int, m->nc + 1);
    B.cpn = PL_NEW(A, int, m->nc + 1);
    fans = PL_NEW(A, fan, verts.n + 1);
    for (i = 0; i < verts.n; i++) fans[i] = fan_of(&B, verts.a[i]);

    /* slide and miter points, vertex by vertex */
    for (i = 0; i < verts.n; i++) {
        int v = verts.a[i], nf = fans[i].faces.n, j;
        ivec ws;          /* unbeveled neighbours in order of first use */
        double *sum = PL_NEW(A, double, 2 * nf + 2);
        int *cnt = PL_NEW(A, int, 2 * nf + 2);
        memset(&ws, 0, sizeof ws);
        for (j = 0; j < nf; j++) {
            int pv = fans[i].prevs.a[j], nx = fans[i].nexts.a[j];
            int bp = is_bev(&B, v, pv), bn = is_bev(&B, v, nx);
            if (bp != bn) {
                v3 up = v3_norm(v3_sub(m->co[pv], m->co[v])), un = v3_norm(v3_sub(m->co[nx], m->co[v]));
                double sn = v3_len(v3_cross(up, un)), d = B.width / (sn > 0.05 ? sn : 0.05);
                int w = bp ? nx : pv, t;
                for (t = 0; t < ws.n && ws.a[t] != w; t++) {
                }
                if (t == ws.n) iv_push(A, &ws, w);
                sum[t] += d;
                cnt[t]++;
            }
        }
        for (j = 0; j < ws.n; j++) {
            int w = ws.a[j];
            double d = sum[j] / cnt[j], len = v3_dist(m->co[v], m->co[w]);
            v3 dir = v3_norm(v3_sub(m->co[w], m->co[v]));
            if (d > len * 0.5 + 1e-9) {
                if (!overlaps) overlap_at = v3_mid(m->co[v], m->co[w]);
                overlaps++;
            }
            imap_put(A, &B.slide, okey(v, w), mesh_add_vert(m, v3_add(m->co[v], v3_scale(dir, d < len * 0.999 ? d : len * 0.999))));
        }
        for (j = 0; j < nf; j++) {
            int f = fans[i].faces.a[j], pv = fans[i].prevs.a[j], nx = fans[i].nexts.a[j];
            int bp = is_bev(&B, v, pv), bn = is_bev(&B, v, nx);
            if (bp && bn) {
                v3 up = v3_norm(v3_sub(m->co[pv], m->co[v])), un = v3_norm(v3_sub(m->co[nx], m->co[v]));
                double sn = v3_len(v3_cross(up, un));
                int mv = mesh_add_vert(m, v3_add(m->co[v], v3_scale(v3_add(up, un), B.width / (sn > 0.05 ? sn : 0.05))));
                set_corner(&B, f, v, mv, -1);
            } else if (bn) set_corner(&B, f, v, imap_get(&B.slide, okey(v, pv), v), -1);
            else if (bp) set_corner(&B, f, v, imap_get(&B.slide, okey(v, nx), v), -1);
            else set_corner(&B, f, v, imap_get(&B.slide, okey(v, pv), v), imap_get(&B.slide, okey(v, nx), v));
        }
    }
    if (overlaps)
        pl_diag(c, PLOB_WARNING, "bevel-overlap",
                "the bevel is wider than half of %d edge%s it slides along (e.g. near [%.4g, %.4g, %.4g]); use a smaller width or "
                "bevel fewer edges",
                overlaps, overlaps > 1 ? "s" : "", overlap_at.x, overlap_at.y, overlap_at.z);

    /* strips along each beveled edge (edge order); kept aside: a corner may fold into one */
    strips = PL_NEW(A, strip, nbev + 1);
    {
        int si = 0;
        for (e = 0; e < m->ne; e++) {
            int f1, f2, v1, v2, p1v1, p1v2, p2v1, p2v2, s;
            ivec end1, end2;
            v3 dir;
            if (!B.bev[e]) continue;
            f1 = m->ef[m->ef_off[e]];
            f2 = m->ef[m->ef_off[e] + 1];
            if (mesh_face_has_directed(m, f1, m->ev[2 * e], m->ev[2 * e + 1])) {
                v1 = m->ev[2 * e];
                v2 = m->ev[2 * e + 1];
            } else {
                v1 = m->ev[2 * e + 1];
                v2 = m->ev[2 * e];
            }
            p1v1 = corner_pt(&B, f1, v1, -1);
            p1v2 = corner_pt(&B, f1, v2, 0);
            p2v1 = corner_pt(&B, f2, v1, 0);
            p2v2 = corner_pt(&B, f2, v2, -1);
            dir = v3_norm(v3_sub(m->co[v2], m->co[v1]));
            memset(&end1, 0, sizeof end1);
            memset(&end2, 0, sizeof end2);
            iv_push(A, &end1, p1v1);
            arc(&B, v1, p1v1, p2v1, dir, &end1);
            iv_push(A, &end1, p2v1);
            iv_push(A, &end2, p1v2);
            arc(&B, v2, p1v2, p2v2, v3_neg(dir), &end2);
            iv_push(A, &end2, p2v2);
            /* an end whose two points are one vertex has no arc: repeat the point (the strip's
             * faces drop repeated corners when they are added) */
            while (end1.n < B.segments + 1) iv_push(A, &end1, p2v1);
            while (end2.n < B.segments + 1) iv_push(A, &end2, p2v2);
            memset(&strips[si], 0, sizeof strips[si]);
            strips[si].like = f1;
            for (s = 0; s < B.segments; s++) {
                iv_push(A, &strips[si].q, end2.a[s]);
                iv_push(A, &strips[si].q, end1.a[s]);
                iv_push(A, &strips[si].q, end1.a[s + 1]);
                iv_push(A, &strips[si].q, end2.a[s + 1]);
                iv_push(A, &strips[si].qn, 4);
            }
            si++;
        }
    }

    /* rewrite the faces around beveled vertices (face order) */
    {
        uint8_t *touched = PL_NEW(A, uint8_t, m->nf + 1);
        int f;
        for (i = 0; i < verts.n; i++)
            for (k = 0; k < fans[i].faces.n; k++) touched[fans[i].faces.a[k]] = 1;
        for (f = 0; f < m->nf; f++) {
            ivec out;
            int n = m->fn[f], j, w;
            int *orig;
            if (!touched[f]) continue;
            memset(&out, 0, sizeof out);
            orig = PL_NEW(A, int, n);
            memcpy(orig, mesh_fverts(m, f), sizeof(int) * (size_t)n);
            for (k = 0; k < n; k++) {
                int v = orig[k], cn = corner_n(&B, f, v);
                if (!cn) {
                    iv_push(A, &out, v);
                    continue;
                }
                for (j = 0; j < cn; j++) {
                    if (j > 0) arc(&B, v, corner_pt(&B, f, v, j - 1), corner_pt(&B, f, v, j), V3(0, 0, 0), &out);
                    iv_push(A, &out, corner_pt(&B, f, v, j));
                }
            }
            /* drop entries equal to their successor (cyclic) */
            w = 0;
            for (k = 0; k < out.n; k++)
                if (out.a[k] != out.a[(k + 1) % out.n]) out.a[w++] = out.a[k];
            mesh_set_face_verts(m, f, out.a, w);
        }
    }

    /* corner patches where three or more points surround a vertex */
    {
        ivec patches, plike;
        memset(&patches, 0, sizeof patches);
        memset(&plike, 0, sizeof plike);
        for (i = 0; i < verts.n; i++) {
            int v = verts.a[i], nf = fans[i].faces.n, j;
            ivec ring;
            memset(&ring, 0, sizeof ring);
            for (j = 0; j < nf; j++) {
                int f = fans[i].faces.a[j], cn = corner_n(&B, f, v), t;
                for (t = 0; t < cn; t++) {
                    if (t > 0) arc(&B, v, corner_pt(&B, f, v, t - 1), corner_pt(&B, f, v, t), V3(0, 0, 0), &ring);
                    iv_push(A, &ring, corner_pt(&B, f, v, t));
                }
                if (fans[i].closed || j + 1 < nf) {
                    int nfc = fans[i].faces.a[(j + 1) % nf];
                    int q = corner_pt(&B, nfc, v, 0), p = corner_pt(&B, f, v, -1);
                    if (is_bev(&B, v, fans[i].nexts.a[j]) && p != q) arc(&B, v, p, q, V3(0, 0, 0), &ring);
                }
            }
            remove_spurs(&ring);
            if (ring.n >= 3 && fans[i].closed) {
                v3 *pts = PL_NEW(A, v3, ring.n);
                double area, span = 0;
                for (k = 0; k < ring.n; k++) {
                    double d;
                    pts[k] = m->co[ring.a[k]];
                    d = v3_dist(pts[k], pts[0]);
                    if (d > span) span = d;
                }
                area = v3_len(newell_of(pts, ring.n)) / 2;
                if (ring.n == 3 && area < span * span * 1e-4) {
                    /* degenerate corner (v lies between two slide points): fold v into the strip end */
                    int vi = -1, folded = 0, s, qi;
                    for (k = 0; k < 3; k++)
                        if (ring.a[k] == v) vi = k;
                    if (vi >= 0) {
                        int pa = ring.a[(vi + 1) % 3], pb = ring.a[(vi + 2) % 3];
                        for (s = 0; s < nbev && !folded; s++) {
                            int off = 0;
                            for (qi = 0; qi < strips[s].qn.n && !folded; qi++) {
                                int qn = strips[s].qn.a[qi], ia = -1, ib = -1, t;
                                for (t = 0; t < qn; t++) {
                                    if (strips[s].q.a[off + t] == pa) ia = t;
                                    if (strips[s].q.a[off + t] == pb) ib = t;
                                }
                                if (ia >= 0 && ib >= 0) {
                                    int at = (ia + 1) % qn == ib ? ib : ia;
                                    /* insert v at position `at` of this quad */
                                    iv_push(A, &strips[s].q, 0);
                                    memmove(strips[s].q.a + off + at + 1, strips[s].q.a + off + at,
                                            sizeof(int) * (size_t)(strips[s].q.n - 1 - (off + at)));
                                    strips[s].q.a[off + at] = v;
                                    strips[s].qn.a[qi]++;
                                    folded = 1;
                                }
                                off += qn;
                            }
                        }
                    }
                    if (folded) continue;
                }
                {
                    /* the patch uses each ring edge opposite to the faces around: reversed */
                    int R[64], n = ring.n, arcs = 0;
                    if (n <= 64) {
                        for (k = 0; k < n; k++) R[k] = ring.a[n - 1 - k];
                        for (k = 0; k < n; k++) arcs += is_arc(&B, R[k]) != is_arc(&B, R[(k + 1) % n]);
                    }
                    if (B.segments == 2 && n == 6 && arcs == 6) {
                        /* a round corner where three strips meet: three quads around a point on the
                         * rounded corner (on the sphere through the profile midpoints for a cube) */
                        v3 ac = V3(0, 0, 0), mc = V3(0, 0, 0), cp;
                        int cv;
                        for (k = 0; k < 6; k++) {
                            if (is_arc(&B, R[k])) ac = v3_add(ac, m->co[R[k]]);
                            else mc = v3_add(mc, m->co[R[k]]);
                        }
                        ac = v3_scale(ac, 1.0 / 3);
                        cp = v3_add(ac, v3_scale(v3_sub(ac, v3_scale(mc, 1.0 / 3)), 0.765));
                        cv = mesh_add_vert(m, cp);
                        for (k = 0; k < 6; k++) {
                            int q[4];
                            if (is_arc(&B, R[k])) continue;
                            q[0] = R[(k + 5) % 6];
                            q[1] = R[k];
                            q[2] = R[(k + 1) % 6];
                            q[3] = cv;
                            iv_push(A, &patches, 4);
                            for (j = 0; j < 4; j++) iv_push(A, &patches, q[j]);
                            iv_push(A, &plike, fans[i].faces.a[0]);
                        }
                    } else {
                        iv_push(A, &patches, n);
                        for (k = 0; k < n; k++) iv_push(A, &patches, ring.a[n - 1 - k]);
                        iv_push(A, &plike, fans[i].faces.a[0]);
                    }
                }
            }
        }
        /* add strips, then patches */
        for (i = 0; i < nbev; i++) {
            int off = 0, qi;
            for (qi = 0; qi < strips[i].qn.n; qi++) {
                int qn = strips[i].qn.a[qi], *q = strips[i].q.a + off, w = 0, t;
                int dd[16];
                for (t = 0; t < qn && t < 16; t++)
                    if (q[t] != q[(t + 1) % qn]) dd[w++] = q[t];
                if (w >= 3) iv_push(A, &made, mesh_add_face(m, dd, w, strips[i].like));
                off += qn;
            }
        }
        {
            int off = 0, pi = 0;
            while (off < patches.n) {
                int n = patches.a[off];
                iv_push(A, &made, mesh_add_face(m, patches.a + off + 1, n, plike.a[pi++]));
                off += n + 1;
            }
        }
    }
    /* edge flags of unbeveled edges move to their slide points */
    {
        int n = m->nea;
        edge_attr *old = PL_NEW(A, edge_attr, n + 1);
        if (n > 0) memcpy(old, m->ea, sizeof(edge_attr) * (size_t)n);
        for (i = 0; i < n; i++) {
            int s1 = imap_get(&B.slide, okey(old[i].a, old[i].b), -1), s2 = imap_get(&B.slide, okey(old[i].b, old[i].a), -1);
            int a0 = s1 >= 0 ? s1 : old[i].a, b0 = s2 >= 0 ? s2 : old[i].b;
            if (s1 >= 0 || s2 >= 0) mesh_set_edge_flags(m, a0, b0, old[i].flags, 0);
        }
    }
    /* beveled vertices nothing uses any more go away */
    {
        uint8_t *used = PL_NEW(A, uint8_t, m->nv + 1), *dead = PL_NEW(A, uint8_t, m->nv + 1);
        int f, any = 0, *vmap = PL_NEW(A, int, m->nv + 1), nm = 0;
        for (f = 0; f < m->nf; f++)
            for (k = 0; k < m->fn[f]; k++) used[mesh_fv(m, f, k)] = 1;
        for (i = 0; i < m->nw; i++) used[m->wire[2 * i]] = used[m->wire[2 * i + 1]] = 1;
        for (i = 0; i < verts.n; i++)
            if (!used[verts.a[i]]) {
                dead[verts.a[i]] = 1;
                any = 1;
            }
        (void)nv0;
        sel_faces(m, A, made.a, made.n);
        if (any) mesh_delete(m, A, dead, NULL, NULL, vmap, NULL);
        (void)nm;
    }
    pl_set_group(c, "bevel", K_FACE, made.a, made.n);
}
