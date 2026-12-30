/* Topology validation after every step (spec/validation.md). Errors stop the run; warnings are
 * reported at the step that introduced them. */
#include "internal.h"

#include <stdio.h>

typedef struct issue {
    const char *code;
    int sev;
    int kind;
    int a, b;       /* element (edges: vertex pair) */
    uint64_t key;
} issue;

typedef struct issues {
    issue *v;
    int n, cap;
    pl_arena *A;
} issues;

static uint64_t key_of(const mesh *m, const char *code, int kind, int a, int b) {
    pl_hash h;
    int k;
    ph_init(&h);
    ph_str(&h, code);
    if (kind == K_VERT) {
        ph_f64(&h, m->co[a].x);
        ph_f64(&h, m->co[a].y);
        ph_f64(&h, m->co[a].z);
    } else if (kind == K_EDGE) {
        v3 p = m->co[a], q = m->co[b];
        /* order-independent: smaller point first */
        if (q.x < p.x || (q.x == p.x && (q.y < p.y || (q.y == p.y && q.z < p.z)))) {
            v3 t = p;
            p = q;
            q = t;
        }
        ph_f64(&h, p.x); ph_f64(&h, p.y); ph_f64(&h, p.z);
        ph_f64(&h, q.x); ph_f64(&h, q.y); ph_f64(&h, q.z);
    } else {
        for (k = 0; k < m->fn[a]; k++) {
            v3 p = m->co[mesh_fv(m, a, k)];
            ph_f64(&h, p.x); ph_f64(&h, p.y); ph_f64(&h, p.z);
        }
    }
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

static int has_key(const uint64_t *keys, int n, uint64_t k) {
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (keys[mid] < k) lo = mid + 1;
        else hi = mid;
    }
    return lo < n && keys[lo] == k;
}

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

/* ------------------------------------------------------------------ reporting */

static void report(pl_ctx *c, issues *is, int final) {
    pl_arena *A = &c->scratch;
    int i, j;
    uint64_t *keys = PL_NEW(A, uint64_t, is->n + 1);
    int *order = PL_NEW(A, int, is->n + 1);
    uint8_t *done = PL_NEW(A, uint8_t, is->n + 1);
    for (i = 0; i < is->n; i++) keys[i] = is->v[i].key;
    /* group by code in order of first appearance; report only issues new since the last step */
    for (i = 0; i < is->n; i++) {
        const issue *x = &is->v[i];
        int nnew = 0, per = x->kind == K_EDGE ? 2 : 1, cnt = 0;
        int *elems;
        uint64_t *dk;
        plob_diag *d;
        if (done[i]) continue;
        for (j = i; j < is->n; j++)
            if (!done[j] && is->v[j].code == x->code) {
                done[j] = 1;
                if (x->sev == PLOB_ERROR || !has_key(c->vkeys, c->nvkeys, is->v[j].key)) order[nnew++] = j;
            }
        if (!nnew) continue;
        elems = PL_NEW(A, int, per * nnew);
        dk = PL_NEW(&c->keep, uint64_t, nnew);
        for (j = 0; j < nnew; j++) {
            const issue *y = &is->v[order[j]];
            elems[per * cnt] = y->a;
            if (per == 2) elems[per * cnt + 1] = y->b;
            dk[cnt] = y->key;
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
            if (d->severity == PLOB_WARNING) {
                PL_ARENA_RESERVE(&c->keep, struct wdiag, c->wdiags, c->capwdiags, c->nwdiags + 1);
                c->wdiags[c->nwdiags].diag = c->ndiags - 1;
                c->wdiags[c->nwdiags].n = cnt;
                c->wdiags[c->nwdiags].keys = dk;
                c->nwdiags++;
            }
        }
    }
    /* remember this step's keys (sorted) */
    for (i = 0; i < is->n; i++) order[i] = i;
    pl_sort_ints(A, order, is->n, cmp_u64, keys);
    PL_ARENA_RESERVE(&c->keep, uint64_t, c->vkeys, c->capvkeys, is->n + 1);
    for (i = 0; i < is->n; i++) c->vkeys[i] = keys[order[i]];
    c->nvkeys = is->n;
}

static int same_bytes(const void *a, const void *b, size_t n) { return !n || !memcmp(a, b, n); }

/* Whether everything the checks after a step read is as it was the last time: the vertices, the
 * faces' corners, which faces are fans, the loose edges. Then they would find the same issues, all
 * reported already. (Issues that are errors end the run, so there was none.) Keeps a copy of it
 * for the next time. Corners are compact here (canonicalize). */
static int as_checked(pl_ctx *c) {
    const mesh *m = &c->m;
    size_t nco = (size_t)m->nv * sizeof(v3), nfn = (size_t)m->nf * sizeof(int), ncv = m->nf ? (size_t)m->nc * sizeof(int) : 0;
    size_t nwi = 2 * (size_t)m->nw * sizeof(int), nfan = (size_t)m->nf;
    int count[4], f, same;
    size_t n = sizeof count + nco + nfn + ncv + nwi + nfan;
    unsigned char *p;
    count[0] = m->nv;
    count[1] = m->nf;
    count[2] = m->nf ? m->nc : 0;
    count[3] = m->nw;
    if (c->checked && c->nchecked == n && same_bytes(c->checked, count, sizeof count)) {
        p = c->checked + sizeof count;
        same = same_bytes(p, m->co, nco) && same_bytes(p + nco, m->fn, nfn) && same_bytes(p + nco + nfn, m->cv, ncv) &&
               same_bytes(p + nco + nfn + ncv, m->wire, nwi);
        p += nco + nfn + ncv + nwi;
        for (f = 0; f < m->nf && same; f++) same = p[f] == ((m->fflags[f] & FF_FAN) != 0);
        if (same) return 1;
    }
    if (n > c->capchecked) {
        c->capchecked = n + n / 2;
        c->checked = (unsigned char *)pl_realloc(c->checked, c->capchecked);
    }
    c->nchecked = n;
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
    return 0;
}

void validate_mesh(pl_ctx *c, int final) {
    mesh *m = &c->m;
    issues is;
    int i;
    if (!final && as_checked(c)) {
        mesh_adj(m);
        return;
    }
    memset(&is, 0, sizeof is);
    is.A = &c->scratch;
    mesh_adj(m);
    check_faces(m, &is, &c->scratch);
    check_edges(m, &is);
    if (is.n == 0) {
        check_planar(m, &is);
        check_fans(m, &is, &c->scratch);
        check_coincident(m, &is, &c->scratch);
        check_inverted(m, &is, &c->scratch);
    }
    if (final) {
        int e, v;
        uint8_t *used = PL_NEW(&c->scratch, uint8_t, m->nv + 1);
        int npole = 0, nngon = 0, nbound = 0;
        for (i = 0; i < m->nw; i++) add(&is, m, "wire", PLOB_WARNING, K_EDGE, m->wire[2 * i], m->wire[2 * i + 1]);
        for (e = 0; e < m->ne; e++) used[m->ev[2 * e]] = used[m->ev[2 * e + 1]] = 1;
        for (v = 0; v < m->nv; v++)
            if (!used[v]) add(&is, m, "loose-vert", PLOB_WARNING, K_VERT, v, 0);
        for (e = 0; e < m->ne; e++)
            if (mesh_edge_nfaces(m, e) == 1) {
                add(&is, m, "boundary", PLOB_WARNING, K_EDGE, m->ev[2 * e], m->ev[2 * e + 1]);
                nbound++;
            }
        for (v = 0; v < m->nv; v++)
            if (m->ve_off[v + 1] - m->ve_off[v] >= 6) npole++;
        for (i = 0; i < m->nf; i++)
            if (m->fn[i] > 4) nngon++;
        (void)npole;
        (void)nngon;
        (void)nbound;
        /* final: compare against nothing, so every remaining issue is listed once more? No: only
         * report final-only checks; issues already reported at their steps stay attributed. */
        {
            issues fin;
            memset(&fin, 0, sizeof fin);
            fin.A = &c->scratch;
            for (i = 0; i < is.n; i++) {
                const char *code = is.v[i].code;
                if (!strcmp(code, "wire") || !strcmp(code, "loose-vert") || !strcmp(code, "boundary")) {
                    add(&fin, m, code, is.v[i].sev, is.v[i].kind, is.v[i].a, is.v[i].b);
                }
            }
            /* mark warnings no longer present as transient */
            {
                uint64_t *keys = PL_NEW(&c->scratch, uint64_t, is.n + 1);
                int *order = PL_NEW(&c->scratch, int, is.n + 1);
                int w, k;
                for (i = 0; i < is.n; i++) {
                    keys[i] = is.v[i].key;
                    order[i] = i;
                }
                pl_sort_ints(&c->scratch, order, is.n, cmp_u64, keys);
                {
                    uint64_t *sorted = PL_NEW(&c->scratch, uint64_t, is.n + 1);
                    for (i = 0; i < is.n; i++) sorted[i] = keys[order[i]];
                    for (w = 0; w < c->nwdiags; w++) {
                        int any = 0;
                        for (k = 0; k < c->wdiags[w].n && !any; k++) any = has_key(sorted, is.n, c->wdiags[w].keys[k]);
                        if (!any) c->diags[c->wdiags[w].diag].transient = 1;
                    }
                }
            }
            c->nvkeys = 0;
            report(c, &fin, 1);
        }
        /* parts crossing themselves, and tagged parts that must stay apart */
        {
            uint8_t *flag = PL_NEW(&c->scratch, uint8_t, m->nf + 1);
            if (find_self_intersections(m, &c->scratch, flag)) {
                ivec fl;
                plob_diag *d;
                memset(&fl, 0, sizeof fl);
                for (i = 0; i < m->nf; i++)
                    if (flag[i]) iv_push(&c->scratch, &fl, i);
                d = pl_diag(c, PLOB_WARNING, "self-intersection", "%d faces cross other faces of the same part in the finished model", fl.n);
                pl_diag_elems(c, d, K_FACE, fl.a, fl.n);
                d->line = d->col = 0;
            }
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
