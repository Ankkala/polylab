/* render: deterministic software renderer for the agent tools (see render.h).
 *
 * Pipeline per view: project in double, snap to 8-bit fixed-point sub-samples, rasterize with
 * integer edge functions (top-left fill rule) into a 3x3 supersampled buffer, box-downsample into
 * the sheet, then draw text at final resolution. Depth, colour and coverage are integer after the
 * snap; the double-precision parts use only + - * / sqrt floor in a fixed order with contraction
 * disabled, so the same scene gives the same bytes on every IEEE 754 platform. Textures are
 * sampled perspective-correctly (u/z, v/z and 1/z interpolated, divided per sample, all in
 * double) from integer mipmaps with integer bilinear weights.
 */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("fp-contract=off") /* GCC ignores the standard pragma */
#else
#pragma STDC FP_CONTRACT OFF
#endif
#if defined(__FAST_MATH__)
#error "the renderer must not be compiled with -ffast-math: images would differ between platforms"
#endif
#if defined(_MSC_VER)
#pragma fp_contract(off)
#endif

#include "render.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

extern const uint8_t rn_font_glyphs[95][10];

/* ------------------------------------------------------------------ constants */

#define SS 3                      /* supersampling factor per axis */
#define SUB 256                   /* fixed-point resolution of a sample (8 sub-sample bits) */
#define DBASE 268435456.0         /* depth values: scene maps into [DBASE, DBASE + DRANGE], larger = nearer */
#define DRANGE 1073741824.0
#define DEPTH_BIAS 6000000        /* lines/points beat surfaces within ~0.56% of the depth range */
#define BACK_BIAS 1500000.0       /* back faces lose depth ties to front faces (two-sided cards made of
                                     two faces back to back) */
#define GUARD 268435456.0         /* |coordinate * SUB| beyond this goes through 2D clipping */
#define MAX_CELL 2048            /* per-view pixel cap (the 3x3 sample buffers grow with its square) */
#define PERSP_DIST 3.8            /* perspective camera distance in framing radii */

/* palette (0xRRGGBB) */
#define C_BG 0xE2E2E2u
#define C_GRID 0xCBCBCBu
#define C_AXIS 0x9A9A9Au
#define C_SEP 0x8C8C8Cu
#define C_TEXT 0x1A1A1Au
#define C_WIRE 0x202328u
#define C_SEL 0xF2582Au           /* selected faces */
#define C_XRAY 0xFF3A12u          /* selected faces seen through other geometry */
#define C_SEL_LINE 0xFFA200u      /* selected lines and points */
#define C_OUTLINE 0x141414u
#define C_ERROR 0xE21ECAu
#define C_WARN 0xFF9800u
#define C_BACK 0x3F74F2u          /* back faces */
#define C_LABEL_BG 0xF6F6F6u

/* per-sample flags */
enum { F_GEOM = 1, F_SEL = 2, F_XRAY = 4 };
/* raster modes */
enum { M_SURF, M_LINE, M_TOP, M_XRAY, M_OVER, M_TEX };
#define SHADE_ONE 192             /* M_TEX: shading value that leaves a texel as it is (room for highlights) */

/* ------------------------------------------------------------------ small helpers */

static double dot3(const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static void sub3(const double a[3], const double b[3], double o[3]) {
    o[0] = a[0] - b[0];
    o[1] = a[1] - b[1];
    o[2] = a[2] - b[2];
}

static void cross3(const double a[3], const double b[3], double o[3]) {
    double x = a[1] * b[2] - a[2] * b[1];
    double y = a[2] * b[0] - a[0] * b[2];
    double z = a[0] * b[1] - a[1] * b[0];
    o[0] = x;
    o[1] = y;
    o[2] = z;
}

static int norm3(double v[3]) {
    double l = sqrt(dot3(v, v));
    if (!(l > 1e-300) || !(l < 1e300)) return 0;
    v[0] /= l;
    v[1] /= l;
    v[2] /= l;
    return 1;
}

static int finite1(double v) { return v - v == 0.0; }
static int finite3(const double v[3]) { return finite1(v[0]) && finite1(v[1]) && finite1(v[2]); }

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

static void unpack(uint32_t c, double o[3]) {
    o[0] = (double)((c >> 16) & 255);
    o[1] = (double)((c >> 8) & 255);
    o[2] = (double)(c & 255);
}

static void mix3(const double a[3], const double b[3], double t, double o[3]) {
    o[0] = a[0] + (b[0] - a[0]) * t;
    o[1] = a[1] + (b[1] - a[1]) * t;
    o[2] = a[2] + (b[2] - a[2]) * t;
}

static uint32_t blend(uint32_t dst, uint32_t src, int a) { /* a in 0..256 */
    uint32_t ia = (uint32_t)(256 - a), ua = (uint32_t)a;
    uint32_t r = (((dst >> 16) & 255) * ia + ((src >> 16) & 255) * ua + 128) >> 8;
    uint32_t g = (((dst >> 8) & 255) * ia + ((src >> 8) & 255) * ua + 128) >> 8;
    uint32_t b = ((dst & 255) * ia + (src & 255) * ua + 128) >> 8;
    return (r << 16) | (g << 8) | b;
}

/* ------------------------------------------------------------------ final-resolution drawing */

typedef struct irect {
    int x0, y0, x1, y1; /* x1, y1 exclusive */
} irect;

static void img_fill(rn_image *img, const irect *clip, int x0, int y0, int x1, int y1, uint32_t color, int alpha) {
    int x, y;
    if (clip) {
        x0 = imax(x0, clip->x0);
        y0 = imax(y0, clip->y0);
        x1 = imin(x1, clip->x1);
        y1 = imin(y1, clip->y1);
    }
    x0 = imax(x0, 0);
    y0 = imax(y0, 0);
    x1 = imin(x1, img->w);
    y1 = imin(y1, img->h);
    for (y = y0; y < y1; y++) {
        uint8_t *p = img->rgb + ((size_t)y * (size_t)img->w + (size_t)x0) * 3;
        for (x = x0; x < x1; x++, p += 3) {
            if (alpha >= 256) {
                p[0] = (uint8_t)(color >> 16);
                p[1] = (uint8_t)(color >> 8);
                p[2] = (uint8_t)color;
            } else {
                uint32_t d = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
                d = blend(d, color, alpha);
                p[0] = (uint8_t)(d >> 16);
                p[1] = (uint8_t)(d >> 8);
                p[2] = (uint8_t)d;
            }
        }
    }
}

static void img_text(rn_image *img, const irect *clip, int x, int y, const char *s, uint32_t color, int scale) {
    int cx = x, cy = y;
    if (!s) return;
    if (scale < 1) scale = 1;
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        const uint8_t *g;
        int row, col;
        if (ch == '\n') {
            cx = x;
            cy += 10 * scale;
            continue;
        }
        if (ch < 32 || ch > 126) ch = '?';
        g = rn_font_glyphs[ch - 32];
        for (row = 0; row < 10; row++) {
            if (!g[row]) continue;
            for (col = 0; col < 5; col++)
                if (g[row] & (16 >> col))
                    img_fill(img, clip, cx + col * scale, cy + row * scale, cx + (col + 1) * scale, cy + (row + 1) * scale,
                             color, 256);
        }
        cx += 6 * scale;
    }
}

static int text_width(const char *s, int scale) { /* widest line, without the trailing gap */
    int w = 0, n = 0;
    if (!s) return 0;
    for (;; s++) {
        if (*s == '\n' || *s == 0) {
            if (n * 6 * scale - scale > w) w = n * 6 * scale - scale;
            n = 0;
            if (!*s) break;
        } else {
            n++;
        }
    }
    return w;
}

static int text_lines(const char *s) {
    int n = 1;
    if (!s || !*s) return 0;
    for (; *s; s++)
        if (*s == '\n') n++;
    return n;
}

/* Text on a translucent box (keeps labels readable over grid lines and geometry). */
static void img_text_box(rn_image *img, const irect *clip, int x, int y, const char *s, uint32_t fg, uint32_t bg, int alpha,
                         int scale) {
    int w = text_width(s, scale), h = text_lines(s) * 10 * scale, pad = scale + 1;
    img_fill(img, clip, x - pad, y + scale - pad, x + w + pad, y + h - scale + pad, bg, alpha);
    img_text(img, clip, x, y, s, fg, scale);
}

void rn_text(rn_image *img, int x, int y, const char *text, uint32_t color, int scale) {
    if (!img || !img->rgb) return;
    img_text(img, NULL, x, y, text, color, scale);
}

/* ------------------------------------------------------------------ supersampled raster buffer */

typedef struct rbuf {
    int W, H; /* in samples */
    uint32_t *col;
    int32_t *dep;
    uint8_t *flg;
} rbuf;

typedef struct rvert {
    double x, y; /* sample units (sample i covers [i, i+1)) */
    double d;    /* depth value, larger = nearer */
    double c[3]; /* colour 0..255 */
    double q, s, t; /* texture: q = 1/z (1 in ortho views), s = u * q, t = v * q: affine on screen */
} rvert;

/* A texture with its mipmaps (level 0 is the scene's image, not owned). */
#define MAX_LEVELS 16
typedef struct tmip {
    int nlev;
    int w[MAX_LEVELS], h[MAX_LEVELS];
    const uint8_t *px[MAX_LEVELS];
} tmip;

typedef struct rmode {
    int mode;
    uint8_t flag; /* M_SURF, M_TEX: flags stored with the sample */
    int alpha;    /* M_TOP: blend weight (0..256) where the element is hidden */
    const tmip *tex;  /* M_TEX: texture; the colour planes carry the shading (SHADE_ONE = 1) */
    uint32_t tint;    /* M_TEX: blended over the shaded texel with weight tint_a (0..256) */
    int tint_a;
    int duo;          /* M_TEX: texel brightness in the tint colour (selected faces) */
    int cut;          /* M_TEX: 1 alpha test, texels with alpha below 128 are holes; 2 dark texels are (additive) */
} rmode;

static int64_t floordiv(int64_t a, int64_t b) { /* b > 0 */
    int64_t q = a / b;
    if ((a % b) != 0 && a < 0) q--;
    return q;
}

static int64_t fix16(double v, double lim) {
    if (v > lim) v = lim;
    if (v < -lim) v = -lim;
    return (int64_t)floor(v * 65536.0 + 0.5);
}

static uint32_t c8(int64_t v) {
    if (v <= 0) return 0;
    if (v >= ((int64_t)255 << 16)) return 255;
    return (uint32_t)(v >> 16);
}

static int32_t d32(int64_t v) {
    if (v <= 0) return 0;
    if (v >= ((int64_t)0x7FFFFFFF << 16)) return 0x7FFFFFFF;
    return (int32_t)(v >> 16);
}

static uint32_t pack_rgb(const double c[3]) {
    uint32_t r = c8(fix16(c[0], 1e6)), g = c8(fix16(c[1], 1e6)), b = c8(fix16(c[2], 1e6));
    return (r << 16) | (g << 8) | b;
}

static void raster_tri(rbuf *b, const rvert *a0, const rvert *a1, const rvert *a2, const rmode *m);

/* ------------------------------------------------------------------ textures */

/* Texel at (u, v) of a level: wrapped (the texture repeats), nearest or bilinear with 8-bit
 * integer weights. Returns 0xAARRGGBB. With `cut` (alpha-tested triangles) the colour is
 * interpolated weighted by alpha, so transparent texels don't bleed their colour into the edge. */
static uint32_t tex_fetch(const tmip *t, int lev, int nearest, int cut, double u, double v) {
    int w = t->w[lev], h = t->h[lev], x0, y0, x1, y1, wx, wy, c;
    const uint8_t *px = t->px[lev], *p00, *p10, *p01, *p11;
    uint32_t out = 0;
    double x, y, fx, fy;
    if (!(u > -1e7 && u < 1e7)) u = 0.0; /* also NaN */
    if (!(v > -1e7 && v < 1e7)) v = 0.0;
    u -= floor(u);
    v -= floor(v);
    if (nearest) {
        const uint8_t *p;
        x0 = (int)(u * (double)w);
        y0 = (int)(v * (double)h);
        if (x0 >= w) x0 = w - 1;
        if (y0 >= h) y0 = h - 1;
        p = px + 4 * ((size_t)y0 * (size_t)w + (size_t)x0);
        return ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
    }
    x = u * (double)w - 0.5;
    y = v * (double)h - 0.5;
    fx = floor(x);
    fy = floor(y);
    wx = (int)((x - fx) * 256.0);
    wy = (int)((y - fy) * 256.0);
    x0 = (int)fx;
    y0 = (int)fy;
    if (x0 < 0) x0 += w;
    if (y0 < 0) y0 += h;
    if (x0 >= w) x0 -= w;
    if (y0 >= h) y0 -= h;
    x1 = x0 + 1 < w ? x0 + 1 : 0;
    y1 = y0 + 1 < h ? y0 + 1 : 0;
    p00 = px + 4 * ((size_t)y0 * (size_t)w + (size_t)x0);
    p10 = px + 4 * ((size_t)y0 * (size_t)w + (size_t)x1);
    p01 = px + 4 * ((size_t)y1 * (size_t)w + (size_t)x0);
    p11 = px + 4 * ((size_t)y1 * (size_t)w + (size_t)x1);
    if (cut) {
        uint64_t k00 = (uint64_t)(256 - wx) * (uint64_t)(256 - wy) * p00[3], k10 = (uint64_t)wx * (uint64_t)(256 - wy) * p10[3];
        uint64_t k01 = (uint64_t)(256 - wx) * (uint64_t)wy * p01[3], k11 = (uint64_t)wx * (uint64_t)wy * p11[3], ks = k00 + k10 + k01 + k11;
        uint32_t a = (uint32_t)((ks + 32768u) >> 16);
        if (!ks) return 0;
        for (c = 0; c < 3; c++) {
            uint64_t val = (k00 * p00[c] + k10 * p10[c] + k01 * p01[c] + k11 * p11[c] + ks / 2) / ks;
            out = (out << 8) | (uint32_t)(val > 255 ? 255 : val);
        }
        return ((a > 255 ? 255u : a) << 24) | out;
    }
    for (c = 0; c < 4; c++) {
        int k = (c + 3) & 3; /* alpha first */
        uint32_t top = (uint32_t)p00[k] * (uint32_t)(256 - wx) + (uint32_t)p10[k] * (uint32_t)wx;
        uint32_t bot = (uint32_t)p01[k] * (uint32_t)(256 - wx) + (uint32_t)p11[k] * (uint32_t)wx;
        uint32_t val = (top * (uint32_t)(256 - wy) + bot * (uint32_t)wy + 32768u) >> 16;
        out = (out << 8) | (val > 255 ? 255 : val);
    }
    return out;
}

/* Mip level and filter for a triangle from its texel density: texels per sample (by area at
 * level 0) above 2 go down a level per factor 4; nearest when one texel spans more than 6 samples
 * (2 pixels), so magnified pixel art stays crisp (the supersampling still smooths texel edges). */
static void tex_level(const tmip *t, const rvert *const *v, double det, int *lev, int *nearest) {
    double u[3], w[3], a, r2;
    int k;
    *lev = 0;
    *nearest = 0;
    for (k = 0; k < 3; k++) {
        double iq = v[k]->q > 1e-300 ? 1.0 / v[k]->q : 0.0;
        u[k] = v[k]->s * iq;
        w[k] = v[k]->t * iq;
    }
    a = (u[1] - u[0]) * (w[2] - w[0]) - (u[2] - u[0]) * (w[1] - w[0]);
    if (a < 0) a = -a;
    r2 = a * (double)t->w[0] * (double)t->h[0] / det;
    if (!(r2 < 1e30)) r2 = 1e30;
    if (r2 < 1.0 / 36.0) {
        *nearest = 1;
        return;
    }
    while (r2 > 2.0 && *lev < t->nlev - 1) {
        r2 *= 0.25;
        (*lev)++;
    }
}

static uint32_t shade8(uint32_t texel, int64_t fixed) { /* texel channel times shading (SHADE_ONE = 1) */
    uint32_t v = (texel * c8(fixed) + SHADE_ONE / 2) / SHADE_ONE;
    return v > 255 ? 255 : v;
}

static int clip_poly(const rvert *in, int n, rvert *out, int axis, double lim, int keep_greater) {
    int i, k = 0;
    for (i = 0; i < n; i++) {
        const rvert *p = &in[i], *q = &in[(i + 1) % n];
        double pv = axis ? p->y : p->x, qv = axis ? q->y : q->x;
        int pin = keep_greater ? pv >= lim : pv <= lim;
        int qin = keep_greater ? qv >= lim : qv <= lim;
        if (pin) out[k++] = *p;
        if (pin != qin) {
            double t = (lim - pv) / (qv - pv);
            rvert r;
            int c;
            r.x = p->x + (q->x - p->x) * t;
            r.y = p->y + (q->y - p->y) * t;
            r.d = p->d + (q->d - p->d) * t;
            for (c = 0; c < 3; c++) r.c[c] = p->c[c] + (q->c[c] - p->c[c]) * t;
            r.q = p->q + (q->q - p->q) * t;
            r.s = p->s + (q->s - p->s) * t;
            r.t = p->t + (q->t - p->t) * t;
            if (axis) r.y = lim;
            else r.x = lim;
            out[k++] = r;
        }
    }
    return k;
}

/* Rare path: a triangle reaching far outside the buffer is clipped to a margin around it in 2D
 * (all attributes are affine in screen space, so this is exact up to rounding). */
static void raster_clipped(rbuf *b, const rvert *a0, const rvert *a1, const rvert *a2, const rmode *m) {
    rvert p[12], q[12];
    int n = 3, i;
    const double M = 64.0;
    p[0] = *a0;
    p[1] = *a1;
    p[2] = *a2;
    for (i = 0; i < 3; i++)
        if (!finite1(p[i].x) || !finite1(p[i].y) || !finite1(p[i].d)) return;
    n = clip_poly(p, n, q, 0, -M, 1);
    n = clip_poly(q, n, p, 0, (double)b->W + M, 0);
    n = clip_poly(p, n, q, 1, -M, 1);
    n = clip_poly(q, n, p, 1, (double)b->H + M, 0);
    for (i = 1; i + 1 < n; i++) raster_tri(b, &p[0], &p[i], &p[i + 1], m);
}

static void raster_tri(rbuf *b, const rvert *a0, const rvert *a1, const rvert *a2, const rmode *m) {
    static const int ea[3] = {1, 2, 0}, eb[3] = {2, 0, 1};
    const rvert *v[3];
    int64_t X[3], Y[3], area, minx, maxx, miny, maxy, ia, ib, ja, jb, E[3], A[3], B[3], px, py, j;
    double x0, y0, e1x, e1y, e2x, e2y, det, gdx, gdy, gcx[3], gcy[3];
    double gqx = 0, gqy = 0, gsx = 0, gsy = 0, gtx = 0, gty = 0;
    uint32_t flat;
    int k, lev = 0, nearest = 0;

    v[0] = a0;
    v[1] = a1;
    v[2] = a2;
    for (k = 0; k < 3; k++) {
        double fx = v[k]->x * SUB, fy = v[k]->y * SUB;
        if (!(fx > -GUARD && fx < GUARD && fy > -GUARD && fy < GUARD)) {
            raster_clipped(b, a0, a1, a2, m);
            return;
        }
        X[k] = (int64_t)floor(fx + 0.5);
        Y[k] = (int64_t)floor(fy + 0.5);
    }
    area = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
    if (area == 0) return;
    flat = pack_rgb(a0->c);
    if (area < 0) {
        const rvert *tv = v[1];
        int64_t t;
        v[1] = v[2];
        v[2] = tv;
        t = X[1];
        X[1] = X[2];
        X[2] = t;
        t = Y[1];
        Y[1] = Y[2];
        Y[2] = t;
        area = -area;
    }
    minx = X[0] < X[1] ? X[0] : X[1];
    if (X[2] < minx) minx = X[2];
    maxx = X[0] > X[1] ? X[0] : X[1];
    if (X[2] > maxx) maxx = X[2];
    miny = Y[0] < Y[1] ? Y[0] : Y[1];
    if (Y[2] < miny) miny = Y[2];
    maxy = Y[0] > Y[1] ? Y[0] : Y[1];
    if (Y[2] > maxy) maxy = Y[2];
    /* sample i has its centre at i*SUB + SUB/2 */
    ia = floordiv(minx - SUB / 2 + SUB - 1, SUB);
    ib = floordiv(maxx - SUB / 2, SUB);
    ja = floordiv(miny - SUB / 2 + SUB - 1, SUB);
    jb = floordiv(maxy - SUB / 2, SUB);
    if (ia < 0) ia = 0;
    if (ja < 0) ja = 0;
    if (ib > b->W - 1) ib = b->W - 1;
    if (jb > b->H - 1) jb = b->H - 1;
    if (ia > ib || ja > jb) return;

    /* Edge k is opposite vertex k. Inside: E >= 0; edges that are neither top nor left get a -1
     * bias so that samples exactly on them belong to the neighbour (top-left rule). */
    px = ia * SUB + SUB / 2;
    py = ja * SUB + SUB / 2;
    for (k = 0; k < 3; k++) {
        int64_t ax = X[ea[k]], ay = Y[ea[k]], dx = X[eb[k]] - ax, dy = Y[eb[k]] - ay;
        E[k] = dx * (py - ay) - dy * (px - ax);
        if (!(dy < 0 || (dy == 0 && dx > 0))) E[k] -= 1;
        A[k] = -dy * SUB;
        B[k] = dx * SUB;
    }

    /* Attribute planes over the snapped vertex positions (sample units). */
    x0 = (double)X[0] / SUB;
    y0 = (double)Y[0] / SUB;
    e1x = (double)(X[1] - X[0]) / SUB;
    e1y = (double)(Y[1] - Y[0]) / SUB;
    e2x = (double)(X[2] - X[0]) / SUB;
    e2y = (double)(Y[2] - Y[0]) / SUB;
    det = (double)area / (double)(SUB * SUB);
    gdx = ((v[1]->d - v[0]->d) * e2y - (v[2]->d - v[0]->d) * e1y) / det;
    gdy = ((v[2]->d - v[0]->d) * e1x - (v[1]->d - v[0]->d) * e2x) / det;
    if (m->mode == M_SURF || m->mode == M_TEX)
        for (k = 0; k < 3; k++) {
            gcx[k] = ((v[1]->c[k] - v[0]->c[k]) * e2y - (v[2]->c[k] - v[0]->c[k]) * e1y) / det;
            gcy[k] = ((v[2]->c[k] - v[0]->c[k]) * e1x - (v[1]->c[k] - v[0]->c[k]) * e2x) / det;
        }
    else
        for (k = 0; k < 3; k++) gcx[k] = gcy[k] = 0.0;
    if (m->mode == M_TEX) {
        gqx = ((v[1]->q - v[0]->q) * e2y - (v[2]->q - v[0]->q) * e1y) / det;
        gqy = ((v[2]->q - v[0]->q) * e1x - (v[1]->q - v[0]->q) * e2x) / det;
        gsx = ((v[1]->s - v[0]->s) * e2y - (v[2]->s - v[0]->s) * e1y) / det;
        gsy = ((v[2]->s - v[0]->s) * e1x - (v[1]->s - v[0]->s) * e2x) / det;
        gtx = ((v[1]->t - v[0]->t) * e2y - (v[2]->t - v[0]->t) * e1y) / det;
        gty = ((v[2]->t - v[0]->t) * e1x - (v[1]->t - v[0]->t) * e2x) / det;
        tex_level(m->tex, v, det, &lev, &nearest);
    }

    for (j = ja; j <= jb; j++) {
        int64_t lo = ia, hi = ib;
        for (k = 0; k < 3 && lo <= hi; k++) {
            int64_t e = E[k], a = A[k];
            if (a > 0) {
                if (e < 0) {
                    int64_t t = ia + (-e + a - 1) / a;
                    if (t > lo) lo = t;
                }
            } else if (a < 0) {
                if (e < 0) hi = lo - 1;
                else {
                    int64_t t = ia + e / (-a);
                    if (t < hi) hi = t;
                }
            } else if (e < 0) {
                hi = lo - 1;
            }
        }
        if (lo <= hi) {
            double sx = (double)lo + 0.5 - x0, sy = (double)j + 0.5 - y0;
            int64_t D = fix16(v[0]->d + gdx * sx + gdy * sy, 4.0e9), DX = fix16(gdx, 2.0e9);
            size_t row = (size_t)j * (size_t)b->W;
            uint32_t *cp = b->col + row;
            int32_t *dp = b->dep + row;
            uint8_t *fp = b->flg + row;
            int x, xl = (int)lo, xr = (int)hi;
            switch (m->mode) {
            case M_SURF: {
                int64_t R = fix16(v[0]->c[0] + gcx[0] * sx + gcy[0] * sy, 1e6), RX = fix16(gcx[0], 1e6);
                int64_t G = fix16(v[0]->c[1] + gcx[1] * sx + gcy[1] * sy, 1e6), GX = fix16(gcx[1], 1e6);
                int64_t Bl = fix16(v[0]->c[2] + gcx[2] * sx + gcy[2] * sy, 1e6), BX = fix16(gcx[2], 1e6);
                uint8_t fl = m->flag;
                for (x = xl; x <= xr; x++) {
                    int32_t dz = d32(D);
                    if (dz > dp[x]) {
                        dp[x] = dz;
                        cp[x] = (c8(R) << 16) | (c8(G) << 8) | c8(Bl);
                        fp[x] = fl;
                    }
                    D += DX;
                    R += RX;
                    G += GX;
                    Bl += BX;
                }
            } break;
            case M_TEX: {
                int64_t R = fix16(v[0]->c[0] + gcx[0] * sx + gcy[0] * sy, 1e6), RX = fix16(gcx[0], 1e6);
                int64_t G = fix16(v[0]->c[1] + gcx[1] * sx + gcy[1] * sy, 1e6), GX = fix16(gcx[1], 1e6);
                int64_t Bl = fix16(v[0]->c[2] + gcx[2] * sx + gcy[2] * sy, 1e6), BX = fix16(gcx[2], 1e6);
                double Q = v[0]->q + gqx * sx + gqy * sy, S = v[0]->s + gsx * sx + gsy * sy, T = v[0]->t + gtx * sx + gty * sy;
                uint8_t fl = m->flag;
                for (x = xl; x <= xr; x++) {
                    int32_t dz = d32(D);
                    if (dz > dp[x]) {
                        double iq = Q > 1e-300 ? 1.0 / Q : 0.0;
                        uint32_t tc = tex_fetch(m->tex, lev, nearest, m->cut, S * iq, T * iq), c;
                        if (m->cut == 1 && (tc >> 24) < 128) goto next_tex_sample;
                        if (m->cut == 2 && ((tc >> 16) & 255) < 40 && ((tc >> 8) & 255) < 40 && (tc & 255) < 40) goto next_tex_sample;
                        tc &= 0xFFFFFFu;
                        if (m->duo) { /* duotone: 0.72 .. 0.97 of the tint by the texel's luma */
                            uint32_t lk = 184 + ((77 * ((tc >> 16) & 255) + 150 * ((tc >> 8) & 255) + 29 * (tc & 255)) >> 10);
                            tc = ((((m->tint >> 16) & 255) * lk >> 8) << 16) | ((((m->tint >> 8) & 255) * lk >> 8) << 8) | ((m->tint & 255) * lk >> 8);
                        }
                        c = (shade8((tc >> 16) & 255, R) << 16) | (shade8((tc >> 8) & 255, G) << 8) | shade8(tc & 255, Bl);
                        if (m->tint_a > 0 && !m->duo) c = blend(c, m->tint, m->tint_a);
                        dp[x] = dz;
                        cp[x] = c;
                        fp[x] = fl;
                    }
                next_tex_sample:
                    D += DX;
                    R += RX;
                    G += GX;
                    Bl += BX;
                    Q += gqx;
                    S += gsx;
                    T += gtx;
                }
            } break;
            case M_LINE:
                for (x = xl; x <= xr; x++) {
                    if ((int64_t)d32(D) + DEPTH_BIAS > (int64_t)dp[x]) cp[x] = flat;
                    D += DX;
                }
                break;
            case M_TOP:
                for (x = xl; x <= xr; x++) {
                    if ((int64_t)d32(D) + DEPTH_BIAS > (int64_t)dp[x]) cp[x] = flat;
                    else cp[x] = blend(cp[x], flat, m->alpha);
                    D += DX;
                }
                break;
            case M_XRAY:
                for (x = xl; x <= xr; x++)
                    if ((fp[x] & (F_GEOM | F_SEL)) == F_GEOM) fp[x] |= F_XRAY;
                break;
            default: /* M_OVER */
                for (x = xl; x <= xr; x++) cp[x] = flat;
                break;
            }
        }
        for (k = 0; k < 3; k++) E[k] += B[k];
    }
}

/* Thick segment as a quad (two triangles sharing a diagonal, so no sample is covered twice),
 * with square caps; a zero-length segment becomes a square. Width in samples. */
static void raster_seg(rbuf *b, const rvert *pa, const rvert *pb, double width, uint32_t color, const rmode *m) {
    double dx = pb->x - pa->x, dy = pb->y - pa->y, L = sqrt(dx * dx + dy * dy), ux = 1.0, uy = 0.0, hw = width * 0.5;
    double nx, ny, ex, ey;
    rvert q[4];
    int i;
    if (L > 1e-9) {
        ux = dx / L;
        uy = dy / L;
    }
    nx = -uy * hw;
    ny = ux * hw;
    ex = ux * hw;
    ey = uy * hw;
    q[0].x = pa->x - ex + nx;
    q[0].y = pa->y - ey + ny;
    q[1].x = pa->x - ex - nx;
    q[1].y = pa->y - ey - ny;
    q[2].x = pb->x + ex - nx;
    q[2].y = pb->y + ey - ny;
    q[3].x = pb->x + ex + nx;
    q[3].y = pb->y + ey + ny;
    q[0].d = q[1].d = pa->d;
    q[2].d = q[3].d = pb->d;
    for (i = 0; i < 4; i++) {
        unpack(color, q[i].c);
        q[i].q = 1.0;
        q[i].s = q[i].t = 0.0;
    }
    raster_tri(b, &q[0], &q[1], &q[2], m);
    raster_tri(b, &q[0], &q[2], &q[3], m);
}

static void fill_samples(rbuf *b, int x0, int y0, int x1, int y1, uint32_t color) {
    int x, y;
    x0 = imax(x0, 0);
    y0 = imax(y0, 0);
    x1 = imin(x1, b->W);
    y1 = imin(y1, b->H);
    for (y = y0; y < y1; y++) {
        uint32_t *p = b->col + (size_t)y * (size_t)b->W;
        for (x = x0; x < x1; x++) p[x] = color;
    }
}

/* ------------------------------------------------------------------ scene preparation */

typedef struct ekey {
    uint64_t k[6]; /* canonical edge: bits of the smaller endpoint, then the larger */
    int32_t face;
    int32_t code; /* tri * 3 + edge */
} ekey;

static uint64_t dbits(double v) {
    uint64_t u;
    v = v + 0.0; /* -0 -> +0 */
    memcpy(&u, &v, sizeof u);
    return u;
}

static int ekey_cmp(const ekey *a, const ekey *b) {
    int i;
    for (i = 0; i < 6; i++)
        if (a->k[i] != b->k[i]) return a->k[i] < b->k[i] ? -1 : 1;
    return 0;
}

/* Stable bottom-up merge sort. */
static void ekey_sort(ekey *a, ekey *tmp, int n) {
    int w, i;
    ekey *src = a, *dst = tmp;
    for (w = 1; w < n; w *= 2) {
        for (i = 0; i < n; i += 2 * w) {
            int l = i, mid = imin(i + w, n), r = mid, end = imin(i + 2 * w, n), o = i;
            while (l < mid && r < end) dst[o++] = ekey_cmp(&src[r], &src[l]) < 0 ? src[r++] : src[l++];
            while (l < mid) dst[o++] = src[l++];
            while (r < end) dst[o++] = src[r++];
        }
        {
            ekey *t = src;
            src = dst;
            dst = t;
        }
    }
    if (src != a) memcpy(a, src, (size_t)n * sizeof *a);
}

typedef struct prep {
    double bmin[3], bmax[3], center[3], radius;
    double *pts; /* all finite scene positions, 3 per point */
    int npts;
    double *tn;    /* unit geometric normal per tri */
    uint8_t *tok;  /* tri is finite and non-degenerate */
    int *bnd;      /* face-boundary edges, as tri*3 + edge */
    int nbnd;
    int *sil;      /* pairs (tri*3 + edge, other tri) of edges inside one face: drawn on silhouettes */
    int nsil;
    uint8_t *facing; /* per view: 1 = front face visible */
    tmip *mips;      /* per scene texture (nlev 0: unusable) */
    int nmips;
} prep;

static void prep_free(prep *P) {
    int i, l;
    for (i = 0; i < P->nmips; i++)
        for (l = 1; l < P->mips[i].nlev; l++) free((void *)P->mips[i].px[l]);
    free(P->mips);
    free(P->pts);
    free(P->tn);
    free(P->tok);
    free(P->bnd);
    free(P->sil);
    free(P->facing);
}

/* Mipmaps by 2x2 box filtering (a level of odd size drops its last row/column), down to 1x1. */
static int build_mips(const rn_rgba *img, tmip *t) {
    memset(t, 0, sizeof *t);
    if (!img->rgba || img->w <= 0 || img->h <= 0 || img->w > 65536 || img->h > 65536) return 0;
    t->w[0] = img->w;
    t->h[0] = img->h;
    t->px[0] = img->rgba;
    t->nlev = 1;
    while (t->nlev < MAX_LEVELS && (t->w[t->nlev - 1] > 1 || t->h[t->nlev - 1] > 1)) {
        int l = t->nlev, pw = t->w[l - 1], ph = t->h[l - 1], w = pw > 1 ? pw / 2 : 1, h = ph > 1 ? ph / 2 : 1, x, y, c;
        int sx = pw > 1 ? 2 : 1, sy = ph > 1 ? 2 : 1;
        const uint8_t *src = t->px[l - 1];
        uint8_t *dst = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
        if (!dst) return -1;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
                { /* colour weighted by alpha (the same as a plain average for opaque texels) */
                    const uint8_t *q0 = src + 4 * ((size_t)(y * sy) * (size_t)pw + (size_t)(x * sx)), *q1 = q0 + 4 * (size_t)(sx - 1);
                    const uint8_t *q2 = q0 + 4 * (size_t)pw * (size_t)(sy - 1), *q3 = q2 + 4 * (size_t)(sx - 1);
                    uint32_t as = (uint32_t)q0[3] + q1[3] + q2[3] + q3[3];
                    uint8_t *o = dst + 4 * ((size_t)y * (size_t)w + (size_t)x);
                    for (c = 0; c < 3; c++)
                        o[c] = as ? (uint8_t)(((uint32_t)q0[c] * q0[3] + (uint32_t)q1[c] * q1[3] + (uint32_t)q2[c] * q2[3] + (uint32_t)q3[c] * q3[3] + as / 2) / as)
                                  : (uint8_t)(((uint32_t)q0[c] + q1[c] + q2[c] + q3[c] + 2) >> 2);
                    o[3] = (uint8_t)((as + 2) >> 2);
                }
        t->w[l] = w;
        t->h[l] = h;
        t->px[l] = dst;
        t->nlev++;
    }
    return 0;
}

static int prep_scene(const rn_scene *sc, prep *P) {
    int i, k, n = 0, cap;
    memset(P, 0, sizeof *P);
    if (sc->ntextures > 0 && sc->textures) {
        P->mips = (tmip *)calloc((size_t)sc->ntextures, sizeof(tmip));
        if (!P->mips) return -1;
        P->nmips = sc->ntextures;
        for (i = 0; i < sc->ntextures; i++)
            if (build_mips(&sc->textures[i], &P->mips[i]) != 0) return -1;
    }
    cap = sc->ntris * 3 + sc->nlines * 2 + sc->npoints + sc->nlabels;
    P->pts = (double *)malloc(sizeof(double) * 3 * (size_t)(cap > 0 ? cap : 1));
    P->tn = (double *)malloc(sizeof(double) * 3 * (size_t)(sc->ntris > 0 ? sc->ntris : 1));
    P->tok = (uint8_t *)calloc((size_t)(sc->ntris > 0 ? sc->ntris : 1), 1);
    P->facing = (uint8_t *)calloc((size_t)(sc->ntris > 0 ? sc->ntris : 1), 1);
    if (!P->pts || !P->tn || !P->tok || !P->facing) return -1;

#define ADDPT(p)                                                                                                       \
    do {                                                                                                               \
        if (finite3(p)) {                                                                                              \
            memcpy(P->pts + 3 * n, (p), 3 * sizeof(double));                                                           \
            n++;                                                                                                       \
        }                                                                                                              \
    } while (0)
    for (i = 0; i < sc->ntris; i++) {
        const rn_tri *t = &sc->tris[i];
        double e1[3], e2[3], *nn = P->tn + 3 * i;
        for (k = 0; k < 3; k++) ADDPT(t->p[k]);
        if (!finite3(t->p[0]) || !finite3(t->p[1]) || !finite3(t->p[2])) continue;
        sub3(t->p[1], t->p[0], e1);
        sub3(t->p[2], t->p[0], e2);
        cross3(e1, e2, nn);
        if (norm3(nn)) P->tok[i] = 1;
    }
    for (i = 0; i < sc->nlines; i++) {
        ADDPT(sc->lines[i].a);
        ADDPT(sc->lines[i].b);
    }
    for (i = 0; i < sc->npoints; i++) ADDPT(sc->points[i].p);
    for (i = 0; i < sc->nlabels; i++) ADDPT(sc->labels[i].p);
#undef ADDPT
    P->npts = n;

    if (n == 0) {
        for (k = 0; k < 3; k++) {
            P->bmin[k] = -0.5;
            P->bmax[k] = 0.5;
        }
    } else {
        for (k = 0; k < 3; k++) P->bmin[k] = P->bmax[k] = P->pts[k];
        for (i = 1; i < n; i++)
            for (k = 0; k < 3; k++) {
                double v = P->pts[3 * i + k];
                if (v < P->bmin[k]) P->bmin[k] = v;
                if (v > P->bmax[k]) P->bmax[k] = v;
            }
    }
    {
        double d[3];
        for (k = 0; k < 3; k++) {
            P->center[k] = (P->bmin[k] + P->bmax[k]) * 0.5;
            d[k] = (P->bmax[k] - P->bmin[k]) * 0.5;
        }
        P->radius = sqrt(dot3(d, d));
        if (!(P->radius > 1e-9)) P->radius = 0.5; /* empty or a single point */
    }

    /* Wire edges: sort all triangle edges by their endpoints; an edge is skipped when every
     * triangle sharing it has the same face index (>= 0). Edges inside a face that are shared by
     * exactly two triangles are kept as silhouette candidates. */
    if (sc->draw_wire && sc->ntris > 0) {
        int ne = 0, g;
        ekey *ek = (ekey *)malloc(sizeof(ekey) * (size_t)sc->ntris * 3);
        ekey *tmp = (ekey *)malloc(sizeof(ekey) * (size_t)sc->ntris * 3);
        P->bnd = (int *)malloc(sizeof(int) * (size_t)sc->ntris * 3);
        P->sil = (int *)malloc(sizeof(int) * (size_t)sc->ntris * 3);
        if (!ek || !tmp || !P->bnd || !P->sil) {
            free(ek);
            free(tmp);
            return -1;
        }
        for (i = 0; i < sc->ntris; i++) {
            if (!P->tok[i]) continue;
            for (k = 0; k < 3; k++) {
                const double *a = sc->tris[i].p[k], *b = sc->tris[i].p[(k + 1) % 3];
                uint64_t ka[3], kb[3];
                int c, swap = 0;
                for (c = 0; c < 3; c++) {
                    ka[c] = dbits(a[c]);
                    kb[c] = dbits(b[c]);
                }
                for (c = 0; c < 3; c++)
                    if (ka[c] != kb[c]) {
                        swap = ka[c] > kb[c];
                        break;
                    }
                for (c = 0; c < 3; c++) {
                    ek[ne].k[c] = swap ? kb[c] : ka[c];
                    ek[ne].k[3 + c] = swap ? ka[c] : kb[c];
                }
                ek[ne].face = sc->tris[i].face;
                ek[ne].code = i * 3 + k;
                ne++;
            }
        }
        ekey_sort(ek, tmp, ne);
        for (g = 0; g < ne;) {
            int h = g + 1, same = ek[g].face >= 0;
            while (h < ne && ekey_cmp(&ek[h], &ek[g]) == 0) {
                if (ek[h].face != ek[g].face) same = 0;
                h++;
            }
            if (h - g == 1 || !same) P->bnd[P->nbnd++] = ek[g].code;
            else if (h - g == 2) {
                P->sil[2 * P->nsil] = ek[g].code;
                P->sil[2 * P->nsil + 1] = ek[g + 1].code / 3;
                P->nsil++;
            }
            g = h;
        }
        free(ek);
        free(tmp);
    }
    return 0;
}

/* ------------------------------------------------------------------ views and layout */

typedef struct gridstep {
    double step; /* grid spacing in metres = m * 10^k */
    int m, k, px; /* px: spacing in pixels (the scale is rounded so this is whole) */
} gridstep;

typedef struct vlay {
    int ortho;
    double f[3], r[3], u[3], eye[3];
    double s;          /* ortho: pixels per metre; perspective: focal length in pixels */
    double ox, oy;     /* cell pixel position of view-plane origin (ortho) / optical axis (persp) */
    double zn, zf, zclip, dscale;
    double cx, cy, hx, hy; /* content centre and half extents (view-plane units or tangents) */
    int ml, mr, mt, mb;    /* margins in pixels */
    int grid;
    int oxi, oyi;          /* ortho: pixel column / row of view-plane coordinate 0 */
    int haxis, hsign, vaxis, vsign; /* world axis read along screen x / y (-1: view-plane coordinate) */
    double fkey;           /* ortho views with equal framing (0 = scene bounds, else frame_radius) share a scale */
    int grouped;
    int two_line;          /* the grid step text goes on a second header line */
    gridstep st;
} vlay;

typedef struct sheet {
    int cw, ch;
    int lscale;  /* cell label text scale */
    int gscale;  /* grid label text scale */
} sheet;

static void basis(const rn_view *v, double f[3], double r[3], double u[3]) {
    double up[3];
    int k;
    for (k = 0; k < 3; k++) {
        f[k] = v->dir[k];
        up[k] = v->up[k];
    }
    if (!finite3(f) || !norm3(f)) {
        f[0] = 0;
        f[1] = 1;
        f[2] = 0;
    }
    if (!finite3(up)) up[0] = up[1] = up[2] = 0;
    cross3(f, up, r);
    /* up missing or (nearly) parallel to the view direction: fall back to world Z, or Y */
    if (!(sqrt(dot3(r, r)) > 1e-9 * sqrt(dot3(up, up))) || !norm3(r)) {
        double alt[3] = {0, 0, 1};
        if (fabs(f[2]) > 0.9) {
            alt[1] = 1;
            alt[2] = 0;
        }
        cross3(f, alt, r);
        norm3(r);
    }
    cross3(r, f, u);
    norm3(u);
}

static void axis_of(const double a[3], int *axis, int *sign) {
    int k;
    *axis = -1;
    *sign = 1;
    for (k = 0; k < 3; k++) {
        int o1 = (k + 1) % 3, o2 = (k + 2) % 3;
        if (fabs(a[k]) > 0.999999999 && fabs(a[o1]) < 1e-9 && fabs(a[o2]) < 1e-9) {
            *axis = k;
            *sign = a[k] > 0 ? 1 : -1;
        }
    }
}

static void to_view(const vlay *L, const double p[3], double o[3]) {
    if (L->ortho) {
        o[0] = dot3(p, L->r);
        o[1] = dot3(p, L->u);
        o[2] = dot3(p, L->f);
    } else {
        double q[3];
        sub3(p, L->eye, q);
        o[0] = dot3(q, L->r);
        o[1] = dot3(q, L->u);
        o[2] = dot3(q, L->f);
    }
}

/* View coordinates -> cell pixels (final resolution) and depth value. Perspective needs z > 0. */
static void view_to_px(const vlay *L, const double v[3], double *x, double *y, double *d) {
    if (L->ortho) {
        *x = L->ox + v[0] * L->s;
        *y = L->oy - v[1] * L->s;
        *d = DBASE + (L->zf - v[2]) * L->dscale;
    } else {
        double iz = 1.0 / v[2];
        *x = L->ox + L->s * (v[0] * iz);
        *y = L->oy - L->s * (v[1] * iz);
        *d = DBASE + (iz - 1.0 / L->zf) * L->dscale;
    }
}

static void view_to_rv(const vlay *L, const double v[3], const double c[3], const double *uv, rvert *o) {
    double x, y;
    view_to_px(L, v, &x, &y, &o->d);
    o->x = x * SS;
    o->y = y * SS;
    o->c[0] = c[0];
    o->c[1] = c[1];
    o->c[2] = c[2];
    o->q = L->ortho ? 1.0 : 1.0 / v[2];
    o->s = uv ? uv[0] * o->q : 0.0;
    o->t = uv ? uv[1] * o->q : 0.0;
}

static double pow10i(int k) {
    double p = 1.0;
    int i, n = k < 0 ? -k : k;
    for (i = 0; i < n; i++) p *= 10.0;
    return k < 0 ? 1.0 / p : p;
}

/* Value n * 10^k as a short decimal string ("0.15", "-2", "300"). */
static void fmt_scaled(long long n, int k, char *out) {
    char dig[48];
    int nd = 0, neg = n < 0, o = 0, i;
    unsigned long long u = neg ? (unsigned long long)(-(n + 1)) + 1u : (unsigned long long)n;
    if (n == 0) {
        strcpy(out, "0");
        return;
    }
    do {
        dig[nd++] = (char)('0' + (int)(u % 10u));
        u /= 10u;
    } while (u && nd < 40);
    if (neg) out[o++] = '-';
    if (k >= 0) {
        for (i = nd - 1; i >= 0; i--) out[o++] = dig[i];
        for (i = 0; i < k && o < 40; i++) out[o++] = '0';
        out[o] = 0;
        return;
    }
    {
        int fr = -k;
        while (nd <= fr && nd < 46) dig[nd++] = '0';
        for (i = nd - 1; i >= fr; i--) out[o++] = dig[i];
        out[o++] = '.';
        for (i = fr - 1; i >= 0; i--) out[o++] = dig[i];
        while (out[o - 1] == '0') o--;
        if (out[o - 1] == '.') o--;
        out[o] = 0;
    }
}

static void grid_label(const gridstep *g, long long idx, int sign, char *buf) { fmt_scaled(idx * sign * g->m, g->k, buf); }

/* Smallest 1/2/5 x 10^k step giving at most 12 grid lines across the cell width. */
static void choose_step(const sheet *S, double s, gridstep *g) {
    static const int ms[3] = {1, 2, 5};
    int k, i;
    g->px = 0;
    for (k = -12; k <= 12; k++)
        for (i = 0; i < 3; i++) {
            double st = (double)ms[i] * pow10i(k);
            if ((double)S->cw / (st * s) <= 12.0) {
                g->step = st;
                g->m = ms[i];
                g->k = k;
                return;
            }
        }
    g->step = 1e12;
    g->m = 1;
    g->k = 12;
}

/* Width of the widest vertical-axis grid label an ortho view will show (for its left margin). */
static int left_label_width(const sheet *S, const vlay *L, const gridstep *g, double s) {
    double half = (double)S->ch * 0.5 / s;
    double lo = (L->cy - half) / g->step, hi = (L->cy + half) / g->step;
    long long a = (long long)floor(lo) - 1, b = (long long)ceil(hi) + 1, i;
    int w = 0;
    char buf[64];
    if (b - a > 200) return 6 * 6 * S->gscale;
    for (i = a; i <= b; i++) {
        int tw;
        grid_label(g, i, L->vsign, buf);
        tw = text_width(buf, S->gscale);
        if (tw > w) w = tw;
    }
    return w;
}

static double fit_scale(const sheet *S, const vlay *L) {
    double aw = (double)(S->cw - L->ml - L->mr), ah = (double)(S->ch - L->mt - L->mb);
    double sx, sy;
    if (aw < 8) aw = 8;
    if (ah < 8) ah = 8;
    sx = aw / (2.0 * L->hx);
    sy = ah / (2.0 * L->hy);
    return sx < sy ? sx : sy;
}

/* "grid 0.05 m" */
static void grid_text(const gridstep *g, char *buf) {
    char num[64];
    fmt_scaled(g->m, g->k, num);
    strcpy(buf, "grid ");
    strcat(buf, num);
    strcat(buf, " m");
}

static void layout_views(sheet *S, const prep *P, const rn_view *views, int nviews, vlay *Ls) {
    int i, j, pass;
    double tiny = P->radius * 0.02; /* smallest half extent an ortho view frames */
    for (i = 0; i < nviews; i++) {
        vlay *L = &Ls[i];
        const rn_view *v = &views[i];
        int use_frame = v->frame_radius > 0 && finite1(v->frame_radius) && finite3(v->frame_center);
        memset(L, 0, sizeof *L);
        L->ortho = v->proj != RN_PERSPECTIVE;
        basis(v, L->f, L->r, L->u);
        L->grid = L->ortho && v->grid;
        axis_of(L->r, &L->haxis, &L->hsign);
        axis_of(L->u, &L->vaxis, &L->vsign);
        L->mt = 10 * S->lscale + 10;
        L->mr = 12;
        L->mb = L->grid ? 10 * S->gscale + 10 : 12;
        L->ml = L->grid ? 4 * 6 * S->gscale + 12 : 12;
        if (L->ortho) {
            double zmin = 0, zmax = 0;
            L->fkey = use_frame ? v->frame_radius : 0.0;
            if (use_frame) {
                L->cx = dot3(v->frame_center, L->r);
                L->cy = dot3(v->frame_center, L->u);
                L->hx = L->hy = v->frame_radius;
            } else if (P->npts > 0) {
                double xa = 0, xb = 0, ya = 0, yb = 0;
                for (j = 0; j < P->npts; j++) {
                    double x = dot3(P->pts + 3 * j, L->r), y = dot3(P->pts + 3 * j, L->u);
                    if (j == 0 || x < xa) xa = x;
                    if (j == 0 || x > xb) xb = x;
                    if (j == 0 || y < ya) ya = y;
                    if (j == 0 || y > yb) yb = y;
                }
                L->cx = (xa + xb) * 0.5;
                L->cy = (ya + yb) * 0.5;
                L->hx = (xb - xa) * 0.5;
                L->hy = (yb - ya) * 0.5;
                if (L->hx < tiny && L->hy < tiny) L->hx = L->hy = tiny; /* a point: frame a small area around it */
            } else {
                L->hx = L->hy = 0.5;
            }
            if (L->hx < 1e-12) L->hx = 1e-12;
            if (L->hy < 1e-12) L->hy = 1e-12;
            for (j = 0; j < P->npts; j++) {
                double z = dot3(P->pts + 3 * j, L->f);
                if (j == 0 || z < zmin) zmin = z;
                if (j == 0 || z > zmax) zmax = z;
            }
            if (P->npts == 0) {
                zmin = -0.5;
                zmax = 0.5;
            }
            {
                double pad = (zmax - zmin) * 0.02 + P->radius * 1e-3 + 1e-12;
                L->zn = zmin - pad;
                L->zf = zmax + pad;
                L->dscale = DRANGE / (L->zf - L->zn);
            }
        } else {
            double tgt[3], rad, dist, zmin = 0, zmax = 0;
            int k, any = 0, anyz = 0;
            if (use_frame) {
                for (k = 0; k < 3; k++) tgt[k] = v->frame_center[k];
                rad = v->frame_radius;
            } else {
                for (k = 0; k < 3; k++) tgt[k] = P->center[k];
                rad = P->radius;
            }
            dist = PERSP_DIST * rad;
            for (k = 0; k < 3; k++) L->eye[k] = tgt[k] - L->f[k] * dist;
            L->zclip = 0.02 * rad;
            if (!use_frame) {
                double xa = 0, xb = 0, ya = 0, yb = 0;
                for (j = 0; j < P->npts; j++) {
                    double q[3], x, y;
                    to_view(L, P->pts + 3 * j, q);
                    if (!anyz || q[2] < zmin) zmin = q[2];
                    if (!anyz || q[2] > zmax) zmax = q[2];
                    anyz = 1;
                    if (q[2] < L->zclip) continue;
                    x = q[0] / q[2];
                    y = q[1] / q[2];
                    if (!any || x < xa) xa = x;
                    if (!any || x > xb) xb = x;
                    if (!any || y < ya) ya = y;
                    if (!any || y > yb) yb = y;
                    any = 1;
                }
                L->cx = (xa + xb) * 0.5;
                L->cy = (ya + yb) * 0.5;
                L->hx = (xb - xa) * 0.5;
                L->hy = (yb - ya) * 0.5;
            }
            if (use_frame || !any) {
                double ta = rad / sqrt(dist * dist - rad * rad);
                L->cx = L->cy = 0;
                L->hx = L->hy = ta;
                if (!anyz) {
                    zmin = dist - rad;
                    zmax = dist + rad;
                }
            }
            if (use_frame) {
                for (j = 0; j < P->npts; j++) {
                    double q[3];
                    to_view(L, P->pts + 3 * j, q);
                    if (j == 0 || q[2] < zmin) zmin = q[2];
                    if (j == 0 || q[2] > zmax) zmax = q[2];
                }
                if (P->npts == 0) {
                    zmin = dist - rad;
                    zmax = dist + rad;
                }
            }
            if (L->hx < 1e-9) L->hx = 1e-9;
            if (L->hy < 1e-9) L->hy = 1e-9;
            L->zn = zmin * 0.98;
            if (L->zn < L->zclip) L->zn = L->zclip;
            L->zf = zmax * 1.02;
            if (!(L->zf > L->zn * 1.0001)) L->zf = L->zn * 1.5 + 1e-12;
            L->dscale = DRANGE / (1.0 / L->zn - 1.0 / L->zf);
            L->s = fit_scale(S, L);
            L->ox = (double)L->ml + (double)(S->cw - L->ml - L->mr) * 0.5 - L->s * L->cx;
            L->oy = (double)L->mt + (double)(S->ch - L->mt - L->mb) * 0.5 + L->s * L->cy;
        }
    }

    /* Ortho views with the same framing share one scale, so their sizes compare directly. Two
     * passes: the left margin depends on the grid labels, which depend on the scale. Then the
     * scale is rounded down so the grid step is a whole number of pixels and the view-plane
     * origin is put on a pixel centre: grid lines land exactly on pixel centres, crisp and at the
     * positions their labels state. */
    for (i = 0; i < nviews; i++) {
        double key = Ls[i].fkey, s = 1e300;
        gridstep g;
        if (!Ls[i].ortho || Ls[i].grouped) continue;
        for (pass = 0; pass < 2; pass++) {
            s = 1e300;
            for (j = i; j < nviews; j++)
                if (Ls[j].ortho && !Ls[j].grouped && Ls[j].fkey == key) {
                    double sj = fit_scale(S, &Ls[j]);
                    if (sj < s) s = sj;
                }
            choose_step(S, s, &g);
            if (pass == 0) {
                char buf[96];
                grid_text(&g, buf);
                for (j = i; j < nviews; j++) {
                    vlay *L = &Ls[j];
                    if (!L->ortho || L->grouped || L->fkey != key) continue;
                    if (L->grid) L->ml = left_label_width(S, L, &g, s) + 12;
                    /* label and grid step on one header line, or two */
                    if (text_width(views[j].label, S->lscale) + 12 + text_width(buf, S->lscale) + 2 * 6 > S->cw) {
                        L->two_line = 1;
                        L->mt += 10 * S->lscale + 4;
                    }
                }
            }
        }
        {
            double px = floor(g.step * s);
            if (px < 1) px = 1;
            g.px = (int)px;
            s = px / g.step;
        }
        for (j = i; j < nviews; j++) {
            vlay *L = &Ls[j];
            double ax, ay;
            if (!L->ortho || L->grouped || L->fkey != key) continue;
            L->grouped = 1;
            L->st = g;
            L->s = s;
            ax = (double)L->ml + (double)(S->cw - L->ml - L->mr) * 0.5 - L->cx * s;
            ay = (double)L->mt + (double)(S->ch - L->mt - L->mb) * 0.5 + L->cy * s;
            L->oxi = (int)floor(ax);
            L->oyi = (int)floor(ay);
            L->ox = (double)L->oxi + 0.5;
            L->oy = (double)L->oyi + 0.5;
        }
    }
}

/* ------------------------------------------------------------------ shading */

typedef struct lights {
    double key[3], fill[3];
} lights;

#define AMBIENT 0.34
#define KEY 0.55
#define FILL 0.22
#define HEAD 0.12 /* headlight: faces turned toward the viewer read a little brighter */

static void lights_init(lights *Lt) {
    Lt->key[0] = -0.42;
    Lt->key[1] = 0.58;
    Lt->key[2] = 0.70;
    Lt->fill[0] = 0.62;
    Lt->fill[1] = -0.22;
    Lt->fill[2] = 0.52;
    norm3(Lt->key);
    norm3(Lt->fill);
}

/* Colour at one corner. nw: world normal (already flipped for back faces). */
static void shade(const lights *Lt, const vlay *L, const double nw[3], const double base[3], int bright, double o[3]) {
    double nv[3], a, b, I;
    nv[0] = dot3(nw, L->r);
    nv[1] = dot3(nw, L->u);
    nv[2] = -dot3(nw, L->f);
    a = dot3(nv, Lt->key);
    b = dot3(nv, Lt->fill);
    I = AMBIENT;
    if (a > 0) I += KEY * a;
    if (b > 0) I += FILL * b;
    if (nv[2] > 0) I += HEAD * nv[2];
    if (bright) I = 0.56 + 0.5 * I; /* selection and errors stay saturated */
    o[0] = base[0] * I;
    o[1] = base[1] * I;
    o[2] = base[2] * I;
}

/* ------------------------------------------------------------------ per-view drawing */

typedef struct vctx {
    const rn_scene *sc;
    const prep *P;
    const vlay *L;
    const sheet *S;
    rbuf *b;
    lights lt;
    int gx, gy, glen, gsc, ghb; /* gizmo origin, axis length, letter scale, panel half size */
} vctx;

/* Project a triangle (with per-corner colours and optional UVs) to a polygon of up to 4 raster
 * vertices, clipping at the perspective near plane (UVs are linear in 3D, so they are clipped
 * there before the perspective divide). Returns the vertex count. */
static int project_tri(const vctx *V, const double p[3][3], const double col[3][3], const double (*uv)[2], rvert *out) {
    const vlay *L = V->L;
    double q[3][3], poly[4][8];
    int i, n = 0;
    for (i = 0; i < 3; i++) to_view(L, p[i], q[i]);
    if (L->ortho || (q[0][2] >= L->zclip && q[1][2] >= L->zclip && q[2][2] >= L->zclip)) {
        for (i = 0; i < 3; i++) view_to_rv(L, q[i], col[i], uv ? uv[i] : NULL, &out[i]);
        return 3;
    }
    for (i = 0; i < 3; i++) {
        int j = (i + 1) % 3, c;
        int in_i = q[i][2] >= L->zclip, in_j = q[j][2] >= L->zclip;
        if (in_i) {
            for (c = 0; c < 3; c++) {
                poly[n][c] = q[i][c];
                poly[n][3 + c] = col[i][c];
            }
            poly[n][6] = uv ? uv[i][0] : 0.0;
            poly[n][7] = uv ? uv[i][1] : 0.0;
            n++;
        }
        if (in_i != in_j) {
            double t = (L->zclip - q[i][2]) / (q[j][2] - q[i][2]);
            for (c = 0; c < 3; c++) {
                poly[n][c] = q[i][c] + (q[j][c] - q[i][c]) * t;
                poly[n][3 + c] = col[i][c] + (col[j][c] - col[i][c]) * t;
            }
            poly[n][6] = uv ? uv[i][0] + (uv[j][0] - uv[i][0]) * t : 0.0;
            poly[n][7] = uv ? uv[i][1] + (uv[j][1] - uv[i][1]) * t : 0.0;
            poly[n][2] = L->zclip;
            n++;
        }
    }
    for (i = 0; i < n; i++) view_to_rv(L, poly[i], poly[i] + 3, uv ? poly[i] + 6 : NULL, &out[i]);
    return n;
}

static void draw_poly(rbuf *b, const rvert *v, int n, const rmode *m) {
    int i;
    for (i = 1; i + 1 < n; i++) raster_tri(b, &v[0], &v[i], &v[i + 1], m);
}

/* Project a segment, clipped at the perspective near plane. Returns 0 if nothing is in front. */
static int project_seg(const vlay *L, const double a[3], const double b[3], rvert *ra, rvert *rb) {
    double qa[3], qb[3], c0[3] = {0, 0, 0};
    int k;
    if (!finite3(a) || !finite3(b)) return 0;
    to_view(L, a, qa);
    to_view(L, b, qb);
    if (!L->ortho) {
        if (qa[2] < L->zclip && qb[2] < L->zclip) return 0;
        if (qa[2] < L->zclip) {
            double t = (L->zclip - qa[2]) / (qb[2] - qa[2]);
            for (k = 0; k < 3; k++) qa[k] = qa[k] + (qb[k] - qa[k]) * t;
            qa[2] = L->zclip;
        } else if (qb[2] < L->zclip) {
            double t = (L->zclip - qb[2]) / (qa[2] - qb[2]);
            for (k = 0; k < 3; k++) qb[k] = qb[k] + (qa[k] - qb[k]) * t;
            qb[2] = L->zclip;
        }
    }
    view_to_rv(L, qa, c0, NULL, ra);
    view_to_rv(L, qb, c0, NULL, rb);
    return 1;
}

static int project_pt(const vlay *L, const double p[3], rvert *o) {
    double q[3], c0[3] = {0, 0, 0};
    if (!finite3(p)) return 0;
    to_view(L, p, q);
    if (!L->ortho && q[2] < L->zclip) return 0;
    view_to_rv(L, q, c0, NULL, o);
    return 1;
}

static void draw_line3(const vctx *V, const double a[3], const double b[3], double width, uint32_t color, const rmode *m) {
    rvert ra, rb;
    if (project_seg(V->L, a, b, &ra, &rb)) raster_seg(V->b, &ra, &rb, width, color, m);
}

static void draw_point3(const vctx *V, const double p[3], double size, uint32_t color, const rmode *m) {
    rvert r;
    if (project_pt(V->L, p, &r)) raster_seg(V->b, &r, &r, size, color, m);
}

static void draw_grid(const vctx *V) {
    const vlay *L = V->L;
    const sheet *S = V->S;
    rbuf *b = V->b;
    int pass, i, ia, ib;
    int sp = L->st.px;
    /* vertical lines (constant horizontal coordinate), then horizontal; axis lines last */
    for (pass = 0; pass < 2; pass++) {
        ia = (int)floordiv(-(int64_t)L->oxi + sp - 1, sp);
        ib = (int)floordiv((int64_t)S->cw - 1 - L->oxi, sp);
        for (i = ia; i <= ib; i++) {
            int col = L->oxi + i * sp;
            if ((i == 0) != (pass == 1)) continue;
            fill_samples(b, col * SS, 0, col * SS + SS, b->H, i == 0 ? C_AXIS : C_GRID);
        }
        ia = (int)floordiv((int64_t)L->oyi - (S->ch - 1) + sp - 1, sp);
        ib = (int)floordiv((int64_t)L->oyi, sp);
        for (i = ia; i <= ib; i++) {
            int row = L->oyi - i * sp;
            if ((i == 0) != (pass == 1)) continue;
            fill_samples(b, 0, row * SS, b->W, row * SS + SS, i == 0 ? C_AXIS : C_GRID);
        }
    }
}

/* Axis gizmo: a small panel in a corner. Grid views use the bottom-left corner, where the two
 * label strips meet; other views take whichever free corner has the least drawn content. */
static void gizmo_place(vctx *V) {
    const sheet *S = V->S;
    const vlay *L = V->L;
    const rbuf *b = V->b;
    int cand[3][2], c, best = 0;
    long best_n = -1;
    V->gsc = S->cw >= 300 ? 2 : 1;
    V->glen = S->cw >= 300 ? 17 : 11;
    V->ghb = V->glen + 6 * V->gsc + 3;
    if (L->grid) {
        V->gx = V->ghb + 2;
        V->gy = S->ch - V->ghb - 2;
        return;
    }
    cand[0][0] = S->cw - V->ghb - 4; /* bottom right */
    cand[0][1] = S->ch - V->ghb - 4;
    cand[1][0] = V->ghb + 4; /* bottom left */
    cand[1][1] = S->ch - V->ghb - 4;
    cand[2][0] = S->cw - V->ghb - 4; /* top right, below the label */
    cand[2][1] = L->mt + V->ghb;
    for (c = 0; c < 3; c++) {
        int xa = imax((cand[c][0] - V->ghb) * SS, 0), xb = imin((cand[c][0] + V->ghb) * SS, b->W);
        int ya = imax((cand[c][1] - V->ghb) * SS, 0), yb = imin((cand[c][1] + V->ghb) * SS, b->H);
        int x, y;
        long n = 0;
        for (y = ya; y < yb; y++)
            for (x = xa; x < xb; x++)
                if (b->col[(size_t)y * (size_t)b->W + (size_t)x] != C_BG) n++;
        if (best_n < 0 || n < best_n) {
            best_n = n;
            best = c;
        }
    }
    V->gx = cand[best][0];
    V->gy = cand[best][1];
}

static int gizmo_hits(const vctx *V, int x0, int y0, int x1, int y1) {
    return x1 > V->gx - V->ghb && x0 < V->gx + V->ghb && y1 > V->gy - V->ghb && y0 < V->gy + V->ghb;
}

static const uint32_t axis_col[3] = {0xD02828u, 0x15912Bu, 0x2A5CE8u};

static void draw_gizmo_lines(const vctx *V) {
    const vlay *L = V->L;
    rbuf *b = V->b;
    int order[3] = {0, 1, 2}, i, j, x, y, len = V->glen;
    int xa = imax((V->gx - V->ghb) * SS, 0), xb = imin((V->gx + V->ghb) * SS, b->W);
    int ya = imax((V->gy - V->ghb) * SS, 0), yb = imin((V->gy + V->ghb) * SS, b->H);
    rmode m;
    memset(&m, 0, sizeof m);
    m.mode = M_OVER;
    m.flag = 0;
    m.alpha = 256;
    /* translucent panel so the gizmo stays readable over grid lines or geometry */
    for (y = ya; y < yb; y++)
        for (x = xa; x < xb; x++) {
            uint32_t *p = &b->col[(size_t)y * (size_t)b->W + (size_t)x];
            *p = blend(*p, C_BG, 200);
        }
    /* far axes first */
    for (i = 1; i < 3; i++)
        for (j = i; j > 0 && L->f[order[j]] > L->f[order[j - 1]]; j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    for (i = 0; i < 3; i++) {
        int k = order[i];
        double dx = L->r[k], dy = -L->u[k], l = sqrt(dx * dx + dy * dy);
        rvert a, c;
        memset(&a, 0, sizeof a);
        memset(&c, 0, sizeof c);
        a.x = (V->gx + 0.5) * SS;
        a.y = (V->gy + 0.5) * SS;
        if (l > 0.3) {
            c.x = a.x + dx * len * SS;
            c.y = a.y + dy * len * SS;
            raster_seg(b, &a, &c, 2.0 * SS, axis_col[k], &m);
        } else if (L->f[k] < 0) { /* pointing at the viewer: dot */
            raster_seg(b, &a, &a, 7.0 * SS, axis_col[k], &m);
        } else { /* pointing away from the viewer: cross */
            rvert p0 = a, p1 = a;
            double h = 3.5 * SS;
            p0.x -= h;
            p0.y -= h;
            p1.x += h;
            p1.y += h;
            raster_seg(b, &p0, &p1, 2.0 * SS, axis_col[k], &m);
            p0.y += 2 * h;
            p1.y -= 2 * h;
            raster_seg(b, &p0, &p1, 2.0 * SS, axis_col[k], &m);
        }
    }
}

static void draw_gizmo_letters(const vctx *V, rn_image *img, const irect *clip, int x0, int y0) {
    static const char *names[3] = {"X", "Y", "Z"};
    const vlay *L = V->L;
    int k, sc = V->gsc, len = V->glen;
    for (k = 0; k < 3; k++) {
        double dx = L->r[k], dy = -L->u[k], l = sqrt(dx * dx + dy * dy);
        int tx, ty;
        if (l > 0.3) {
            double ex = dx / l, ey = dy / l;
            tx = V->gx + (int)floor(dx * len + ex * (4 * sc + 2) + 0.5) - (5 * sc) / 2;
            ty = V->gy + (int)floor(dy * len + ey * (4 * sc + 2) + 0.5) - 4 * sc;
        } else { /* in/out axis: letter beside the marker, on the side away from the other two */
            double sx = -(L->r[(k + 1) % 3] + L->r[(k + 2) % 3]), sy = L->u[(k + 1) % 3] + L->u[(k + 2) % 3];
            double sl = sqrt(sx * sx + sy * sy);
            if (sl < 1e-6) {
                sx = -1;
                sy = -1;
                sl = sqrt(2.0);
            }
            tx = V->gx + (int)floor(sx / sl * (5 * sc + 4) + 0.5) - (5 * sc) / 2;
            ty = V->gy + (int)floor(sy / sl * (5 * sc + 4) + 0.5) - 4 * sc;
        }
        img_text(img, clip, x0 + tx, y0 + ty, names[k], axis_col[k], sc);
    }
}

/* Label every stride-th grid line, stride from 1, 2, 5, 10, ... so labels keep round values. */
static int label_stride(int need_px, int sp) {
    static const int seq[] = {1, 2, 5, 10, 20, 50, 100, 200, 500, 1000};
    int i;
    for (i = 0; i < 10; i++)
        if (seq[i] * sp >= need_px) return seq[i];
    return 1000;
}

static void draw_grid_labels(const vctx *V, rn_image *img, const irect *clip, int x0, int y0) {
    const vlay *L = V->L;
    const sheet *S = V->S;
    int gs = S->gscale, sp = L->st.px, th = 10 * gs;
    int ia, ib, i, stride, maxw = 0;
    char buf[64];

    /* bottom edge: horizontal coordinate */
    ia = (int)floordiv(-(int64_t)L->oxi + sp - 1, sp);
    ib = (int)floordiv((int64_t)S->cw - 1 - L->oxi, sp);
    for (i = ia; i <= ib; i++) {
        grid_label(&L->st, i, L->hsign, buf);
        maxw = imax(maxw, text_width(buf, gs));
    }
    stride = label_stride(maxw + 6 * gs + 4, sp);
    for (i = ia; i <= ib; i++) {
        int col = L->oxi + i * sp, tw, tx, ty = S->ch - th - 3;
        if (i % stride != 0) continue;
        grid_label(&L->st, i, L->hsign, buf);
        tw = text_width(buf, gs);
        tx = col - tw / 2;
        if (tx < L->ml - 6 || tx + tw > S->cw - 4) continue;
        if (gizmo_hits(V, tx - 3, ty - 2, tx + tw + 3, ty + th + 2)) continue;
        img_text_box(img, clip, x0 + tx, y0 + ty, buf, C_TEXT, C_BG, 230, gs);
    }

    /* left edge: vertical coordinate */
    ia = (int)floordiv((int64_t)L->oyi - (S->ch - 1) + sp - 1, sp);
    ib = (int)floordiv((int64_t)L->oyi, sp);
    stride = label_stride(th + 6, sp);
    for (i = ia; i <= ib; i++) {
        int row = L->oyi - i * sp, tw, ty;
        if (i % stride != 0) continue;
        grid_label(&L->st, i, L->vsign, buf);
        tw = text_width(buf, gs);
        ty = row - 4 * gs;
        if (ty < L->mt - 2 || ty + th > S->ch - L->mb + 2) continue;
        if (gizmo_hits(V, L->ml - 6 - tw - 3, ty - 2, L->ml - 3, ty + th + 2)) continue;
        img_text_box(img, clip, x0 + L->ml - 6 - tw, y0 + ty, buf, C_TEXT, C_BG, 230, gs);
    }
}

static void draw_labels3d(const vctx *V, rn_image *img, const irect *clip, int x0, int y0) {
    const rn_scene *sc = V->sc;
    const vlay *L = V->L;
    int i, ls = (sc->nlabels <= 16 && V->S->cw >= 300) ? 2 : 1;
    for (i = 0; i < sc->nlabels; i++) {
        const rn_label3d *lb = &sc->labels[i];
        double q[3], x, y, d;
        int px, py;
        if (!finite3(lb->p)) continue;
        to_view(L, lb->p, q);
        if (!L->ortho && q[2] < L->zclip) continue;
        view_to_px(L, q, &x, &y, &d);
        if (!(x > -1e6 && x < 1e6 && y > -1e6 && y < 1e6)) continue;
        px = (int)floor(x);
        py = (int)floor(y);
        img_fill(img, clip, x0 + px - 3, y0 + py - 3, x0 + px + 4, y0 + py + 4, C_OUTLINE, 256);
        img_fill(img, clip, x0 + px - 2, y0 + py - 2, x0 + px + 3, y0 + py + 3, lb->color, 256);
        if (lb->text && *lb->text) {
            int tw = text_width(lb->text, ls), tx = px + 8;
            if (tx + tw > V->S->cw - 4 && px - 8 - tw >= 4) tx = px - 8 - tw;
            img_text_box(img, clip, x0 + tx, y0 + py - 4 * ls - 1, lb->text, lb->color, C_LABEL_BG, 235, ls);
        }
    }
}

static void xray_composite(rbuf *b) {
    int x, y;
    const int period = 8 * SS, band = 3 * SS;
    for (y = 0; y < b->H; y++) {
        uint32_t *cp = b->col + (size_t)y * (size_t)b->W;
        const uint8_t *fp = b->flg + (size_t)y * (size_t)b->W;
        for (x = 0; x < b->W; x++)
            if (fp[x] & F_XRAY) cp[x] = blend(cp[x], C_XRAY, (x + y) % period < band ? 150 : 60);
    }
}

static void downsample(const rbuf *b, rn_image *img, int ox, int oy, int cw, int ch) {
    int px, py, sx, sy;
    for (py = 0; py < ch; py++) {
        uint8_t *out = img->rgb + ((size_t)(oy + py) * (size_t)img->w + (size_t)ox) * 3;
        for (px = 0; px < cw; px++) {
            uint32_t r = 0, g = 0, bl = 0;
            for (sy = 0; sy < SS; sy++) {
                const uint32_t *s = b->col + (size_t)(py * SS + sy) * (size_t)b->W + (size_t)px * SS;
                for (sx = 0; sx < SS; sx++) {
                    uint32_t c = s[sx];
                    r += (c >> 16) & 255;
                    g += (c >> 8) & 255;
                    bl += c & 255;
                }
            }
            out[0] = (uint8_t)((r + SS * SS / 2) / (SS * SS));
            out[1] = (uint8_t)((g + SS * SS / 2) / (SS * SS));
            out[2] = (uint8_t)((bl + SS * SS / 2) / (SS * SS));
            out += 3;
        }
    }
}

static void render_view(vctx *V, const rn_view *view, rn_image *img, int x0, int y0) {
    const rn_scene *sc = V->sc;
    const prep *P = V->P;
    const vlay *L = V->L;
    const sheet *S = V->S;
    rbuf *b = V->b;
    uint8_t *facing = P->facing;
    size_t i, n = (size_t)b->W * (size_t)b->H;
    int t, any_sel = 0;
    irect clip;
    rmode msurf, mline, mtop, mx, mtex;
    double cback[3], csel[3], cerr[3], cwarn[3];

    unpack(C_BACK, cback);
    unpack(C_SEL, csel);
    unpack(C_ERROR, cerr);
    unpack(C_WARN, cwarn);
    memset(&msurf, 0, sizeof msurf);
    memset(&mline, 0, sizeof mline);
    memset(&mtop, 0, sizeof mtop);
    memset(&mx, 0, sizeof mx);
    memset(&mtex, 0, sizeof mtex);
    mtex.mode = M_TEX;
    msurf.mode = M_SURF;
    msurf.alpha = 256;
    mline.mode = M_LINE;
    mline.flag = 0;
    mline.alpha = 256;
    mtop.mode = M_TOP;
    mtop.flag = 0;
    mtop.alpha = 150;
    mx.mode = M_XRAY;
    mx.flag = 0;
    mx.alpha = 256;

    for (i = 0; i < n; i++) {
        b->col[i] = C_BG;
        b->dep[i] = -1;
    }
    memset(b->flg, 0, n);

    if (L->grid) draw_grid(V);

    /* surfaces */
    for (t = 0; t < sc->ntris; t++) {
        const rn_tri *T = &sc->tris[t];
        const double *gn = P->tn + 3 * t;
        double base[3], col[3][3], tv[3];
        int front, k, bright = 0, textured;
        rvert rv[4];
        int nv;
        if (!P->tok[t]) continue;
        if (L->ortho) front = dot3(gn, L->f) < 0;
        else {
            sub3(T->p[0], L->eye, tv);
            front = dot3(gn, tv) < 0;
        }
        facing[t] = (uint8_t)front;
        textured = (T->flags & RN_TEXTURED) && !(T->flags & RN_ERROR) && T->tex >= 0 && T->tex < P->nmips &&
                   P->mips[T->tex].nlev > 0;
        unpack(T->color, base);
        mtex.tint_a = 0;
        mtex.duo = 0;
        mtex.cut = (T->flags & RN_GLOW) ? 2 : (T->flags & RN_CUTOUT) ? 1 : 0;
        if (textured) {
            /* the texel times the shading, then a tint for the state the face is in; selected
             * faces show the texture's light and dark in the selection colour, so a selection
             * reads as one even over a red texture */
            for (k = 0; k < 3; k++) base[k] = SHADE_ONE * base[k] / 255; /* times the material's color (sRGB) */
            mtex.tex = &P->mips[T->tex];
            if (T->flags & RN_SELECTED) {
                mtex.tint = C_SEL;
                mtex.duo = 1;
                bright = 1;
            } else if (!front) {
                mtex.tint = C_BACK;
                mtex.tint_a = 184;
            } else if (T->flags & RN_WARNING) {
                mtex.tint = C_WARN;
                mtex.tint_a = 154;
            }
        } else if (T->flags & RN_ERROR) {
            memcpy(base, cerr, sizeof base);
            bright = 1;
        } else if (T->flags & RN_SELECTED) {
            memcpy(base, csel, sizeof base);
            bright = 1;
        } else {
            if (T->flags & RN_WARNING) mix3(base, cwarn, 0.6, base);
            if (!front) mix3(base, cback, 0.72, base);
        }
        if (T->flags & RN_SELECTED) any_sel = 1;
        for (k = 0; k < 3; k++) {
            double nw[3];
            if (T->flags & RN_UNLIT) {
                memcpy(col[k], base, sizeof base);
                continue;
            }
            nw[0] = T->n[k][0];
            nw[1] = T->n[k][1];
            nw[2] = T->n[k][2];
            if (!finite3(nw) || dot3(nw, nw) < 0.25) memcpy(nw, gn, sizeof nw);
            if (!front) {
                nw[0] = -nw[0];
                nw[1] = -nw[1];
                nw[2] = -nw[2];
            }
            shade(&V->lt, L, nw, base, bright, col[k]);
        }
        msurf.flag = (uint8_t)(F_GEOM | ((T->flags & RN_SELECTED) ? F_SEL : 0));
        mtex.flag = msurf.flag;
        if ((T->flags & RN_VCOLOR) && !(T->flags & (RN_SELECTED | RN_ERROR)))
            for (k = 0; k < 3; k++) { /* the corner colors multiply the shaded color */
                double vc[3];
                unpack(T->vcolor[k], vc);
                col[k][0] = col[k][0] * vc[0] / 255;
                col[k][1] = col[k][1] * vc[1] / 255;
                col[k][2] = col[k][2] * vc[2] / 255;
            }
        nv = project_tri(V, T->p, (const double(*)[3])col, textured ? (const double(*)[2])T->uv : NULL, rv);
        if (!front)
            for (k = 0; k < nv; k++) rv[k].d -= BACK_BIAS;
        draw_poly(b, rv, nv, textured ? &mtex : &msurf);
    }

    /* wire edges, silhouettes, plain lines and points: depth tested with a bias */
    if (sc->draw_wire) {
        int e;
        for (e = 0; e < P->nbnd; e++) {
            int tri = P->bnd[e] / 3, k = P->bnd[e] % 3;
            draw_line3(V, sc->tris[tri].p[k], sc->tris[tri].p[(k + 1) % 3], 4.0, C_WIRE, &mline);
        }
        for (e = 0; e < P->nsil; e++) {
            int tri = P->sil[2 * e] / 3, k = P->sil[2 * e] % 3, other = P->sil[2 * e + 1];
            if (facing[tri] != facing[other])
                draw_line3(V, sc->tris[tri].p[k], sc->tris[tri].p[(k + 1) % 3], 4.0, C_WIRE, &mline);
        }
    }
    for (t = 0; t < sc->nlines; t++) {
        const rn_line *ln = &sc->lines[t];
        if (ln->flags & (RN_SELECTED | RN_ERROR | RN_OVERLAY)) continue;
        if (ln->flags & RN_WARNING) draw_line3(V, ln->a, ln->b, 6.0, C_WARN, &mline);
        else draw_line3(V, ln->a, ln->b, 4.0, ln->color, &mline);
    }
    for (t = 0; t < sc->npoints; t++) {
        const rn_point *pt = &sc->points[t];
        if (pt->flags & (RN_SELECTED | RN_ERROR)) continue;
        draw_point3(V, pt->p, 3.0 * SS, (pt->flags & RN_WARNING) ? C_WARN : pt->color, &mline);
    }

    /* x-ray: selected faces hidden behind other geometry get a hatched tint */
    if (any_sel) {
        int marked = 0;
        for (t = 0; t < sc->ntris; t++) {
            const rn_tri *T = &sc->tris[t];
            double col[3][3];
            rvert rv[4];
            int nv;
            if (!P->tok[t] || !(T->flags & RN_SELECTED)) continue;
            memset(col, 0, sizeof col);
            nv = project_tri(V, T->p, (const double(*)[3])col, NULL, rv);
            draw_poly(b, rv, nv, &mx);
            marked = 1;
        }
        if (marked) xray_composite(b);
    }

    /* selected / error lines and points on top: dark outline where visible, then the core (solid
     * where visible, translucent where hidden) */
    for (t = 0; t < sc->nlines; t++) { /* overlays (a mirror plane) first: the selection stays on top */
        const rn_line *ln = &sc->lines[t];
        if ((ln->flags & RN_OVERLAY) && !(ln->flags & (RN_SELECTED | RN_ERROR))) draw_line3(V, ln->a, ln->b, 4.0, ln->color, &mtop);
    }
    for (t = 0; t < sc->nlines; t++) {
        const rn_line *ln = &sc->lines[t];
        if (ln->flags & (RN_SELECTED | RN_ERROR)) draw_line3(V, ln->a, ln->b, 6.0 + 4.0, C_OUTLINE, &mline);
    }
    for (t = 0; t < sc->npoints; t++) {
        const rn_point *pt = &sc->points[t];
        if (pt->flags & (RN_SELECTED | RN_ERROR)) draw_point3(V, pt->p, 5.0 * SS + 4.0, C_OUTLINE, &mline);
    }
    for (t = 0; t < sc->nlines; t++) {
        const rn_line *ln = &sc->lines[t];
        if (ln->flags & (RN_SELECTED | RN_ERROR))
            draw_line3(V, ln->a, ln->b, 6.0, (ln->flags & RN_ERROR) ? C_ERROR : C_SEL_LINE, &mtop);
    }
    for (t = 0; t < sc->npoints; t++) {
        const rn_point *pt = &sc->points[t];
        if (pt->flags & (RN_SELECTED | RN_ERROR))
            draw_point3(V, pt->p, 5.0 * SS, (pt->flags & RN_ERROR) ? C_ERROR : C_SEL_LINE, &mtop);
    }

    gizmo_place(V);
    draw_gizmo_lines(V);
    downsample(b, img, x0, y0, S->cw, S->ch);

    /* text at final resolution */
    clip.x0 = x0;
    clip.y0 = y0;
    clip.x1 = x0 + S->cw;
    clip.y1 = y0 + S->ch;
    if (L->grid) draw_grid_labels(V, img, &clip, x0, y0);
    draw_labels3d(V, img, &clip, x0, y0);
    draw_gizmo_letters(V, img, &clip, x0, y0);
    {
        int ls = S->lscale, lw = 0;
        if (view->label && *view->label) {
            lw = text_width(view->label, ls);
            img_text_box(img, &clip, x0 + 6, y0 + 5, view->label, C_TEXT, C_BG, 220, ls);
        }
        if (L->ortho && L->st.px > 0) {
            char buf[96];
            int gw;
            grid_text(&L->st, buf);
            gw = text_width(buf, ls);
            if (!L->two_line && 6 + lw + 12 + gw <= S->cw - 6)
                img_text_box(img, &clip, x0 + S->cw - 6 - gw, y0 + 5, buf, 0x505050u, C_BG, 220, ls);
            else
                img_text_box(img, &clip, x0 + 6, y0 + 5 + 10 * ls + 4, buf, 0x505050u, C_BG, 220, ls);
        }
    }
}

/* ------------------------------------------------------------------ sheet */

/* Copy text, breaking lines longer than maxc characters (at a space when possible). */
static char *wrap_text(const char *s, int maxc) {
    size_t n = strlen(s), i, o = 0;
    char *out = (char *)malloc(n * 2 + 2);
    int col = 0;
    size_t last_space_out = (size_t)-1;
    if (!out) return NULL;
    if (maxc < 4) maxc = 4;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (c == '\n') {
            out[o++] = c;
            col = 0;
            last_space_out = (size_t)-1;
            continue;
        }
        if (col >= maxc) {
            if (last_space_out != (size_t)-1 && (int)(o - last_space_out) < maxc) {
                out[last_space_out] = '\n';
                col = (int)(o - last_space_out - 1);
            } else {
                out[o++] = '\n';
                col = 0;
            }
            last_space_out = (size_t)-1;
        }
        if (c == ' ') last_space_out = o;
        out[o++] = c;
        col++;
    }
    out[o] = 0;
    return out;
}

int rn_render_sheet(const rn_scene *scene, const rn_view *views, int nviews, const rn_sheet_opts *opts, rn_image *img) {
    rn_sheet_opts o;
    sheet S;
    prep P;
    vlay *Ls = NULL;
    rbuf b;
    int rows, W, H, title_h = 0, foot_h = 0, fscale = 2, i, rc = -1;
    char *footer = NULL;

    if (!img) return -1;
    img->w = img->h = 0;
    img->rgb = NULL;
    if (!scene || !views || nviews <= 0) return -1;
    if ((scene->ntris > 0 && !scene->tris) || (scene->nlines > 0 && !scene->lines) ||
        (scene->npoints > 0 && !scene->points) || (scene->nlabels > 0 && !scene->labels) || scene->ntris < 0 ||
        scene->nlines < 0 || scene->npoints < 0 || scene->nlabels < 0)
        return -1;
    if (opts) o = *opts;
    else {
        memset(&o, 0, sizeof o);
    }
    if (o.cell_w <= 0) o.cell_w = 480;
    if (o.cell_h <= 0) o.cell_h = 400;
    if (o.cols <= 0) o.cols = 3;
    if (o.cell_w < 64) o.cell_w = 64;
    if (o.cell_h < 64) o.cell_h = 64;
    if (o.cell_w > MAX_CELL) o.cell_w = MAX_CELL;
    if (o.cell_h > MAX_CELL) o.cell_h = MAX_CELL;
    if (o.cols > nviews) o.cols = nviews;
    rows = (nviews + o.cols - 1) / o.cols;
    W = o.cols * o.cell_w;

    memset(&S, 0, sizeof S);
    S.cw = o.cell_w;
    S.ch = o.cell_h;
    /* cell labels at scale 2 when every label (plus the grid step text of ortho views) fits */
    S.lscale = 2;
    for (i = 0; i < nviews; i++) {
        int w = text_width(views[i].label, 2);
        if (views[i].proj != RN_PERSPECTIVE) w += 16 + text_width("grid 0.05 m", 2);
        if (w > S.cw - 12) S.lscale = 1;
    }
    S.gscale = (S.cw >= 300 && S.ch >= 240) ? 2 : 1;

    if (o.title && *o.title) title_h = 10 * 2 + 12;
    if (o.footer && *o.footer) {
        if (W < 300) fscale = 1;
        footer = wrap_text(o.footer, (W - 16) / (6 * fscale));
        if (!footer) return -1;
        foot_h = text_lines(footer) * 11 * fscale + 12;
    }
    H = title_h + rows * o.cell_h + foot_h;

    memset(&P, 0, sizeof P);
    memset(&b, 0, sizeof b);
    if (prep_scene(scene, &P) != 0) goto done;
    Ls = (vlay *)calloc((size_t)nviews, sizeof(vlay));
    b.W = o.cell_w * SS;
    b.H = o.cell_h * SS;
    b.col = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)b.W * (size_t)b.H);
    b.dep = (int32_t *)malloc(sizeof(int32_t) * (size_t)b.W * (size_t)b.H);
    b.flg = (uint8_t *)malloc((size_t)b.W * (size_t)b.H);
    img->rgb = (uint8_t *)malloc((size_t)W * (size_t)H * 3);
    if (!Ls || !b.col || !b.dep || !b.flg || !img->rgb) goto done;
    img->w = W;
    img->h = H;
    img_fill(img, NULL, 0, 0, W, H, C_BG, 256);

    layout_views(&S, &P, views, nviews, Ls);
    for (i = 0; i < nviews; i++) {
        vctx V;
        V.sc = scene;
        V.P = &P;
        V.L = &Ls[i];
        V.S = &S;
        V.b = &b;
        lights_init(&V.lt);
        render_view(&V, &views[i], img, (i % o.cols) * o.cell_w, title_h + (i / o.cols) * o.cell_h);
    }

    /* separators, title, footer */
    for (i = 1; i < o.cols; i++) img_fill(img, NULL, i * o.cell_w - 1, title_h, i * o.cell_w + 1, title_h + rows * o.cell_h, C_SEP, 256);
    for (i = 1; i < rows; i++) img_fill(img, NULL, 0, title_h + i * o.cell_h - 1, W, title_h + i * o.cell_h + 1, C_SEP, 256);
    if (title_h) {
        img_fill(img, NULL, 0, title_h - 1, W, title_h, C_SEP, 256);
        img_text(img, NULL, 8, 6, o.title, C_TEXT, 2);
    }
    if (foot_h) {
        int y = title_h + rows * o.cell_h;
        img_fill(img, NULL, 0, y, W, y + 1, C_SEP, 256);
        {
            /* draw line by line with 11-row pitch */
            const char *s = footer;
            int ln = 0;
            while (*s) {
                const char *e = strchr(s, '\n');
                size_t len = e ? (size_t)(e - s) : strlen(s);
                char line[1024];
                if (len > sizeof line - 1) len = sizeof line - 1;
                memcpy(line, s, len);
                line[len] = 0;
                img_text(img, NULL, 8, y + 7 + ln * 11 * fscale, line, C_TEXT, fscale);
                ln++;
                if (!e) break;
                s = e + 1;
            }
        }
    }
    rc = 0;

done:
    prep_free(&P);
    free(Ls);
    free(b.col);
    free(b.dep);
    free(b.flg);
    free(footer);
    if (rc != 0) {
        free(img->rgb);
        img->rgb = NULL;
        img->w = img->h = 0;
    }
    return rc;
}

void rn_free(rn_image *img) {
    if (!img) return;
    free(img->rgb);
    img->rgb = NULL;
    img->w = img->h = 0;
}

int rn_standard_views(rn_view *views) {
    static const struct {
        rn_proj proj;
        double dir[3], up[3];
        const char *label;
        int grid;
    } tab[6] = {
        {RN_ORTHO, {0, 1, 0}, {0, 0, 1}, "front  -Y  (x right, z up)", 1},
        {RN_ORTHO, {-1, 0, 0}, {0, 0, 1}, "right  +X  (y right, z up)", 1},
        {RN_ORTHO, {0, 0, -1}, {0, 1, 0}, "top  +Z  (x right, y up)", 1},
        {RN_PERSPECTIVE, {1.0, 1.8, -1.2}, {0, 0, 1}, "persp  front-left-above", 0},
        {RN_PERSPECTIVE, {-1.2, -1.6, -1.1}, {0, 0, 1}, "persp  back-right-above", 0},
        {RN_PERSPECTIVE, {-0.7, 1.2, 1.5}, {0, 0, 1}, "persp  below (front-right)", 0},
    };
    int i, k;
    if (!views) return 0;
    for (i = 0; i < 6; i++) {
        memset(&views[i], 0, sizeof views[i]);
        views[i].proj = tab[i].proj;
        for (k = 0; k < 3; k++) {
            views[i].dir[k] = tab[i].dir[k];
            views[i].up[k] = tab[i].up[k];
        }
        views[i].label = tab[i].label;
        views[i].grid = tab[i].grid;
    }
    return 6;
}
