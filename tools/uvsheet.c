/* plob uv: the UV layout sheet of the current object, for agents and people doing texture work.
 *
 * One panel per texture the object's faces use (in declaration order), and one for faces with
 * UVs but no texture (the unit square). A panel shows the image (a gray checker for a bake target
 * that hasn't been baked, magenta for a missing file) with rulers and a grid in texture pixels
 * (the units of `uv.fit pixels: [x0, y0, x1, y1]`), every face's UV polygon outlined, selected
 * faces filled red, and faces whose UVs overlap other faces' UVs (mirrored or reused texture
 * space) tinted blue and labelled "shared". UVs beyond 0..1 (a repeating texture) are drawn
 * wrapped into the square and labelled with how often they repeat. Islands (faces joined by
 * edges with the same UVs on both sides) are labelled with their tag and normal direction.
 * The same information is printed as text: pixel rectangles per island. */
#include "plob_tools.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#define mkdir_p(d) _mkdir(d)
#else
#define mkdir_p(d) mkdir(d, 0755)
#endif

#define C_BG 0xE2E2E2u
#define C_TEXT 0x1A1A1Au
#define C_DIM 0x505050u
#define C_SEP 0x8C8C8Cu
#define C_PANEL 0xD6D6D6u
#define C_EDGE 0xFFE14Du      /* UV outlines */
#define C_EDGE_SEL 0xFF5A2Au  /* outlines of selected faces */
#define C_SEL 0xF2582Au
#define C_SHARED 0x2F7BFFu
#define AREA_MAX 768            /* longest side of a panel's texture area, pixels */

/* ------------------------------------------------------------------ drawing */

typedef struct clip {
    int x0, y0, x1, y1; /* x1, y1 exclusive */
} clip;

static uint32_t blend(uint32_t d, uint32_t s, int a) { /* a 0..256 */
    uint32_t ia = (uint32_t)(256 - a), ua = (uint32_t)a;
    uint32_t r = (((d >> 16) & 255) * ia + ((s >> 16) & 255) * ua + 128) >> 8;
    uint32_t g = (((d >> 8) & 255) * ia + ((s >> 8) & 255) * ua + 128) >> 8;
    uint32_t b = ((d & 255) * ia + (s & 255) * ua + 128) >> 8;
    return (r << 16) | (g << 8) | b;
}

static void plot(rn_image *im, const clip *c, int x, int y, uint32_t col, int a) {
    uint8_t *p;
    if (x < 0 || y < 0 || x >= im->w || y >= im->h) return;
    if (c && (x < c->x0 || y < c->y0 || x >= c->x1 || y >= c->y1)) return;
    p = im->rgb + ((size_t)y * (size_t)im->w + (size_t)x) * 3;
    if (a < 256) col = blend(((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2], col, a);
    p[0] = (uint8_t)(col >> 16);
    p[1] = (uint8_t)(col >> 8);
    p[2] = (uint8_t)col;
}

static void fill(rn_image *im, const clip *c, int x0, int y0, int x1, int y1, uint32_t col, int a) {
    int x, y;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++) plot(im, c, x, y, col, a);
}

static int text_w(const char *s, int sc) {
    int w = 0, n = 0;
    for (;; s++) {
        if (*s == '\n' || !*s) {
            if (n * 6 * sc - sc > w) w = n * 6 * sc - sc;
            n = 0;
            if (!*s) break;
        } else n++;
    }
    return w;
}

static void text(rn_image *im, int x, int y, const char *s, uint32_t col, int sc) { rn_text(im, x, y, s, col, sc); }

static void text_box(rn_image *im, const clip *c, int x, int y, const char *s, uint32_t fg, uint32_t bg, int a, int sc) {
    int lines = 1;
    const char *q;
    for (q = s; *q; q++) lines += *q == '\n';
    fill(im, c, x - 3, y - 2, x + text_w(s, sc) + 3, y + lines * 10 * sc + 1, bg, a);
    text(im, x, y, s, fg, sc);
}

/* Square brush of size w along a segment (opaque). */
static void line(rn_image *im, const clip *c, double x0, double y0, double x1, double y1, uint32_t col, int w) {
    double dx = x1 - x0, dy = y1 - y0, len = fabs(dx) > fabs(dy) ? fabs(dx) : fabs(dy);
    int n = (int)ceil(len), i, h = (w - 1) / 2;
    if (!(len < 1e6)) return;
    for (i = 0; i <= n; i++) {
        double t = n ? (double)i / n : 0.0;
        int x = (int)floor(x0 + dx * t), y = (int)floor(y0 + dy * t);
        fill(im, c, x - h, y - h, x - h + w, y - h + w, col, 256);
    }
}

/* Even-odd scan conversion at pixel centres; calls span(y, xa, xb) for xa..xb inclusive. */
typedef void (*span_fn)(void *ctx, int y, int xa, int xb);

static void scan_poly(const double *xy, int n, const clip *c, span_fn span, void *ctx) {
    double ymin = xy[1], ymax = xy[1], xs[64];
    int i, y, ya, yb;
    if (n < 3 || n > 64) return;
    for (i = 1; i < n; i++) {
        if (xy[2 * i + 1] < ymin) ymin = xy[2 * i + 1];
        if (xy[2 * i + 1] > ymax) ymax = xy[2 * i + 1];
    }
    if (!(ymin > -1e6 && ymax < 1e6)) return;
    ya = (int)floor(ymin - 0.5);
    yb = (int)ceil(ymax);
    if (ya < c->y0) ya = c->y0;
    if (yb > c->y1 - 1) yb = c->y1 - 1;
    for (y = ya; y <= yb; y++) {
        double yc = y + 0.5;
        int k = 0, a, b;
        for (i = 0; i < n; i++) {
            const double *p = xy + 2 * i, *q = xy + 2 * ((i + 1) % n);
            if ((p[1] <= yc && yc < q[1]) || (q[1] <= yc && yc < p[1])) xs[k++] = p[0] + (yc - p[1]) * (q[0] - p[0]) / (q[1] - p[1]);
        }
        for (a = 1; a < k; a++) /* insertion sort */
            for (b = a; b > 0 && xs[b] < xs[b - 1]; b--) {
                double t = xs[b];
                xs[b] = xs[b - 1];
                xs[b - 1] = t;
            }
        for (a = 0; a + 1 < k; a += 2) {
            int xa = (int)ceil(xs[a] - 0.5), xb = (int)ceil(xs[a + 1] - 0.5) - 1;
            if (xa < c->x0) xa = c->x0;
            if (xb > c->x1 - 1) xb = c->x1 - 1;
            if (xa <= xb) span(ctx, y, xa, xb);
        }
    }
}

typedef struct fillctx {
    rn_image *im;
    uint32_t col;
    int a;
} fillctx;

static void span_fill(void *ctx, int y, int xa, int xb) {
    fillctx *f = (fillctx *)ctx;
    int x;
    for (x = xa; x <= xb; x++) plot(f->im, NULL, x, y, f->col, f->a);
}

/* ------------------------------------------------------------------ faces, islands, overlaps */

typedef struct uvface {
    int face, tex, island, selected;
    int n;
    double *uv;       /* 2n, as in the mesh */
    double lo[2], hi[2];
    long cover, overlap; /* texels of the overlap grid covered, and covered by another face too */
    int shared;
    int rep;          /* its island repeats the texture (extent over 1) */
} uvface;

typedef struct island {
    int first;        /* uvface index of its first face */
    int nfaces, selected, shared, tex;
    double lo[2], hi[2];
    double normal[3]; /* area-weighted */
    int tag;          /* a tag all its faces have, or -1 */
    int best;         /* its largest face (for the label) */
    double best_area;
} island;

typedef struct ekey {
    int a, b, f, k; /* vertex pair (a < b), uvface, corner of a in the face */
} ekey;

static int ekey_less(const ekey *x, const ekey *y) {
    if (x->a != y->a) return x->a < y->a;
    if (x->b != y->b) return x->b < y->b;
    return x->f < y->f;
}

static void ekey_sort(ekey *e, ekey *tmp, int n) { /* stable merge sort */
    int w, i;
    ekey *src = e, *dst = tmp;
    for (w = 1; w < n; w *= 2) {
        for (i = 0; i < n; i += 2 * w) {
            int l = i, mid = i + w < n ? i + w : n, r = mid, end = i + 2 * w < n ? i + 2 * w : n, o = i;
            while (l < mid && r < end) dst[o++] = ekey_less(&src[r], &src[l]) ? src[r++] : src[l++];
            while (l < mid) dst[o++] = src[l++];
            while (r < end) dst[o++] = src[r++];
        }
        {
            ekey *t = src;
            src = dst;
            dst = t;
        }
    }
    if (src != e) memcpy(e, src, sizeof(ekey) * (size_t)n);
}

static int uf_find(int *p, int i) {
    while (p[i] != i) i = p[i] = p[p[i]];
    return i;
}

static const double *corner_uv(const uvface *f, int k) { return f->uv + 2 * (k % f->n); }

static int repeats(const double *lo, const double *hi) { return hi[0] - lo[0] > 1.0 + 1e-9 || hi[1] - lo[1] > 1.0 + 1e-9; }

static int same_uv(const double *a, const double *b) { return a[0] == b[0] && a[1] == b[1]; }

/* Faces sharing an edge whose two corners have the same UVs on both sides form an island. */
static void find_islands(const plob_mesh *m, uvface *uf, int nf, int *island_of) {
    ekey *e, *tmp;
    int i, k, ne = 0, *par = (int *)malloc(sizeof(int) * (size_t)(nf + 1));
    for (i = 0; i < nf; i++) ne += uf[i].n;
    e = (ekey *)malloc(sizeof(ekey) * (size_t)(ne + 1));
    tmp = (ekey *)malloc(sizeof(ekey) * (size_t)(ne + 1));
    ne = 0;
    for (i = 0; i < nf; i++) {
        par[i] = i;
        for (k = 0; k < uf[i].n; k++) {
            int a = m->face_verts[m->face_start[uf[i].face] + k], b = m->face_verts[m->face_start[uf[i].face] + (k + 1) % uf[i].n];
            e[ne].a = a < b ? a : b;
            e[ne].b = a < b ? b : a;
            e[ne].f = i;
            e[ne].k = k;
            ne++;
        }
    }
    ekey_sort(e, tmp, ne);
    for (i = 0; i + 1 < ne; i++) {
        const ekey *x = &e[i], *y = &e[i + 1];
        const uvface *fx, *fy;
        int xa, xb, ya, yb;
        if (x->a != y->a || x->b != y->b || uf[x->f].tex != uf[y->f].tex) continue;
        fx = &uf[x->f];
        fy = &uf[y->f];
        /* corners of the shared vertices in each face: k and k+1 (in some order) */
        xa = m->face_verts[m->face_start[fx->face] + x->k] == x->a ? x->k : x->k + 1;
        xb = xa == x->k ? x->k + 1 : x->k;
        ya = m->face_verts[m->face_start[fy->face] + y->k] == y->a ? y->k : y->k + 1;
        yb = ya == y->k ? y->k + 1 : y->k;
        if (same_uv(corner_uv(fx, xa), corner_uv(fy, ya)) && same_uv(corner_uv(fx, xb), corner_uv(fy, yb))) {
            int r0 = uf_find(par, x->f), r1 = uf_find(par, y->f);
            if (r0 < r1) par[r1] = r0;
            else if (r1 < r0) par[r0] = r1;
        }
    }
    for (i = 0; i < nf; i++) island_of[i] = uf_find(par, i);
    free(e);
    free(tmp);
    free(par);
}

/* Integer offsets (i, j) that bring a face's wrapped copies into the unit square: the face is
 * first moved by -floor(lo) so its low corner is in [0, 1). */
static void wrap_range(const uvface *f, double *su, double *sv, int *ni, int *nj) {
    *su = -floor(f->lo[0]);
    *sv = -floor(f->lo[1]);
    *ni = (int)ceil(f->hi[0] + *su) - 1; /* copies at offsets 0, -1, ..., -ni */
    *nj = (int)ceil(f->hi[1] + *sv) - 1;
    if (*ni < 0) *ni = 0;
    if (*nj < 0) *nj = 0;
    if (*ni > 64) *ni = 64;
    if (*nj > 64) *nj = 64;
}

typedef struct ovctx {
    int *owner;
    int W;
    uvface *uf;
    int self;
} ovctx;

static void span_owner(void *ctx, int y, int xa, int xb) {
    ovctx *o = (ovctx *)ctx;
    int x;
    for (x = xa; x <= xb; x++) {
        int *p = &o->owner[(size_t)y * (size_t)o->W + (size_t)x];
        o->uf[o->self].cover++;
        if (*p < 0) *p = o->self;
        else if (*p != o->self) {
            o->uf[o->self].overlap++;
            if (*p >= 0) o->uf[*p].overlap++;
        }
    }
}

/* Mark faces whose UVs overlap other faces' (on a grid of about one cell per texel). Faces that
 * repeat the texture (an extent over 1) are left out: covering it all is their purpose. */
static void find_overlaps(uvface *uf, int nf, int tex, int W, int H) {
    int *owner = (int *)malloc(sizeof(int) * (size_t)W * (size_t)H), i, a, b, k;
    ovctx o;
    clip c;
    double *xy;
    if (!owner) return;
    for (i = 0; i < W * H; i++) owner[i] = -1;
    o.owner = owner;
    o.W = W;
    o.uf = uf;
    c.x0 = c.y0 = 0;
    c.x1 = W;
    c.y1 = H;
    xy = (double *)malloc(sizeof(double) * 2 * 64);
    for (i = 0; i < nf; i++) {
        double su, sv;
        int ni, nj;
        if (uf[i].tex != tex || uf[i].n > 64 || uf[i].rep) continue;
        wrap_range(&uf[i], &su, &sv, &ni, &nj);
        o.self = i;
        for (a = 0; a <= ni; a++)
            for (b = 0; b <= nj; b++) {
                for (k = 0; k < uf[i].n; k++) {
                    xy[2 * k] = (uf[i].uv[2 * k] + su - a) * W;
                    xy[2 * k + 1] = (uf[i].uv[2 * k + 1] + sv - b) * H;
                }
                scan_poly(xy, uf[i].n, &c, span_owner, &o);
            }
    }
    for (i = 0; i < nf; i++)
        if (uf[i].tex == tex && uf[i].overlap >= 2 && uf[i].overlap * 50 >= uf[i].cover) uf[i].shared = 1;
    free(xy);
    free(owner);
}

/* ------------------------------------------------------------------ panels */

typedef struct panel {
    int tex;            /* texture index, -1 for faces without a texture */
    int W, H;           /* ruler units: declared (or image) pixels; 0 = UV units */
    int aw, ah;         /* texture area on screen */
    int x, y;           /* top-left of the panel in the sheet */
    int nfaces, nsel, nshared, ntiled, nislands;
    int nlist;          /* lines of the list of repeating islands under the area */
    char head[2][320];
} panel;

#define LIST_MAX 8

#define HEAD_H 50
#define RULE_T 30
#define RULE_L 60

static int pick_step(int zoom_num, int zoom_den, int unit_px) { /* ruler label step in texture pixels */
    static const int steps[] = {1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384};
    int i;
    for (i = 0; i < 15; i++)
        if ((long)steps[i] * zoom_num >= (long)unit_px * zoom_den) return steps[i];
    return 16384;
}

static void draw_image(rn_image *im, const panel *P, const tex_entry *te) {
    int px, py, ox = P->x + RULE_L, oy = P->y + HEAD_H + RULE_T;
    for (py = 0; py < P->ah; py++)
        for (px = 0; px < P->aw; px++) {
            uint32_t bgc = ((px / 8) + (py / 8)) & 1 ? 0xFFFFFFu : 0xCCCCCCu, col = bgc;
            if (te && te->img.rgba) {
                const rn_rgba *t = &te->img;
                int x0 = (int)((long)px * t->w / P->aw), x1 = (int)((long)(px + 1) * t->w / P->aw);
                int y0 = (int)((long)py * t->h / P->ah), y1 = (int)((long)(py + 1) * t->h / P->ah), x, y;
                uint32_t s[4] = {0, 0, 0, 0}, n = 0;
                if (x1 <= x0) x1 = x0 + 1;
                if (y1 <= y0) y1 = y0 + 1;
                for (y = y0; y < y1 && y < t->h; y++)
                    for (x = x0; x < x1 && x < t->w; x++) {
                        const uint8_t *p = t->rgba + 4 * ((size_t)y * (size_t)t->w + (size_t)x);
                        s[0] += p[0];
                        s[1] += p[1];
                        s[2] += p[2];
                        s[3] += p[3];
                        n++;
                    }
                if (n) {
                    uint32_t c = ((s[0] / n) << 16) | ((s[1] / n) << 8) | (s[2] / n);
                    col = blend(bgc, c, (int)((s[3] / n) * 256 / 255));
                }
            } else if (!te) {
                col = 0xF4F4F4u;
            }
            plot(im, NULL, ox + px, oy + py, col, 256);
        }
}

static void fmt_num(double v, char *buf) { /* whole numbers plain, else one decimal */
    double r = floor(v + 0.5);
    if (fabs(v - r) < 1e-6) snprintf(buf, 32, "%.0f", r + 0.0);
    else snprintf(buf, 32, "%.1f", v);
}

/* Rulers and a grid over the texture area in texture pixels (or UV units). */
static void draw_rulers(rn_image *im, const panel *P) {
    int ox = P->x + RULE_L, oy = P->y + HEAD_H + RULE_T, axis;
    clip area;
    area.x0 = ox;
    area.y0 = oy;
    area.x1 = ox + P->aw;
    area.y1 = oy + P->ah;
    for (axis = 0; axis < 2; axis++) {
        int units = axis ? P->H : P->W, len = axis ? P->ah : P->aw, step, minor, i, end_lo = 1 << 30, prev_hi = -(1 << 30);
        double per; /* screen px per unit */
        if (units > 0) {
            step = pick_step(len, units, 44);
            per = (double)len / units;
        } else {
            units = 10; /* UV units: tenths */
            step = 1;
            per = len / 10.0;
        }
        minor = step >= 4 && step * per >= 64 ? step / 4 : step >= 2 && step * per >= 32 ? step / 2 : step;
        { /* the far edge's label first: the others give way to it */
            char buf[32];
            if (P->W > 0) snprintf(buf, sizeof buf, "%d", units);
            else fmt_num(units / 10.0, buf);
            if (axis == 0) {
                text(im, ox + len - text_w(buf, 2), oy - 30, buf, C_TEXT, 2);
                end_lo = len - text_w(buf, 2) - 6;
            } else {
                text(im, ox - 12 - text_w(buf, 2), oy + len - 20, buf, C_TEXT, 2);
                end_lo = len - 20 - 4;
            }
        }
        for (i = 0; i <= units; i += minor) {
            int pos = (int)floor(i * per + 0.5), major = i % step == 0;
            char buf[32];
            if (i == units) pos = len; /* the far edge */
            if (axis == 0) {
                fill(im, NULL, ox + pos - (i == units), oy - (major ? 9 : 5), ox + pos - (i == units) + 1, oy, C_TEXT, 256);
                if (i > 0 && i < units) fill(im, &area, ox + pos, oy, ox + pos + 1, oy + P->ah, major ? 0x000000u : 0xFFFFFFu, major ? 70 : 45);
                if (major && i < units) {
                    int x;
                    if (P->W > 0) snprintf(buf, sizeof buf, "%d", i);
                    else fmt_num(i / 10.0, buf);
                    x = pos - text_w(buf, 2) / 2 + (i == 0 ? text_w(buf, 2) / 2 : 0);
                    if (x > prev_hi + 6 && x + text_w(buf, 2) < end_lo) {
                        text(im, ox + x, oy - 30, buf, C_TEXT, 2);
                        prev_hi = x + text_w(buf, 2);
                    }
                }
            } else {
                fill(im, NULL, ox - (major ? 9 : 5), oy + pos - (i == units), ox, oy + pos - (i == units) + 1, C_TEXT, 256);
                if (i > 0 && i < units) fill(im, &area, ox, oy + pos, ox + P->aw, oy + pos + 1, major ? 0x000000u : 0xFFFFFFu, major ? 70 : 45);
                if (major && i < units) {
                    int ty = pos - 10 + (i == 0 ? 10 : 0);
                    if (P->H > 0) snprintf(buf, sizeof buf, "%d", i);
                    else fmt_num(i / 10.0, buf);
                    if (ty > prev_hi + 2 && ty + 20 < end_lo) {
                        text(im, ox - 12 - text_w(buf, 2), oy + ty, buf, C_TEXT, 2);
                        prev_hi = ty + 20;
                    }
                }
            }
        }
    }
    /* frame */
    fill(im, NULL, ox - 1, oy - 1, ox + P->aw + 1, oy, C_TEXT, 256);
    fill(im, NULL, ox - 1, oy + P->ah, ox + P->aw + 1, oy + P->ah + 1, C_TEXT, 256);
    fill(im, NULL, ox - 1, oy, ox, oy + P->ah, C_TEXT, 256);
    fill(im, NULL, ox + P->aw, oy, ox + P->aw + 1, oy + P->ah, C_TEXT, 256);
}

/* Screen polygon of a face copy (offset a, b after the wrap shift). */
static void face_screen(const panel *P, const uvface *f, double su, double sv, int a, int b, double *xy) {
    int k, ox = P->x + RULE_L, oy = P->y + HEAD_H + RULE_T;
    for (k = 0; k < f->n; k++) {
        xy[2 * k] = ox + (f->uv[2 * k] + su - a) * P->aw;
        xy[2 * k + 1] = oy + (f->uv[2 * k + 1] + sv - b) * P->ah;
    }
}

typedef struct lrect {
    int x0, y0, x1, y1;
} lrect;

static void draw_faces(rn_image *im, const panel *P, uvface *uf, int nf, island *isl, int nisl, const plob_result *r, int obj) {
    int pass, i, a, b, k, nl = 0;
    int ox = P->x + RULE_L, oy = P->y + HEAD_H + RULE_T;
    double xy[128];
    clip area;
    lrect *labels = (lrect *)malloc(sizeof(lrect) * (size_t)(nisl + 1));
    area.x0 = ox;
    area.y0 = oy;
    area.x1 = ox + P->aw;
    area.y1 = oy + P->ah;
    /* fills: shared (blue), then selected (red) on top */
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < nf; i++) {
            double su, sv;
            int ni, nj;
            fillctx fc;
            if (uf[i].tex != P->tex || uf[i].n > 64 || uf[i].rep) continue; /* listed below the area */
            if (pass == 0 ? !uf[i].shared || uf[i].selected : !uf[i].selected) continue;
            fc.im = im;
            fc.col = pass ? C_SEL : C_SHARED;
            fc.a = pass ? 120 : 72;
            wrap_range(&uf[i], &su, &sv, &ni, &nj);
            for (a = 0; a <= ni; a++)
                for (b = 0; b <= nj; b++) {
                    face_screen(P, &uf[i], su, sv, a, b, xy);
                    scan_poly(xy, uf[i].n, &area, span_fill, &fc);
                }
        }
    /* outlines: a dark halo, then the line; selected faces last */
    for (pass = 0; pass < 3; pass++)
        for (i = 0; i < nf; i++) {
            double su, sv;
            int ni, nj;
            if (uf[i].tex != P->tex || uf[i].n > 64) continue;
            if (pass == 2 && !uf[i].selected) continue;
            wrap_range(&uf[i], &su, &sv, &ni, &nj);
            for (a = 0; a <= ni; a++)
                for (b = 0; b <= nj; b++) {
                    face_screen(P, &uf[i], su, sv, a, b, xy);
                    for (k = 0; k < uf[i].n; k++) {
                        const double *p = xy + 2 * k, *q = xy + 2 * ((k + 1) % uf[i].n);
                        if (pass == 0) line(im, &area, p[0], p[1], q[0], q[1], 0x101010u, 3);
                        else line(im, &area, p[0], p[1], q[0], q[1], pass == 2 ? C_EDGE_SEL : C_EDGE, 1);
                    }
                }
        }
    /* island labels: tag, normal direction, repeats, shared; skipped where they would overlap */
    for (i = 0; i < nisl; i++) {
        const island *is = &isl[i];
        const uvface *f = &uf[is->best];
        char buf[160], dir[8] = "";
        double cx = 0, cy = 0, su, sv, nx = fabs(is->normal[0]), ny = fabs(is->normal[1]), nz = fabs(is->normal[2]);
        int ni, nj, x, y, w, h, tries, len = 0;
        if (is->tex != P->tex || repeats(is->lo, is->hi)) continue;
        if (nx + ny + nz > 0) {
            int ax = nx >= ny && nx >= nz ? 0 : ny >= nz ? 1 : 2;
            snprintf(dir, sizeof dir, "%c%c", is->normal[ax] >= 0 ? '+' : '-', "xyz"[ax]);
        }
        if (is->tag >= 0) len += snprintf(buf + len, sizeof buf - (size_t)len, "%s ", plob_result_tag_name(r, is->tag));
        len += snprintf(buf + len, sizeof buf - (size_t)len, "%s", dir);
        if (is->nfaces > 1) len += snprintf(buf + len, sizeof buf - (size_t)len, " (%d)", is->nfaces);
        if (is->shared) snprintf(buf + len, sizeof buf - (size_t)len, "\nshared");
        wrap_range(f, &su, &sv, &ni, &nj);
        for (k = 0; k < f->n; k++) {
            cx += f->uv[2 * k] + su;
            cy += f->uv[2 * k + 1] + sv;
        }
        cx /= f->n;
        cy /= f->n;
        cx -= floor(cx);
        cy -= floor(cy);
        w = text_w(buf, 2);
        h = 10 * 2;
        for (k = 0; buf[k]; k++) h += buf[k] == '\n' ? 20 : 0;
        x = ox + (int)floor(cx * P->aw + 0.5) - w / 2;
        y = oy + (int)floor(cy * P->ah + 0.5) - h / 2;
        (void)obj;
        for (tries = 0; tries < 3; tries++) {
            int hit = 0, j;
            if (x < ox + 2) x = ox + 2;
            if (y < oy + 2) y = oy + 2;
            if (x + w > ox + P->aw - 2) x = ox + P->aw - 2 - w;
            if (y + h > oy + P->ah - 2) y = oy + P->ah - 2 - h;
            for (j = 0; j < nl; j++)
                if (x - 4 < labels[j].x1 && x + w + 4 > labels[j].x0 && y - 3 < labels[j].y1 && y + h + 2 > labels[j].y0) hit = 1;
            if (!hit) {
                text_box(im, &area, x, y, buf, is->selected ? 0x8A1A00u : C_TEXT, 0xFFFFFFu, 200, 2);
                labels[nl].x0 = x - 3;
                labels[nl].y0 = y - 2;
                labels[nl].x1 = x + w + 3;
                labels[nl].y1 = y + h + 1;
                nl++;
                break;
            }
            y += h + 6; /* try just below (twins of mirrored UVs) */
        }
    }
    free(labels);
}

/* "wall -y  1 face  2.5 x 2.5 repeats  pixels [...]  selected" */
static void print_rect(char *buf, size_t n, const panel *P, const double *lo, const double *hi);

static void island_line(char *buf, size_t n, const panel *P, const island *is, const plob_result *r) {
    char dir[8] = "", rect[160], a1[32], a2[32];
    double nx = fabs(is->normal[0]), ny = fabs(is->normal[1]), nz = fabs(is->normal[2]);
    if (nx + ny + nz > 0) {
        int ax = nx >= ny && nx >= nz ? 0 : ny >= nz ? 1 : 2;
        snprintf(dir, sizeof dir, "%c%c", is->normal[ax] >= 0 ? '+' : '-', "xyz"[ax]);
    }
    fmt_num(is->hi[0] - is->lo[0], a1);
    fmt_num(is->hi[1] - is->lo[1], a2);
    print_rect(rect, sizeof rect, P, is->lo, is->hi);
    snprintf(buf, n, "  %s%s%s  %d face%s  %s x %s repeats  %s%s", is->tag >= 0 ? plob_result_tag_name(r, is->tag) : "", is->tag >= 0 ? " " : "", dir,
             is->nfaces, is->nfaces == 1 ? "" : "s", a1, a2, rect, is->selected ? "  selected" : "");
}

/* ------------------------------------------------------------------ the command */

static void face_normal(const plob_mesh *m, int f, double *n) {
    int k, s = m->face_start[f], c = m->face_size[f];
    n[0] = n[1] = n[2] = 0;
    for (k = 0; k < c; k++) { /* Newell */
        const double *a = m->positions + 3 * m->face_verts[s + k], *b = m->positions + 3 * m->face_verts[s + (k + 1) % c];
        n[0] += (a[1] - b[1]) * (a[2] + b[2]);
        n[1] += (a[2] - b[2]) * (a[0] + b[0]);
        n[2] += (a[0] - b[0]) * (a[1] + b[1]);
    }
}

static double uv_area(const uvface *f) {
    double a = 0;
    int k;
    for (k = 0; k < f->n; k++) {
        const double *p = f->uv + 2 * k, *q = f->uv + 2 * ((k + 1) % f->n);
        a += p[0] * q[1] - q[0] * p[1];
    }
    return fabs(a) * 0.5;
}

static void print_rect(char *buf, size_t n, const panel *P, const double *lo, const double *hi) {
    char a[32], b[32], c[32], d[32];
    if (P->W > 0 && P->H > 0) {
        fmt_num(lo[0] * P->W, a);
        fmt_num(lo[1] * P->H, b);
        fmt_num(hi[0] * P->W, c);
        fmt_num(hi[1] * P->H, d);
        snprintf(buf, n, "pixels [%s, %s, %s, %s]", a, b, c, d);
    } else {
        snprintf(buf, n, "rect [%.4g, %.4g, %.4g, %.4g]", lo[0] + 0.0, lo[1] + 0.0, hi[0] + 0.0, hi[1] + 0.0);
    }
}

int cmd_uv(int argc, char **argv) {
    const char *file = NULL, *outp = NULL;
    int at = PLOB_ALL_STEPS, i, k, rc = 0, failed = 0;
    plob_program *p;
    plob_result *r;
    plob_mesh m;
    plob_tris t;
    texset ts;
    double *cuv;
    uvface *uf;
    island *isl;
    int *island_of, nf = 0, nisl = 0, nnouv = 0, cur, npanels = 0, cols, cellw = 0, cellh = 0, W, H, title_h = 40, foot_h;
    panel *P;
    rn_image im;
    char out[1024], title[512], footer[4096], fbuf[4096];
    size_t fl = 0;
    for (i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) outp = argv[++i];
        else if (!strcmp(argv[i], "--at") && i + 1 < argc) at = atoi(argv[++i]);
        else if (argv[i][0] == '-') {
            fprintf(stderr, "plob: unknown option %s\n", argv[i]);
            file = NULL;
            break;
        } else file = argv[i];
    }
    if (!file) {
        fprintf(stderr, "usage: plob uv FILE [--at STEP] [-o OUT.png]\n");
        return 2;
    }
    p = load_program(file);
    if (!p) return 1;
    r = plob_run(p, at);
    for (k = 0; k < plob_result_diag_count(r); k++) {
        const plob_diag *d = plob_result_diag(r, k);
        if (d->severity == PLOB_ERROR) print_diag(stdout, file, d, p);
    }
    footer[0] = 0;
    if (!plob_result_ok(r)) {
        int ran = plob_result_steps_run(r);
        failed = 1;
        plob_result_free(r);
        r = plob_run(p, ran);
        fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "showing the state before step %d, which failed (see plob check)\n", ran + 1);
    }
    cur = plob_result_current_object(r);
    memset(&m, 0, sizeof m);
    memset(&t, 0, sizeof t);
    if (cur >= 0) {
        plob_result_object_mesh(r, cur, &m);
        plob_result_object_tris(r, cur, &t);
    }
    texset_load(&ts, r, file, NULL);
    cuv = face_corner_uvs(&m, &t);
    uf = (uvface *)calloc((size_t)m.nfaces + 1, sizeof(uvface));
    island_of = (int *)calloc((size_t)m.nfaces + 1, sizeof(int));
    for (i = 0; i < m.nfaces; i++) {
        uvface *f;
        plob_material mt;
        if (!(m.face_flags[i] & PLOB_FACE_HAS_UV)) {
            nnouv++;
            continue;
        }
        mt = plob_result_material(r, m.face_material[i]);
        f = &uf[nf++];
        f->face = i;
        f->tex = mt.texture_index >= 0 && mt.texture_index < ts.n ? mt.texture_index : -1;
        f->selected = m.selection_kind == PLOB_FACE && m.face_selected[i];
        f->n = m.face_size[i];
        f->uv = cuv + 2 * m.face_start[i];
        for (k = 0; k < f->n; k++) {
            int c;
            for (c = 0; c < 2; c++) {
                if (!k || f->uv[2 * k + c] < f->lo[c]) f->lo[c] = f->uv[2 * k + c];
                if (!k || f->uv[2 * k + c] > f->hi[c]) f->hi[c] = f->uv[2 * k + c];
            }
        }
    }
    find_islands(&m, uf, nf, island_of);
    /* islands */
    isl = (island *)calloc((size_t)nf + 1, sizeof(island));
    {
        int *idx = (int *)malloc(sizeof(int) * (size_t)(nf + 1));
        for (i = 0; i < nf; i++) idx[i] = -1;
        for (i = 0; i < nf; i++) {
            int root = island_of[i], c, tg;
            island *is;
            double fn[3], ar;
            if (idx[root] < 0) {
                idx[root] = nisl;
                is = &isl[nisl++];
                is->first = i;
                is->tex = uf[i].tex;
                is->best = i;
                is->best_area = -1;
                is->tag = -1;
                for (c = 0; c < 2; c++) {
                    is->lo[c] = uf[i].lo[c];
                    is->hi[c] = uf[i].hi[c];
                }
                for (tg = 0; tg < plob_result_tag_count(r); tg++)
                    if (plob_result_object_face_has_tag(r, cur, uf[i].face, tg)) {
                        is->tag = tg;
                        break;
                    }
            }
            is = &isl[idx[root]];
            uf[i].island = idx[root];
            is->nfaces++;
            is->selected |= uf[i].selected;
            for (c = 0; c < 2; c++) {
                if (uf[i].lo[c] < is->lo[c]) is->lo[c] = uf[i].lo[c];
                if (uf[i].hi[c] > is->hi[c]) is->hi[c] = uf[i].hi[c];
            }
            face_normal(&m, uf[i].face, fn);
            for (c = 0; c < 3; c++) is->normal[c] += fn[c];
            if (is->tag >= 0 && !plob_result_object_face_has_tag(r, cur, uf[i].face, is->tag)) is->tag = -1;
            ar = uv_area(&uf[i]);
            if (ar > is->best_area) {
                is->best_area = ar;
                is->best = i;
            }
        }
        free(idx);
    }
    for (i = 0; i < nf; i++) uf[i].rep = repeats(isl[uf[i].island].lo, isl[uf[i].island].hi);

    /* panels: each used texture in declaration order, then faces without a texture */
    P = (panel *)calloc((size_t)ts.n + 2, sizeof(panel));
    for (k = 0; k <= ts.n; k++) {
        int tex = k < ts.n ? k : -1, n = 0, ns = 0;
        panel *pa;
        for (i = 0; i < nf; i++)
            if (uf[i].tex == tex) {
                n++;
                ns += uf[i].selected;
            }
        if (!n) continue;
        pa = &P[npanels++];
        pa->tex = tex;
        pa->nfaces = n;
        pa->nsel = ns;
        if (tex >= 0) {
            const tex_entry *te = &ts.t[tex];
            pa->W = te->info.width > 0 ? te->info.width : te->placeholder ? 0 : te->img.w;
            pa->H = te->info.height > 0 ? te->info.height : te->placeholder ? 0 : te->img.h;
        }
        if (pa->W > 0 && pa->H > 0) {
            int big = pa->W > pa->H ? pa->W : pa->H;
            if (big <= AREA_MAX) {
                int zoom = AREA_MAX / big;
                pa->aw = pa->W * zoom;
                pa->ah = pa->H * zoom;
            } else {
                pa->aw = (int)((long)pa->W * AREA_MAX / big);
                pa->ah = (int)((long)pa->H * AREA_MAX / big);
            }
            if (pa->aw < 96) pa->aw = 96;
            if (pa->ah < 96) pa->ah = 96;
        } else {
            pa->aw = pa->ah = 640;
        }
        find_overlaps(uf, nf, tex, pa->W > 0 ? (pa->W < 64 ? 64 : pa->W > 1024 ? 1024 : pa->W) : 256,
                      pa->H > 0 ? (pa->H < 64 ? 64 : pa->H > 1024 ? 1024 : pa->H) : 256);
    }
    for (i = 0; i < nf; i++) isl[uf[i].island].shared |= uf[i].shared;
    for (k = 0; k < npanels; k++) {
        panel *pa = &P[k];
        for (i = 0; i < nisl; i++)
            if (isl[i].tex == pa->tex) {
                pa->nislands++;
                pa->nshared += isl[i].shared;
                pa->ntiled += isl[i].hi[0] - isl[i].lo[0] > 1.0 + 1e-9 || isl[i].hi[1] - isl[i].lo[1] > 1.0 + 1e-9;
            }
    }

    /* text report */
    {
        char objname[200] = "";
        if (plob_result_object_count(r) > 1 && cur >= 0) snprintf(objname, sizeof objname, " object '%s'", plob_result_object(r, cur).name);
        printf("%s%s: %d faces with UVs, %d without\n", file, objname, nf, nnouv);
    }
    for (k = 0; k < npanels; k++) {
        panel *pa = &P[k];
        int shown = 0;
        if (pa->tex >= 0) {
            const tex_entry *te = &ts.t[pa->tex];
            printf("texture '%s' (%s%s, %dx%d px): %d faces in %d islands\n", te->info.name, te->info.file ? te->path : "baked: ", te->info.file ? "" : te->path,
                   pa->W, pa->H, pa->nfaces, pa->nislands);
        } else printf("no texture (UV 0..1): %d faces in %d islands\n", pa->nfaces, pa->nislands);
        for (i = 0; i < nisl; i++) {
            const island *is = &isl[i];
            char rect[160], dir[8] = "";
            double nx = fabs(is->normal[0]), ny = fabs(is->normal[1]), nz = fabs(is->normal[2]);
            if (is->tex != pa->tex) continue;
            if (shown++ >= 60) {
                printf("  ...\n");
                break;
            }
            if (nx + ny + nz > 0) {
                int ax = nx >= ny && nx >= nz ? 0 : ny >= nz ? 1 : 2;
                snprintf(dir, sizeof dir, "%c%c", is->normal[ax] >= 0 ? '+' : '-', "xyz"[ax]);
            }
            print_rect(rect, sizeof rect, pa, is->lo, is->hi);
            printf("  %-3s %-12s %3d face%s  %s%s%s\n", dir, is->tag >= 0 ? plob_result_tag_name(r, is->tag) : "", is->nfaces, is->nfaces == 1 ? " " : "s", rect,
                   is->selected ? "  selected" : "", is->shared ? "  shared" : "");
        }
    }

    /* panel headers */
    for (k = 0; k < npanels; k++) {
        panel *pa = &P[k];
        const tex_entry *te = pa->tex >= 0 ? &ts.t[pa->tex] : NULL;
        char sel[200] = "";
        if (te)
            snprintf(pa->head[0], sizeof pa->head[0], "texture '%s'  %s%s  %dx%d px", te->info.name, te->info.file ? te->info.file : "baked",
                     te->status == TEX_NOT_BAKED ? " (not baked yet)" : te->status == TEX_MISSING ? " (MISSING)" : te->status == TEX_UNREADABLE ? " (unreadable)" : "",
                     pa->W, pa->H);
        else snprintf(pa->head[0], sizeof pa->head[0], "faces without a texture  (UV units)");
        if (pa->nsel) {
            double lo[2] = {0, 0}, hi[2] = {0, 0};
            int first = 1, c;
            char rect[160];
            for (i = 0; i < nf; i++)
                if (uf[i].tex == pa->tex && uf[i].selected) {
                    for (c = 0; c < 2; c++) {
                        if (first || uf[i].lo[c] < lo[c]) lo[c] = uf[i].lo[c];
                        if (first || uf[i].hi[c] > hi[c]) hi[c] = uf[i].hi[c];
                    }
                    first = 0;
                }
            print_rect(rect, sizeof rect, pa, lo, hi);
            snprintf(sel, sizeof sel, "   selected %d: %s", pa->nsel, rect);
        }
        snprintf(pa->head[1], sizeof pa->head[1], "%d face%s, %d island%s%s%s", pa->nfaces, pa->nfaces == 1 ? "" : "s", pa->nislands,
                 pa->nislands == 1 ? "" : "s", pa->nshared ? ", some shared" : "", sel);
        pa->nlist = pa->ntiled ? 1 + (pa->ntiled > LIST_MAX ? LIST_MAX + 1 : pa->ntiled) : 0;
    }

    /* sheet layout */
    if (!npanels) {
        P[0].tex = -2; /* an empty unit square with a message */
        P[0].aw = P[0].ah = 480;
        npanels = 1;
    }
    for (k = 0; k < npanels; k++) {
        int pw = RULE_L + P[k].aw + 24, ph = HEAD_H + RULE_T + P[k].ah + 16 + P[k].nlist * 22 + (P[k].nlist ? 8 : 0), c;
        for (c = 0; c < 2; c++)
            if (text_w(P[k].head[c], 2) + 24 > pw) pw = text_w(P[k].head[c], 2) + 24;
        if (P[k].nlist) {
            for (i = 0; i < nisl; i++) {
                char ln[320];
                if (isl[i].tex != P[k].tex || !repeats(isl[i].lo, isl[i].hi)) continue;
                island_line(ln, sizeof ln, &P[k], &isl[i], r);
                if (text_w(ln, 2) + 24 > pw) pw = text_w(ln, 2) + 24;
            }
        }
        if (pw > cellw) cellw = pw;
        if (ph > cellh) cellh = ph;
    }
    if (cellw < 560) cellw = 560;
    cols = npanels >= 2 ? 2 : 1;
    W = cols * cellw;
    {
        int n = plob_program_step_count(p), s = plob_result_steps_run(r);
        plob_step_info si = plob_program_step(p, s > 0 ? s : 1);
        char objname[200] = "";
        if (plob_result_object_count(r) > 1) snprintf(objname, sizeof objname, "  object '%s'", cur >= 0 ? plob_result_object(r, cur).name : "(empty)");
        snprintf(title, sizeof title, "%s%s   UV layout after step %d/%d%s%s (line %d)   %d faces with UVs", base_name(file), objname, s, n,
                 s > 0 ? ": " : "", s > 0 && si.op ? si.op : "", s > 0 ? si.line : 0, nf);
        if (text_w(title, 2) + 16 > W) W = text_w(title, 2) + 16;
    }
    /* footer text */
    for (k = 0; k < npanels; k++) {
        if (P[k].tex >= 0 && ts.t[P[k].tex].note[0] && fl + 300 < sizeof footer)
            fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "%s\n", ts.t[P[k].tex].note);
        if (P[k].tex >= 0 && (ts.t[P[k].tex].info.width <= 0 || ts.t[P[k].tex].info.height <= 0) && fl + 200 < sizeof footer)
            fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "texture '%s' has no declared size: rulers %s (declare size: [w, h] to use uv.fit pixels:)\n",
                                   ts.t[P[k].tex].info.name, P[k].W > 0 ? "show the image's pixels" : "are in UV units");
    }
    if (nnouv && fl + 200 < sizeof footer)
        fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "%d face%s without UVs not shown (uv.box, uv.planar, uv.fit, uv.unwrap give UVs)\n", nnouv, nnouv == 1 ? "" : "s");
    fl += (size_t)snprintf(footer + fl, sizeof footer - fl,
                           "yellow: face UV outlines   red: selected faces   blue \"shared\": UVs overlapping other faces' (mirrored or reused texture space)   "
                           "labels: tag, normal direction (+x...) and face count of each UV island   faces repeating the texture (UVs past 0..1) are listed under their panel and drawn wrapped   "
                           "rulers: texture pixels, as in uv.fit pixels: [x0, y0, x1, y1] (v down: y grows downward)");
    {
        /* wrap the footer to the sheet width */
        int maxc = (W - 16) / 12, col = 0;
        size_t o = 0, lastsp = (size_t)-1;
        for (i = 0; footer[i] && o + 2 < sizeof fbuf; i++) {
            char ch = footer[i];
            if (ch == '\n') {
                fbuf[o++] = ch;
                col = 0;
                lastsp = (size_t)-1;
                continue;
            }
            if (col >= maxc) {
                if (lastsp != (size_t)-1) {
                    fbuf[lastsp] = '\n';
                    col = (int)(o - lastsp - 1);
                } else {
                    fbuf[o++] = '\n';
                    col = 0;
                }
                lastsp = (size_t)-1;
            }
            if (ch == ' ') lastsp = o;
            fbuf[o++] = ch;
            col++;
        }
        fbuf[o] = 0;
    }
    {
        int lines = 1;
        for (i = 0; fbuf[i]; i++) lines += fbuf[i] == '\n';
        foot_h = lines * 22 + 14;
    }
    H = title_h + ((npanels + cols - 1) / cols) * cellh + foot_h;
    im.w = W;
    im.h = H;
    im.rgb = (uint8_t *)malloc((size_t)W * (size_t)H * 3);
    if (!im.rgb) {
        fprintf(stderr, "plob: out of memory\n");
        return 1;
    }
    fill(&im, NULL, 0, 0, W, H, C_BG, 256);
    text(&im, 8, 10, title, C_TEXT, 2);
    fill(&im, NULL, 0, title_h - 1, W, title_h, C_SEP, 256);
    for (k = 0; k < npanels; k++) {
        panel *pa = &P[k];
        const tex_entry *te = pa->tex >= 0 ? &ts.t[pa->tex] : NULL;
        pa->x = (k % cols) * cellw;
        pa->y = title_h + (k / cols) * cellh;
        if (k % cols) fill(&im, NULL, pa->x - 1, pa->y, pa->x + 1, pa->y + cellh, C_SEP, 256);
        if (k >= cols) fill(&im, NULL, pa->x, pa->y - 1, pa->x + cellw, pa->y + 1, C_SEP, 256);
        if (pa->tex == -2) {
            text(&im, pa->x + 12, pa->y + 12, cur >= 0 ? "no face has UVs yet" : "the current object is empty", C_TEXT, 2);
            continue;
        }
        text(&im, pa->x + 10, pa->y + 6, pa->head[0], C_TEXT, 2);
        text(&im, pa->x + 10, pa->y + 28, pa->head[1], pa->nsel ? 0x9A2A00u : C_DIM, 2);
        draw_image(&im, pa, te);
        draw_rulers(&im, pa);
        draw_faces(&im, pa, uf, nf, isl, nisl, r, cur);
        if (pa->ntiled) { /* islands that repeat the texture: listed, not labelled on the image */
            int y = pa->y + HEAD_H + RULE_T + pa->ah + 12, shown = 0;
            text(&im, pa->x + 10, y, "repeating the texture (UVs past 0..1, drawn wrapped):", C_TEXT, 2);
            for (i = 0; i < nisl; i++) {
                const island *is = &isl[i];
                char ln[320];
                if (is->tex != pa->tex || !repeats(is->lo, is->hi)) continue;
                y += 22;
                if (shown++ == LIST_MAX) {
                    snprintf(ln, sizeof ln, "  ... and %d more (see the text output)", pa->ntiled - LIST_MAX);
                    text(&im, pa->x + 10, y, ln, C_DIM, 2);
                    break;
                }
                island_line(ln, sizeof ln, pa, is, r);
                text(&im, pa->x + 10, y, ln, is->selected ? 0x9A2A00u : C_TEXT, 2);
            }
        }
    }
    {
        int y = title_h + ((npanels + cols - 1) / cols) * cellh;
        const char *s = fbuf;
        fill(&im, NULL, 0, y, W, y + 1, C_SEP, 256);
        y += 8;
        while (*s) {
            const char *e = strchr(s, '\n');
            size_t len = e ? (size_t)(e - s) : strlen(s);
            char ln[1024];
            if (len > sizeof ln - 1) len = sizeof ln - 1;
            memcpy(ln, s, len);
            ln[len] = 0;
            text(&im, 8, y, ln, C_TEXT, 2);
            y += 22;
            if (!e) break;
            s = e + 1;
        }
    }
    if (outp) snprintf(out, sizeof out, "%s", outp);
    else {
        char stem[512];
        model_stem(file, stem, sizeof stem);
        mkdir_p("out");
        if (at >= 0) snprintf(out, sizeof out, "out/%s.at%d.uv.png", stem, at);
        else snprintf(out, sizeof out, "out/%s.uv.png", stem);
    }
    if (rn_png_write(out, &im) != 0) {
        fprintf(stderr, "plob: can't write %s\n", out);
        rc = 1;
    } else printf("wrote %s\n", out);
    if (failed) rc = 1;
    free(im.rgb);
    free(P);
    free(isl);
    free(uf);
    free(island_of);
    free(cuv);
    texset_free(&ts);
    plob_result_free(r);
    plob_program_free(p);
    return rc;
}
