/* Memory, containers, sorting, hashing and small vector math. */
#include "internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

void *pl_realloc(void *p, size_t n) {
    void *q;
    if (n == 0) n = 1;
    q = PLOB_REALLOC(p, n);
    if (!q) {
        fprintf(stderr, "plob3d: out of memory (%zu bytes)\n", n);
        abort();
    }
    return q;
}

void pl_free(void *p) {
    if (p) PLOB_FREE(p);
}

int pl_newcap(int cap, int need) {
    int c = cap < 8 ? 8 : cap;
    while (c < need) c *= 2;
    return c;
}

/* ------------------------------------------------------------------ arena */

#define PL_ALIGN 16
#define PL_BLOCK_HDR ((sizeof(pl_block) + PL_ALIGN - 1) & ~(size_t)(PL_ALIGN - 1))

void *pl_alloc(pl_arena *a, size_t n) {
    pl_block *b = a->top;
    void *p;
    n = (n + PL_ALIGN - 1) & ~(size_t)(PL_ALIGN - 1);
    if (n == 0) n = PL_ALIGN;
    if (!b || b->used + n > b->size) {
        size_t size = 64 * 1024;
        while (size < n) size *= 2;
        b = (pl_block *)pl_realloc(NULL, PL_BLOCK_HDR + size);
        b->prev = a->top;
        b->size = size;
        b->used = 0;
        a->top = b;
    }
    p = (char *)b + PL_BLOCK_HDR + b->used;
    b->used += n;
    memset(p, 0, n);
    return p;
}

pl_mark pl_arena_mark(pl_arena *a) {
    pl_mark m;
    m.top = a->top;
    m.used = a->top ? a->top->used : 0;
    return m;
}

void pl_arena_reset(pl_arena *a, pl_mark m) {
    while (a->top && a->top != m.top) {
        pl_block *prev = a->top->prev;
        pl_free(a->top);
        a->top = prev;
    }
    if (a->top) a->top->used = m.used;
}

void pl_arena_free(pl_arena *a) {
    while (a->top) {
        pl_block *prev = a->top->prev;
        pl_free(a->top);
        a->top = prev;
    }
}

char *pl_strndup(pl_arena *a, const char *s, size_t n) {
    char *d = (char *)pl_alloc(a, n + 1);
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

char *pl_sprintf(pl_arena *a, const char *fmt, ...) {
    va_list ap;
    int n;
    char *s;
    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    s = (char *)pl_alloc(a, (size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(s, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return s;
}

/* ------------------------------------------------------------------ ivec */

void iv_reserve(pl_arena *A, ivec *v, int need) {
    if (need > v->cap) {
        int nc = pl_newcap(v->cap, need);
        int *na = PL_NEW(A, int, nc);
        if (v->n) memcpy(na, v->a, sizeof(int) * (size_t)v->n);
        v->a = na;
        v->cap = nc;
    }
}

void iv_push(pl_arena *A, ivec *v, int x) {
    if (v->n == v->cap) iv_reserve(A, v, v->n + 1);
    v->a[v->n++] = x;
}

int iv_contains(const ivec *v, int x) {
    int i;
    for (i = 0; i < v->n; i++)
        if (v->a[i] == x) return 1;
    return 0;
}

/* ------------------------------------------------------------------ imap */

static uint64_t mix64(uint64_t z) {
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

void imap_init(pl_arena *A, imap *m, int expect) {
    int cap = 16;
    while (cap < expect * 2) cap *= 2;
    m->cap = cap;
    m->n = 0;
    m->keys = PL_NEW(A, uint64_t, cap);
    m->vals = PL_NEW(A, int, cap);
    memset(m->keys, 0xff, sizeof(uint64_t) * (size_t)cap); /* empty = all ones */
}

int imap_get(const imap *m, uint64_t key, int dflt) {
    uint64_t i;
    if (!m->cap) return dflt;
    i = mix64(key) & (uint64_t)(m->cap - 1);
    for (;;) {
        if (m->keys[i] == key) return m->vals[i];
        if (m->keys[i] == ~0ULL) return dflt;
        i = (i + 1) & (uint64_t)(m->cap - 1);
    }
}

void imap_put(pl_arena *A, imap *m, uint64_t key, int val) {
    uint64_t i;
    if (!m->cap) imap_init(A, m, 16);
    if ((m->n + 1) * 2 > m->cap) {
        imap old = *m;
        int j;
        imap_init(A, m, old.cap);
        for (j = 0; j < old.cap; j++)
            if (old.keys[j] != ~0ULL) imap_put(A, m, old.keys[j], old.vals[j]);
    }
    i = mix64(key) & (uint64_t)(m->cap - 1);
    for (;;) {
        if (m->keys[i] == key) {
            m->vals[i] = val;
            return;
        }
        if (m->keys[i] == ~0ULL) {
            m->keys[i] = key;
            m->vals[i] = val;
            m->n++;
            return;
        }
        i = (i + 1) & (uint64_t)(m->cap - 1);
    }
}

uint64_t pl_pair_key(int a, int b) {
    if (a > b) {
        int t = a;
        a = b;
        b = t;
    }
    return ((uint64_t)(uint32_t)a << 32) | (uint32_t)b;
}

/* ------------------------------------------------------------------ stable sort */

static void merge_sort(int *v, int *tmp, int n, pl_cmp cmp, const void *ctx) {
    int mid, i, j, k;
    if (n < 2) return;
    if (n <= 12) { /* insertion sort: stable */
        for (i = 1; i < n; i++) {
            int x = v[i];
            j = i - 1;
            while (j >= 0 && cmp(ctx, v[j], x) > 0) {
                v[j + 1] = v[j];
                j--;
            }
            v[j + 1] = x;
        }
        return;
    }
    mid = n / 2;
    merge_sort(v, tmp, mid, cmp, ctx);
    merge_sort(v + mid, tmp, n - mid, cmp, ctx);
    i = 0;
    j = mid;
    k = 0;
    while (i < mid && j < n) {
        if (cmp(ctx, v[j], v[i]) < 0) tmp[k++] = v[j++];
        else tmp[k++] = v[i++];
    }
    while (i < mid) tmp[k++] = v[i++];
    while (j < n) tmp[k++] = v[j++];
    memcpy(v, tmp, sizeof(int) * (size_t)n);
}

void pl_sort_ints(pl_arena *A, int *v, int n, pl_cmp cmp, const void *ctx) {
    pl_mark mk = pl_arena_mark(A);
    int *tmp = PL_NEW(A, int, n > 0 ? n : 1);
    merge_sort(v, tmp, n, cmp, ctx);
    pl_arena_reset(A, mk);
}

static int cmp_asc(const void *ctx, int a, int b) {
    (void)ctx;
    return a < b ? -1 : a > b;
}

void pl_sort_ints_asc(pl_arena *A, int *v, int n) {
    pl_sort_ints(A, v, n, cmp_asc, NULL);
}

/* ------------------------------------------------------------------ hashing */

void ph_init(pl_hash *h) { h->h = 0xcbf29ce484222325ULL; }

void ph_bytes(pl_hash *h, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    size_t i;
    for (i = 0; i < n; i++) {
        h->h ^= b[i];
        h->h *= 0x100000001b3ULL;
    }
}

void ph_u32(pl_hash *h, uint32_t x) {
    uint8_t b[4];
    b[0] = (uint8_t)x;
    b[1] = (uint8_t)(x >> 8);
    b[2] = (uint8_t)(x >> 16);
    b[3] = (uint8_t)(x >> 24);
    ph_bytes(h, b, 4);
}

void ph_f64(pl_hash *h, double x) {
    uint64_t u;
    uint8_t b[8];
    int i;
    if (x == 0) x = 0; /* -0 and +0 hash alike: they are equal values */
    memcpy(&u, &x, 8);
    for (i = 0; i < 8; i++) b[i] = (uint8_t)(u >> (8 * i));
    ph_bytes(h, b, 8);
}

void ph_str(pl_hash *h, const char *s) {
    size_t n = strlen(s);
    ph_u32(h, (uint32_t)n);
    ph_bytes(h, s, n);
}

/* ------------------------------------------------------------------ vectors, rotations */

v3 v3_norm(v3 a) {
    double l = v3_len(a);
    if (l == 0) return V3(0, 0, 0);
    return V3(a.x / l, a.y / l, a.z / l);
}

m3 m3_identity(void) {
    m3 r;
    memset(&r, 0, sizeof r);
    r.m[0][0] = r.m[1][1] = r.m[2][2] = 1;
    return r;
}

/* Rodrigues' rotation matrix for a unit axis. Axis-aligned rotations by multiples of 90 degrees
 * are exact because dm_sincosd is. */
m3 m3_axis_angle(v3 k, double deg) {
    double s, c, t;
    m3 r;
    dm_sincosd(deg, &s, &c);
    t = 1 - c;
    r.m[0][0] = c + k.x * k.x * t;
    r.m[0][1] = k.x * k.y * t - k.z * s;
    r.m[0][2] = k.x * k.z * t + k.y * s;
    r.m[1][0] = k.y * k.x * t + k.z * s;
    r.m[1][1] = c + k.y * k.y * t;
    r.m[1][2] = k.y * k.z * t - k.x * s;
    r.m[2][0] = k.z * k.x * t - k.y * s;
    r.m[2][1] = k.z * k.y * t + k.x * s;
    r.m[2][2] = c + k.z * k.z * t;
    return r;
}

m3 m3_mul(m3 a, m3 b) {
    m3 r;
    int i, j;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++) r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    return r;
}

m3 m3_euler_xyz(v3 deg) {
    m3 rx = m3_axis_angle(V3(1, 0, 0), deg.x);
    m3 ry = m3_axis_angle(V3(0, 1, 0), deg.y);
    m3 rz = m3_axis_angle(V3(0, 0, 1), deg.z);
    return m3_mul(rz, m3_mul(ry, rx));
}

v3 m3_apply(m3 r, v3 p) {
    return V3(r.m[0][0] * p.x + r.m[0][1] * p.y + r.m[0][2] * p.z,
              r.m[1][0] * p.x + r.m[1][1] * p.y + r.m[1][2] * p.z,
              r.m[2][0] * p.x + r.m[2][1] * p.y + r.m[2][2] * p.z);
}
