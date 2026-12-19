/* Triangle intersection checks for the finished model (spec/validation.md): self-intersection
 * within a part, and clashes between tagged parts (`expect apart:`). */
#include "internal.h"
#include "topo.h"

#define ISECT_EPS 1e-10

typedef struct tri3 {
    int v[3];       /* mesh vertices */
    int face, island;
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

/* Collect triangles of the faces accepted by `facemask` (NULL: all). */
static int collect(mesh *m, pl_arena *A, const uint8_t *facemask, const int *island, tri3 **out) {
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
            for (k = 0; k < 3; k++) x->v[k] = mesh_fv(m, f, loc[3 * j + k]);
            x->island = island[x->v[0]];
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

typedef struct self_ctx {
    mesh *m;
    uint8_t *flag; /* faces involved */
    int count;
} self_ctx;

static int self_hit(void *vc, const tri3 *a, const tri3 *b) {
    self_ctx *s = (self_ctx *)vc;
    mesh *m = s->m;
    if (a->island != b->island || a->face == b->face || share_vertex(a, b)) return 0;
    if (!tri_tri(m->co[a->v[0]], m->co[a->v[1]], m->co[a->v[2]], m->co[b->v[0]], m->co[b->v[1]], m->co[b->v[2]])) return 0;
    s->flag[a->face] = s->flag[b->face] = 1;
    s->count++;
    return 0;
}

/* Faces of one part whose non-adjacent triangles cross each other. Returns the number of faces
 * flagged in `flag` (sized m->nf). */
int find_self_intersections(mesh *m, pl_arena *A, uint8_t *flag) {
    int *island, n, i, cnt = 0;
    tri3 *t;
    self_ctx s;
    mesh_islands(m, A, &island);
    n = collect(m, A, NULL, island, &t);
    s.m = m;
    s.flag = flag;
    s.count = 0;
    sweep(A, t, n, self_hit, &s);
    for (i = 0; i < m->nf; i++) cnt += flag[i] != 0;
    return cnt;
}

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
