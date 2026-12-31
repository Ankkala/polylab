/* Triangle intersection checks (spec/validation.md): after a step, faces that cross others of their
 * part or overlap others in their plane; for the finished model, clashes between tagged parts
 * (`expect apart:`). */
#include "internal.h"
#include "topo.h"

#define ISECT_EPS 1e-10

typedef struct tri3 {
    int v[3];       /* mesh vertices */
    int face, island, obj, asked;
    v3 p[3], n;     /* the corners, the unit normal (zero without an area) */
    double lo[3], hi[3];
} tri3;

/* Interval of triangle (with signed plane distances d0..d2 and projections p0..p2 on the line)
 * where it crosses the other plane. Möller 1997, without division by a vanishing value. */
static int interval(double p0, double p1, double p2, double d0, double d1, double d2, double *a, double *b) {
    double t0, t1;
    if (d0 * d1 > 0) { /* p2 alone on its side */
        t0 = p2 + (p0 - p2) * d2 / (d2 - d0);
        t1 = p2 + (p1 - p2) * d2 / (d2 - d1);
    } else if (d0 * d2 > 0) {
        t0 = p1 + (p0 - p1) * d1 / (d1 - d0);
        t1 = p1 + (p2 - p1) * d1 / (d1 - d2);
    } else if (d1 * d2 > 0 || d0 != 0) {
        t0 = p0 + (p1 - p0) * d0 / (d0 - d1);
        t1 = p0 + (p2 - p0) * d0 / (d0 - d2);
    } else if (d1 != 0) {
        t0 = p1 + (p0 - p1) * d1 / (d1 - d0);
        t1 = p1 + (p2 - p1) * d1 / (d1 - d2);
    } else if (d2 != 0) {
        t0 = p2 + (p0 - p2) * d2 / (d2 - d0);
        t1 = p2 + (p1 - p2) * d2 / (d2 - d1);
    } else return 0; /* coplanar */
    *a = t0 < t1 ? t0 : t1;
    *b = t0 < t1 ? t1 : t0;
    return 1;
}

/* Do the interiors of two triangles cross? Touching (within ISECT_EPS) and coplanar pairs don't
 * count. */
static int tri_tri(v3 a0, v3 a1, v3 a2, v3 b0, v3 b1, v3 b2) {
    v3 n1 = v3_cross(v3_sub(a1, a0), v3_sub(a2, a0)), n2 = v3_cross(v3_sub(b1, b0), v3_sub(b2, b0)), dir;
    double l1 = v3_len(n1), l2 = v3_len(n2), da[3], db[3], pa[3], pb[3], s0, s1, t0, t1;
    int i, ax;
    if (l1 == 0 || l2 == 0) return 0;
    n1 = v3_scale(n1, 1 / l1);
    n2 = v3_scale(n2, 1 / l2);
    db[0] = v3_dot(n1, v3_sub(b0, a0));
    db[1] = v3_dot(n1, v3_sub(b1, a0));
    db[2] = v3_dot(n1, v3_sub(b2, a0));
    for (i = 0; i < 3; i++)
        if (dm_abs(db[i]) < ISECT_EPS) db[i] = 0;
    if ((db[0] > 0 && db[1] > 0 && db[2] > 0) || (db[0] < 0 && db[1] < 0 && db[2] < 0)) return 0;
    da[0] = v3_dot(n2, v3_sub(a0, b0));
    da[1] = v3_dot(n2, v3_sub(a1, b0));
    da[2] = v3_dot(n2, v3_sub(a2, b0));
    for (i = 0; i < 3; i++)
        if (dm_abs(da[i]) < ISECT_EPS) da[i] = 0;
    if ((da[0] > 0 && da[1] > 0 && da[2] > 0) || (da[0] < 0 && da[1] < 0 && da[2] < 0)) return 0;
    if (da[0] == 0 && da[1] == 0 && da[2] == 0) return 0;
    dir = v3_cross(n1, n2);
    ax = 0;
    if (dm_abs(dir.y) > dm_abs(v3_comp(dir, ax))) ax = 1;
    if (dm_abs(dir.z) > dm_abs(v3_comp(dir, ax))) ax = 2;
    pa[0] = v3_comp(a0, ax);
    pa[1] = v3_comp(a1, ax);
    pa[2] = v3_comp(a2, ax);
    pb[0] = v3_comp(b0, ax);
    pb[1] = v3_comp(b1, ax);
    pb[2] = v3_comp(b2, ax);
    if (!interval(pa[0], pa[1], pa[2], da[0], da[1], da[2], &s0, &s1)) return 0;
    if (!interval(pb[0], pb[1], pb[2], db[0], db[1], db[2], &t0, &t1)) return 0;
    return !(s1 <= t0 + ISECT_EPS || t1 <= s0 + ISECT_EPS);
}

static int cmp_lo_x(const void *ctx, int a, int b) {
    const tri3 *t = (const tri3 *)ctx;
    return t[a].lo[0] < t[b].lo[0] ? -1 : t[a].lo[0] > t[b].lo[0];
}

/* Collect triangles of the faces accepted by `facemask` (NULL: all). island may be NULL. */
static int collect(const mesh *m, pl_arena *A, const uint8_t *facemask, const int *island, tri3 **out) {
    int f, n = 0, cap = 0, k;
    tri3 *t = NULL;
    for (f = 0; f < m->nf; f++)
        if (!facemask || facemask[f]) cap += m->fn[f] - 2;
    t = PL_NEW(A, tri3, cap + 1);
    for (f = 0; f < m->nf; f++) {
        int *loc, nt, j;
        if (facemask && !facemask[f]) continue;
        loc = PL_NEW(A, int, 3 * m->fn[f]);
        nt = triangulate_face(m, f, loc, A);
        for (j = 0; j < nt; j++) {
            tri3 *x = &t[n++];
            x->face = f;
            for (k = 0; k < 3; k++) {
                x->v[k] = mesh_fv(m, f, loc[3 * j + k]);
                x->p[k] = m->co[x->v[k]];
            }
            x->n = v3_cross(v3_sub(x->p[1], x->p[0]), v3_sub(x->p[2], x->p[0]));
            {
                double l = v3_len(x->n);
                x->n = l > 0 ? v3_scale(x->n, 1 / l) : V3(0, 0, 0);
            }
            x->obj = 0;
            x->island = island ? island[x->v[0]] : 0;
            for (k = 0; k < 3; k++) {
                x->lo[k] = x->hi[k] = v3_comp(m->co[x->v[0]], k);
            }
            for (k = 1; k < 3; k++) {
                int a;
                for (a = 0; a < 3; a++) {
                    double c = v3_comp(m->co[x->v[k]], a);
                    if (c < x->lo[a]) x->lo[a] = c;
                    if (c > x->hi[a]) x->hi[a] = c;
                }
            }
        }
    }
    *out = t;
    return n;
}

static int share_vertex(const tri3 *a, const tri3 *b) {
    int i, j;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            if (a->v[i] == b->v[j]) return 1;
    return 0;
}

/* Sweep and prune over x; calls hit(ctx, i, j) for every pair (i < j in sorted order, then by
 * index) whose boxes overlap, until it returns nonzero. */
typedef int (*pair_fn)(void *ctx, const tri3 *a, const tri3 *b);

static void sweep(pl_arena *A, tri3 *t, int n, pair_fn hit, void *ctx) {
    int *ord = PL_NEW(A, int, n + 1), i, j;
    for (i = 0; i < n; i++) ord[i] = i;
    pl_sort_ints(A, ord, n, cmp_lo_x, t);
    for (i = 0; i < n; i++) {
        const tri3 *a = &t[ord[i]];
        for (j = i + 1; j < n; j++) {
            const tri3 *b = &t[ord[j]];
            if (b->lo[0] > a->hi[0]) break;
            if (b->lo[1] > a->hi[1] || a->lo[1] > b->hi[1] || b->lo[2] > a->hi[2] || a->lo[2] > b->hi[2]) continue;
            if (hit(ctx, a, b)) return;
        }
    }
}

/* ------------------------------------------------------------------ faces that touch after a step */

#define NEAR_PLANE 1e-4  /* meters: how far from one plane two overlapping triangles may be */
#define SAME_CORNER 1e-6
#define SLIVER 1e-4      /* meters: an overlap no wider than this doesn't count */

static int near_plane(const tri3 *a, const tri3 *b) {
    int k;
    for (k = 0; k < 3; k++)
        if (dm_abs(v3_dot(a->n, v3_sub(b->p[k], a->p[0]))) > NEAR_PLANE) return 0;
    return 1;
}

static int corners_meet(v3 p, v3 q) {
    v3 d = v3_sub(p, q);
    return dm_abs(d.x) <= SAME_CORNER && dm_abs(d.y) <= SAME_CORNER && dm_abs(d.z) <= SAME_CORNER;
}

static int same_triangle(const tri3 *a, const tri3 *b) {
    static const int perm[6][3] = {{0, 1, 2}, {1, 2, 0}, {2, 0, 1}, {0, 2, 1}, {2, 1, 0}, {1, 0, 2}};
    int i;
    for (i = 0; i < 6; i++)
        if (corners_meet(a->p[0], b->p[perm[i][0]]) && corners_meet(a->p[1], b->p[perm[i][1]]) && corners_meet(a->p[2], b->p[perm[i][2]])) return 1;
    return 0;
}

/* Do they share more than a sliver of their plane? a clipped by b's edges, both seen along the axis
 * a's normal is longest on. The piece they share goes to *out unless that is NULL. */
static int share_area(const tri3 *a, const tri3 *b, region *out) {
    double P[8][2], Q[8][2], bb[3][2], sg, area = 0, lo[2], hi[2], w;
    int ax = 0, u, v, i, k, n = 3;
    if (dm_abs(a->n.y) > dm_abs(v3_comp(a->n, ax))) ax = 1;
    if (dm_abs(a->n.z) > dm_abs(v3_comp(a->n, ax))) ax = 2;
    u = (ax + 1) % 3;
    v = (ax + 2) % 3;
    sg = v3_comp(a->n, ax) > 0 ? 1 : -1; /* counter-clockwise in (u, v), or not; b runs the same way */
    for (i = 0; i < 3; i++) {
        P[i][0] = v3_comp(a->p[i], u);
        P[i][1] = v3_comp(a->p[i], v);
        bb[i][0] = v3_comp(b->p[i], u);
        bb[i][1] = v3_comp(b->p[i], v);
    }
    for (k = 0; k < 3; k++) {
        const double *c = bb[k], *d = bb[(k + 1) % 3];
        int m = 0;
        for (i = 0; i < n; i++) {
            const double *x = P[i], *y = P[(i + 1) % n];
            double dx = sg * ((d[0] - c[0]) * (x[1] - c[1]) - (d[1] - c[1]) * (x[0] - c[0]));
            double dy = sg * ((d[0] - c[0]) * (y[1] - c[1]) - (d[1] - c[1]) * (y[0] - c[0]));
            if (dx >= 0) {
                Q[m][0] = x[0];
                Q[m++][1] = x[1];
            }
            if ((dx > 0 && dy < 0) || (dx < 0 && dy > 0)) {
                double t = dx / (dx - dy);
                Q[m][0] = x[0] + t * (y[0] - x[0]);
                Q[m++][1] = x[1] + t * (y[1] - x[1]);
            }
        }
        n = m;
        if (n < 3) return 0;
        memcpy(P, Q, sizeof P);
    }
    for (k = 0; k < 2; k++) lo[k] = hi[k] = P[0][k];
    for (i = 0; i < n; i++) {
        const double *x = P[i], *y = P[(i + 1) % n];
        area += x[0] * y[1] - y[0] * x[1];
        for (k = 0; k < 2; k++) {
            if (x[k] < lo[k]) lo[k] = x[k];
            if (x[k] > hi[k]) hi[k] = x[k];
        }
    }
    w = hi[0] - lo[0] > hi[1] - lo[1] ? hi[0] - lo[0] : hi[1] - lo[1];
    if (!(dm_abs(area) * 0.5 > SLIVER * w)) return 0;
    if (out) {
        out->n = n;
        out->normal = a->n;
        for (i = 0; i < n; i++) { /* back into a's plane */
            double c[3];
            c[u] = P[i][0];
            c[v] = P[i][1];
            c[ax] = v3_comp(a->p[0], ax) - (v3_comp(a->n, u) * (c[u] - v3_comp(a->p[0], u)) + v3_comp(a->n, v) * (c[v] - v3_comp(a->p[0], v))) / v3_comp(a->n, ax);
            out->p[i] = V3(c[0], c[1], c[2]);
        }
    }
    return 1;
}

/* a before b (object, face, triangle): the result doesn't depend on which is asked about */
static int overlap(const tri3 *a, const tri3 *b) {
    if (!(v3_dot(a->n, b->n) > 0)) return 0;
    if (!near_plane(a, b) && !near_plane(b, a)) return 0;
    return !same_triangle(a, b) && share_area(a, b, NULL);
}

/* A tree of boxes over triangles: the triangles in Morton order of their boxes' middles, the node of
 * a range over those of its halves, node k's children 2k and 2k + 1. */
#define LEAF 4
typedef struct box {
    double lo[3], hi[3];
} box;
typedef struct tree {
    const tri3 *t;
    int *ord;
    box *node;
} tree;

static int cmp_code(const void *ctx, int a, int b) {
    const uint64_t *k = (const uint64_t *)ctx;
    return k[a] < k[b] ? -1 : k[a] > k[b];
}

static void tree_node(tree *T, int k, int lo, int hi) {
    box *B = &T->node[k];
    int i, a;
    if (hi - lo > LEAF) {
        int mid = lo + (hi - lo) / 2;
        const box *L = &T->node[2 * k], *R = &T->node[2 * k + 1];
        tree_node(T, 2 * k, lo, mid);
        tree_node(T, 2 * k + 1, mid, hi);
        for (a = 0; a < 3; a++) {
            B->lo[a] = L->lo[a] < R->lo[a] ? L->lo[a] : R->lo[a];
            B->hi[a] = L->hi[a] > R->hi[a] ? L->hi[a] : R->hi[a];
        }
        return;
    }
    for (i = lo; i < hi; i++) {
        const tri3 *t = &T->t[T->ord[i]];
        for (a = 0; a < 3; a++) {
            if (i == lo || t->lo[a] < B->lo[a]) B->lo[a] = t->lo[a];
            if (i == lo || t->hi[a] > B->hi[a]) B->hi[a] = t->hi[a];
        }
    }
}

static void tree_build(tree *T, pl_arena *A, const tri3 *t, int n) {
    uint64_t *code = PL_NEW(A, uint64_t, n + 1);
    double lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    int i, a, bit;
    T->t = t;
    T->ord = PL_NEW(A, int, n + 1);
    T->node = PL_NEW(A, box, 2 * n + 8);
    for (i = 0; i < n; i++)
        for (a = 0; a < 3; a++) {
            if (!i || t[i].lo[a] < lo[a]) lo[a] = t[i].lo[a];
            if (!i || t[i].hi[a] > hi[a]) hi[a] = t[i].hi[a];
        }
    for (i = 0; i < n; i++) {
        T->ord[i] = i;
        for (a = 0; a < 3; a++) {
            double w = hi[a] - lo[a], x = w > 0 ? (0.5 * (t[i].lo[a] + t[i].hi[a]) - lo[a]) / w * 1048575.0 : 0;
            uint64_t q = (uint64_t)(x > 0 ? x : 0);
            for (bit = 0; bit < 20; bit++) code[i] |= (q >> bit & 1) << (3 * bit + a);
        }
    }
    pl_sort_ints(A, T->ord, n, cmp_code, code);
    if (n) tree_node(T, 1, 0, n);
}

typedef struct contact_ctx {
    pl_ctx *c;
    const tree *T;
    uint8_t *crossing;
    face_pair *v;
    int n, cap;
} contact_ctx;

static int boxes_meet(const double *alo, const double *ahi, const double *blo, const double *bhi) {
    int a;
    for (a = 0; a < 3; a++)
        if (blo[a] > ahi[a] + NEAR_PLANE || alo[a] > bhi[a] + NEAR_PLANE) return 0;
    return 1;
}

/* triangle i, of the current object, against those of a node */
static void contacts(contact_ctx *s, int i, int k, int lo, int hi) {
    const tree *T = s->T;
    const tri3 *x = &T->t[i];
    int j, cur = s->c->curobj, drawn = s->c->objs[cur].exported; /* a helper's faces don't flicker */
    if (!boxes_meet(x->lo, x->hi, T->node[k].lo, T->node[k].hi)) return;
    if (hi - lo > LEAF) {
        int mid = lo + (hi - lo) / 2;
        contacts(s, i, 2 * k, lo, mid);
        contacts(s, i, 2 * k + 1, mid, hi);
        return;
    }
    for (j = lo; j < hi; j++) {
        int q = T->ord[j];
        const tri3 *y = &T->t[q], *a = i < q ? x : y, *b = i < q ? y : x;
        if (y->obj == cur && ((y->asked && q <= i) || y->face == x->face)) continue; /* each pair once */
        if (!boxes_meet(x->lo, x->hi, y->lo, y->hi)) continue;
        if (y->obj == cur && y->island == x->island && !(s->crossing[x->face] && s->crossing[y->face]) && !share_vertex(x, y) &&
            tri_tri(a->p[0], a->p[1], a->p[2], b->p[0], b->p[1], b->p[2]))
            s->crossing[x->face] = s->crossing[y->face] = 1;
        if (drawn && overlap(a, b)) {
            face_pair *p;
            PL_ARENA_RESERVE(&s->c->scratch, face_pair, s->v, s->cap, s->n + 1);
            p = &s->v[s->n++];
            p->oa = a->obj;
            p->fa = a->face;
            p->ob = b->obj;
            p->fb = b->face;
            p->ta = i < q ? i : q;
            p->tb = i < q ? q : i;
        }
    }
}

static int cmp_pair(const void *ctx, int a, int b) {
    const face_pair *v = (const face_pair *)ctx;
    if (v[a].ta != v[b].ta) return v[a].ta < v[b].ta ? -1 : 1;
    return v[a].tb < v[b].tb ? -1 : v[a].tb > v[b].tb;
}

static void face_box(const mesh *m, int f, double *lo, double *hi) {
    int k, a;
    for (k = 0; k < m->fn[f]; k++) {
        v3 p = m->co[mesh_fv(m, f, k)];
        for (a = 0; a < 3; a++) {
            double x = v3_comp(p, a);
            if (!k || x < lo[a]) lo[a] = x;
            if (!k || x > hi[a]) hi[a] = x;
        }
    }
}

int find_contacts(pl_ctx *c, const uint8_t *asked, uint8_t *crossing, face_pair **pairs, region **where) {
    pl_arena *A = &c->scratch;
    int *island, *count = PL_NEW(A, int, c->nobjs + 1), *ord, n = 0, i, k, o, f, at = 0, first = 1, cur = c->curobj;
    tri3 **part = PL_NEW(A, tri3 *, c->nobjs + 1), *all;
    double lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0}, flo[3], fhi[3];
    contact_ctx s;
    tree T;
    *pairs = NULL;
    *where = NULL;
    for (f = 0; f < c->m.nf; f++) { /* the box of what is asked about */
        if (asked && !asked[f]) continue;
        face_box(&c->m, f, flo, fhi);
        for (k = 0; k < 3; k++) {
            if (first || flo[k] < lo[k]) lo[k] = flo[k];
            if (first || fhi[k] > hi[k]) hi[k] = fhi[k];
        }
        first = 0;
    }
    if (first) return 0;
    mesh_islands(&c->m, A, &island);
    for (o = 0; o < c->nobjs; o++) { /* the faces of each object near it */
        const mesh *m = pl_object_mesh(c, o);
        uint8_t *near;
        int any = 0;
        if (o != cur && !(c->objs[cur].exported && c->objs[o].exported && c->objs[o].kind == PL_OBJ_MESH)) continue;
        near = PL_NEW(A, uint8_t, m->nf + 1);
        for (f = 0; f < m->nf; f++) {
            if (!m->fn[f]) continue;
            face_box(m, f, flo, fhi);
            if (boxes_meet(lo, hi, flo, fhi)) near[f] = 1, any = 1;
        }
        if (any) count[o] = collect(m, A, near, o == cur ? island : NULL, &part[o]);
        n += count[o];
    }
    all = PL_NEW(A, tri3, n + 1);
    for (o = 0; o < c->nobjs; o++)
        for (i = 0; i < count[o]; i++, at++) {
            all[at] = part[o][i];
            all[at].obj = o;
            all[at].asked = o == cur && (!asked || asked[all[at].face]);
        }
    memset(&s, 0, sizeof s);
    tree_build(&T, A, all, n);
    s.c = c;
    s.T = &T;
    s.crossing = crossing;
    for (i = 0; i < n; i++)
        if (all[i].asked) contacts(&s, i, 1, 0, n);
    if (!s.n) return 0;
    /* in the faces' order, however they were found */
    ord = PL_NEW(A, int, s.n + 1);
    for (i = 0; i < s.n; i++) ord[i] = i;
    pl_sort_ints(A, ord, s.n, cmp_pair, s.v);
    *pairs = PL_NEW(A, face_pair, s.n);
    for (i = 0; i < s.n; i++) (*pairs)[i] = s.v[ord[i]];
    if (s.n <= MAX_REGIONS) {
        *where = PL_NEW(A, region, s.n);
        for (i = 0; i < s.n; i++) share_area(&all[(*pairs)[i].ta], &all[(*pairs)[i].tb], &(*where)[i]);
    }
    return s.n;
}

/* ------------------------------------------------------------------ parts that must stay apart */

typedef struct clash_ctx {
    mesh *m;
    const uint8_t *in_a, *in_b;
    int found;
    v3 at;
} clash_ctx;

static int clash_hit(void *vc, const tri3 *a, const tri3 *b) {
    clash_ctx *s = (clash_ctx *)vc;
    mesh *m = s->m;
    int ab = s->in_a[a->face] && s->in_b[b->face], ba = s->in_a[b->face] && s->in_b[a->face];
    if (!ab && !ba) return 0;
    if (share_vertex(a, b)) return 0;
    if (!tri_tri(m->co[a->v[0]], m->co[a->v[1]], m->co[a->v[2]], m->co[b->v[0]], m->co[b->v[1]], m->co[b->v[2]])) return 0;
    s->found = 1;
    s->at = v3_mid(mesh_face_center(m, a->face), mesh_face_center(m, b->face));
    return 1;
}

/* Do any faces tagged ta cross any faces tagged tb? */
int find_clash(mesh *m, pl_arena *A, int ta, int tb, v3 *at) {
    uint8_t *ia = PL_NEW(A, uint8_t, m->nf + 1), *ib = PL_NEW(A, uint8_t, m->nf + 1), *either = PL_NEW(A, uint8_t, m->nf + 1);
    int f, *island, n;
    tri3 *t;
    clash_ctx s;
    for (f = 0; f < m->nf; f++) {
        ia[f] = (uint8_t)mesh_face_has_tag(m, f, ta);
        ib[f] = (uint8_t)mesh_face_has_tag(m, f, tb);
        either[f] = ia[f] || ib[f];
    }
    mesh_islands(m, A, &island);
    n = collect(m, A, either, island, &t);
    s.m = m;
    s.in_a = ia;
    s.in_b = ib;
    s.found = 0;
    sweep(A, t, n, clash_hit, &s);
    if (s.found) *at = s.at;
    return s.found;
}
