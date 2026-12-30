/* The polygon mesh: storage, editing, derived adjacency, face geometry, selection. */
#include "internal.h"

void mesh_init(mesh *m) {
    memset(m, 0, sizeof *m);
    m->selkind = K_FACE;
}

void mesh_free(mesh *m) {
    pl_free(m->co);
    pl_free(m->fc);
    pl_free(m->fn);
    pl_free(m->fmat);
    pl_free(m->fflags);
    pl_free(m->ftags);
    pl_free(m->cv);
    pl_free(m->cuv);
    pl_free(m->ccol);
    if (m->luv) {
        int k;
        for (k = 1; k < m->nuvl; k++) pl_free(m->luv[k]);
        pl_free(m->luv);
    }
    pl_free(m->fuvl);
    pl_free(m->wire);
    pl_free(m->ea);
    pl_free(m->vsel);
    pl_free(m->fsel);
    pl_free(m->esel);
    pl_arena_free(&m->adj_arena);
    memset(m, 0, sizeof *m);
}

#define DUP(T, field, count)                                                  \
    do {                                                                      \
        dst->field = NULL;                                                    \
        if ((count) > 0) {                                                    \
            dst->field = (T *)pl_realloc(NULL, sizeof(T) * (size_t)(count));  \
            memcpy(dst->field, src->field, sizeof(T) * (size_t)(count));      \
        }                                                                     \
    } while (0)

void mesh_copy(mesh *dst, const mesh *src) {
    mesh_free(dst);
    mesh_init(dst);
    dst->nv = dst->capv = src->nv;
    DUP(v3, co, src->nv);
    dst->nf = dst->capf = src->nf;
    DUP(int, fc, src->nf);
    DUP(int, fn, src->nf);
    DUP(int, fmat, src->nf);
    DUP(uint32_t, fflags, src->nf);
    dst->tagw = src->tagw;
    DUP(uint64_t, ftags, src->nf * src->tagw);
    dst->nc = dst->capc = src->nc;
    DUP(int, cv, src->nc);
    DUP(double, cuv, src->nc * 2);
    DUP(double, ccol, src->nc * 4);
    DUP(uint32_t, fuvl, src->nf);
    if (src->nuvl > 1) {
        int k;
        dst->nuvl = src->nuvl;
        dst->luv = (double **)pl_realloc(NULL, sizeof(double *) * (size_t)src->nuvl);
        dst->luv[0] = NULL;
        for (k = 1; k < src->nuvl; k++) DUP(double, luv[k], src->nc * 2);
    }
    dst->nw = dst->capw = src->nw;
    DUP(int, wire, src->nw * 2);
    dst->nea = dst->capea = src->nea;
    DUP(edge_attr, ea, src->nea);
    dst->selkind = src->selkind;
    dst->capvs = src->nv;
    DUP(uint8_t, vsel, src->nv);
    dst->capfs = src->nf;
    DUP(uint8_t, fsel, src->nf);
    dst->nes = dst->capes = src->nes;
    DUP(int, esel, src->nes * 2);
}
#undef DUP

void mesh_touch(mesh *m) {
    m->adj_valid = 0;
}

/* Keep the selection arrays as long as the element arrays (new elements unselected). */
void sel_sync_sizes(mesh *m) {
    if (m->capvs < m->nv) {
        int old = m->capvs;
        int nc = pl_newcap(m->capvs, m->nv);
        m->vsel = (uint8_t *)pl_realloc(m->vsel, (size_t)nc);
        memset(m->vsel + old, 0, (size_t)(nc - old));
        m->capvs = nc;
    }
    if (m->capfs < m->nf) {
        int old = m->capfs;
        int nc = pl_newcap(m->capfs, m->nf);
        m->fsel = (uint8_t *)pl_realloc(m->fsel, (size_t)nc);
        memset(m->fsel + old, 0, (size_t)(nc - old));
        m->capfs = nc;
    }
}

int mesh_add_vert(mesh *m, v3 p) {
    PL_RESERVE(v3, m->co, m->capv, m->nv + 1);
    m->co[m->nv] = p;
    m->nv++;
    sel_sync_sizes(m);
    m->vsel[m->nv - 1] = 0;
    mesh_touch(m);
    return m->nv - 1;
}

static int add_corners(mesh *m, const int *verts, int n) {
    int start = m->nc, k;
    int capc = m->capc;
    PL_RESERVE(int, m->cv, m->capc, m->nc + n);
    if (m->capc != capc) {
        m->cuv = (double *)pl_realloc(m->cuv, sizeof(double) * 2 * (size_t)m->capc);
        m->ccol = (double *)pl_realloc(m->ccol, sizeof(double) * 4 * (size_t)m->capc);
        for (k = 1; k < m->nuvl; k++) m->luv[k] = (double *)pl_realloc(m->luv[k], sizeof(double) * 2 * (size_t)m->capc);
    }
    memcpy(m->cv + start, verts, sizeof(int) * (size_t)n);
    memset(m->cuv + 2 * start, 0, sizeof(double) * 2 * (size_t)n);
    memset(m->ccol + 4 * start, 0, sizeof(double) * 4 * (size_t)n);
    for (k = 1; k < m->nuvl; k++) memset(m->luv[k] + 2 * start, 0, sizeof(double) * 2 * (size_t)n);
    m->nc += n;
    return start;
}

void mesh_ensure_tagw(mesh *m, int ntags) {
    int w = (ntags + 63) / 64;
    int f, i;
    uint64_t *nt;
    if (w <= m->tagw) return;
    nt = (uint64_t *)pl_realloc(NULL, sizeof(uint64_t) * (size_t)(m->capf > 0 ? m->capf : 1) * (size_t)w);
    memset(nt, 0, sizeof(uint64_t) * (size_t)(m->capf > 0 ? m->capf : 1) * (size_t)w);
    for (f = 0; f < m->nf; f++)
        for (i = 0; i < m->tagw; i++) nt[f * w + i] = m->ftags[f * m->tagw + i];
    pl_free(m->ftags);
    m->ftags = nt;
    m->tagw = w;
}

int mesh_add_face(mesh *m, const int *verts, int n, int like) {
    int f = m->nf;
    int capf = m->capf;
    PL_RESERVE(int, m->fc, m->capf, m->nf + 1);
    if (m->capf != capf) {
        m->fn = (int *)pl_realloc(m->fn, sizeof(int) * (size_t)m->capf);
        m->fmat = (int *)pl_realloc(m->fmat, sizeof(int) * (size_t)m->capf);
        m->fflags = (uint32_t *)pl_realloc(m->fflags, sizeof(uint32_t) * (size_t)m->capf);
        m->fuvl = (uint32_t *)pl_realloc(m->fuvl, sizeof(uint32_t) * (size_t)m->capf);
        if (m->tagw) m->ftags = (uint64_t *)pl_realloc(m->ftags, sizeof(uint64_t) * (size_t)m->capf * (size_t)m->tagw);
    }
    m->fc[f] = add_corners(m, verts, n);
    m->fn[f] = n;
    m->fuvl[f] = 0;
    if (like >= 0) {
        m->fmat[f] = m->fmat[like];
        m->fflags[f] = m->fflags[like] & ~(uint32_t)FF_LIST;
        if (m->tagw) memcpy(m->ftags + f * m->tagw, m->ftags + like * m->tagw, sizeof(uint64_t) * (size_t)m->tagw);
    } else {
        m->fmat[f] = 0;
        m->fflags[f] = 0;
        if (m->tagw) memset(m->ftags + f * m->tagw, 0, sizeof(uint64_t) * (size_t)m->tagw);
    }
    m->nf++;
    sel_sync_sizes(m);
    m->fsel[f] = 0;
    mesh_touch(m);
    return f;
}

void mesh_set_face_verts(mesh *m, int f, const int *verts, int n) {
    if (n <= m->fn[f]) {
        memcpy(m->cv + m->fc[f], verts, sizeof(int) * (size_t)n);
    } else {
        int *tmp = (int *)pl_realloc(NULL, sizeof(int) * (size_t)n);
        memcpy(tmp, verts, sizeof(int) * (size_t)n); /* verts may point into the corner pool */
        m->fc[f] = add_corners(m, tmp, n);
        pl_free(tmp);
    }
    m->fn[f] = n;
    m->fflags[f] &= ~(uint32_t)FF_LIST;
    m->fuvl[f] = 0;
    mesh_touch(m);
}

cattrs mesh_save_cattrs(const mesh *m, pl_arena *A, int f) {
    cattrs s;
    int k;
    s.has = m->fflags[f] & FF_CORNER;
    s.fan = m->fflags[f] & FF_FAN;
    s.layers = m->fuvl[f];
    s.n = m->fn[f];
    s.nuvl = m->nuvl;
    s.uv = PL_NEW(A, double, 2 * s.n);
    s.col = PL_NEW(A, double, 4 * s.n);
    s.luv = PL_NEW(A, double, 2 * s.n * (s.nuvl > 1 ? s.nuvl : 1));
    memcpy(s.uv, m->cuv + 2 * m->fc[f], sizeof(double) * 2 * (size_t)s.n);
    memcpy(s.col, m->ccol + 4 * m->fc[f], sizeof(double) * 4 * (size_t)s.n);
    for (k = 1; k < s.nuvl; k++) memcpy(s.luv + 2 * s.n * k, m->luv[k] + 2 * m->fc[f], sizeof(double) * 2 * (size_t)s.n);
    return s;
}

void mesh_put_cattrs(mesh *m, int g, const cattrs *s, const int *src) {
    int k, j;
    for (k = 0; k < m->fn[g]; k++) {
        int sk = src ? src[k] : k, c = m->fc[g] + k;
        for (j = 0; j < 2; j++) m->cuv[2 * c + j] = s->uv[2 * sk + j];
        for (j = 0; j < 4; j++) m->ccol[4 * c + j] = s->col[4 * sk + j];
        for (j = 1; j < s->nuvl && j < m->nuvl; j++) {
            m->luv[j][2 * c] = s->luv[2 * s->n * j + 2 * sk];
            m->luv[j][2 * c + 1] = s->luv[2 * s->n * j + 2 * sk + 1];
        }
    }
    m->fflags[g] = (m->fflags[g] & ~(uint32_t)FF_LIST) | s->has | (m->fn[g] == s->n && (!src || src[0] == 0) ? s->fan : 0);
    m->fuvl[g] = s->layers;
}

cattrs cattrs_grow(pl_arena *A, const cattrs *s, int n) {
    cattrs t = *s;
    int l;
    t.n = n;
    t.fan = 0;
    t.uv = PL_NEW(A, double, 2 * n);
    t.col = PL_NEW(A, double, 4 * n);
    t.luv = PL_NEW(A, double, 2 * n * (s->nuvl > 1 ? s->nuvl : 1));
    memcpy(t.uv, s->uv, sizeof(double) * 2 * (size_t)s->n);
    memcpy(t.col, s->col, sizeof(double) * 4 * (size_t)s->n);
    for (l = 1; l < s->nuvl; l++) memcpy(t.luv + 2 * n * l, s->luv + 2 * s->n * l, sizeof(double) * 2 * (size_t)s->n);
    return t;
}

void cattrs_lerp(cattrs *s, int k, int a, int b, double t) {
    int j, l;
    for (j = 0; j < 2; j++) s->uv[2 * k + j] = s->uv[2 * a + j] + (s->uv[2 * b + j] - s->uv[2 * a + j]) * t;
    for (j = 0; j < 4; j++) s->col[4 * k + j] = s->col[4 * a + j] + (s->col[4 * b + j] - s->col[4 * a + j]) * t;
    for (l = 1; l < s->nuvl; l++) {
        double *uv = s->luv + 2 * s->n * l;
        for (j = 0; j < 2; j++) uv[2 * k + j] = uv[2 * a + j] + (uv[2 * b + j] - uv[2 * a + j]) * t;
    }
}

void cattrs_mix(cattrs *s, int k, int a, int b, int c, double wb, double wc) {
    int j, l;
    for (j = 0; j < 2; j++) s->uv[2 * k + j] = s->uv[2 * a + j] + (s->uv[2 * b + j] - s->uv[2 * a + j]) * wb + (s->uv[2 * c + j] - s->uv[2 * a + j]) * wc;
    for (j = 0; j < 4; j++) s->col[4 * k + j] = s->col[4 * a + j] + (s->col[4 * b + j] - s->col[4 * a + j]) * wb + (s->col[4 * c + j] - s->col[4 * a + j]) * wc;
    for (l = 1; l < s->nuvl; l++) {
        double *uv = s->luv + 2 * s->n * l;
        for (j = 0; j < 2; j++) uv[2 * k + j] = uv[2 * a + j] + (uv[2 * b + j] - uv[2 * a + j]) * wb + (uv[2 * c + j] - uv[2 * a + j]) * wc;
    }
}

static double column_mean(const double *v, int stride, int n) {
    double sum = 0;
    int i;
    for (i = 0; i < n; i++) sum += v[stride * i];
    return sum / n;
}

void cattrs_mean(cattrs *s, int k, int n) {
    int j, l;
    for (j = 0; j < 2; j++) s->uv[2 * k + j] = column_mean(s->uv + j, 2, n);
    for (j = 0; j < 4; j++) s->col[4 * k + j] = column_mean(s->col + j, 4, n);
    for (l = 1; l < s->nuvl; l++)
        for (j = 0; j < 2; j++) s->luv[2 * s->n * l + 2 * k + j] = column_mean(s->luv + 2 * s->n * l + j, 2, n);
}

void mesh_start_face_at(mesh *m, pl_arena *A, int f, int k) {
    int n = m->fn[f], j, *vs, *src;
    uint32_t fan = m->fflags[f] & FF_FAN;
    cattrs s;
    if (k == 0) return;
    vs = PL_NEW(A, int, n);
    src = PL_NEW(A, int, n);
    s = mesh_save_cattrs(m, A, f);
    for (j = 0; j < n; j++) {
        src[j] = (k + j) % n;
        vs[j] = mesh_fv(m, f, src[j]);
    }
    mesh_set_face_verts(m, f, vs, n);
    mesh_put_cattrs(m, f, &s, src);
    m->fflags[f] |= fan;
}

void mesh_swap_corners(mesh *m, int ca, int cb) {
    int j;
    for (j = 0; j < 2; j++) {
        double t = m->cuv[2 * ca + j];
        m->cuv[2 * ca + j] = m->cuv[2 * cb + j];
        m->cuv[2 * cb + j] = t;
    }
    for (j = 0; j < 4; j++) {
        double t = m->ccol[4 * ca + j];
        m->ccol[4 * ca + j] = m->ccol[4 * cb + j];
        m->ccol[4 * cb + j] = t;
    }
    for (j = 1; j < m->nuvl; j++) {
        double t0 = m->luv[j][2 * ca], t1 = m->luv[j][2 * ca + 1];
        m->luv[j][2 * ca] = m->luv[j][2 * cb];
        m->luv[j][2 * ca + 1] = m->luv[j][2 * cb + 1];
        m->luv[j][2 * cb] = t0;
        m->luv[j][2 * cb + 1] = t1;
    }
}

void mesh_ensure_uvl(mesh *m, int k) {
    int j;
    if (k < m->nuvl) return;
    m->luv = (double **)pl_realloc(m->luv, sizeof(double *) * (size_t)(k + 1));
    for (j = m->nuvl > 1 ? m->nuvl : 1; j <= k; j++) {
        m->luv[j] = (double *)pl_realloc(NULL, sizeof(double) * 2 * (size_t)(m->capc > 0 ? m->capc : 1));
        memset(m->luv[j], 0, sizeof(double) * 2 * (size_t)(m->capc > 0 ? m->capc : 1));
    }
    m->luv[0] = NULL;
    m->nuvl = k + 1;
}

void mesh_swap_uvl(mesh *m, int k) {
    double *t = m->cuv;
    uint32_t bit = 1u << k;
    int f;
    m->cuv = m->luv[k];
    m->luv[k] = t;
    for (f = 0; f < m->nf; f++) {
        int a = (m->fflags[f] & FF_HAS_UV) != 0, b = (m->fuvl[f] & bit) != 0;
        m->fflags[f] = (m->fflags[f] & ~(uint32_t)FF_HAS_UV) | (b ? FF_HAS_UV : 0);
        m->fuvl[f] = (m->fuvl[f] & ~bit) | (a ? bit : 0);
    }
}

void mesh_add_wire(mesh *m, int a, int b) {
    int i;
    if (a > b) {
        int t = a;
        a = b;
        b = t;
    }
    for (i = 0; i < m->nw; i++)
        if (m->wire[2 * i] == a && m->wire[2 * i + 1] == b) return;
    PL_RESERVE(int, m->wire, m->capw, 2 * (m->nw + 1));
    m->wire[2 * m->nw] = a;
    m->wire[2 * m->nw + 1] = b;
    m->nw++;
    mesh_touch(m);
}

int mesh_face_has_tag(const mesh *m, int f, int tag) {
    if (tag < 0 || tag / 64 >= m->tagw) return 0;
    return (int)((m->ftags[f * m->tagw + tag / 64] >> (tag % 64)) & 1);
}

void mesh_face_set_tag(mesh *m, int f, int tag, int on) {
    mesh_ensure_tagw(m, tag + 1);
    if (on) m->ftags[f * m->tagw + tag / 64] |= 1ULL << (tag % 64);
    else m->ftags[f * m->tagw + tag / 64] &= ~(1ULL << (tag % 64));
}

void mesh_compact_corners(mesh *m) {
    int f, total = 0, k = 0;
    int *ncv;
    double *nuv, *ncol, *nluv[32];
    int j;
    for (f = 0; f < m->nf; f++) total += m->fn[f];
    if (total == m->nc) {
        /* already compact only if faces are laid out in order */
        int pos = 0, inorder = 1;
        for (f = 0; f < m->nf; f++) {
            if (m->fc[f] != pos) {
                inorder = 0;
                break;
            }
            pos += m->fn[f];
        }
        if (inorder) return;
    }
    ncv = (int *)pl_realloc(NULL, sizeof(int) * (size_t)(total > 0 ? total : 1));
    nuv = (double *)pl_realloc(NULL, sizeof(double) * 2 * (size_t)(total > 0 ? total : 1));
    ncol = (double *)pl_realloc(NULL, sizeof(double) * 4 * (size_t)(total > 0 ? total : 1));
    for (j = 1; j < m->nuvl; j++) nluv[j] = (double *)pl_realloc(NULL, sizeof(double) * 2 * (size_t)(total > 0 ? total : 1));
    for (f = 0; f < m->nf; f++) {
        memcpy(ncv + k, m->cv + m->fc[f], sizeof(int) * (size_t)m->fn[f]);
        memcpy(nuv + 2 * k, m->cuv + 2 * m->fc[f], sizeof(double) * 2 * (size_t)m->fn[f]);
        memcpy(ncol + 4 * k, m->ccol + 4 * m->fc[f], sizeof(double) * 4 * (size_t)m->fn[f]);
        for (j = 1; j < m->nuvl; j++) memcpy(nluv[j] + 2 * k, m->luv[j] + 2 * m->fc[f], sizeof(double) * 2 * (size_t)m->fn[f]);
        m->fc[f] = k;
        k += m->fn[f];
    }
    pl_free(m->cv);
    pl_free(m->cuv);
    pl_free(m->ccol);
    m->cv = ncv;
    m->cuv = nuv;
    m->ccol = ncol;
    for (j = 1; j < m->nuvl; j++) {
        pl_free(m->luv[j]);
        m->luv[j] = nluv[j];
    }
    m->nc = m->capc = total > 0 ? total : 1;
    m->nc = total;
    mesh_touch(m);
}

/* ------------------------------------------------------------------ edge attributes */

static int ea_find(const mesh *m, int a, int b, int *ins) {
    int lo = 0, hi = m->nea;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        const edge_attr *e = &m->ea[mid];
        if (e->a < a || (e->a == a && e->b < b)) lo = mid + 1;
        else hi = mid;
    }
    if (ins) *ins = lo;
    if (lo < m->nea && m->ea[lo].a == a && m->ea[lo].b == b) return lo;
    return -1;
}

uint32_t mesh_edge_flags(const mesh *m, int a, int b) {
    int i;
    if (a > b) {
        int t = a;
        a = b;
        b = t;
    }
    i = ea_find(m, a, b, NULL);
    return i < 0 ? 0 : m->ea[i].flags;
}

void mesh_set_edge_flags(mesh *m, int a, int b, uint32_t set, uint32_t clear) {
    int i, ins;
    if (a > b) {
        int t = a;
        a = b;
        b = t;
    }
    i = ea_find(m, a, b, &ins);
    if (i >= 0) {
        m->ea[i].flags = (m->ea[i].flags | set) & ~clear;
        if (!m->ea[i].flags) {
            memmove(m->ea + i, m->ea + i + 1, sizeof(edge_attr) * (size_t)(m->nea - i - 1));
            m->nea--;
        }
        return;
    }
    if (!(set & ~clear)) return;
    PL_RESERVE(edge_attr, m->ea, m->capea, m->nea + 1);
    memmove(m->ea + ins + 1, m->ea + ins, sizeof(edge_attr) * (size_t)(m->nea - ins));
    m->ea[ins].a = a;
    m->ea[ins].b = b;
    m->ea[ins].flags = set & ~clear;
    m->nea++;
}

static int cmp_pairs(const void *ctx, int i, int j) {
    const int *p = (const int *)ctx;
    if (p[2 * i] != p[2 * j]) return p[2 * i] < p[2 * j] ? -1 : 1;
    if (p[2 * i + 1] != p[2 * j + 1]) return p[2 * i + 1] < p[2 * j + 1] ? -1 : 1;
    return 0;
}

/* ------------------------------------------------------------------ deletion */

void mesh_delete(mesh *m, pl_arena *A, const uint8_t *vdead, const uint8_t *fdead,
                 const uint8_t *wdead, int *vmap_out, int *fmap_out) {
    pl_mark mk = pl_arena_mark(A);
    int *vmap = PL_NEW(A, int, m->nv + 1);
    int *fmap = PL_NEW(A, int, m->nf + 1);
    int i, k, f, nv = 0, nf = 0, nw = 0;
    int old_nv = m->nv, old_nf = m->nf;
    for (i = 0; i < m->nv; i++) vmap[i] = (vdead && vdead[i]) ? -1 : nv++;
    for (f = 0; f < m->nf; f++) fmap[f] = (fdead && fdead[f]) ? -1 : nf++;
    /* faces */
    for (f = 0; f < m->nf; f++) {
        int nfi = fmap[f];
        if (nfi < 0) continue;
        m->fc[nfi] = m->fc[f];
        m->fn[nfi] = m->fn[f];
        m->fmat[nfi] = m->fmat[f];
        m->fflags[nfi] = m->fflags[f];
        m->fuvl[nfi] = m->fuvl[f];
        if (m->tagw) memmove(m->ftags + nfi * m->tagw, m->ftags + f * m->tagw, sizeof(uint64_t) * (size_t)m->tagw);
        m->fsel[nfi] = m->fsel[f];
    }
    m->nf = nf;
    /* corners: remap vertices */
    for (f = 0; f < m->nf; f++)
        for (k = 0; k < m->fn[f]; k++) m->cv[m->fc[f] + k] = vmap[m->cv[m->fc[f] + k]];
    /* vertices */
    for (i = 0; i < m->nv; i++) {
        if (vmap[i] < 0) continue;
        m->co[vmap[i]] = m->co[i];
        m->vsel[vmap[i]] = m->vsel[i];
    }
    m->nv = nv;
    /* wires */
    for (i = 0; i < m->nw; i++) {
        int a = vmap[m->wire[2 * i]], b = vmap[m->wire[2 * i + 1]];
        if ((wdead && wdead[i]) || a < 0 || b < 0) continue;
        m->wire[2 * nw] = a < b ? a : b;
        m->wire[2 * nw + 1] = a < b ? b : a;
        nw++;
    }
    m->nw = nw;
    /* edge attributes: remap; vertex order is preserved by the remap so the list stays sorted */
    k = 0;
    for (i = 0; i < m->nea; i++) {
        int a = vmap[m->ea[i].a], b = vmap[m->ea[i].b];
        if (a < 0 || b < 0) continue;
        m->ea[k].a = a;
        m->ea[k].b = b;
        m->ea[k].flags = m->ea[i].flags;
        k++;
    }
    m->nea = k;
    /* selected edges */
    k = 0;
    for (i = 0; i < m->nes; i++) {
        int a = vmap[m->esel[2 * i]], b = vmap[m->esel[2 * i + 1]];
        if (a < 0 || b < 0) continue;
        m->esel[2 * k] = a;
        m->esel[2 * k + 1] = b;
        k++;
    }
    m->nes = k;
    if (vmap_out) memcpy(vmap_out, vmap, sizeof(int) * (size_t)old_nv);
    if (fmap_out) memcpy(fmap_out, fmap, sizeof(int) * (size_t)old_nf);
    mesh_touch(m);
    mesh_compact_corners(m);
    pl_arena_reset(A, mk);
}

void mesh_drop_unused_verts(mesh *m, pl_arena *A) {
    pl_mark mk = pl_arena_mark(A);
    uint8_t *used = PL_NEW(A, uint8_t, m->nv + 1);
    uint8_t *dead = PL_NEW(A, uint8_t, m->nv + 1);
    int i, f, k, any = 0;
    for (f = 0; f < m->nf; f++)
        for (k = 0; k < m->fn[f]; k++) used[mesh_fv(m, f, k)] = 1;
    for (i = 0; i < m->nw; i++) used[m->wire[2 * i]] = used[m->wire[2 * i + 1]] = 1;
    for (i = 0; i < m->nv; i++)
        if (!used[i]) {
            dead[i] = 1;
            any = 1;
        }
    if (any) mesh_delete(m, A, dead, NULL, NULL, NULL, NULL);
    pl_arena_reset(A, mk);
}

/* ------------------------------------------------------------------ adjacency */

void mesh_adj(mesh *m) {
    pl_arena *A = &m->adj_arena;
    int f, k, i, e, ne = 0;
    int *cnt;
    if (m->adj_valid) return;
    pl_arena_free(A);
    m->cedge = PL_NEW(A, int, m->nc + 1);
    m->ev = PL_NEW(A, int, 2 * (m->nc + m->nw) + 2);
    imap_init(A, &m->emap, m->nc + m->nw);
    /* edges in order of first appearance: faces in order, corners in order, then wires */
    for (f = 0; f < m->nf; f++) {
        int n = m->fn[f];
        for (k = 0; k < n; k++) {
            int a = mesh_fv(m, f, k), b = mesh_fv(m, f, (k + 1) % n);
            uint64_t key = pl_pair_key(a, b);
            int id = imap_get(&m->emap, key, -1);
            if (id < 0) {
                id = ne++;
                m->ev[2 * id] = a < b ? a : b;
                m->ev[2 * id + 1] = a < b ? b : a;
                imap_put(A, &m->emap, key, id);
            }
            m->cedge[m->fc[f] + k] = id;
        }
    }
    for (i = 0; i < m->nw; i++) {
        int a = m->wire[2 * i], b = m->wire[2 * i + 1];
        uint64_t key = pl_pair_key(a, b);
        if (imap_get(&m->emap, key, -1) < 0) {
            int id = ne++;
            m->ev[2 * id] = a;
            m->ev[2 * id + 1] = b;
            imap_put(A, &m->emap, key, id);
        }
    }
    m->ne = ne;
    /* edge -> faces */
    cnt = PL_NEW(A, int, ne + 1);
    for (f = 0; f < m->nf; f++)
        for (k = 0; k < m->fn[f]; k++) cnt[m->cedge[m->fc[f] + k]]++;
    m->ef_off = PL_NEW(A, int, ne + 1);
    for (e = 0; e < ne; e++) m->ef_off[e + 1] = m->ef_off[e] + cnt[e];
    m->ef = PL_NEW(A, int, m->ef_off[ne] + 1);
    memset(cnt, 0, sizeof(int) * (size_t)(ne + 1));
    for (f = 0; f < m->nf; f++)
        for (k = 0; k < m->fn[f]; k++) {
            int id = m->cedge[m->fc[f] + k];
            int o = m->ef_off[id];
            /* a face may use an edge twice (degenerate); keep unique */
            if (cnt[id] > 0 && m->ef[o + cnt[id] - 1] == f) continue;
            m->ef[o + cnt[id]++] = f;
        }
    /* compress in case of duplicates */
    {
        int w = 0;
        int *noff = PL_NEW(A, int, ne + 1);
        for (e = 0; e < ne; e++) {
            int o = m->ef_off[e];
            noff[e] = w;
            for (i = 0; i < cnt[e]; i++) m->ef[w++] = m->ef[o + i];
        }
        noff[ne] = w;
        m->ef_off = noff;
    }
    /* vert -> faces */
    {
        int *vc = PL_NEW(A, int, m->nv + 1);
        int *last = PL_NEW(A, int, m->nv + 1);
        for (i = 0; i < m->nv; i++) last[i] = -1;
        for (f = 0; f < m->nf; f++)
            for (k = 0; k < m->fn[f]; k++) {
                int v = mesh_fv(m, f, k);
                if (last[v] != f) {
                    last[v] = f;
                    vc[v]++;
                }
            }
        m->vf_off = PL_NEW(A, int, m->nv + 1);
        for (i = 0; i < m->nv; i++) m->vf_off[i + 1] = m->vf_off[i] + vc[i];
        m->vf = PL_NEW(A, int, m->vf_off[m->nv] + 1);
        memset(vc, 0, sizeof(int) * (size_t)(m->nv + 1));
        for (i = 0; i < m->nv; i++) last[i] = -1;
        for (f = 0; f < m->nf; f++)
            for (k = 0; k < m->fn[f]; k++) {
                int v = mesh_fv(m, f, k);
                if (last[v] != f) {
                    last[v] = f;
                    m->vf[m->vf_off[v] + vc[v]++] = f;
                }
            }
    }
    /* vert -> edges */
    {
        int *vc = PL_NEW(A, int, m->nv + 1);
        for (e = 0; e < ne; e++) {
            vc[m->ev[2 * e]]++;
            vc[m->ev[2 * e + 1]]++;
        }
        m->ve_off = PL_NEW(A, int, m->nv + 1);
        for (i = 0; i < m->nv; i++) m->ve_off[i + 1] = m->ve_off[i] + vc[i];
        m->ve = PL_NEW(A, int, m->ve_off[m->nv] + 1);
        memset(vc, 0, sizeof(int) * (size_t)(m->nv + 1));
        for (e = 0; e < ne; e++) {
            int a = m->ev[2 * e], b = m->ev[2 * e + 1];
            m->ve[m->ve_off[a] + vc[a]++] = e;
            if (b != a) m->ve[m->ve_off[b] + vc[b]++] = e;
        }
    }
    m->adj_valid = 1;
}

int mesh_edge(mesh *m, int a, int b) {
    mesh_adj(m);
    return imap_get(&m->emap, pl_pair_key(a, b), -1);
}

int mesh_face_corner(const mesh *m, int f, int v) {
    int k;
    for (k = 0; k < m->fn[f]; k++)
        if (mesh_fv(m, f, k) == v) return k;
    return -1;
}

int mesh_face_has_directed(const mesh *m, int f, int a, int b) {
    int k, n = m->fn[f];
    for (k = 0; k < n; k++)
        if (mesh_fv(m, f, k) == a && mesh_fv(m, f, (k + 1) % n) == b) return 1;
    return 0;
}

/* ------------------------------------------------------------------ face geometry */

/* Newell's method: sum over corners i of (p_i - p_{i+1}) x-ish terms, in corner order. */
v3 newell_of(const v3 *p, int n) {
    double nx = 0, ny = 0, nz = 0;
    int i;
    for (i = 0; i < n; i++) {
        v3 a = p[i], b = p[(i + 1) % n];
        nx += (a.y - b.y) * (a.z + b.z);
        ny += (a.z - b.z) * (a.x + b.x);
        nz += (a.x - b.x) * (a.y + b.y);
    }
    return V3(nx, ny, nz);
}

v3 mesh_face_newell(const mesh *m, int f) {
    double nx = 0, ny = 0, nz = 0;
    int i, n = m->fn[f];
    const int *vs = mesh_fverts(m, f);
    for (i = 0; i < n; i++) {
        v3 a = m->co[vs[i]], b = m->co[vs[(i + 1) % n]];
        nx += (a.y - b.y) * (a.z + b.z);
        ny += (a.z - b.z) * (a.x + b.x);
        nz += (a.x - b.x) * (a.y + b.y);
    }
    return V3(nx, ny, nz);
}

v3 mesh_face_normal(const mesh *m, int f) {
    return v3_norm(mesh_face_newell(m, f));
}

v3 mesh_face_center(const mesh *m, int f) {
    double x = 0, y = 0, z = 0;
    int i, n = m->fn[f];
    const int *vs = mesh_fverts(m, f);
    for (i = 0; i < n; i++) {
        x += m->co[vs[i]].x;
        y += m->co[vs[i]].y;
        z += m->co[vs[i]].z;
    }
    return V3(x / n, y / n, z / n);
}

double mesh_face_area(const mesh *m, int f) {
    return v3_len(mesh_face_newell(m, f)) * 0.5;
}

/* ------------------------------------------------------------------ selection */

void sel_clear(mesh *m, int kind) {
    sel_sync_sizes(m);
    if (m->nv) memset(m->vsel, 0, (size_t)m->nv);
    if (m->nf) memset(m->fsel, 0, (size_t)m->nf);
    m->nes = 0;
    m->selkind = kind;
}

void sel_faces(mesh *m, pl_arena *A, const int *faces, int n) {
    int i;
    (void)A;
    sel_clear(m, K_FACE);
    for (i = 0; i < n; i++) m->fsel[faces[i]] = 1;
}

void sel_verts(mesh *m, pl_arena *A, const int *verts, int n) {
    int i;
    (void)A;
    sel_clear(m, K_VERT);
    for (i = 0; i < n; i++) m->vsel[verts[i]] = 1;
}

void sel_edges(mesh *m, pl_arena *A, const int *pairs, int n) {
    pl_mark mk = pl_arena_mark(A);
    int *tmp = PL_NEW(A, int, 2 * n + 2);
    int *idx = PL_NEW(A, int, n + 1);
    int i, k = 0;
    sel_clear(m, K_EDGE);
    for (i = 0; i < n; i++) {
        int a = pairs[2 * i], b = pairs[2 * i + 1];
        tmp[2 * i] = a < b ? a : b;
        tmp[2 * i + 1] = a < b ? b : a;
        idx[i] = i;
    }
    pl_sort_ints(A, idx, n, cmp_pairs, tmp);
    PL_RESERVE(int, m->esel, m->capes, 2 * n + 2);
    for (i = 0; i < n; i++) {
        int a = tmp[2 * idx[i]], b = tmp[2 * idx[i] + 1];
        if (k > 0 && m->esel[2 * (k - 1)] == a && m->esel[2 * (k - 1) + 1] == b) continue;
        m->esel[2 * k] = a;
        m->esel[2 * k + 1] = b;
        k++;
    }
    m->nes = k;
    pl_arena_reset(A, mk);
}

int sel_has_edge(const mesh *m, int a, int b) {
    int lo = 0, hi = m->nes;
    if (a > b) {
        int t = a;
        a = b;
        b = t;
    }
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        int ea = m->esel[2 * mid], eb = m->esel[2 * mid + 1];
        if (ea < a || (ea == a && eb < b)) lo = mid + 1;
        else hi = mid;
    }
    return lo < m->nes && m->esel[2 * lo] == a && m->esel[2 * lo + 1] == b;
}

int sel_count(const mesh *m) {
    int i, n = 0;
    if (m->selkind == K_EDGE) return m->nes;
    if (m->selkind == K_VERT) {
        for (i = 0; i < m->nv; i++) n += m->vsel[i] != 0;
    } else {
        for (i = 0; i < m->nf; i++) n += m->fsel[i] != 0;
    }
    return n;
}

ivec sel_face_list(mesh *m, pl_arena *A) {
    ivec out = {0, 0, 0};
    int f, k;
    if (m->selkind == K_FACE) {
        for (f = 0; f < m->nf; f++)
            if (m->fsel[f]) iv_push(A, &out, f);
        return out;
    }
    for (f = 0; f < m->nf; f++) {
        int all = 1, n = m->fn[f];
        for (k = 0; k < n && all; k++) {
            int a = mesh_fv(m, f, k), b = mesh_fv(m, f, (k + 1) % n);
            if (m->selkind == K_VERT) all = m->vsel[a] != 0;
            else all = sel_has_edge(m, a, b);
        }
        if (all && n > 0) iv_push(A, &out, f);
    }
    return out;
}

ivec sel_vert_list(mesh *m, pl_arena *A) {
    ivec out = {0, 0, 0};
    int i, f, k;
    if (m->selkind == K_VERT) {
        for (i = 0; i < m->nv; i++)
            if (m->vsel[i]) iv_push(A, &out, i);
        return out;
    }
    {
        uint8_t *mark = PL_NEW(A, uint8_t, m->nv + 1);
        if (m->selkind == K_FACE) {
            for (f = 0; f < m->nf; f++)
                if (m->fsel[f])
                    for (k = 0; k < m->fn[f]; k++) mark[mesh_fv(m, f, k)] = 1;
        } else {
            for (i = 0; i < m->nes; i++) mark[m->esel[2 * i]] = mark[m->esel[2 * i + 1]] = 1;
        }
        for (i = 0; i < m->nv; i++)
            if (mark[i]) iv_push(A, &out, i);
    }
    return out;
}

ivec sel_edge_list(mesh *m, pl_arena *A) {
    ivec out = {0, 0, 0};
    int e;
    mesh_adj(m);
    for (e = 0; e < m->ne; e++) {
        int a = m->ev[2 * e], b = m->ev[2 * e + 1];
        int on;
        if (m->selkind == K_EDGE) on = sel_has_edge(m, a, b);
        else if (m->selkind == K_VERT) on = m->vsel[a] && m->vsel[b];
        else {
            int i;
            on = 0;
            for (i = m->ef_off[e]; i < m->ef_off[e + 1] && !on; i++) on = m->fsel[m->ef[i]] != 0;
        }
        if (on) iv_push(A, &out, e);
    }
    return out;
}
