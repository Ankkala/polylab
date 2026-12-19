/* test_render: builds scenes in code, renders the standard six-view sheet, writes
 * build/test_render.png and checks that the output is deterministic, that the PNG is structurally
 * valid (signature, IHDR, chunk CRCs, zlib header, Adler-32) and that it decodes (with the small
 * inflate below) back to exactly the rendered pixels. Also checks view orientation, textures
 * (orientation of the image on a face, perspective-correct interpolation, alpha cutout, selection
 * over textures), the PNG decoder (RGBA round trip, a hand-made palette PNG with the index-0
 * colour key) and times a 20k-triangle scene. Scene geometry uses only + - * / sqrt so it is
 * identical on every platform; the CRC printed for the textured sheet must match across CPUs. */
#define _POSIX_C_SOURCE 200809L
#pragma STDC FP_CONTRACT OFF
#if defined(_MSC_VER)
#pragma fp_contract(off)
#endif

#include "render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0755)
#endif

static int failures;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c);                                      \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

/* ------------------------------------------------------------------ scene building */

typedef struct mesh {
    rn_tri *tris;
    int ntris, cap;
    rn_line *lines;
    int nlines, lcap;
    rn_point *points;
    int npoints, pcap;
} mesh;

static void *grow(void *p, int *cap, int need, size_t elem) {
    if (need <= *cap) return p;
    while (*cap < need) *cap = *cap ? *cap * 2 : 64;
    p = realloc(p, (size_t)*cap * elem);
    if (!p) {
        fprintf(stderr, "out of memory\n");
        exit(2);
    }
    return p;
}

static void v3(double *o, double x, double y, double z) {
    o[0] = x;
    o[1] = y;
    o[2] = z;
}

static void normalize(double *v) {
    double l = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    v[0] /= l;
    v[1] /= l;
    v[2] /= l;
}

static void add_tri(mesh *m, const double *a, const double *b, const double *c, const double *na, const double *nb,
                    const double *nc, uint32_t color, uint32_t flags, int face) {
    rn_tri *t;
    m->tris = (rn_tri *)grow(m->tris, &m->cap, m->ntris + 1, sizeof(rn_tri));
    t = &m->tris[m->ntris++];
    memcpy(t->p[0], a, sizeof t->p[0]);
    memcpy(t->p[1], b, sizeof t->p[1]);
    memcpy(t->p[2], c, sizeof t->p[2]);
    memcpy(t->n[0], na, sizeof t->n[0]);
    memcpy(t->n[1], nb, sizeof t->n[1]);
    memcpy(t->n[2], nc, sizeof t->n[2]);
    t->color = color;
    t->flags = flags;
    t->face = face;
}

static void add_line(mesh *m, const double *a, const double *b, uint32_t color, uint32_t flags) {
    rn_line *l;
    m->lines = (rn_line *)grow(m->lines, &m->lcap, m->nlines + 1, sizeof(rn_line));
    l = &m->lines[m->nlines++];
    memcpy(l->a, a, sizeof l->a);
    memcpy(l->b, b, sizeof l->b);
    l->color = color;
    l->flags = flags;
}

static void add_point(mesh *m, const double *p, uint32_t color, uint32_t flags) {
    rn_point *q;
    m->points = (rn_point *)grow(m->points, &m->pcap, m->npoints + 1, sizeof(rn_point));
    q = &m->points[m->npoints++];
    memcpy(q->p, p, sizeof q->p);
    q->color = color;
    q->flags = flags;
}

/* Convex planar polygon (vertices in cyclic order) as a fan of triangles with one flat normal,
 * oriented counter-clockwise seen from outside (outside = away from `inside`). */
static void add_poly(mesh *m, double (*v)[3], int n, const double *inside, uint32_t color, uint32_t flags, int face) {
    double nrm[3] = {0, 0, 0}, cen[3] = {0, 0, 0}, out[3];
    int i;
    for (i = 0; i < n; i++) {
        const double *a = v[i], *b = v[(i + 1) % n];
        nrm[0] += (a[1] - b[1]) * (a[2] + b[2]);
        nrm[1] += (a[2] - b[2]) * (a[0] + b[0]);
        nrm[2] += (a[0] - b[0]) * (a[1] + b[1]);
        cen[0] += a[0];
        cen[1] += a[1];
        cen[2] += a[2];
    }
    normalize(nrm);
    for (i = 0; i < 3; i++) out[i] = cen[i] / n - inside[i];
    if (nrm[0] * out[0] + nrm[1] * out[1] + nrm[2] * out[2] < 0) {
        for (i = 0; i < n / 2; i++) {
            double t[3];
            memcpy(t, v[i], sizeof t);
            memcpy(v[i], v[n - 1 - i], sizeof t);
            memcpy(v[n - 1 - i], t, sizeof t);
        }
        nrm[0] = -nrm[0];
        nrm[1] = -nrm[1];
        nrm[2] = -nrm[2];
    }
    for (i = 1; i + 1 < n; i++) add_tri(m, v[0], v[i], v[i + 1], nrm, nrm, nrm, color, flags, face);
}

/* Chamfered cube: 6 main faces, 12 edge bevels, 8 corner triangles. Returns the next face id.
 * sel_face(face_kind, index) decides flags. */
static int add_bevel_cube(mesh *m, const double *c, double h, double bev, uint32_t color, int face0,
                          uint32_t (*flags_of)(int kind, int idx)) {
    double a = h - bev, v[4][3];
    int face = face0, k, s, i;
    /* main faces: kind 0, idx = axis*2 + (sign>0) */
    for (k = 0; k < 3; k++)
        for (s = -1; s <= 1; s += 2) {
            int k1 = (k + 1) % 3, k2 = (k + 2) % 3;
            static const int cyc[4][2] = {{1, 1}, {-1, 1}, {-1, -1}, {1, -1}};
            for (i = 0; i < 4; i++) {
                v[i][k] = c[k] + s * h;
                v[i][k1] = c[k1] + cyc[i][0] * a;
                v[i][k2] = c[k2] + cyc[i][1] * a;
            }
            add_poly(m, v, 4, c, color, flags_of(0, k * 2 + (s > 0)), face++);
        }
    /* edge bevels: kind 1, along axis k3 between faces (k1, s1) and (k2, s2) */
    for (k = 0; k < 3; k++) {
        int k1 = (k + 1) % 3, k2 = (k + 2) % 3, s1, s2, idx = 0;
        for (s1 = -1; s1 <= 1; s1 += 2)
            for (s2 = -1; s2 <= 1; s2 += 2) {
                double zz[4] = {a, a, -a, -a};
                for (i = 0; i < 4; i++) {
                    int onk1 = (i == 0 || i == 3);
                    v[i][k1] = c[k1] + s1 * (onk1 ? h : a);
                    v[i][k2] = c[k2] + s2 * (onk1 ? a : h);
                    v[i][k] = c[k] + zz[i];
                }
                add_poly(m, v, 4, c, color, flags_of(1, k * 4 + idx++), face++);
            }
    }
    /* corners: kind 2 */
    for (i = 0; i < 8; i++) {
        int sx = (i & 1) ? 1 : -1, sy = (i & 2) ? 1 : -1, sz = (i & 4) ? 1 : -1;
        v3(v[0], c[0] + sx * h, c[1] + sy * a, c[2] + sz * a);
        v3(v[1], c[0] + sx * a, c[1] + sy * h, c[2] + sz * a);
        v3(v[2], c[0] + sx * a, c[1] + sy * a, c[2] + sz * h);
        add_poly(m, v, 3, c, color, flags_of(2, i), face++);
    }
    return face;
}

/* Unit circle with 4 * 2^levels points, counter-clockwise from +X, using only sqrt. */
static int circle(double (*pts)[2], int levels) {
    int n = 4, l, i;
    static const double start[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
    memcpy(pts, start, sizeof start);
    for (l = 0; l < levels; l++) {
        double tmp[256][2];
        for (i = 0; i < n; i++) {
            double x = pts[i][0] + pts[(i + 1) % n][0], y = pts[i][1] + pts[(i + 1) % n][1], len = sqrt(x * x + y * y);
            tmp[2 * i][0] = pts[i][0];
            tmp[2 * i][1] = pts[i][1];
            tmp[2 * i + 1][0] = x / len;
            tmp[2 * i + 1][1] = y / len;
        }
        n *= 2;
        memcpy(pts, tmp, sizeof(double) * 2 * (size_t)n);
    }
    return n;
}

/* Cylinder along Z: smooth side (one face), flat caps (one face each). */
static int add_cylinder(mesh *m, const double *base, double r, double hgt, int levels, uint32_t color, int face0,
                        uint32_t side_flags, uint32_t top_flags) {
    double pts[256][2];
    int n = circle(pts, levels), i;
    double up[3] = {0, 0, 1}, dn[3] = {0, 0, -1}, ct[3], cb[3];
    v3(ct, base[0], base[1], base[2] + hgt);
    v3(cb, base[0], base[1], base[2]);
    for (i = 0; i < n; i++) {
        int j = (i + 1) % n;
        double a0[3], a1[3], b0[3], b1[3], n0[3], n1[3];
        v3(a0, base[0] + r * pts[i][0], base[1] + r * pts[i][1], base[2]);
        v3(a1, base[0] + r * pts[j][0], base[1] + r * pts[j][1], base[2]);
        v3(b0, a0[0], a0[1], base[2] + hgt);
        v3(b1, a1[0], a1[1], base[2] + hgt);
        v3(n0, pts[i][0], pts[i][1], 0);
        v3(n1, pts[j][0], pts[j][1], 0);
        add_tri(m, a0, a1, b1, n0, n1, n1, color, side_flags, face0);
        add_tri(m, a0, b1, b0, n0, n1, n0, color, side_flags, face0);
        add_tri(m, ct, b0, b1, up, up, up, color, top_flags, face0 + 1);
        add_tri(m, cb, a1, a0, dn, dn, dn, color, 0, face0 + 2);
    }
    return face0 + 3;
}

static uint32_t demo_flags(int kind, int idx) {
    if (kind == 0 && idx == 5) return RN_SELECTED; /* +Z (top) */
    if (kind == 0 && idx == 3) return RN_SELECTED; /* +Y (back): seen through the cube in the front view */
    if (kind == 1 && idx == 3) return RN_SELECTED; /* bevel along X between +Y and +Z (back top) */
    if (kind == 1 && idx == 8) return RN_WARNING;  /* vertical bevel between -X and -Y (front left) */
    if (kind == 2 && idx == 1) return RN_ERROR;    /* corner (+x, -y, -z) */
    return 0;
}

static uint32_t plain_flags(int kind, int idx) {
    (void)kind;
    (void)idx;
    return 0;
}

static rn_label3d demo_labels[2];

static void build_demo(mesh *m, rn_scene *sc) {
    double c[3] = {-0.15, -0.05, 0.15}, base[3] = {0.20, 0.10, 0.0};
    double pts[256][2], a[3], b[3];
    int face = 0, n, i;
    memset(m, 0, sizeof *m);
    face = add_bevel_cube(m, c, 0.15, 0.025, 0xB4BECCu, face, demo_flags);
    face = add_cylinder(m, base, 0.075, 0.22, 3, 0x8CC79Au, face, 0, 0);
    /* a fin with inverted winding: its front faces +Y, so the front view sees its back (blue) */
    {
        double q[4][3], inside[3] = {0.40, -0.30, 0.06};
        v3(q[0], 0.33, -0.12, 0.0);
        v3(q[1], 0.47, -0.12, 0.0);
        v3(q[2], 0.47, -0.12, 0.12);
        v3(q[3], 0.33, -0.12, 0.12);
        add_poly(m, q, 4, inside, 0xD8C8A0u, 0, face++);
    }
    /* selected edges: the cylinder's top rim; one vertical cube edge (hidden in the front view) */
    n = circle(pts, 3);
    for (i = 0; i < n; i++) {
        int j = (i + 1) % n;
        v3(a, base[0] + 0.075 * pts[i][0], base[1] + 0.075 * pts[i][1], 0.22);
        v3(b, base[0] + 0.075 * pts[j][0], base[1] + 0.075 * pts[j][1], 0.22);
        add_line(m, a, b, 0, RN_SELECTED);
    }
    v3(a, c[0] - 0.15, c[1] + 0.125, c[2] - 0.125);
    v3(b, c[0] - 0.15, c[1] + 0.125, c[2] + 0.125);
    add_line(m, a, b, 0, RN_SELECTED);
    /* a plain wire line (construction line from the cube to the cylinder) */
    v3(a, c[0] + 0.15, c[1], c[2]);
    v3(b, base[0], base[1], 0.11);
    add_line(m, a, b, 0x2050B0u, 0);
    /* selected points */
    v3(a, c[0] - 0.125, c[1] - 0.125, c[2] + 0.15);
    add_point(m, a, 0, RN_SELECTED);
    v3(a, c[0] + 0.15, c[1] + 0.125, c[2] - 0.125);
    add_point(m, a, 0, RN_SELECTED);
    v3(a, base[0], base[1], 0.22);
    add_point(m, a, 0, RN_SELECTED);
    v3(a, 0, 0, 0);
    add_point(m, a, 0x303030u, 0);

    v3(demo_labels[0].p, c[0] + 0.15, c[1] - 0.15, c[2] - 0.15);
    demo_labels[0].color = 0xB0108Cu;
    demo_labels[0].text = "E12 bad corner";
    v3(demo_labels[1].p, 0.40, -0.12, 0.12);
    demo_labels[1].color = 0x1B3FA0u;
    demo_labels[1].text = "fin";

    memset(sc, 0, sizeof *sc);
    sc->tris = m->tris;
    sc->ntris = m->ntris;
    sc->lines = m->lines;
    sc->nlines = m->nlines;
    sc->points = m->points;
    sc->npoints = m->npoints;
    sc->labels = demo_labels;
    sc->nlabels = 2;
    sc->draw_wire = 1;
}

/* Quad-sphere: each cube face split n x n, projected to the sphere; every quad is its own face. */
static void build_sphere(mesh *m, rn_scene *sc, int n) {
    int f, i, j, face = 0;
    memset(m, 0, sizeof *m);
    for (f = 0; f < 6; f++) {
        int ax = f / 2, s = (f % 2) ? 1 : -1, a1 = (ax + 1) % 3, a2 = (ax + 2) % 3;
        for (i = 0; i < n; i++)
            for (j = 0; j < n; j++) {
                double q[4][3];
                int c;
                static const int di[4] = {0, 1, 1, 0}, dj[4] = {0, 0, 1, 1};
                for (c = 0; c < 4; c++) {
                    q[c][ax] = s;
                    q[c][a1] = -1.0 + 2.0 * (i + di[c]) / n;
                    q[c][a2] = -1.0 + 2.0 * (j + dj[c]) / n;
                    normalize(q[c]);
                }
                if (s < 0) { /* keep counter-clockwise seen from outside */
                    double t[3];
                    memcpy(t, q[1], sizeof t);
                    memcpy(q[1], q[3], sizeof t);
                    memcpy(q[3], t, sizeof t);
                }
                {
                    uint32_t fl = (f == 3 && i > n / 3 && i < n / 2 && j > n / 3 && j < n / 2) ? RN_SELECTED : 0;
                    add_tri(m, q[0], q[1], q[2], q[0], q[1], q[2], 0xC8B898u, fl, face);
                    add_tri(m, q[0], q[2], q[3], q[0], q[2], q[3], 0xC8B898u, fl, face);
                }
                face++;
            }
    }
    memset(sc, 0, sizeof *sc);
    sc->tris = m->tris;
    sc->ntris = m->ntris;
    sc->draw_wire = 1;
}

static void mesh_free(mesh *m) {
    free(m->tris);
    free(m->lines);
    free(m->points);
}

/* ------------------------------------------------------------------ minimal inflate (RFC 1951) */

typedef struct inflater {
    const uint8_t *in;
    size_t inlen, pos;
    uint32_t bitbuf;
    int bitcnt;
    uint8_t *out;
    size_t outlen, outcap;
    int err;
} inflater;

typedef struct huff {
    short count[16];
    short symbol[320];
} huff;

static int getbits(inflater *s, int need) {
    uint64_t val = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->pos >= s->inlen) {
            s->err = 1;
            return 0;
        }
        val |= (uint64_t)s->in[s->pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = (uint32_t)(val >> need);
    s->bitcnt -= need;
    return (int)(val & ((1u << need) - 1u));
}

static void putbyte(inflater *s, uint8_t c) {
    if (s->outlen == s->outcap) {
        s->outcap = s->outcap ? s->outcap * 2 : 65536;
        s->out = (uint8_t *)realloc(s->out, s->outcap);
        if (!s->out) {
            fprintf(stderr, "out of memory\n");
            exit(2);
        }
    }
    s->out[s->outlen++] = c;
}

static int decode_sym(inflater *s, const huff *h) {
    int code = 0, first = 0, index = 0, len;
    for (len = 1; len <= 15; len++) {
        int count;
        code |= getbits(s, 1);
        count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
        if (s->err) return -1;
    }
    s->err = 1;
    return -1;
}

static int construct(huff *h, const short *length, int n) {
    short offs[16];
    int len, sym, left;
    for (len = 0; len < 16; len++) h->count[len] = 0;
    for (sym = 0; sym < n; sym++) h->count[length[sym]]++;
    if (h->count[0] == n) return 0;
    left = 1;
    for (len = 1; len < 16; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return left;
    }
    offs[1] = 0;
    for (len = 1; len < 15; len++) offs[len + 1] = (short)(offs[len] + h->count[len]);
    for (sym = 0; sym < n; sym++)
        if (length[sym]) h->symbol[offs[length[sym]]++] = (short)sym;
    return left;
}

static const short lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const short dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static int codes(inflater *s, const huff *lc, const huff *dc) {
    for (;;) {
        int sym = decode_sym(s, lc);
        if (s->err || sym < 0) return -1;
        if (sym < 256) putbyte(s, (uint8_t)sym);
        else if (sym == 256) return 0;
        else {
            int len, dist, i;
            sym -= 257;
            if (sym >= 29) return -1;
            len = lbase[sym] + getbits(s, lext[sym]);
            sym = decode_sym(s, dc);
            if (s->err || sym < 0 || sym >= 30) return -1;
            dist = dbase[sym] + getbits(s, dext[sym]);
            if ((size_t)dist > s->outlen) return -1;
            for (i = 0; i < len; i++) putbyte(s, s->out[s->outlen - (size_t)dist]);
        }
    }
}

static int inflate_raw(inflater *s) {
    int last;
    do {
        int type;
        last = getbits(s, 1);
        type = getbits(s, 2);
        if (s->err) return -1;
        if (type == 0) {
            unsigned len, nlen;
            s->bitbuf = 0;
            s->bitcnt = 0;
            if (s->pos + 4 > s->inlen) return -1;
            len = s->in[s->pos] | (s->in[s->pos + 1] << 8);
            nlen = s->in[s->pos + 2] | (s->in[s->pos + 3] << 8);
            s->pos += 4;
            if (len != (~nlen & 0xFFFFu) || s->pos + len > s->inlen) return -1;
            while (len--) putbyte(s, s->in[s->pos++]);
        } else if (type == 1) {
            short lengths[320];
            huff lc, dc;
            int i;
            for (i = 0; i < 144; i++) lengths[i] = 8;
            for (; i < 256; i++) lengths[i] = 9;
            for (; i < 280; i++) lengths[i] = 7;
            for (; i < 288; i++) lengths[i] = 8;
            construct(&lc, lengths, 288);
            for (i = 0; i < 30; i++) lengths[i] = 5;
            construct(&dc, lengths, 30);
            if (codes(s, &lc, &dc)) return -1;
        } else if (type == 2) {
            static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            short lengths[320];
            huff lc, dc;
            int nlen = getbits(s, 5) + 257, ndist = getbits(s, 5) + 1, ncode = getbits(s, 4) + 4, i;
            if (nlen > 286 || ndist > 30) return -1;
            for (i = 0; i < 19; i++) lengths[i] = 0;
            for (i = 0; i < ncode; i++) lengths[order[i]] = (short)getbits(s, 3);
            if (construct(&lc, lengths, 19) != 0) return -1;
            i = 0;
            while (i < nlen + ndist) {
                int sym = decode_sym(s, &lc), len = 0, rep;
                if (sym < 0) return -1;
                if (sym < 16) {
                    lengths[i++] = (short)sym;
                    continue;
                }
                if (sym == 16) {
                    if (i == 0) return -1;
                    len = lengths[i - 1];
                    rep = 3 + getbits(s, 2);
                } else if (sym == 17) rep = 3 + getbits(s, 3);
                else rep = 11 + getbits(s, 7);
                if (i + rep > nlen + ndist) return -1;
                while (rep--) lengths[i++] = (short)len;
            }
            if (lengths[256] == 0) return -1;
            if (construct(&lc, lengths, nlen) < 0) return -1;
            if (construct(&dc, lengths + nlen, ndist) < 0) return -1;
            if (codes(s, &lc, &dc)) return -1;
        } else {
            return -1;
        }
    } while (!last);
    return s->err ? -1 : 0;
}

/* ------------------------------------------------------------------ PNG checks */

static uint32_t rd32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static uint32_t crc32_ref(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    size_t i;
    int k;
    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

/* Full structural check plus decode; returns 0 when the PNG decodes to exactly img's pixels. */
static int check_png(const uint8_t *png, size_t n, const rn_image *img) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    size_t pos = 8, idat_n = 0, stride, y, x;
    uint8_t *idat = NULL;
    int seen_ihdr = 0, seen_iend = 0, ok = 1;
    inflater s;
    if (n < 8 || memcmp(png, sig, 8) != 0) return -1;
    while (pos + 12 <= n) {
        uint32_t len = rd32(png + pos);
        const uint8_t *type = png + pos + 4, *data = png + pos + 8;
        if (pos + 12 + len > n) return -2;
        if (crc32_ref(type, 4 + (size_t)len) != rd32(data + len)) return -3;
        if (!seen_ihdr) {
            if (memcmp(type, "IHDR", 4) != 0 || len != 13) return -4;
            if ((int)rd32(data) != img->w || (int)rd32(data + 4) != img->h) return -5;
            if (data[8] != 8 || data[9] != 2 || data[10] != 0 || data[11] != 0 || data[12] != 0) return -6;
            seen_ihdr = 1;
        } else if (memcmp(type, "IDAT", 4) == 0) {
            idat = (uint8_t *)realloc(idat, idat_n + len + 1);
            memcpy(idat + idat_n, data, len);
            idat_n += len;
        } else if (memcmp(type, "IEND", 4) == 0) {
            seen_iend = 1;
            pos += 12 + len;
            break;
        }
        pos += 12 + len;
    }
    if (!seen_iend || pos != n || idat_n < 6) {
        free(idat);
        return -7;
    }
    if ((idat[0] & 0x0F) != 8 || ((idat[0] << 8) | idat[1]) % 31 != 0 || (idat[1] & 0x20)) {
        free(idat);
        return -8;
    }
    memset(&s, 0, sizeof s);
    s.in = idat + 2;
    s.inlen = idat_n - 2 - 4;
    if (inflate_raw(&s) != 0) {
        free(idat);
        free(s.out);
        return -9;
    }
    stride = (size_t)img->w * 3;
    if (s.outlen != (stride + 1) * (size_t)img->h) ok = 0;
    {
        uint32_t a = 1, b = 0;
        size_t i;
        for (i = 0; i < s.outlen; i++) {
            a = (a + s.out[i]) % 65521u;
            b = (b + a) % 65521u;
        }
        if (((b << 16) | a) != rd32(idat + idat_n - 4)) ok = 0;
    }
    if (ok) {
        uint8_t *prev = (uint8_t *)calloc(stride, 1), *cur = (uint8_t *)malloc(stride);
        for (y = 0; y < (size_t)img->h && ok; y++) {
            const uint8_t *row = s.out + y * (stride + 1);
            int ft = row[0];
            for (x = 0; x < stride; x++) {
                int a = x >= 3 ? cur[x - 3] : 0, b = prev[x], c = x >= 3 ? prev[x - 3] : 0, v = row[1 + x];
                switch (ft) {
                case 0: break;
                case 1: v += a; break;
                case 2: v += b; break;
                case 3: v += (a + b) >> 1; break;
                case 4: v += paeth(a, b, c); break;
                default: ok = 0;
                }
                cur[x] = (uint8_t)v;
            }
            if (memcmp(cur, img->rgb + y * stride, stride) != 0) ok = 0;
            memcpy(prev, cur, stride);
        }
        free(prev);
        free(cur);
    }
    free(idat);
    free(s.out);
    return ok ? 0 : -10;
}

/* ------------------------------------------------------------------ orientation and grid checks */

typedef struct centroid {
    double x, y;
    int n;
} centroid;

/* Cube colours chosen so that nothing else in a sheet (gizmo, grid, text) is classified as one. */
enum { YELLOW, CYAN, MAGENTA };

static int classify(const uint8_t *p) {
    int r = p[0], g = p[1], b = p[2];
    if (r > 110 && g > 110 && b * 2 < (r < g ? r : g)) return YELLOW;
    if (g > 110 && b > 110 && r * 2 < (g < b ? g : b)) return CYAN;
    if (r > 110 && b > 110 && g * 2 < (r < b ? r : b)) return MAGENTA;
    return -1;
}

static centroid find(const rn_image *img, int cx, int cy, int cw, int chh, int cls) {
    centroid c = {0, 0, 0};
    int x, y;
    for (y = cy + 2; y < cy + chh - 2; y++)
        for (x = cx + 2; x < cx + cw - 2; x++)
            if (classify(img->rgb + ((size_t)y * (size_t)img->w + (size_t)x) * 3) == cls) {
                c.x += x;
                c.y += y;
                c.n++;
            }
    if (c.n) {
        c.x /= c.n;
        c.y /= c.n;
    }
    return c;
}

static void test_orientation(void) {
    mesh m;
    rn_scene sc;
    rn_view views[6];
    rn_sheet_opts o;
    rn_image img;
    static const double pos[4][3] = {{0.4, 0, 0}, {0, 0.4, 0}, {0, 0, 0.5}, {0, 0, 0}};
    static const uint32_t col[4] = {0xE6D21Eu, 0x1EC8DCu, 0xD228D2u, 0x909090u};
    int i;
    centroid ye, cy, mg;
    memset(&m, 0, sizeof m);
    for (i = 0; i < 4; i++) add_bevel_cube(&m, pos[i], 0.1, 0.01, col[i], i * 100, plain_flags);
    memset(&sc, 0, sizeof sc);
    sc.tris = m.tris;
    sc.ntris = m.ntris;
    sc.draw_wire = 1;
    CHECK(rn_standard_views(views) == 6);
    memset(&o, 0, sizeof o);
    o.cell_w = 320;
    o.cell_h = 280;
    o.cols = 3;
    CHECK(rn_render_sheet(&sc, views, 6, &o, &img) == 0);
    CHECK(img.w == 960 && img.h == 560);
    /* front: x right, z up (cyan at +y is hidden behind the grey cube) */
    ye = find(&img, 0, 0, 320, 280, YELLOW);
    mg = find(&img, 0, 0, 320, 280, MAGENTA);
    CHECK(ye.n > 100 && mg.n > 100 && find(&img, 0, 0, 320, 280, CYAN).n == 0);
    CHECK(ye.x > mg.x + 40 && mg.y < ye.y - 40);
    /* grid: in the empty row at z = 0.25 the darkest grey column is the x = 0 axis line; the
     * magenta cube (x = 0) must be centred on it and the yellow cube (x = 0.4) on a grid line */
    {
        int row = (int)((ye.y + mg.y) * 0.5), x, axis = -1, next = -1, bg;
        const uint8_t *r = img.rgb + (size_t)row * img.w * 3;
        bg = r[3 * 300];
        for (x = 80; x < 316; x++) {
            const uint8_t *p = r + 3 * x;
            if (p[0] == p[1] && p[1] == p[2] && p[0] + 12 < bg && (axis < 0 || p[0] < r[3 * axis])) axis = x;
        }
        for (x = axis + 2; axis > 0 && x < 316; x++) {
            const uint8_t *p = r + 3 * x;
            if (p[0] == p[1] && p[1] == p[2] && p[0] + 12 < bg) {
                next = x;
                break;
            }
        }
        CHECK(axis > 0 && next > axis);
        if (axis > 0 && next > axis) {
            double sp = next - axis, k = (ye.x - axis) / sp;
            CHECK(fabs(mg.x - axis) <= 1.0);
            CHECK(fabs(k - floor(k + 0.5)) * sp <= 1.0);
        }
    }
    /* right (looking -X): y right, z up */
    cy = find(&img, 320, 0, 320, 280, CYAN);
    mg = find(&img, 320, 0, 320, 280, MAGENTA);
    CHECK(cy.n > 100 && mg.n > 100);
    CHECK(cy.x > mg.x + 40 && mg.y < cy.y - 40);
    /* top (looking -Z): x right, y up */
    ye = find(&img, 640, 0, 320, 280, YELLOW);
    cy = find(&img, 640, 0, 320, 280, CYAN);
    CHECK(ye.n > 100 && cy.n > 100);
    CHECK(ye.x > cy.x + 40 && cy.y < ye.y - 40);
    /* front-left-above: +x to the right of +y, +z above both */
    ye = find(&img, 0, 280, 320, 280, YELLOW);
    cy = find(&img, 0, 280, 320, 280, CYAN);
    mg = find(&img, 0, 280, 320, 280, MAGENTA);
    CHECK(ye.n > 100 && cy.n > 100 && mg.n > 100);
    CHECK(ye.x > cy.x && mg.y < ye.y && mg.y < cy.y);
    /* back-right-above: +y to the right of +x */
    ye = find(&img, 320, 280, 320, 280, YELLOW);
    cy = find(&img, 320, 280, 320, 280, CYAN);
    CHECK(ye.n > 100 && cy.n > 100 && cy.x > ye.x);
    CHECK(rn_png_write("build/test_render_axes.png", &img) == 0);
    rn_free(&img);
    mesh_free(&m);
}

/* Degenerate and unusual inputs must render (deterministically) without trouble. */
static void test_edge_cases(void) {
    mesh m;
    rn_scene sc;
    rn_view views[9];
    rn_sheet_opts o;
    rn_image a, b;
    double p[3] = {1, 2, 3};
    int i;
    memset(&o, 0, sizeof o);
    o.cell_w = 240;
    o.cell_h = 200;
    o.cols = 3;
    rn_standard_views(views);

    memset(&sc, 0, sizeof sc); /* empty scene */
    CHECK(rn_render_sheet(&sc, views, 6, &o, &a) == 0 && a.w == 720 && a.h == 400);
    rn_free(&a);

    memset(&m, 0, sizeof m); /* a single point */
    add_point(&m, p, 0x000000u, RN_SELECTED);
    sc.points = m.points;
    sc.npoints = 1;
    CHECK(rn_render_sheet(&sc, views, 6, NULL, &a) == 0 && a.w == 1440);
    rn_free(&a);
    mesh_free(&m);

    /* millimetre scale: a flat 4 x 3 mm plate in the XY plane (edge-on in the front view), a
     * 100 m cube far away, and extra views: framed ortho/perspective (camera inside the cube),
     * and degenerate direction / up vectors */
    memset(&m, 0, sizeof m);
    {
        double q[4][3], up[3] = {0, 0, 1}, c[3] = {0.0021, -0.0005, 0.001}, big[3] = {300, 0, 0};
        v3(q[0], 0, 0, 0.001);
        v3(q[1], 0.004, 0, 0.001);
        v3(q[2], 0.004, 0.003, 0.001);
        v3(q[3], 0, 0.003, 0.001);
        add_poly(&m, q, 4, c, 0xA0B0C0u, RN_SELECTED, 0);
        (void)up;
        memset(&sc, 0, sizeof sc);
        sc.tris = m.tris;
        sc.ntris = m.ntris;
        sc.draw_wire = 1;
        o.title = "millimetre plate";
        CHECK(rn_render_sheet(&sc, views, 6, &o, &a) == 0);
        CHECK(rn_png_write("build/test_render_small.png", &a) == 0);
        rn_free(&a);
        add_bevel_cube(&m, big, 50, 5, 0xC0C0C0u, 1, plain_flags);
    }
    sc.tris = m.tris;
    sc.ntris = m.ntris;
    views[6] = views[0];
    views[6].frame_radius = 0.01;
    v3(views[6].frame_center, 0.002, 0, 0.001);
    views[7] = views[3];
    views[7].frame_radius = 5; /* camera inside the big cube: near-plane clipping, back faces */
    v3(views[7].frame_center, 300, 0, 0);
    views[8] = views[1];
    v3(views[8].dir, 0, 0, 0);
    v3(views[8].up, 0, 0, 0);
    views[8].label = NULL;
    o.title = NULL;
    o.footer = "a long footer line that is going to be wrapped because it does not fit into the width of the sheet at all";
    CHECK(rn_render_sheet(&sc, views, 9, &o, &a) == 0);
    CHECK(rn_render_sheet(&sc, views, 9, &o, &b) == 0);
    CHECK(a.w == b.w && a.h == b.h && memcmp(a.rgb, b.rgb, (size_t)a.w * a.h * 3) == 0);
    CHECK(rn_png_write("build/test_render_edge.png", &a) == 0);
    for (i = 0; i < 9; i++) CHECK(views[i].label == NULL || strlen(views[i].label) > 0);
    rn_free(&a);
    rn_free(&b);
    mesh_free(&m);
}


/* ------------------------------------------------------------------ textures */

/* 64 x 64 RGBA: quadrants red (top-left), green (top-right), blue (bottom-left), yellow
 * (bottom-right); with `hole`, the left half is transparent. */
static void quad_texture(rn_rgba *t, int hole) {
    int x, y;
    t->w = t->h = 64;
    t->rgba = (uint8_t *)malloc(64 * 64 * 4);
    for (y = 0; y < 64; y++)
        for (x = 0; x < 64; x++) {
            uint8_t *p = t->rgba + 4 * (y * 64 + x);
            uint32_t c = y < 32 ? (x < 32 ? 0xE01818u : 0x18C018u) : (x < 32 ? 0x1830E0u : 0xE8D018u);
            p[0] = (uint8_t)(c >> 16);
            p[1] = (uint8_t)(c >> 8);
            p[2] = (uint8_t)c;
            p[3] = (uint8_t)(hole && x < 32 ? 0 : 255);
        }
}

enum { T_RED, T_GREEN, T_BLUE, T_YELLOW, T_OTHER };

static int tclass(const uint8_t *p) {
    int r = p[0], g = p[1], b = p[2];
    if (r > 100 && g < r / 2 && b < r / 2) return T_RED;
    if (g > 90 && r < g / 2 && b < g / 2) return T_GREEN;
    if (b > 100 && r < b / 2 && g < b / 2) return T_BLUE;
    if (r > 100 && g > 90 && b < g / 3) return T_YELLOW;
    return T_OTHER;
}

/* A quad facing -Y at y = y0 (x in [x0, x1], z in [0, 1]), the whole texture on it read upright
 * from the front: (u, v) = (0, 0) at its top-left corner as seen from -Y. */
static void add_tex_quad(mesh *m, double x0, double x1, double y0, uint32_t flags, int tex, int face) {
    double a[3], b[3], c[3], d[3], n[3] = {0, -1, 0};
    static const double uv[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    int k;
    v3(a, x0, y0, 0);
    v3(b, x1, y0, 0);
    v3(c, x1, y0, 1);
    v3(d, x0, y0, 1);
    add_tri(m, a, b, c, n, n, n, 0x808080u, flags | RN_TEXTURED, face);
    add_tri(m, a, c, d, n, n, n, 0x808080u, flags | RN_TEXTURED, face);
    for (k = 0; k < 3; k++) {
        static const int i0[3] = {0, 1, 2}, i1[3] = {0, 2, 3};
        m->tris[m->ntris - 2].uv[k][0] = uv[i0[k]][0];
        m->tris[m->ntris - 2].uv[k][1] = uv[i0[k]][1];
        m->tris[m->ntris - 1].uv[k][0] = uv[i1[k]][0];
        m->tris[m->ntris - 1].uv[k][1] = uv[i1[k]][1];
    }
    m->tris[m->ntris - 2].tex = m->tris[m->ntris - 1].tex = tex;
}

static void test_textures(void) {
    mesh m;
    rn_scene sc;
    rn_view views[6];
    rn_sheet_opts o;
    rn_image a, b;
    rn_rgba tex[2];
    int x, y, cnt[5], i;
    memset(&m, 0, sizeof m);
    quad_texture(&tex[0], 0);
    quad_texture(&tex[1], 1);
    memset(&o, 0, sizeof o);
    o.cell_w = 320;
    o.cell_h = 280;
    o.cols = 2;
    rn_standard_views(views);
    views[1] = views[0];
    views[1].proj = RN_PERSPECTIVE;
    v3(views[1].dir, 1.6, 1.0, -0.15); /* from the front-left: the right end is farther away */
    views[1].grid = 0;

    /* 1. orientation in the front view: top-left of the face red, top-right green... */
    add_tex_quad(&m, -0.5, 0.5, 0, 0, 0, 0);
    memset(&sc, 0, sizeof sc);
    sc.tris = m.tris;
    sc.ntris = m.ntris;
    sc.textures = tex;
    sc.ntextures = 2;
    sc.draw_wire = 1;
    CHECK(rn_render_sheet(&sc, views, 1, &o, &a) == 0);
    {
        centroid q[4];
        for (i = 0; i < 4; i++) {
            q[i].x = q[i].y = 0;
            q[i].n = 0;
        }
        for (y = 0; y < a.h; y++)
            for (x = 0; x < 320; x++) {
                int c = tclass(a.rgb + ((size_t)y * a.w + x) * 3);
                if (c == T_OTHER) continue;
                q[c].x += x;
                q[c].y += y;
                q[c].n++;
            }
        for (i = 0; i < 4; i++) {
            CHECK(q[i].n > 1000);
            if (q[i].n) {
                q[i].x /= q[i].n;
                q[i].y /= q[i].n;
            }
        }
        CHECK(q[T_RED].x < q[T_GREEN].x - 40 && q[T_RED].y < q[T_BLUE].y - 40); /* not mirrored, not upside down */
        CHECK(q[T_BLUE].x < q[T_YELLOW].x - 40 && q[T_GREEN].y < q[T_YELLOW].y - 40);
    }
    rn_free(&a);

    /* 2. perspective: a long quad seen from the front-left; the red/green boundary (u = 0.5,
     * the 3D middle) is past the middle of the quad's screen extent, where affine interpolation
     * would put it */
    m.ntris = 0;
    add_tex_quad(&m, 0, 4, 0, 0, 0, 0);
    sc.tris = m.tris;
    sc.ntris = m.ntris;
    CHECK(rn_render_sheet(&sc, views + 1, 1, &o, &a) == 0);
    {
        int best_row = -1, best = 0, left = -1, right = -1, bound = -1;
        for (y = 0; y < a.h; y++) {
            int n = 0;
            for (x = 0; x < 320; x++) {
                int c = tclass(a.rgb + ((size_t)y * a.w + x) * 3);
                n += c == T_RED || c == T_GREEN;
            }
            if (n > best) {
                best = n;
                best_row = y;
            }
        }
        { /* the middle row of the red quarter: inside the top half along the whole quad */
            double sy = 0;
            int nr = 0;
            for (y = 0; y < a.h; y++)
                for (x = 0; x < 320; x++)
                    if (tclass(a.rgb + ((size_t)y * a.w + x) * 3) == T_RED) {
                        sy += y;
                        nr++;
                    }
            best_row = nr ? (int)(sy / nr) : -1;
        }
        for (x = 0; x < 320 && best_row >= 0; x++) {
            int c = tclass(a.rgb + ((size_t)best_row * a.w + x) * 3);
            if (c == T_RED || c == T_GREEN) {
                if (left < 0) left = x;
                right = x;
            }
            if (c == T_GREEN && bound < 0) bound = x;
        }
        if (!(left >= 0 && bound > left && right > bound && bound - left > (right - bound) + 10))
            fprintf(stderr, "perspective texture: row %d, quad %d..%d, red/green boundary %d\n", best_row, left, right, bound);
        CHECK(left >= 0 && bound > left && right > bound);
        CHECK(bound - left > (right - bound) + 10);
    }
    CHECK(rn_png_write("build/test_render_tex_persp.png", &a) == 0);
    rn_free(&a);

    /* 3. cutout: the left half of a quad is a hole and shows the gray quad behind it; selected
     * textured faces read in the selection colour (red-orange) */
    m.ntris = 0;
    add_tex_quad(&m, -0.5, 0.5, 0, RN_CUTOUT, 1, 0);
    {
        double p0[3], p1[3], p2[3], p3[3], n[3] = {0, -1, 0};
        v3(p0, -0.6, 0.3, -0.1);
        v3(p1, 0.6, 0.3, -0.1);
        v3(p2, 0.6, 0.3, 1.1);
        v3(p3, -0.6, 0.3, 1.1);
        add_tri(&m, p0, p1, p2, n, n, n, 0x707070u, 0, 1);
        add_tri(&m, p0, p2, p3, n, n, n, 0x707070u, 0, 1);
    }
    add_tex_quad(&m, 0.7, 1.2, 0, RN_SELECTED, 0, 2);
    sc.tris = m.tris;
    sc.ntris = m.ntris;
    CHECK(rn_render_sheet(&sc, views, 2, &o, &a) == 0);
    CHECK(rn_render_sheet(&sc, views, 2, &o, &b) == 0);
    CHECK(a.w == b.w && a.h == b.h && memcmp(a.rgb, b.rgb, (size_t)a.w * a.h * 3) == 0);
    for (i = 0; i < 5; i++) cnt[i] = 0;
    {
        int gray = 0, sel = 0;
        for (y = 0; y < a.h; y++)
            for (x = 0; x < 320; x++) {
                const uint8_t *p = a.rgb + ((size_t)y * a.w + x) * 3;
                if (p[0] > 120 && p[1] * 4 > p[0] && p[1] * 2 < p[0] + 20 && p[2] * 3 < p[0]) sel++; /* selection orange */
                else cnt[tclass(p)]++;
                if (p[0] == p[1] && p[1] == p[2] && p[0] > 60 && p[0] < 140) gray++;
            }
        if (!(cnt[T_RED] < 200 && cnt[T_BLUE] < 200)) fprintf(stderr, "cutout: %d red, %d blue pixels\n", cnt[T_RED], cnt[T_BLUE]);
        CHECK(cnt[T_RED] < 200 && cnt[T_BLUE] < 200); /* the transparent half: no red, no blue */
        CHECK(cnt[T_GREEN] > 1000 && cnt[T_YELLOW] > 1000);
        CHECK(gray > 1000);  /* the quad behind shows through the hole */
        CHECK(sel > 1000);   /* the selected textured quad */
    }
    {
        uint32_t h = crc32_ref(a.rgb, (size_t)a.w * a.h * 3);
        printf("textured sheet crc32 %08x (must be the same on every CPU)\n", (unsigned)h);
    }
    CHECK(rn_png_write("build/test_render_tex.png", &a) == 0);
    rn_free(&a);
    rn_free(&b);

    /* 4. PNG decoder: RGBA round trip through the encoder */
    {
        uint8_t *png = NULL;
        size_t n = 0;
        rn_rgba d;
        char err[128];
        CHECK(rn_png_encode_rgba(&tex[1], &png, &n) == 0);
        CHECK(rn_png_decode(png, n, &d, err, sizeof err) == 0);
        CHECK(d.w == 64 && d.h == 64 && d.rgba && memcmp(d.rgba, tex[1].rgba, 64 * 64 * 4) == 0);
        rn_rgba_free(&d);
        png[20] ^= 1; /* corrupt IHDR: CRC error, reported, no crash */
        CHECK(rn_png_decode(png, n, &d, err, sizeof err) != 0 && d.rgba == NULL && strstr(err, "CRC") != NULL);
        free(png);
    }
    /* 5. a hand-made 3 x 2 palette PNG (stored deflate block), palette index 0 yellow, no tRNS */
    {
        static const uint8_t raw[] = {0, 0, 1, 2, 0, 2, 1, 0}; /* two rows: filter byte + 3 indices */
        static const uint8_t plte[9] = {255, 255, 0, 200, 0, 0, 0, 200, 0};
        uint8_t png[256], ihdr[13] = {0, 0, 0, 3, 0, 0, 0, 2, 8, 3, 0, 0, 0}, z[64];
        size_t n = 0, zn = 0, k;
        uint32_t s1 = 1, s2 = 0, c;
        rn_rgba d;
        char err[128];
        static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
#define PUT32(buf, off, v)                                                                                             \
    do {                                                                                                               \
        (buf)[(off)] = (uint8_t)((v) >> 24);                                                                           \
        (buf)[(off) + 1] = (uint8_t)((v) >> 16);                                                                       \
        (buf)[(off) + 2] = (uint8_t)((v) >> 8);                                                                        \
        (buf)[(off) + 3] = (uint8_t)(v);                                                                               \
    } while (0)
#define CHUNK(type, data, len)                                                                                         \
    do {                                                                                                               \
        PUT32(png, n, (uint32_t)(len));                                                                                \
        memcpy(png + n + 4, type, 4);                                                                                  \
        memcpy(png + n + 8, data, len);                                                                                \
        c = crc32_ref(png + n + 4, (len) + 4);                                                                         \
        PUT32(png, n + 8 + (len), c);                                                                                  \
        n += 12 + (len);                                                                                               \
    } while (0)
        z[zn++] = 0x78;
        z[zn++] = 0x01;
        z[zn++] = 1; /* last stored block */
        z[zn++] = sizeof raw;
        z[zn++] = 0;
        z[zn++] = (uint8_t)~sizeof raw;
        z[zn++] = 0xFF;
        for (k = 0; k < sizeof raw; k++) {
            z[zn++] = raw[k];
            s1 = (s1 + raw[k]) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
        PUT32(z, zn, (s2 << 16) | s1);
        zn += 4;
        memcpy(png, sig, 8);
        n = 8;
        CHUNK("IHDR", ihdr, 13);
        CHUNK("PLTE", plte, 9);
        CHUNK("IDAT", z, zn);
        CHUNK("IEND", "", 0);
        CHECK(rn_png_decode(png, n, &d, err, sizeof err) == 0 && d.w == 3 && d.h == 2);
        if (d.rgba) {
            CHECK(d.rgba[0] == 255 && d.rgba[1] == 255 && d.rgba[2] == 0 && d.rgba[3] == 255); /* (0,0): index 0, opaque */
            CHECK(d.rgba[4] == 200 && d.rgba[5] == 0 && d.rgba[7] == 255);                     /* (1,0): index 1 */
            CHECK(d.rgba[4 * 3 + 1] == 200 && d.rgba[4 * 5 + 2] == 0);                         /* (0,1): 2, (2,1): 0 */
        }
        rn_rgba_free(&d);
        CHECK(rn_png_decode_ex(png, n, RN_PNG_KEY_INDEX0, &d, err, sizeof err) == 0);
        if (d.rgba) CHECK(d.rgba[3] == 0 && d.rgba[7] == 255 && d.rgba[4 * 5 + 3] == 0); /* index 0 keyed out */
        rn_rgba_free(&d);
        ihdr[12] = 1; /* interlaced: rejected with a reason */
        n = 8;
        CHUNK("IHDR", ihdr, 13);
        CHECK(rn_png_decode(png, n, &d, err, sizeof err) != 0 && strstr(err, "interlaced") != NULL);
#undef CHUNK
#undef PUT32
    }
    rn_rgba_free(&tex[0]);
    rn_rgba_free(&tex[1]);
    mesh_free(&m);
}

/* ------------------------------------------------------------------ main */

static double now_ms(void) { return (double)clock() * 1000.0 / CLOCKS_PER_SEC; }

int main(void) {
    mesh m;
    rn_scene sc;
    rn_view views[6];
    rn_sheet_opts o;
    rn_image img, img2;
    uint8_t *png = NULL, *png2 = NULL;
    size_t npng = 0, npng2 = 0;
    double t0, t1;
    int rc;

    MKDIR("build");

    /* basic API behaviour */
    CHECK(rn_standard_views(views) == 6);
    CHECK(views[0].proj == RN_ORTHO && views[0].grid && views[0].dir[1] > 0);
    CHECK(views[3].proj == RN_PERSPECTIVE && !views[3].grid);
    CHECK(rn_render_sheet(NULL, views, 6, NULL, &img) != 0 && img.rgb == NULL);

    build_demo(&m, &sc);
    memset(&o, 0, sizeof o);
    o.cell_w = 480;
    o.cell_h = 400;
    o.cols = 3;
    o.title = "demo.plob  step 7/12: select faces  (test_render)";
    o.footer = "selected: 3 faces, 33 edges, 3 points   x-ray hatching = selected but hidden\n"
               "errors: 1 (E12 bad corner, magenta)   warnings: 1 (orange)   blue = back face";

    t0 = now_ms();
    rc = rn_render_sheet(&sc, views, 6, &o, &img);
    t1 = now_ms();
    CHECK(rc == 0);
    if (rc != 0) return 1;
    CHECK(img.w == 1440 && img.h > 800);
    printf("demo sheet %dx%d, %d tris: render %.1f ms\n", img.w, img.h, sc.ntris, t1 - t0);

    /* rn_text draws something */
    {
        rn_image t;
        size_t i, dark = 0;
        t.w = 64;
        t.h = 24;
        t.rgb = (uint8_t *)calloc((size_t)t.w * t.h * 3, 1);
        memset(t.rgb, 255, (size_t)t.w * t.h * 3);
        rn_text(&t, 1, 1, "0.15", 0x000000u, 2);
        for (i = 0; i < (size_t)t.w * t.h * 3; i += 3)
            if (t.rgb[i] == 0) dark++;
        CHECK(dark > 20 && dark < 400);
        free(t.rgb);
    }

    t0 = now_ms();
    CHECK(rn_png_encode(&img, &png, &npng) == 0);
    t1 = now_ms();
    printf("png encode: %.1f ms, %zu bytes (raw %zu)\n", t1 - t0, npng, (size_t)img.w * img.h * 3);
    CHECK(check_png(png, npng, &img) == 0);
    CHECK(rn_png_write("build/test_render.png", &img) == 0);

    /* determinism: a second render and encode give identical bytes */
    CHECK(rn_render_sheet(&sc, views, 6, &o, &img2) == 0);
    CHECK(img2.w == img.w && img2.h == img.h && memcmp(img.rgb, img2.rgb, (size_t)img.w * img.h * 3) == 0);
    CHECK(rn_png_encode(&img2, &png2, &npng2) == 0);
    CHECK(npng2 == npng && memcmp(png, png2, npng) == 0);
    {
        uint32_t h = crc32_ref(png, npng);
        printf("png crc32 %08x\n", (unsigned)h);
    }
    free(png);
    free(png2);
    rn_free(&img);
    rn_free(&img2);
    mesh_free(&m);

    test_orientation();
    test_edge_cases();
    test_textures();

    /* performance: ~20k triangles, every quad its own face (dense wire) */
    build_sphere(&m, &sc, 41);
    t0 = now_ms();
    rc = rn_render_sheet(&sc, views, 6, &o, &img);
    t1 = now_ms();
    CHECK(rc == 0);
    printf("perf sheet: %d tris, 6 views at %dx%d (3x3 supersampling): %.1f ms\n", sc.ntris, o.cell_w, o.cell_h,
           t1 - t0);
    if (rc == 0) {
        t0 = now_ms();
        CHECK(rn_png_encode(&img, &png, &npng) == 0);
        t1 = now_ms();
        printf("perf png encode: %.1f ms, %zu bytes\n", t1 - t0, npng);
        CHECK(check_png(png, npng, &img) == 0);
        rn_png_write("build/test_render_perf.png", &img);
        free(png);
        rn_free(&img);
    }
    mesh_free(&m);

    if (failures) {
        fprintf(stderr, "test_render: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_render: ok\n");
    return 0;
}
