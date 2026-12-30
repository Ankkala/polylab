/* Topology validation after every step (spec/validation.md). Errors stop the run; warnings are
 * reported at the step that introduced them. */
#include "internal.h"

#include <stdio.h>

typedef struct issue {
    const char *code;
    int sev;
    int kind;
    int a, b;       /* element (edges: vertex pair) */
    int other;      /* an overlap: the other face's object */
    int region;     /* and its place in issues.where, or -1 */
    uint64_t key;
} issue;

static const char *const OVERLAP = "overlap"; /* compared by address */

typedef struct issues {
    issue *v;
    int n, cap;
    pl_arena *A;
    region *where;  /* of the overlaps, or NULL */
    int nwhere;
} issues;

static int before(v3 p, v3 q) { return p.x < q.x || (p.x == q.x && (p.y < q.y || (p.y == q.y && p.z < q.z))); }

/* a face's corners from the smallest on: where it starts makes no other face of it */
static void hash_face(pl_hash *h, const mesh *m, int f) {
    int k, n = m->fn[f], s = 0;
    for (k = 1; k < n; k++)
        if (before(m->co[mesh_fv(m, f, k)], m->co[mesh_fv(m, f, s)])) s = k;
    for (k = 0; k < n; k++) {
        v3 p = m->co[mesh_fv(m, f, (s + k) % n)];
        ph_f64(h, p.x); ph_f64(h, p.y); ph_f64(h, p.z);
    }
}

static uint64_t key_of(const mesh *m, const char *code, int kind, int a, int b) {
    pl_hash h;
    ph_init(&h);
    ph_str(&h, code);
    if (kind == K_VERT) {
        ph_f64(&h, m->co[a].x);
        ph_f64(&h, m->co[a].y);
        ph_f64(&h, m->co[a].z);
    } else if (kind == K_EDGE) {
        v3 p = m->co[a], q = m->co[b];
        /* order-independent: smaller point first */
        if (before(q, p)) {
            v3 t = p;
            p = q;
            q = t;
        }
        ph_f64(&h, p.x); ph_f64(&h, p.y); ph_f64(&h, p.z);
        ph_f64(&h, q.x); ph_f64(&h, q.y); ph_f64(&h, q.z);
    } else hash_face(&h, m, a);
    return h.h;
}

static void add(issues *is, const mesh *m, const char *code, int sev, int kind, int a, int b) {
    issue *x;
    if (is->n == is->cap) {
        int nc = is->cap ? is->cap * 2 : 64;
        issue *nv = PL_NEW(is->A, issue, nc);
        if (is->n) memcpy(nv, is->v, sizeof(issue) * (size_t)is->n);
        is->v = nv;
        is->cap = nc;
    }
    x = &is->v[is->n++];
    x->code = code;
    x->sev = sev;
    x->kind = kind;
    x->a = a;
    x->b = b;
    x->key = key_of(m, code, kind, a, b);
}

static int cmp_u64(const void *ctx, int i, int j) {
    const uint64_t *k = (const uint64_t *)ctx;
    return k[i] < k[j] ? -1 : k[i] > k[j];
}

static int find_key(const uint64_t *keys, int n, uint64_t k) {
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (keys[mid] < k) lo = mid + 1;
        else hi = mid;
    }
    return lo < n && keys[lo] == k ? lo : -1;
}

static int has_key(const uint64_t *keys, int n, uint64_t k) { return find_key(keys, n, k) >= 0; }

/* What each code is about, for many elements and for one. */
static const char *const DESCRIBE[][3] = {
    {"degenerate", "faces with fewer than 3 distinct vertices", "face with fewer than 3 distinct vertices"},
    {"zero-area", "faces with no area", "face with no area"},
    {"non-manifold-edge", "edges shared by more than two faces", "edge shared by more than two faces"},
    {"flipped", "edges whose two faces wind the same way (one of them is flipped)",
     "edge whose two faces wind the same way (one of them is flipped)"},
    {"duplicate-face", "faces on the same vertices as another face", "face on the same vertices as another face"},
    {"non-planar", "non-planar faces (a quad folded more than 20 degrees, or an n-gon off its plane)",
     "non-planar face (a quad folded more than 20 degrees, or an n-gon off its plane)"},
    {"coincident", "unmerged vertices at the same place within one part (weld them)",
     "unmerged vertex at the same place as another within one part (weld them)"},
    {"inverted", "closed parts with inward-facing normals (flip them)", "closed part with inward-facing normals (flip it)"},
    {"bowtie", "vertices joining separate fans of faces", "vertex joining separate fans of faces"},
    {"self-intersection", "faces crossing other faces of the same part", "face crossing other faces of the same part"},
    {"overlap", "faces overlapping others in the same plane (z-fighting: move one off, or cut it away)",
     "face overlapping another in the same plane (z-fighting: move it off, or cut it away)"},
    {"wire", "loose edges (no faces)", "loose edge (no faces)"},
    {"loose-vert", "loose vertices (no edges)", "loose vertex (no edges)"},
    {"boundary", "open boundary edges", "open boundary edge"},
    {"ngon", "faces with more than 4 sides", "face with more than 4 sides"},
    {"pole", "vertices with 6 or more edges", "vertex with 6 or more edges"},
};

static const char *describe_n(const char *code, int one) {
    int i;
    for (i = 0; i < (int)(sizeof DESCRIBE / sizeof DESCRIBE[0]); i++)
        if (!strcmp(code, DESCRIBE[i][0])) return DESCRIBE[i][one ? 2 : 1];
    return code;
}

static const char *describe(const char *code) { return describe_n(code, 0); }

/* ------------------------------------------------------------------ checks */

typedef struct dupctx {
    const mesh *m;
    int **sorted;
} dupctx;

static int cmp_sorted_faces(const void *ctx, int a, int b) {
    const dupctx *d = (const dupctx *)ctx;
    int k, na = d->m->fn[a], nb = d->m->fn[b];
    if (na != nb) return na < nb ? -1 : 1;
    for (k = 0; k < na; k++)
        if (d->sorted[a][k] != d->sorted[b][k]) return d->sorted[a][k] < d->sorted[b][k] ? -1 : 1;
    return 0;
}

static void check_faces(mesh *m, issues *is, pl_arena *A) {
    int f, k, j;
    for (f = 0; f < m->nf; f++) {
        int n = m->fn[f], bad = n < 3;
        for (k = 0; k < n && !bad; k++)
            for (j = k + 1; j < n; j++)
                if (mesh_fv(m, f, k) == mesh_fv(m, f, j)) bad = 1;
        if (bad) {
            add(is, m, "degenerate", PLOB_ERROR, K_FACE, f, 0);
            continue;
        }
        if (mesh_face_area(m, f) < 1e-12) add(is, m, "zero-area", PLOB_ERROR, K_FACE, f, 0);
    }
    /* duplicate faces: a face whose vertex set equals an earlier face's is reported. Buckets by
     * a hash of the sorted vertex list; members are compared exactly. */
    {
        dupctx dc;
        imap first;
        int *next = PL_NEW(A, int, m->nf + 1);
        dc.m = m;
        dc.sorted = PL_NEW(A, int *, m->nf + 1);
        imap_init(A, &first, m->nf);
        for (f = 0; f < m->nf; f++) {
            int n = m->fn[f], *sv = PL_NEW(A, int, n), g;
            pl_hash h;
            memcpy(sv, mesh_fverts(m, f), sizeof(int) * (size_t)n);
            for (k = 1; k < n; k++) { /* insertion sort: faces are small */
                int x = sv[k];
                j = k - 1;
                while (j >= 0 && sv[j] > x) {
                    sv[j + 1] = sv[j];
                    j--;
                }
                sv[j + 1] = x;
            }
            dc.sorted[f] = sv;
            ph_init(&h);
            for (k = 0; k < n; k++) ph_u32(&h, (uint32_t)sv[k]);
            next[f] = imap_get(&first, h.h, -1);
            for (g = next[f]; g >= 0; g = next[g])
                if (cmp_sorted_faces(&dc, g, f) == 0) {
                    add(is, m, "duplicate-face", PLOB_ERROR, K_FACE, f, 0);
                    break;
                }
            imap_put(A, &first, h.h, f);
        }
    }
}

static void check_edges(mesh *m, issues *is) {
    int e;
    for (e = 0; e < m->ne; e++) {
        int nf = mesh_edge_nfaces(m, e), a = m->ev[2 * e], b = m->ev[2 * e + 1];
        if (nf > 2) add(is, m, "non-manifold-edge", PLOB_ERROR, K_EDGE, a, b);
        else if (nf == 2) {
            int f0 = m->ef[m->ef_off[e]], f1 = m->ef[m->ef_off[e] + 1];
            if (mesh_face_has_directed(m, f0, a, b) == mesh_face_has_directed(m, f1, a, b))
                add(is, m, "flipped", PLOB_ERROR, K_EDGE, a, b);
        }
    }
}

static int folded_over_20(v3 a, v3 b, v3 c, v3 d) {
    /* whether the angle between the normals of triangles abc and acd is over 20 degrees (not when
     * either is degenerate) */
    v3 n0 = v3_norm(v3_cross(v3_sub(b, a), v3_sub(c, a)));
    v3 n1 = v3_norm(v3_cross(v3_sub(c, a), v3_sub(d, a)));
    double dd;
    if (v3_len2(n0) == 0 || v3_len2(n1) == 0) return 0;
    dd = v3_dot(n0, n1);
    if (dd > 0.95) return 0; /* 18.2 degrees: most faces are nearly flat, and acosd is slow */
    if (dd < -1) dd = -1;
    return dm_acosd(dd) > 20;
}

static void check_planar(mesh *m, issues *is) {
    int f, k;
    for (f = 0; f < m->nf; f++) {
        int n = m->fn[f];
        if (m->fflags[f] & FF_FAN) continue; /* its triangles are chosen: the shape isn't in doubt */
        if (n == 4) {
            v3 p0 = m->co[mesh_fv(m, f, 0)], p1 = m->co[mesh_fv(m, f, 1)];
            v3 p2 = m->co[mesh_fv(m, f, 2)], p3 = m->co[mesh_fv(m, f, 3)];
            if (folded_over_20(p0, p1, p2, p3) && folded_over_20(p1, p2, p3, p0)) add(is, m, "non-planar", PLOB_WARNING, K_FACE, f, 0);
        } else if (n > 4) {
            v3 c = mesh_face_center(m, f), nrm = mesh_face_normal(m, f);
            double lim = 0.01 * dm_sqrt(mesh_face_area(m, f)), worst = 0;
            for (k = 0; k < n; k++) {
                double d = dm_abs(v3_dot(v3_sub(m->co[mesh_fv(m, f, k)], c), nrm));
                if (d > worst) worst = d;
            }
            if (worst > lim) add(is, m, "non-planar", PLOB_WARNING, K_FACE, f, 0);
        }
    }
}

/* Vertices: bowties (faces around a vertex that don't form one fan). */
static void check_fans(mesh *m, issues *is, pl_arena *A) {
    int v;
    int *seen = PL_NEW(A, int, m->nf + 1);
    int *stack = PL_NEW(A, int, m->nf + 1);
    for (v = 0; v < m->nf; v++) seen[v] = -1;
    for (v = 0; v < m->nv; v++) {
        int nf = m->vf_off[v + 1] - m->vf_off[v], sp = 0, reached = 1, i;
        int f0;
        if (nf < 2) continue;
        f0 = m->vf[m->vf_off[v]];
        seen[f0] = v;
        stack[sp++] = f0;
        while (sp) {
            int g = stack[--sp], gk = mesh_face_corner(m, g, v), gn = m->fn[g], s;
            int at_v[2]; /* the face's two edges there: to v, and from v */
            at_v[0] = m->cedge[m->fc[g] + (gk + gn - 1) % gn];
            at_v[1] = m->cedge[m->fc[g] + gk];
            for (s = 0; s < 2; s++) {
                int e = at_v[s];
                for (i = m->ef_off[e]; i < m->ef_off[e + 1]; i++) {
                    int o = m->ef[i];
                    if (seen[o] != v) {
                        seen[o] = v;
                        stack[sp++] = o;
                        reached++;
                    }
                }
            }
        }
        if (reached < nf) add(is, m, "bowtie", PLOB_WARNING, K_VERT, v, 0);
    }
}

/* Union-find over vertices joined by edges: the mesh's connected parts. */
static int uf_find(int *p, int x) {
    while (p[x] != x) {
        p[x] = p[p[x]];
        x = p[x];
    }
    return x;
}

int mesh_islands(mesh *m, pl_arena *A, int **island_of_vert) {
    int *p = PL_NEW(A, int, m->nv + 1), *id = PL_NEW(A, int, m->nv + 1);
    int e, v, n = 0;
    mesh_adj(m);
    for (v = 0; v < m->nv; v++) p[v] = v;
    for (e = 0; e < m->ne; e++) {
        int a = uf_find(p, m->ev[2 * e]), b = uf_find(p, m->ev[2 * e + 1]);
        if (a != b) {
            if (a < b) p[b] = a;
            else p[a] = b;
        }
    }
    /* number islands in order of their lowest vertex */
    for (v = 0; v < m->nv; v++) id[v] = -1;
    for (v = 0; v < m->nv; v++) {
        int r = uf_find(p, v);
        if (id[r] < 0) id[r] = n++;
        id[v] = id[r];
    }
    *island_of_vert = id;
    return n;
}

static int cmp_by_x(const void *ctx, int a, int b) {
    const v3 *co = (const v3 *)ctx;
    return co[a].x < co[b].x ? -1 : co[a].x > co[b].x;
}

/* A vertex is reported when a higher-indexed vertex of the same island lies within 1e-6 in
 * every coordinate (candidates found through a sort by x). */
static void check_coincident(mesh *m, issues *is, pl_arena *A) {
    const double eps = 1e-6;
    int *island, *order = PL_NEW(A, int, m->nv + 1), i, j;
    uint8_t *flag = PL_NEW(A, uint8_t, m->nv + 1);
    mesh_islands(m, A, &island);
    for (i = 0; i < m->nv; i++) order[i] = i;
    pl_sort_ints(A, order, m->nv, cmp_by_x, m->co);
    for (i = 0; i < m->nv; i++) {
        int a = order[i];
        for (j = i + 1; j < m->nv; j++) {
            int b = order[j];
            v3 d;
            if (m->co[b].x - m->co[a].x > eps) break;
            if (island[a] != island[b]) continue;
            d = v3_sub(m->co[a], m->co[b]);
            if (dm_abs(d.y) <= eps && dm_abs(d.z) <= eps) flag[a < b ? a : b] = 1;
        }
    }
    for (i = 0; i < m->nv; i++)
        if (flag[i]) add(is, m, "coincident", PLOB_WARNING, K_VERT, i, 0);
}

/* Closed parts (every edge has two faces) with negative signed volume. */
static void check_inverted(mesh *m, issues *is, pl_arena *A) {
    int *island, n = mesh_islands(m, A, &island), f, e, k;
    uint8_t *open = PL_NEW(A, uint8_t, n + 1);
    uint8_t *hasface = PL_NEW(A, uint8_t, n + 1);
    double *vol = PL_NEW(A, double, n + 1);
    int *first = PL_NEW(A, int, n + 1);
    for (k = 0; k < n; k++) first[k] = -1;
    for (e = 0; e < m->ne; e++)
        if (mesh_edge_nfaces(m, e) != 2) open[island[m->ev[2 * e]]] = 1;
    for (f = 0; f < m->nf; f++) {
        /* signed volume: sum over fan triangles of p0 . (p1 x p2) / 6 */
        int i0 = island[mesh_fv(m, f, 0)];
        v3 p0 = m->co[mesh_fv(m, f, 0)];
        hasface[i0] = 1;
        if (first[i0] < 0) first[i0] = f;
        for (k = 1; k + 1 < m->fn[f]; k++) {
            v3 p1 = m->co[mesh_fv(m, f, k)], p2 = m->co[mesh_fv(m, f, k + 1)];
            vol[i0] += v3_dot(p0, v3_cross(p1, p2));
        }
    }
    for (k = 0; k < n; k++)
        if (hasface[k] && !open[k] && vol[k] < 0) add(is, m, "inverted", PLOB_WARNING, K_FACE, first[k], 0);
}

/* The faces whose crossings and overlaps can be other than they were when this object was last
 * checked: those that changed, and those that had any. NULL: all of them may be, as when faces now
 * share other vertices or belong to other parts. Faces mostly keep their order: a removed one is
 * looked past a little way, and one not found again only counts as changed. */
static uint8_t *changed_faces(pl_ctx *c) {
    const mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int count[4], *fn, *cv, *start, *vnew, *vold, *inew, *iold, *island, *part, nv, nf, f, g = 0, k, n;
    const unsigned char *p = c->checked, *fans;
    const v3 *co;
    uint8_t *asked;
    if (!p || !c->touching || c->checked_obj != c->curobj) return NULL;
#ifdef PLOB_CHECK_ALL_FACES /* to compare with: every face asked about after every step */
    return NULL;
#endif
    memcpy(count, p, sizeof count);
    nv = count[0];
    nf = count[1];
    p += sizeof count;
    /* (the block has the arrays one after another, unaligned) */
    co = (const v3 *)memcpy(PL_NEW(A, v3, nv + 1), p, (size_t)nv * sizeof(v3));
    p += (size_t)nv * sizeof(v3);
    fn = (int *)memcpy(PL_NEW(A, int, nf + 1), p, (size_t)nf * sizeof(int));
    p += (size_t)nf * sizeof(int);
    cv = (int *)memcpy(PL_NEW(A, int, count[2] + 1), p, (size_t)count[2] * sizeof(int));
    p += (size_t)count[2] * sizeof(int) + 2 * (size_t)count[3] * sizeof(int);
    fans = p;
    start = PL_NEW(A, int, nf + 1);
    for (f = 0; f < nf; f++) start[f + 1] = start[f] + fn[f];
    asked = PL_NEW(A, uint8_t, m->nf + 1);
    vnew = PL_NEW(A, int, nv + 1);     /* + 1: 0 is none */
    vold = PL_NEW(A, int, m->nv + 1);
    inew = PL_NEW(A, int, nv + 1);     /* a part by its number then: which it is now, and back */
    iold = PL_NEW(A, int, m->nv + 1);
    mesh_islands((mesh *)&c->m, A, &island);
    part = c->old_island;
    for (f = 0; f < m->nf; f++) {
        int h, end = g + 64 < nf ? g + 64 : nf, hit = -1;
        n = m->fn[f];
        for (h = g; h < end && hit < 0; h++) {
            if (fn[h] != n || fans[h] != ((m->fflags[f] & FF_FAN) != 0)) continue;
            for (k = 0; k < n; k++)
                if (memcmp(&co[cv[start[h] + k]], &m->co[mesh_fv(m, f, k)], sizeof(v3)) != 0) break;
            if (k == n) hit = h;
        }
        if (hit < 0) {
            asked[f] = 1;
            if (g < nf && m->nf >= nf) g++; /* changed where it is */
            continue;
        }
        g = hit + 1;
        asked[f] = c->touching[hit];
        for (k = 0; k < n; k++) {
            int o = cv[start[hit] + k], v = mesh_fv(m, f, k);
            if ((vnew[o] && vnew[o] != v + 1) || (vold[v] && vold[v] != o + 1)) return NULL;
            vnew[o] = v + 1;
            vold[v] = o + 1;
        }
        if (n) {
            int o = part[cv[start[hit]]], v = island[mesh_fv(m, f, 0)];
            if ((inew[o] && inew[o] != v + 1) || (iold[v] && iold[v] != o + 1)) return NULL;
            inew[o] = v + 1;
            iold[v] = o + 1;
        }
    }
    return asked;
}

/* Faces that cross others of their part, and faces that overlap others in one plane. An overlap's
 * key is of both faces, so it is the same issue from either object. */
static void check_contacts(pl_ctx *c, issues *is, const uint8_t *asked) {
    mesh *m = &c->m;
    uint8_t *crossing = PL_NEW(&c->scratch, uint8_t, m->nf + 1);
    face_pair *v;
    int n = find_contacts(c, asked, crossing, &v, &is->where), i, *island;
    is->nwhere = is->where ? n : 0;
    c->touching = (uint8_t *)pl_realloc(c->touching, (size_t)m->nf + 1);
    memcpy(c->touching, crossing, (size_t)m->nf);
    mesh_islands(m, &c->scratch, &island);
    c->old_island = (int *)pl_realloc(c->old_island, sizeof(int) * ((size_t)m->nv + 1));
    memcpy(c->old_island, island, sizeof(int) * (size_t)m->nv);
    for (i = 0; i < m->nf; i++)
        if (crossing[i]) add(is, m, "self-intersection", PLOB_WARNING, K_FACE, i, 0);
    for (i = 0; i < n; i++) {
        const face_pair *p = &v[i];
        pl_hash h;
        int side;
        ph_init(&h);
        for (side = 0; side < 2; side++) {
            ph_u32(&h, (uint32_t)(side ? p->ob : p->oa));
            hash_face(&h, pl_object_mesh(c, side ? p->ob : p->oa), side ? p->fb : p->fa);
        }
        for (side = 0; side < 2; side++) { /* the current object's faces of the two */
            int o = side ? p->ob : p->oa, f = side ? p->fb : p->fa, other = side ? p->oa : p->ob;
            if (o != c->curobj) continue;
            c->touching[f] = 1;
            add(is, m, OVERLAP, PLOB_WARNING, K_FACE, f, 0);
            is->v[is->n - 1].key = h.h;
            is->v[is->n - 1].other = other;
            is->v[is->n - 1].region = is->where ? i : -1;
        }
    }
}

/* ------------------------------------------------------------------ reporting */

/* Is the middle of r in q, both facing the same way in one plane? */
static int within(const region *r, const region *q) {
    v3 mid = V3(0, 0, 0);
    int i, pos = 0, neg = 0;
    for (i = 0; i < r->n; i++) mid = v3_add(mid, r->p[i]);
    mid = v3_scale(mid, 1.0 / r->n);
    if (!(v3_dot(r->normal, q->normal) > 0) || dm_abs(v3_dot(q->normal, v3_sub(mid, q->p[0]))) > 1e-4) return 0;
    for (i = 0; i < q->n; i++) {
        double d = v3_dot(q->normal, v3_cross(v3_sub(q->p[(i + 1) % q->n], q->p[i]), v3_sub(mid, q->p[i])));
        if (d > 0) pos = 1;
        if (d < 0) neg = 1;
    }
    return !(pos && neg);
}

/* An overlap that was there before the step keeps its key where its faces were cut or changed: when
 * its middle is in the piece shared then. was: the keys then, sorted. */
static int overlap_known(const pl_ctx *c, const issues *is, issue *x, const uint64_t *was) {
    int i;
    if (has_key(was, c->noverlaps, x->key)) return 1;
    if (x->region < 0 || !c->nregions) return 0;
    for (i = 0; i < c->noverlaps; i++) {
        const overlap_key *k = &c->overlaps[i];
        if (k->region >= 0 && (k->a == c->curobj || k->b == c->curobj) && within(&is->where[x->region], &c->regions[k->region])) {
            x->key = k->key;
            return 1;
        }
    }
    return 0;
}

static void report(pl_ctx *c, issues *is, int final) {
    pl_arena *A = &c->scratch;
    pl_object *ob = &c->objs[c->curobj];
    int i, j, nk = 0;
    uint64_t *was;
    uint64_t *keys = PL_NEW(A, uint64_t, is->n + 1);
    int *order = PL_NEW(A, int, is->n + 1), *of = PL_NEW(A, int, is->n + 1);
    uint8_t *done = PL_NEW(A, uint8_t, is->n + 1);
    { /* the overlaps there were, to look up */
        uint64_t *k = PL_NEW(A, uint64_t, c->noverlaps + 1);
        int *o = PL_NEW(A, int, c->noverlaps + 1);
        was = PL_NEW(A, uint64_t, c->noverlaps + 1);
        for (i = 0; i < c->noverlaps; i++) {
            k[i] = c->overlaps[i].key;
            o[i] = i;
        }
        pl_sort_ints(A, o, c->noverlaps, cmp_u64, k);
        for (i = 0; i < c->noverlaps; i++) was[i] = k[o[i]];
    }
    /* group by code in order of first appearance; report only issues new since the last step */
    for (i = 0; i < is->n; i++) {
        const issue *x = &is->v[i];
        int nnew = 0, per = x->kind == K_EDGE ? 2 : 1, cnt = 0;
        int *elems;
        uint8_t *seen = NULL; /* a face that overlaps several is one element */
        uint64_t *dk;
        plob_diag *d;
        if (done[i]) continue;
        for (j = i; j < is->n; j++)
            if (!done[j] && is->v[j].code == x->code) {
                done[j] = 1;
                if (x->sev == PLOB_ERROR || final ||
                    !(is->v[j].code == OVERLAP ? overlap_known(c, is, &is->v[j], was) : has_key(ob->vkeys, ob->nvkeys, is->v[j].key)))
                    order[nnew++] = j;
            }
        if (!nnew) continue;
        elems = PL_NEW(A, int, per * nnew);
        dk = PL_NEW(&c->keep, uint64_t, nnew);
        for (j = 0; j < nnew; j++) {
            const issue *y = &is->v[order[j]];
            dk[j] = y->key;
            if (y->code == OVERLAP) {
                if (!seen) seen = PL_NEW(A, uint8_t, c->m.nf + 1);
                if (seen[y->a]) continue;
                seen[y->a] = 1;
            }
            elems[per * cnt] = y->a;
            if (per == 2) elems[per * cnt + 1] = y->b;
            cnt++;
        }
        {
            const char *what = describe(x->code);
            int sev = x->sev;
            if (!strcmp(x->code, "boundary") && !c->expect_closed) sev = PLOB_INFO;
            if (cnt == 1) what = describe_n(x->code, 1);
            d = pl_diag(c, sev, x->code, "%d %s%s", cnt, what, final && !c->step ? " in the finished model" : "");
            pl_diag_elems(c, d, x->kind, elems, cnt);
            if (final && !c->step) {
                d->line = 0;
                d->col = 0;
            }
            if (d->severity == PLOB_WARNING && !final) {
                PL_ARENA_RESERVE(&c->keep, struct wdiag, c->wdiags, c->capwdiags, c->nwdiags + 1);
                c->wdiags[c->nwdiags].diag = c->ndiags - 1;
                c->wdiags[c->nwdiags].n = nnew;
                c->wdiags[c->nwdiags].obj = c->curobj;
                c->wdiags[c->nwdiags].overlap = x->code == OVERLAP;
                c->wdiags[c->nwdiags].keys = dk;
                c->nwdiags++;
            }
        }
    }
    if (final) return;
    /* remember the object's issues: its keys (sorted), and the overlaps it is in */
    for (i = 0; i < is->n; i++)
        if (is->v[i].code != OVERLAP) {
            keys[nk] = is->v[i].key;
            of[nk] = i;
            order[nk] = nk;
            nk++;
        }
    pl_sort_ints(A, order, nk, cmp_u64, keys);
    PL_ARENA_RESERVE(&c->keep, uint64_t, ob->vkeys, ob->capvkeys, nk + 1);
    {
        typedef int pair[2];
        PL_ARENA_RESERVE(&c->keep, pair, ob->velems, ob->capvelems, nk + 1);
    }
    for (i = 0; i < nk; i++) {
        ob->vkeys[i] = keys[order[i]];
        ob->velems[i][0] = is->v[of[order[i]]].a;
        ob->velems[i][1] = is->v[of[order[i]]].b;
    }
    ob->nvkeys = nk;
    for (i = j = 0; i < c->noverlaps; i++)
        if (c->overlaps[i].a != c->curobj && c->overlaps[i].b != c->curobj) {
            c->overlaps[j] = c->overlaps[i];
            c->overlaps[j++].region = -1; /* only where the current object's are is asked again */
        }
    c->noverlaps = j;
    c->nregions = is->nwhere;
    if (is->nwhere) {
        c->regions = (region *)pl_realloc(c->regions, sizeof(region) * (size_t)is->nwhere);
        memcpy(c->regions, is->where, sizeof(region) * (size_t)is->nwhere);
    }
    for (i = 0; i < is->n; i++) {
        overlap_key *k;
        if (is->v[i].code != OVERLAP) continue;
        PL_ARENA_RESERVE(&c->keep, overlap_key, c->overlaps, c->capoverlaps, c->noverlaps + 1);
        k = &c->overlaps[c->noverlaps++];
        k->key = is->v[i].key;
        k->a = c->curobj;
        k->b = is->v[i].other;
        k->face = is->v[i].a;
        k->region = is->v[i].region;
    }
}

/* At the end of the run, each object checked as it is: a warning none of whose issues is left was
 * resolved by a later step. One that lasts lists what is left of them, by the elements' numbers now. */
void resolve_warnings(pl_ctx *c) {
    int w, k, i;
    for (w = 0; w < c->nwdiags; w++) {
        const struct wdiag *x = &c->wdiags[w];
        plob_diag *d = &c->diags[x->diag];
        int per = d->kind == PLOB_EDGE ? 2 : 1, n = 0, obj = x->obj, *e = PL_NEW(&c->keep, int, per * x->n + 1);
        for (k = 0; k < x->n; k++) {
            const pl_object *o = &c->objs[x->obj];
            if (!x->overlap) {
                i = find_key(o->vkeys, o->nvkeys, x->keys[k]);
                if (i < 0) continue;
                e[per * n] = o->velems[i][0];
                if (per == 2) e[per * n + 1] = o->velems[i][1];
                n++;
                continue;
            }
            for (i = 0; i < c->noverlaps; i++) {
                int j;
                if (c->overlaps[i].key != x->keys[k]) continue;
                if (!n) obj = c->overlaps[i].a;
                if (c->overlaps[i].a != obj) continue;
                for (j = 0; j < n && e[j] != c->overlaps[i].face; j++) {
                }
                if (j == n && n < x->n) e[n++] = c->overlaps[i].face;
            }
        }
        d->transient = !n;
        if (n) {
            const mesh *m = pl_object_mesh(c, obj);
            v3 p = d->kind == PLOB_VERT ? m->co[e[0]] : d->kind == PLOB_EDGE ? v3_mid(m->co[e[0]], m->co[e[1]]) : mesh_face_center(m, e[0]);
            if (n != d->nelems) { /* fewer are left, or they were cut */
                char buf[300];
                if (n < d->nelems) snprintf(buf, sizeof buf, "%d of %d %s", n, d->nelems, describe(d->code));
                else snprintf(buf, sizeof buf, "%d %s", n, describe(d->code));
                d->message = pl_strndup(&c->keep, buf, strlen(buf));
            }
            d->elems = e;
            d->nelems = n;
            d->object = obj;
            d->at[0] = p.x;
            d->at[1] = p.y;
            d->at[2] = p.z;
        }
    }
}

static int same_bytes(const void *a, const void *b, size_t n) { return !n || !memcmp(a, b, n); }

/* Whether everything the checks after a step read is as it was the last time, for the same object:
 * the vertices, the faces' corners, which faces are fans, the loose edges. Then they would find the
 * same issues, all reported already. (Issues that are errors end the run, so there was none.)
 * Corners are compact here (canonicalize). */
static int as_checked(const pl_ctx *c) {
    const mesh *m = &c->m;
    size_t nco = (size_t)m->nv * sizeof(v3), nfn = (size_t)m->nf * sizeof(int), ncv = m->nf ? (size_t)m->nc * sizeof(int) : 0;
    size_t nwi = 2 * (size_t)m->nw * sizeof(int);
    int count[4], f;
    const unsigned char *p = c->checked;
    count[0] = m->nv;
    count[1] = m->nf;
    count[2] = m->nf ? m->nc : 0;
    count[3] = m->nw;
    if (!p || c->checked_obj != c->curobj || !same_bytes(p, count, sizeof count)) return 0;
    p += sizeof count;
    if (!same_bytes(p, m->co, nco) || !same_bytes(p + nco, m->fn, nfn) || !same_bytes(p + nco + nfn, m->cv, ncv) ||
        !same_bytes(p + nco + nfn + ncv, m->wire, nwi))
        return 0;
    p += nco + nfn + ncv + nwi;
    for (f = 0; f < m->nf; f++)
        if (p[f] != ((m->fflags[f] & FF_FAN) != 0)) return 0;
    return 1;
}

/* Keeps a copy of all that for the next time. */
static void keep_checked(pl_ctx *c) {
    const mesh *m = &c->m;
    size_t nco = (size_t)m->nv * sizeof(v3), nfn = (size_t)m->nf * sizeof(int), ncv = m->nf ? (size_t)m->nc * sizeof(int) : 0;
    size_t nwi = 2 * (size_t)m->nw * sizeof(int);
    int count[4], f;
    size_t n = sizeof count + nco + nfn + ncv + nwi + (size_t)m->nf;
    unsigned char *p;
    count[0] = m->nv;
    count[1] = m->nf;
    count[2] = m->nf ? m->nc : 0;
    count[3] = m->nw;
    if (n > c->capchecked) {
        c->capchecked = n + n / 2;
        c->checked = (unsigned char *)pl_realloc(c->checked, c->capchecked);
    }
    c->checked_obj = c->curobj;
    p = c->checked;
    memcpy(p, count, sizeof count);
    p += sizeof count;
    if (nco) memcpy(p, m->co, nco);
    p += nco;
    if (nfn) memcpy(p, m->fn, nfn);
    p += nfn;
    if (ncv) memcpy(p, m->cv, ncv);
    p += ncv;
    if (nwi) memcpy(p, m->wire, nwi);
    p += nwi;
    for (f = 0; f < m->nf; f++) p[f] = (m->fflags[f] & FF_FAN) != 0;
}

void validate_mesh(pl_ctx *c, int final) {
    mesh *m = &c->m;
    issues is;
    uint8_t *asked = NULL;
    int i;
    if (!final) {
        mesh_adj(m);
        if (as_checked(c)) return;
        asked = changed_faces(c);
        keep_checked(c);
    }
    memset(&is, 0, sizeof is);
    is.A = &c->scratch;
    mesh_adj(m);
    if (!final) {
        check_faces(m, &is, &c->scratch);
        check_edges(m, &is);
        if (is.n == 0) {
            check_planar(m, &is);
            check_fans(m, &is, &c->scratch);
            check_coincident(m, &is, &c->scratch);
            check_inverted(m, &is, &c->scratch);
            check_contacts(c, &is, asked);
        }
    } else { /* what only a finished model can be judged by; the rest is known from its steps */
        int e, v;
        uint8_t *used = PL_NEW(&c->scratch, uint8_t, m->nv + 1);
        for (i = 0; i < m->nw; i++) add(&is, m, "wire", PLOB_WARNING, K_EDGE, m->wire[2 * i], m->wire[2 * i + 1]);
        for (e = 0; e < m->ne; e++) used[m->ev[2 * e]] = used[m->ev[2 * e + 1]] = 1;
        for (v = 0; v < m->nv; v++)
            if (!used[v]) add(&is, m, "loose-vert", PLOB_WARNING, K_VERT, v, 0);
        for (e = 0; e < m->ne; e++)
            if (mesh_edge_nfaces(m, e) == 1) add(&is, m, "boundary", PLOB_WARNING, K_EDGE, m->ev[2 * e], m->ev[2 * e + 1]);
        report(c, &is, 1);
        { /* tagged parts that must stay apart */
            for (i = 0; i < c->napart; i++) {
                int ta = pl_tag(c, c->apart[i][0], 0), tb = pl_tag(c, c->apart[i][1], 0);
                v3 at;
                if (ta < 0 || tb < 0) {
                    plob_diag *d = pl_diag(c, PLOB_WARNING, "clash", "expect apart: no face is tagged '%s'", ta < 0 ? c->apart[i][0] : c->apart[i][1]);
                    d->line = d->col = 0;
                    continue;
                }
                if (find_clash(m, &c->scratch, ta, tb, &at)) {
                    plob_diag *d = pl_diag(c, PLOB_WARNING, "clash", "the parts tagged '%s' and '%s' intersect", c->apart[i][0], c->apart[i][1]);
                    d->has_at = 1;
                    d->at[0] = at.x;
                    d->at[1] = at.y;
                    d->at[2] = at.z;
                    d->line = d->col = 0;
                }
            }
        }
        /* expectations */
        if (c->max_tris >= 0) {
            int tris = 0;
            for (i = 0; i < m->nf; i++) tris += m->fn[i] - 2;
            if (tris > c->max_tris) pl_diag(c, PLOB_WARNING, "budget", "the model has %d triangles, over the budget of %d", tris, c->max_tris);
        }
        return;
    }
    report(c, &is, 0);
    if (c->nerrors) longjmp(c->jb, 1);
}
