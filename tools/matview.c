/* plob mat render: a material's contact sheet (out/mat/NAME.png), for agents and reviewers judging a
 * material without moving a camera, after materialab's views. Six panels:
 *
 *   cube      a 1 m cube in a soft studio light (a key light at the upper left, a back light whose
 *             highlight falls on the top, a fill at the right), seen from the front-left above: the
 *             overall read, three face orientations
 *   sphere    a 1 m sphere under a sun 38 degrees up and a blue sky: every normal direction, hard
 *             light, sky reflections
 *   tiles     2 x 2 tiles straight on, under uniform light: color, pattern, repetition and seams
 *   raking    30 cm of a wall, lit 8 degrees above its surface from the upper left: relief and
 *             normal-map quality
 *   grazing   a floor to the horizon, eyes 1.6 m up, a low sun ahead: filtering in the distance and
 *             gloss at grazing angles
 *   maps      the channels as images, one tile each, as `plob mat export` writes them
 *
 * The material is evaluated once, on its reference grid capped at 1024 texels on the long side (-r N
 * sets the cap), and the views sample those maps with world-scale UVs: u and v are the position in
 * meters along the surface's tangent and bitangent divided by the tile size, so the material shows at
 * its real size. The views are ray traced per pixel (an analytic box, sphere and planes), 2 x 2
 * samples a pixel, rows spread over threads. Lookups are bilinear in a box-filtered mip pyramid,
 * trilinear, with up to 16 taps along the long axis of a sample's footprint on the surface
 * (anisotropic), so distant and grazing surfaces average instead of aliasing; normals shortened by
 * the averaging widen the specular lobe (Toksvig).
 *
 * Shading: Lambert diffuse and GGX specular (height-correlated Smith visibility, Schlick Fresnel),
 * metallic workflow (F0 = mix(0.04, baseColor, metallic), diffuse = baseColor * (1 - metallic)); a
 * key light (directional or a small sphere, whose size widens its highlight) and a gradient
 * environment (sky, horizon, ground) for ambient light and reflections (Karis's analytic environment
 * BRDF), with ambient occlusion on the environment light; ACES filmic tone curve, sRGB. The tangent
 * frame of every surface follows its UVs: tangent = +u, bitangent = up the image (-v), as the
 * library's normals are (OpenGL convention, green up).
 *
 * --node NAME shows one `let` instead: as an image in the tiles and maps panels (gray, color, or a
 * vector as red and green) and as the base color of the 3D views. A preview, not part of the format:
 * it uses libm, so pixels may differ in the last bits between platforms. */
#if !defined(_WIN32)
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#endif
#include "plob_tools.h"

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <pthread.h>
#endif

#define C_BG 0xE2E2E2u
#define C_TEXT 0x1A1A1Au
#define C_DIM 0x5A5A5Au
#define C_SEP 0x8C8C8Cu
#define PI 3.14159265358979323846
#define DEG (PI / 180)
#define GRID_CAP 1024  /* default cap of the preview grid's long side, texels */
#define MAX_ANISO 16
#define MAX_PARAMS 64

/* ------------------------------------------------------------------ small math */

static double dot3(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void set3(double *o, double x, double y, double z) {
    o[0] = x;
    o[1] = y;
    o[2] = z;
}
static void norm3(double *a) {
    double l = sqrt(dot3(a, a));
    if (l > 0) {
        a[0] /= l;
        a[1] /= l;
        a[2] /= l;
    }
}
static void cross3(const double *a, const double *b, double *o) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}
static double clamp01(double x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static double srgb_enc(double x) {
    x = clamp01(x);
    return x <= 0.0031308 ? 12.92 * x : 1.055 * pow(x, 1 / 2.4) - 0.055;
}
static double srgb_dec(double x) { return x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4); }
static double aces(double x) { /* Narkowicz's fit of the ACES filmic curve */
    if (!(x > 0)) return 0;
    x = (x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14);
    return x > 1 ? 1 : x;
}
static uint8_t to8(double x) { return (uint8_t)(clamp01(x) * 255 + 0.5); }

/* ------------------------------------------------------------------ the maps and their mips */

/* What the views sample, interleaved per texel. */
enum { TX_BASE = 0, TX_NRM = 3, TX_ROUGH = 6, TX_METAL = 7, TX_AO = 8, TX_EMIT = 9, TX_OPAC = 12, TX_NC = 13 };

typedef struct level {
    int w, h;
    float *px;
} level;
typedef struct pyramid {
    int n;
    level lv[40];
} pyramid;

/* Area average of src (sw x sh texels of nc floats) on a dw x dh grid: each output texel averages
 * the source area it covers, fractions of texels weighted by their overlap. NULL when out of memory. */
static float *box_resample(const float *src, int sw, int sh, int nc, int dw, int dh) {
    float *tmp = (float *)malloc(sizeof(float) * (size_t)dw * (size_t)sh * (size_t)nc);
    float *dst = (float *)malloc(sizeof(float) * (size_t)dw * (size_t)dh * (size_t)nc);
    double acc[16];
    int x, y, k, c;
    if (!tmp || !dst || nc > 16) {
        free(tmp);
        free(dst);
        return NULL;
    }
    for (y = 0; y < sh; y++)
        for (x = 0; x < dw; x++) {
            double a = (double)x * sw / dw, b = (double)(x + 1) * sw / dw;
            int k0 = (int)floor(a), k1 = (int)ceil(b);
            if (k1 > sw) k1 = sw;
            memset(acc, 0, sizeof acc);
            for (k = k0; k < k1; k++) {
                double w = (b < k + 1 ? b : k + 1) - (a > k ? a : k);
                const float *s = src + ((size_t)y * (size_t)sw + (size_t)k) * (size_t)nc;
                if (w <= 0) continue;
                for (c = 0; c < nc; c++) acc[c] += w * s[c];
            }
            for (c = 0; c < nc; c++) tmp[((size_t)y * (size_t)dw + (size_t)x) * (size_t)nc + (size_t)c] = (float)(acc[c] / (b - a));
        }
    for (y = 0; y < dh; y++) {
        double a = (double)y * sh / dh, b = (double)(y + 1) * sh / dh;
        int k0 = (int)floor(a), k1 = (int)ceil(b);
        if (k1 > sh) k1 = sh;
        for (x = 0; x < dw; x++) {
            memset(acc, 0, sizeof acc);
            for (k = k0; k < k1; k++) {
                double w = (b < k + 1 ? b : k + 1) - (a > k ? a : k);
                const float *s = tmp + ((size_t)k * (size_t)dw + (size_t)x) * (size_t)nc;
                if (w <= 0) continue;
                for (c = 0; c < nc; c++) acc[c] += w * s[c];
            }
            for (c = 0; c < nc; c++) dst[((size_t)y * (size_t)dw + (size_t)x) * (size_t)nc + (size_t)c] = (float)(acc[c] / (b - a));
        }
    }
    free(tmp);
    return dst;
}

/* Levels halve (rounding up) down to 1 x 1; level 0 is the evaluated grid. */
static int build_mips(pyramid *T) {
    while (T->n < 40) {
        const level *L = &T->lv[T->n - 1];
        level *N = &T->lv[T->n];
        if (L->w == 1 && L->h == 1) break;
        N->w = (L->w + 1) / 2;
        N->h = (L->h + 1) / 2;
        N->px = box_resample(L->px, L->w, L->h, TX_NC, N->w, N->h);
        if (!N->px) return -1;
        T->n++;
    }
    return 0;
}

static void free_mips(pyramid *T) {
    int i;
    for (i = 0; i < T->n; i++) free(T->lv[i].px);
    T->n = 0;
}

/* Adds k times the bilinear lookup at (u, v) to out; the tile repeats. */
static void bilerp(const level *L, double u, double v, double k, double *out) {
    double x = (u - floor(u)) * L->w - 0.5, y = (v - floor(v)) * L->h - 0.5;
    double fx0 = floor(x), fy0 = floor(y), fx = x - fx0, fy = y - fy0;
    int x0 = (int)fx0, y0 = (int)fy0, x1 = x0 + 1, y1 = y0 + 1, c;
    const float *a, *b, *d, *e;
    double w00, w10, w01, w11;
    if (x0 < 0) x0 += L->w;
    if (y0 < 0) y0 += L->h;
    if (x1 >= L->w) x1 -= L->w;
    if (y1 >= L->h) y1 -= L->h;
    a = L->px + ((size_t)y0 * (size_t)L->w + (size_t)x0) * TX_NC;
    b = L->px + ((size_t)y0 * (size_t)L->w + (size_t)x1) * TX_NC;
    d = L->px + ((size_t)y1 * (size_t)L->w + (size_t)x0) * TX_NC;
    e = L->px + ((size_t)y1 * (size_t)L->w + (size_t)x1) * TX_NC;
    w00 = (1 - fx) * (1 - fy) * k;
    w10 = fx * (1 - fy) * k;
    w01 = (1 - fx) * fy * k;
    w11 = fx * fy * k;
    for (c = 0; c < TX_NC; c++) out[c] += w00 * a[c] + w10 * b[c] + w01 * d[c] + w11 * e[c];
}

static void sample_lod(const pyramid *T, double u, double v, double lod, double k, double *out) {
    int l0;
    double f;
    if (lod <= 0) {
        bilerp(&T->lv[0], u, v, k, out);
        return;
    }
    if (lod >= T->n - 1) {
        bilerp(&T->lv[T->n - 1], u, v, k, out);
        return;
    }
    l0 = (int)lod;
    f = lod - l0;
    bilerp(&T->lv[l0], u, v, k * (1 - f), out);
    if (f > 0) bilerp(&T->lv[l0 + 1], u, v, k * f, out);
}

/* The filtered maps at (u, v) for a sample whose footprint spans (dux, dvx) and (duy, dvy) in UV:
 * the level that makes the footprint's short side about a texel, with taps along its long side. */
static void sample(const pyramid *T, double u, double v, double dux, double dvx, double duy, double dvy, double *out) {
    double w0 = T->lv[0].w, h0 = T->lv[0].h;
    double la = sqrt(dux * w0 * dux * w0 + dvx * h0 * dvx * h0), lb = sqrt(duy * w0 * duy * w0 + dvy * h0 * dvy * h0);
    double maj, mnr, mu, mv, lod;
    int n = 1, i;
    memset(out, 0, sizeof(double) * TX_NC);
    if (la >= lb) {
        maj = la;
        mnr = lb;
        mu = dux;
        mv = dvx;
    } else {
        maj = lb;
        mnr = la;
        mu = duy;
        mv = dvy;
    }
    if (!(maj < 1e7)) { /* edge on, or at the horizon: the tile's average */
        sample_lod(T, u, v, T->n, 1, out);
        return;
    }
    if (maj > 1) {
        n = mnr > 1e-9 ? (int)ceil(maj / mnr) : MAX_ANISO;
        if (n > MAX_ANISO) n = MAX_ANISO;
        if (n < 1) n = 1;
    }
    lod = maj / n > 1 ? log2(maj / n) : 0;
    if (n == 1) {
        sample_lod(T, u, v, lod, 1, out);
        return;
    }
    for (i = 0; i < n; i++) {
        double o = (i + 0.5) / n - 0.5;
        sample_lod(T, u + mu * o, v + mv * o, lod, 1.0 / n, out);
    }
}

/* ------------------------------------------------------------------ shading */

typedef struct surf {
    double base[3], tn[3]; /* tn: the tangent-space normal, unit */
    double rough, a2;      /* a2: GGX alpha squared, widened by the normals' spread (Toksvig) */
    double metal, ao, emit[3], opac;
} surf;

static void decode(const double *s, surf *m) {
    double l = sqrt(s[TX_NRM] * s[TX_NRM] + s[TX_NRM + 1] * s[TX_NRM + 1] + s[TX_NRM + 2] * s[TX_NRM + 2]), a;
    int k;
    for (k = 0; k < 3; k++) {
        m->base[k] = clamp01(s[TX_BASE + k]);
        m->emit[k] = s[TX_EMIT + k] > 0 ? s[TX_EMIT + k] : 0;
    }
    if (l > 1e-6) set3(m->tn, s[TX_NRM] / l, s[TX_NRM + 1] / l, s[TX_NRM + 2] / l);
    else set3(m->tn, 0, 0, 1);
    m->rough = s[TX_ROUGH] < 0.03 ? 0.03 : s[TX_ROUGH] > 1 ? 1 : s[TX_ROUGH];
    a = m->rough * m->rough;
    m->a2 = a * a;
    if (l < 0.9999 && l > 1e-6) m->a2 += 2 * (1 - l) / l;
    if (m->a2 > 1) m->a2 = 1;
    m->metal = clamp01(s[TX_METAL]);
    m->ao = clamp01(s[TX_AO]);
    m->opac = clamp01(s[TX_OPAC]);
}

/* The environment: a sky gradient from the horizon to the zenith, a ground below. */
typedef struct envgrad {
    double zen[3], hor[3], gnd[3];
} envgrad;

static void env_rad(const envgrad *e, const double *d, double *o) {
    int k;
    if (d[2] >= 0) {
        double t = sqrt(d[2]);
        for (k = 0; k < 3; k++) o[k] = e->hor[k] + (e->zen[k] - e->hor[k]) * t;
    } else {
        double t = 1 - exp(d[2] * 14);
        for (k = 0; k < 3; k++) o[k] = e->hor[k] + (e->gnd[k] - e->hor[k]) * t;
    }
}

/* Cosine-weighted average of the environment around n: sky and ground by how much n faces each. */
static void env_irr(const envgrad *e, const double *n, double *o) {
    double t = 0.5 + 0.5 * n[2];
    int k;
    for (k = 0; k < 3; k++) {
        double sky = e->hor[k] + (e->zen[k] - e->hor[k]) * 0.6;
        o[k] = e->gnd[k] + (sky - e->gnd[k]) * t;
    }
}

typedef struct light {
    int point;      /* a sphere at pos, else directional along dir (towards the light) */
    double dir[3], pos[3], col[3];
    double size;    /* angular radius, radians (point: the sphere's radius, meters) */
} light;

typedef struct lighting {
    light lt[3];
    int nlt;
    envgrad env;
    double exposure;
    int sun_in_sky; /* lt[0] is drawn as a disc in the background */
} lighting;

static void env_brdf(double rough, double nov, double *a, double *b) { /* Karis, mobile approximation */
    double r0 = rough * -1 + 1, r1 = rough * -0.0275 + 0.0425, r2 = rough * -0.572 + 1.04, r3 = rough * 0.022 - 0.04;
    double e = exp2(-9.28 * nov), a004 = (r0 * r0 < e ? r0 * r0 : e) * r0 + r1;
    *a = -1.04 * a004 + r2;
    *b = 1.04 * a004 + r3;
}

/* Radiance towards V of a surface at P with shading normal N and geometric normal Ng; vis: how much
 * of each light reaches P, amb: of the environment. */
static void shade(const lighting *L, const surf *m, const double *P, const double *N, const double *Ng, const double *V, const double *vis,
                  double amb, double *out) {
    double NoV = dot3(N, V), F0[3], dif[3], R[3], le[3], lb[3], li[3], hz, ea, eb, re;
    int i, k;
    if (NoV < 1e-4) NoV = 1e-4;
    for (k = 0; k < 3; k++) {
        F0[k] = 0.04 + (m->base[k] - 0.04) * m->metal;
        dif[k] = m->base[k] * (1 - m->metal);
        out[k] = 0;
    }
    for (i = 0; i < L->nlt; i++) {
        const light *l = &L->lt[i];
        double Ld[3], col[3], NoL, gl, H[3], NoH, VoH, al2, size = l->size, D, Vis, fw, q;
        if (l->point) {
            double d2, r2 = dot3(l->pos, l->pos);
            for (k = 0; k < 3; k++) Ld[k] = l->pos[k] - P[k];
            d2 = dot3(Ld, Ld);
            norm3(Ld);
            for (k = 0; k < 3; k++) col[k] = l->col[k] * r2 / d2; /* col is the irradiance at the origin */
            size = l->size / sqrt(d2);
        } else {
            memcpy(Ld, l->dir, sizeof Ld);
            memcpy(col, l->col, sizeof col);
        }
        NoL = dot3(N, Ld);
        gl = dot3(Ng, Ld);
        if (NoL <= 0 || gl <= 0 || vis[i] <= 0) continue;
        q = (gl < 0.05 ? gl / 0.05 : 1) * vis[i]; /* fades out as the light sets behind the geometric surface */
        for (k = 0; k < 3; k++) H[k] = Ld[k] + V[k];
        norm3(H);
        NoH = dot3(N, H);
        VoH = dot3(V, H);
        if (NoH < 0) NoH = 0;
        if (VoH < 0) VoH = 0;
        al2 = m->a2 + size * size; /* a light's size widens its highlight (same energy) */
        if (al2 > 1) al2 = 1;
        if (al2 < 1e-7) al2 = 1e-7;
        D = (NoH * NoH * (al2 - 1) + 1);
        D = al2 / (PI * D * D);
        Vis = 0.5 / (NoL * sqrt(NoV * NoV * (1 - al2) + al2) + NoV * sqrt(NoL * NoL * (1 - al2) + al2));
        fw = pow(1 - VoH, 5);
        for (k = 0; k < 3; k++) out[k] += col[k] * NoL * q * (dif[k] + PI * D * Vis * (F0[k] + (1 - F0[k]) * fw));
    }
    /* the environment: diffuse from its cosine-weighted average, specular from the reflected
     * direction, blurred towards the average as the surface gets rough */
    env_irr(&L->env, N, li);
    for (k = 0; k < 3; k++) R[k] = 2 * NoV * N[k] - V[k];
    norm3(R);
    env_rad(&L->env, R, le);
    env_irr(&L->env, R, lb);
    re = sqrt(sqrt(m->a2));
    env_brdf(re, NoV, &ea, &eb);
    hz = 1 + 1.2 * dot3(R, Ng); /* reflections from below the geometric surface fade (horizon occlusion) */
    hz = clamp01(hz);
    hz *= hz;
    {
        double t = clamp01(re * 1.4);
        for (k = 0; k < 3; k++) {
            double env = le[k] + (lb[k] - le[k]) * t;
            out[k] += amb * m->ao * (dif[k] * li[k] + env * (F0[k] * ea + eb) * hz) + m->emit[k];
        }
    }
}

/* ------------------------------------------------------------------ the views */

enum { P_CUBE, P_SPHERE, P_TILES, P_RAKE, P_GRAZE, P_MAPS, P_COUNT };

typedef struct camera {
    int ortho;
    double pos[3], fwd[3], right[3], up[3];
    double hw, hh; /* half the view: tangents of the half angles, or meters (ortho) */
} camera;

typedef struct panel {
    int kind;
    int x, y, w, h; /* the cell in the sheet */
    char label[128];
    camera cam;
    lighting lt;
    double rx0, ry0, rw, rh; /* P_TILES: the rectangle of the 2 x 2 tiles in the cell, pixels */
} panel;

typedef struct sheet {
    pyramid tex;
    double tile[2];
    int node, opacity; /* showing a node; the material has an opacity channel */
    double node_range[2]; /* a gray or vector node: the values shown black and white */
    int node_stretched;   /* node_range isn't 0..1 */
    double bg_lin;     /* the sheet's background, display-linear */
    panel P[P_COUNT];
    int only;          /* the one panel drawn, or -1 for all six */
    rn_image im;
} sheet;

typedef struct hit {
    double t, P[3], N[3], T[3], B[3]; /* N outward; T = +u; B = up the image (-v) */
    double u, v, su, sv;              /* UV per meter along T and along B */
} hit;

static void cam_look(camera *c, int ortho, const double *pos, const double *target, double half, double aspect) {
    static const double Z[3] = {0, 0, 1};
    int k;
    c->ortho = ortho;
    memcpy(c->pos, pos, sizeof c->pos);
    for (k = 0; k < 3; k++) c->fwd[k] = target[k] - pos[k];
    norm3(c->fwd);
    cross3(c->fwd, Z, c->right);
    norm3(c->right);
    cross3(c->right, c->fwd, c->up);
    c->hh = ortho ? half : tan(half * DEG);
    c->hw = c->hh * aspect;
}

/* The ray through (sx, sy), -1..1 across the view, y up. */
static void cam_ray(const camera *c, double sx, double sy, double *O, double *D) {
    double a = sx * c->hw, b = sy * c->hh;
    int k;
    for (k = 0; k < 3; k++) {
        if (c->ortho) {
            O[k] = c->pos[k] + a * c->right[k] + b * c->up[k];
            D[k] = c->fwd[k];
        } else {
            O[k] = c->pos[k];
            D[k] = c->fwd[k] + a * c->right[k] + b * c->up[k];
        }
    }
}

/* The cube's faces: outward normal axis and sign, the tangent (+u) and up the image (+B). Vertical
 * faces keep the image upright; the top has +v towards the front. */
static const double CUBE_T[6][3] = {{0, -1, 0}, {0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {1, 0, 0}, {1, 0, 0}};
static const double CUBE_B[6][3] = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, -1, 0}, {0, 1, 0}};

static int intersect(const sheet *S, const panel *p, const double *O, const double *D, double tmin, hit *h) {
    double W = S->tile[0], H = S->tile[1];
    int k;
    if (p->kind == P_CUBE) { /* [-0.5, 0.5]^3 */
        double t0 = -1e300, t1 = 1e300, s0 = 0, s1 = 0, sg;
        int a0 = 0, a1 = 0, ax, f;
        for (k = 0; k < 3; k++) {
            double ta, tb, sa = -1, sb = 1;
            if (fabs(D[k]) < 1e-15) {
                if (O[k] < -0.5 || O[k] > 0.5) return 0;
                continue;
            }
            ta = (-0.5 - O[k]) / D[k];
            tb = (0.5 - O[k]) / D[k];
            if (ta > tb) {
                double t = ta;
                ta = tb;
                tb = t;
                sa = 1;
                sb = -1;
            }
            if (ta > t0) {
                t0 = ta;
                a0 = k;
                s0 = sa;
            }
            if (tb < t1) {
                t1 = tb;
                a1 = k;
                s1 = sb;
            }
        }
        if (t0 > t1) return 0;
        if (t0 > tmin) {
            h->t = t0;
            ax = a0;
            sg = s0;
        } else if (t1 > tmin) {
            h->t = t1;
            ax = a1;
            sg = s1;
        } else return 0;
        for (k = 0; k < 3; k++) h->P[k] = O[k] + h->t * D[k];
        set3(h->N, 0, 0, 0);
        h->N[ax] = sg;
        f = ax * 2 + (sg > 0);
        memcpy(h->T, CUBE_T[f], sizeof h->T);
        memcpy(h->B, CUBE_B[f], sizeof h->B);
        h->u = (dot3(h->P, h->T) + 0.5) / W;
        h->v = (0.5 - dot3(h->P, h->B)) / H;
        h->su = 1 / W;
        h->sv = 1 / H;
        return 1;
    }
    if (p->kind == P_SPHERE) { /* radius 0.5 at the origin; u along the equator (seam at the back), v along meridians */
        double R = 0.5, a = dot3(D, D), b = dot3(O, D), c = dot3(O, O) - R * R, disc = b * b - a * c, sq, phi, lat, cl;
        if (disc < 0) return 0;
        sq = sqrt(disc);
        if ((-b - sq) / a > tmin) h->t = (-b - sq) / a;
        else if ((-b + sq) / a > tmin) h->t = (-b + sq) / a;
        else return 0;
        for (k = 0; k < 3; k++) {
            h->P[k] = O[k] + h->t * D[k];
            h->N[k] = h->P[k] / R;
        }
        norm3(h->N);
        phi = atan2(h->N[0], -h->N[1]);
        lat = asin(h->N[2] > 1 ? 1 : h->N[2] < -1 ? -1 : h->N[2]);
        cl = cos(lat);
        set3(h->T, cos(phi), sin(phi), 0);
        set3(h->B, -sin(lat) * sin(phi), sin(lat) * cos(phi), cl);
        h->u = R * phi / W + 0.25;
        h->v = 0.5 - R * lat / H;
        h->su = 1 / (W * (cl > 1e-4 ? cl : 1e-4));
        h->sv = 1 / H;
        return 1;
    }
    if (p->kind == P_RAKE) { /* the wall y = 0, facing -y */
        if (D[1] <= 1e-12) return 0;
        h->t = -O[1] / D[1];
        if (h->t <= tmin) return 0;
        for (k = 0; k < 3; k++) h->P[k] = O[k] + h->t * D[k];
        set3(h->N, 0, -1, 0);
        set3(h->T, 1, 0, 0);
        set3(h->B, 0, 0, 1);
        h->u = h->P[0] / W;
        h->v = -h->P[2] / H;
        h->su = 1 / W;
        h->sv = 1 / H;
        return 1;
    }
    if (p->kind == P_GRAZE) { /* the floor z = 0 */
        if (D[2] >= -1e-12) return 0;
        h->t = -O[2] / D[2];
        if (h->t <= tmin || h->t > 1e6 * sqrt(dot3(D, D))) return 0;
        for (k = 0; k < 3; k++) h->P[k] = O[k] + h->t * D[k];
        set3(h->N, 0, 0, 1);
        set3(h->T, 1, 0, 0);
        set3(h->B, 0, 1, 0);
        h->u = h->P[0] / W;
        h->v = -h->P[1] / H;
        h->su = 1 / W;
        h->sv = 1 / H;
        return 1;
    }
    return 0;
}

/* The UV step from h to where a neighbouring ray meets h's tangent plane. */
static void footprint(const hit *h, const double *O, const double *D, double *du, double *dv) {
    double den = dot3(D, h->N), t, dP[3];
    int k;
    if (fabs(den) < 1e-12) {
        *du = *dv = 1e9;
        return;
    }
    t = (dot3(h->P, h->N) - dot3(O, h->N)) / den;
    if (t < 0) {
        *du = *dv = 1e9;
        return;
    }
    for (k = 0; k < 3; k++) dP[k] = O[k] + t * D[k] - h->P[k];
    *du = dot3(dP, h->T) * h->su;
    *dv = -dot3(dP, h->B) * h->sv;
}

static void background(const panel *p, const double *Din, double sy, double *out) {
    double D[3];
    memcpy(D, Din, sizeof D);
    norm3(D);
    if (p->kind == P_CUBE) { /* a studio sweep, lighter at the top */
        double g = 0.10 + 0.16 * clamp01(0.5 + 0.5 * sy);
        set3(out, g, g, g * 1.02);
        return;
    }
    env_rad(&p->lt.env, D, out);
    if (p->lt.sun_in_sky) {
        double c = dot3(D, p->lt.lt[0].dir), k;
        if (c > cos(0.7 * DEG)) k = 60;
        else k = 3 * pow(c > 0 ? c : 0, 2000) + 0.4 * pow(c > 0 ? c : 0, 120);
        out[0] += k * p->lt.lt[0].col[0] / 3;
        out[1] += k * p->lt.lt[0].col[1] / 3;
        out[2] += k * p->lt.lt[0].col[2] / 3;
    }
}

/* How much light from direction Ld gets to P through the shape's see-through parts. */
static double transmission(const sheet *S, const panel *p, const double *P, const double *Ld) {
    double O[3], tm = 1, s[TX_NC];
    hit h;
    int n;
    memcpy(O, P, sizeof O);
    for (n = 0; n < 4 && tm > 0.01 && intersect(S, p, O, Ld, 1e-6, &h); n++) {
        memset(s, 0, sizeof s);
        sample_lod(&S->tex, h.u, h.v, 2, 1, s);
        tm *= 1 - clamp01(s[TX_OPAC]);
        memcpy(O, h.P, sizeof O);
    }
    return tm;
}

/* Radiance along a ray; (Ox, Dx) and (Oy, Dy) are the rays half a pixel over, for the footprint. */
static void trace(const sheet *S, const panel *p, const double *O, const double *D, const double *Ox, const double *Dx, const double *Oy,
                  const double *Dy, double sy, double tmin, int depth, double *out) {
    hit h;
    double s[TX_NC], dux, dvx, duy, dvy, V[3], N[3], Ng[3], vis[3] = {1, 1, 1}, amb = 1;
    surf m;
    int k;
    if (!intersect(S, p, O, D, tmin, &h)) {
        background(p, D, sy, out);
        return;
    }
    footprint(&h, Ox, Dx, &dux, &dvx);
    footprint(&h, Oy, Dy, &duy, &dvy);
    sample(&S->tex, h.u, h.v, dux, dvx, duy, dvy, s);
    decode(s, &m);
    for (k = 0; k < 3; k++) {
        V[k] = -D[k];
        N[k] = h.T[k] * m.tn[0] + h.B[k] * m.tn[1] + h.N[k] * m.tn[2];
        Ng[k] = h.N[k];
    }
    norm3(V);
    norm3(N);
    if (dot3(V, Ng) < 0) { /* the inside of the far side, through a see-through front: in its shadow */
        int i;
        for (k = 0; k < 3; k++) {
            N[k] = -N[k];
            Ng[k] = -Ng[k];
        }
        for (i = 0; i < p->lt.nlt; i++) {
            const light *l = &p->lt.lt[i];
            double Ld[3];
            for (k = 0; k < 3; k++) Ld[k] = l->point ? l->pos[k] - h.P[k] : l->dir[k];
            norm3(Ld);
            vis[i] = transmission(S, p, h.P, Ld);
        }
        amb = 0.3;
    }
    {
        double nv = dot3(N, V); /* keep the shading normal facing the eye */
        if (nv < 0.02)
            for (k = 0; k < 3; k++) N[k] += V[k] * (0.02 - nv);
        norm3(N);
    }
    shade(&p->lt, &m, h.P, N, Ng, V, vis, amb, out);
    if (S->opacity && m.opac < 0.999 && depth < 3) {
        double behind[3];
        trace(S, p, O, D, Ox, Dx, Oy, Dy, sy, h.t + 1e-6, depth + 1, behind);
        for (k = 0; k < 3; k++) out[k] = out[k] * m.opac + behind[k] * (1 - m.opac);
    }
}

/* One sample of a panel at (fx, fy) pixels from its corner: display-linear 0..1. */
static void pixel_sample(const sheet *S, const panel *p, double fx, double fy, double *out) {
    int k;
    if (p->kind == P_TILES) {
        double u = (fx - p->rx0) / p->rw * 2, v = (fy - p->ry0) / p->rh * 2, s[TX_NC];
        surf m;
        if (u < 0 || v < 0 || u >= 2 || v >= 2) {
            set3(out, S->bg_lin, S->bg_lin, S->bg_lin);
            return;
        }
        sample(&S->tex, u, v, 1 / p->rw, 0, 0, 1 / p->rh, s);
        decode(s, &m);
        for (k = 0; k < 3; k++) {
            /* light from the eye: the base color times the ambient occlusion and the normal's
             * facing; a node as it is */
            double c = S->node ? m.base[k] : m.base[k] * m.ao * (m.tn[2] > 0 ? m.tn[2] : 0) + m.emit[k];
            if (S->opacity && !S->node) { /* over a checker */
                double ck = ((int)floor(u * 8) + (int)floor(v * 8)) & 1 ? 0.35 : 0.65;
                c = c * m.opac + ck * (1 - m.opac);
            }
            out[k] = clamp01(c);
        }
        return;
    }
    {
        double sx = 2 * fx / p->w - 1, sy = 1 - 2 * fy / p->h, O[3], D[3], Ox[3], Dx[3], Oy[3], Dy[3], c[3];
        cam_ray(&p->cam, sx, sy, O, D);
        cam_ray(&p->cam, sx + 1.0 / p->w, sy, Ox, Dx); /* half a pixel: the spacing of the samples */
        cam_ray(&p->cam, sx, sy - 1.0 / p->h, Oy, Dy);
        trace(S, p, O, D, Ox, Dx, Oy, Dy, sy, 1e-9, 0, c);
        for (k = 0; k < 3; k++) out[k] = aces(c[k] * p->lt.exposure);
    }
}

static void render_row(sheet *S, const panel *p, int y) {
    static const double off[2] = {0.25, 0.75};
    int x, i, j, k;
    for (x = 0; x < p->w; x++) {
        double acc[3] = {0, 0, 0}, c[3];
        uint8_t *px = S->im.rgb + ((size_t)(p->y + y) * (size_t)S->im.w + (size_t)(p->x + x)) * 3;
        for (j = 0; j < 2; j++)
            for (i = 0; i < 2; i++) {
                pixel_sample(S, p, x + off[i], y + off[j], c);
                for (k = 0; k < 3; k++) acc[k] += c[k];
            }
        for (k = 0; k < 3; k++) px[k] = to8(srgb_enc(acc[k] / 4));
    }
}

/* ------------------------------------------------------------------ threads over rows */

typedef struct rjob {
    sheet *S;
    int kinds[P_COUNT], nk, next, total;
#if !defined(_WIN32)
    pthread_mutex_t lock;
#endif
} rjob;

static void *rworker(void *arg) {
    rjob *j = (rjob *)arg;
    for (;;) {
        int r, q;
#if !defined(_WIN32)
        pthread_mutex_lock(&j->lock);
#endif
        r = j->next;
        j->next += 2;
#if !defined(_WIN32)
        pthread_mutex_unlock(&j->lock);
#endif
        if (r >= j->total) return NULL;
        for (q = r; q < r + 2 && q < j->total; q++) {
            int row = q, i;
            for (i = 0; i < j->nk; i++) {
                const panel *p = &j->S->P[j->kinds[i]];
                if (row < p->h) {
                    render_row(j->S, p, row);
                    break;
                }
                row -= p->h;
            }
        }
    }
}

static void render_panels(sheet *S, int nthreads) {
    rjob j;
    int i;
    memset(&j, 0, sizeof j);
    j.S = S;
    for (i = 0; i < P_COUNT; i++)
        if (i != P_MAPS && (S->only < 0 || i == S->only)) {
            j.kinds[j.nk++] = i;
            j.total += S->P[i].h;
        }
#if defined(_WIN32)
    (void)nthreads;
    rworker(&j);
#else
    if (nthreads <= 1) rworker(&j);
    else {
        pthread_t th[256];
        int started = 0;
        pthread_mutex_init(&j.lock, NULL);
        for (i = 1; i < nthreads && i < 256; i++)
            if (pthread_create(&th[started], NULL, rworker, &j) == 0) started++;
        rworker(&j);
        for (i = 0; i < started; i++) pthread_join(th[i], NULL);
        pthread_mutex_destroy(&j.lock);
    }
#endif
}

/* ------------------------------------------------------------------ drawing on the sheet */

static void put(rn_image *im, int x, int y, uint32_t col, int a) { /* a 0..256 */
    uint8_t *p;
    if (x < 0 || y < 0 || x >= im->w || y >= im->h) return;
    p = im->rgb + ((size_t)y * (size_t)im->w + (size_t)x) * 3;
    p[0] = (uint8_t)((p[0] * (256 - a) + (int)((col >> 16) & 255) * a + 128) >> 8);
    p[1] = (uint8_t)((p[1] * (256 - a) + (int)((col >> 8) & 255) * a + 128) >> 8);
    p[2] = (uint8_t)((p[2] * (256 - a) + (int)(col & 255) * a + 128) >> 8);
}

static void fill(rn_image *im, int x0, int y0, int x1, int y1, uint32_t col, int a) {
    int x, y;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++) put(im, x, y, col, a);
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

static void label_box(rn_image *im, int x, int y, const char *s, int sc) {
    int pad = sc + 1;
    fill(im, x - pad, y + sc - pad, x + text_w(s, sc) + pad, y + 10 * sc - sc + pad, C_BG, 215);
    rn_text(im, x, y, s, C_TEXT, sc);
}

/* Breaks s into lines of at most maxc characters at spaces; malloc'd. */
static char *wrap(const char *s, int maxc) {
    size_t n = strlen(s), i, o = 0, sp = (size_t)-1;
    char *out = (char *)malloc(n * 2 + 2);
    int col = 0;
    if (!out) return NULL;
    if (maxc < 8) maxc = 8;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (c == '\n') {
            out[o++] = c;
            col = 0;
            sp = (size_t)-1;
            continue;
        }
        if (col >= maxc) {
            if (sp != (size_t)-1 && (int)(o - sp) < maxc) {
                out[sp] = '\n';
                col = (int)(o - sp - 1);
            } else {
                out[o++] = '\n';
                col = 0;
            }
            sp = (size_t)-1;
        }
        if (c == ' ') sp = o;
        out[o++] = c;
        col++;
    }
    out[o] = 0;
    return out;
}

static int count_lines(const char *s) {
    int n = 1;
    for (; *s; s++) n += *s == '\n';
    return n;
}

static void draw_lines(rn_image *im, int x, int y, const char *s, uint32_t col, int sc) {
    int ln = 0;
    while (*s) {
        const char *e = strchr(s, '\n');
        size_t len = e ? (size_t)(e - s) : strlen(s);
        char buf[1024];
        if (len > sizeof buf - 1) len = sizeof buf - 1;
        memcpy(buf, s, len);
        buf[len] = 0;
        rn_text(im, x, y + ln * 11 * sc, buf, col, sc);
        ln++;
        if (!e) break;
        s = e + 1;
    }
}

/* printf at buf + *len, keeping *len inside the buffer when the text is cut. */
static void cat_f(char *buf, size_t size, size_t *len, const char *fmt, ...) {
    va_list ap;
    int n;
    if (*len + 1 >= size) return;
    va_start(ap, fmt);
    n = vsnprintf(buf + *len, size - *len, fmt, ap);
    va_end(ap);
    if (n > 0) *len = *len + (size_t)n < size ? *len + (size_t)n : size - 1;
}

/* A length in meters as people write it: 2 m, 30 cm, 1.95 mm. */
static void fmt_len(char *buf, size_t n, double m) {
    double a = fabs(m);
    if (a >= 1 || a == 0) snprintf(buf, n, "%g m", m);
    else if (a >= 0.01) snprintf(buf, n, "%.3g cm", m * 100);
    else snprintf(buf, n, "%.3g mm", m * 1000);
}

/* A channel on the 8-bit scale `plob mat export` writes it; a node as the tiles panel shows it.
 * range: black and white of the height channel, or of a gray or vector node. */
static void map_rgb(int ch, const double *v, int nc, const double *range, uint8_t *rgb) {
    int k;
    for (k = 0; k < 3; k++) {
        double x = v[k < nc ? k : 0];
        if (ch == PLOB_CH_NODE) {
            if (nc == 2 && k == 2) rgb[k] = 0;
            else rgb[k] = to8(nc == 3 ? srgb_enc(x) : (x - range[0]) / (range[1] - range[0]));
        } else if (ch == PLOB_CH_BASECOLOR) rgb[k] = to8(srgb_enc(x));
        else if (ch == PLOB_CH_NORMAL) rgb[k] = to8(x * 0.5 + 0.5);
        else if (ch == PLOB_CH_ANISOTROPY_DIRECTION) rgb[k] = k == 2 ? 0 : to8(x * 0.5 + 0.5);
        else if (ch == PLOB_CH_HEIGHT) rgb[k] = to8((x - range[0]) / (range[1] - range[0]));
        else rgb[k] = to8(x);
    }
}

/* One tile of a channel at tw x th into the sheet at (x0, y0), with a frame. */
static void draw_thumb(rn_image *im, const float *src, int w, int h, int nc, int ch, const double *range, int x0, int y0, int tw, int th) {
    float *t = box_resample(src, w, h, nc, tw, th);
    int x, y, k;
    if (!t) return;
    for (y = 0; y < th; y++)
        for (x = 0; x < tw; x++) {
            double v[3] = {0, 0, 0};
            uint8_t rgb[3];
            for (k = 0; k < nc && k < 3; k++) v[k] = t[((size_t)y * (size_t)tw + (size_t)x) * (size_t)nc + (size_t)k];
            map_rgb(ch, v, nc, range, rgb);
            put(im, x0 + x, y0 + y, ((uint32_t)rgb[0] << 16) | ((uint32_t)rgb[1] << 8) | rgb[2], 256);
        }
    fill(im, x0 - 1, y0 - 1, x0 + tw + 1, y0, C_SEP, 256);
    fill(im, x0 - 1, y0 + th, x0 + tw + 1, y0 + th + 1, C_SEP, 256);
    fill(im, x0 - 1, y0, x0, y0 + th, C_SEP, 256);
    fill(im, x0 + tw, y0, x0 + tw + 1, y0 + th, C_SEP, 256);
    free(t);
}

/* The largest tw x th of the tile's aspect inside aw x ah. */
static void fit_tile(const double *tile, int aw, int ah, int *tw, int *th) {
    double s = aw / tile[0];
    if (tile[1] * s > ah) s = ah / tile[1];
    *tw = (int)(tile[0] * s);
    *th = (int)(tile[1] * s);
    if (*tw < 1) *tw = 1;
    if (*th < 1) *th = 1;
}

static void draw_maps(sheet *S, const panel *p, const plob_mat *m, const plob_mat_eval *e, int w, int h, const plob_mat_info *info,
                      const char *node, const char *stats) {
    int list[PLOB_CH_COUNT], n = 0, k, cols, rows, top = p->y + 34, sw, sh, sc = 2;
    if (node) {
        char *st = wrap(stats, (p->w - 24) / 12);
        int nc, tw, th, sl = st ? count_lines(st) : 0;
        const float *v = plob_mat_channel(e, PLOB_CH_NODE, &nc);
        fit_tile(S->tile, p->w - 24, p->h - 34 - 12 - sl * 22, &tw, &th);
        if (v) draw_thumb(&S->im, v, w, h, nc, PLOB_CH_NODE, S->node_range, p->x + (p->w - tw) / 2, top, tw, th);
        if (st) draw_lines(&S->im, p->x + 12, top + th + 10, st, C_TEXT, 2);
        free(st);
        return;
    }
    for (k = 0; k < PLOB_CH_COUNT; k++)
        if (k <= PLOB_CH_AO || plob_mat_channel_given(m, k)) list[n++] = k;
    cols = 3; /* the grid with the largest thumbnails */
    {
        int best = 0, c;
        for (c = 2; c <= 4; c++) {
            int r = (n + c - 1) / c, tw, th;
            fit_tile(S->tile, (p->w - 12) / c - 10, (p->h - 38) / r - 28, &tw, &th);
            if (tw * th > best) {
                best = tw * th;
                cols = c;
            }
        }
    }
    rows = (n + cols - 1) / cols;
    sw = (p->w - 12) / cols;
    sh = (p->h - 34 - 4) / rows;
    for (k = 0; k < n; k++) /* one text size for all the names */
        if (text_w(plob_channel_name(list[k]), 2) + 12 > sw - 8) sc = 1;
    for (k = 0; k < n; k++) {
        int ch = list[k], nc, tw, th, sx = p->x + 6 + (k % cols) * sw, sy = top + (k / cols) * sh;
        const float *v = plob_mat_channel(e, ch, &nc);
        int given = plob_mat_channel_given(m, ch) || (ch == PLOB_CH_NORMAL && plob_mat_channel_given(m, PLOB_CH_HEIGHT));
        char name[64];
        snprintf(name, sizeof name, "%s%s", plob_channel_name(ch), given ? "" : "*");
        fit_tile(S->tile, sw - 10, sh - 28, &tw, &th);
        sy += (sh - 28 - th) / 2; /* centered in its slot */
        rn_text(&S->im, sx + (sw - tw) / 2, sy + (sc == 1 ? 6 : 0), name, given ? C_TEXT : C_DIM, sc);
        if (v) draw_thumb(&S->im, v, w, h, nc, ch, info->height, sx + (sw - tw) / 2, sy + 22, tw, th);
    }
}

/* Dashed lines along the tile edges of the tiles panel: dashes and gaps, so a seam shows between them. */
static void draw_tile_edges(rn_image *im, const panel *p) {
    int i, t, x0 = p->x + (int)floor(p->rx0 + 0.5), y0 = p->y + (int)floor(p->ry0 + 0.5);
    int x1 = p->x + (int)floor(p->rx0 + p->rw + 0.5), y1 = p->y + (int)floor(p->ry0 + p->rh + 0.5);
    for (i = 0; i <= 2; i++) {
        int x = p->x + (int)floor(p->rx0 + p->rw * i / 2 + 0.5), y = p->y + (int)floor(p->ry0 + p->rh * i / 2 + 0.5);
        if (i == 2) {
            x--;
            y--;
        }
        for (t = y0; t < y1; t++)
            if ((t - y0) % 12 < 6) put(im, x, t, (t - y0) % 12 < 3 ? 0x101010u : 0xF4F4F4u, 190);
        for (t = x0; t < x1; t++)
            if ((t - x0) % 12 < 6) put(im, t, y, (t - x0) % 12 < 3 ? 0x101010u : 0xF4F4F4u, 190);
    }
}

static void draw_scale_bar(rn_image *im, const panel *p, double meters, const char *text) {
    int len = (int)floor(meters / (2 * p->cam.hw) * p->w + 0.5), x0 = p->x + 14, y0 = p->y + p->h - 20;
    fill(im, x0 - 1, y0 - 1, x0 + len + 1, y0 + 6, 0x101010u, 256);
    fill(im, x0, y0, x0 + len, y0 + 5, 0xF4F4F4u, 256);
    label_box(im, x0 + len + 10, y0 - 8, text, 2);
}

/* ------------------------------------------------------------------ setting up the views */

static void setup_panels(sheet *S, int cw, int chh) {
    int i;
    double aspect = (double)cw / chh;
    static const char *labels[P_COUNT] = {"cube 1 m, studio light", "sphere 1 m, sun 38 deg + sky", "", "raking light 8 deg, 30 cm wide",
                                          "grazing: floor to the horizon", "maps (one tile each)"};
    for (i = 0; i < P_COUNT; i++) {
        panel *p = &S->P[i];
        memset(p, 0, sizeof *p);
        p->kind = i;
        p->w = cw;
        p->h = chh;
        snprintf(p->label, sizeof p->label, "%s", labels[i]);
    }
    { /* cube: from the front-left above; a sphere light at the upper left front, a soft back light
       * at the right behind whose reflection the top face shows, a fill at the right */
        panel *p = &S->P[P_CUBE];
        double pos[3] = {-1.0, -1.55, 1.1}, tg[3] = {0, 0, -0.03}, l = sqrt(1.0 + 1.55 * 1.55 + 1.1 * 1.1);
        for (i = 0; i < 3; i++) pos[i] *= 4.4 / l;
        cam_look(&p->cam, 0, pos, tg, 13.5, aspect);
        p->lt.nlt = 3;
        p->lt.lt[0].point = 1;
        set3(p->lt.lt[0].pos, -2.2, -2.0, 3.0);
        set3(p->lt.lt[0].col, 2.2, 2.15, 2.05);
        p->lt.lt[0].size = 0.5;
        p->lt.lt[1].point = 1; /* where the top face mirrors the eye */
        set3(p->lt.lt[1].pos, 1.25, 1.95, 1.9);
        set3(p->lt.lt[1].col, 0.5, 0.52, 0.55);
        p->lt.lt[1].size = 0.3;
        set3(p->lt.lt[2].dir, 0.9, -0.25, 0.25);
        norm3(p->lt.lt[2].dir);
        set3(p->lt.lt[2].col, 0.3, 0.32, 0.37);
        p->lt.lt[2].size = 0.35;
        set3(p->lt.env.zen, 0.85, 0.85, 0.87);
        set3(p->lt.env.hor, 0.45, 0.45, 0.46);
        set3(p->lt.env.gnd, 0.2, 0.2, 0.2);
        p->lt.exposure = 0.34; /* calibrated: a face lit head-on shows about its albedo (an 18% card reads middle gray) */
    }
    { /* sphere: the sun 38 degrees up, from the front left; a blue sky */
        panel *p = &S->P[P_SPHERE];
        double pos[3] = {-0.35, -3.6, 0.75}, tg[3] = {0, 0, 0};
        cam_look(&p->cam, 0, pos, tg, 10.0, aspect);
        p->lt.nlt = 1;
        set3(p->lt.lt[0].dir, -cos(38 * DEG) * sin(50 * DEG), -cos(38 * DEG) * cos(50 * DEG), sin(38 * DEG));
        set3(p->lt.lt[0].col, 3.0, 2.82, 2.52);
        p->lt.lt[0].size = 0.02;
        set3(p->lt.env.zen, 0.16, 0.32, 0.75);
        set3(p->lt.env.hor, 0.62, 0.72, 0.86);
        set3(p->lt.env.gnd, 0.26, 0.23, 0.19);
        p->lt.exposure = 0.3; /* as the cube: the sunlit side shows about its albedo */
    }
    { /* tiles: 2 x 2 tiles fitted below the label */
        panel *p = &S->P[P_TILES];
        double s = (cw - 20) / (2 * S->tile[0]), W, H;
        char a[32], b[32];
        if (2 * S->tile[1] * s > chh - 44) s = (chh - 44) / (2 * S->tile[1]);
        W = 2 * S->tile[0] * s;
        H = 2 * S->tile[1] * s;
        p->rw = floor(W + 0.5);
        p->rh = floor(H + 0.5);
        p->rx0 = floor((cw - p->rw) / 2);
        p->ry0 = floor(34 + (chh - 34 - 6 - p->rh) / 2);
        fmt_len(a, sizeof a, 2 * S->tile[0]);
        fmt_len(b, sizeof b, 2 * S->tile[1]);
        snprintf(p->label, sizeof p->label, "2 x 2 tiles (%s x %s), %s", a, b, !S->node ? "flat light" : S->node_stretched ? "stretched" : "as values");
    }
    { /* raking: 30 cm of a wall straight on; the light 8 degrees above it from the upper left */
        panel *p = &S->P[P_RAKE];
        double pos[3] = {0.37, -1, 0.43}, tg[3] = {0.37, 0, 0.43}, in[3] = {-sin(35 * DEG), 0, cos(35 * DEG)};
        cam_look(&p->cam, 1, pos, tg, 0.15 / aspect, aspect);
        p->lt.nlt = 1;
        set3(p->lt.lt[0].dir, cos(8 * DEG) * in[0], -sin(8 * DEG), cos(8 * DEG) * in[2]);
        set3(p->lt.lt[0].col, 3.6, 3.45, 3.2);
        p->lt.lt[0].size = 0.01;
        set3(p->lt.env.zen, 0.05, 0.055, 0.065);
        set3(p->lt.env.hor, 0.04, 0.045, 0.05);
        set3(p->lt.env.gnd, 0.03, 0.03, 0.03);
        p->lt.exposure = 1.3;
    }
    { /* grazing: eyes 1.6 m above a floor, looking 12 degrees down; the sun 7 degrees up, ahead */
        panel *p = &S->P[P_GRAZE];
        double pos[3] = {0, 0, 1.6}, tg[3];
        set3(tg, 0, cos(12 * DEG), 1.6 - sin(12 * DEG));
        cam_look(&p->cam, 0, pos, tg, 24, aspect);
        p->lt.nlt = 1;
        p->lt.sun_in_sky = 1;
        set3(p->lt.lt[0].dir, sin(16 * DEG) * cos(7 * DEG), cos(16 * DEG) * cos(7 * DEG), sin(7 * DEG));
        set3(p->lt.lt[0].col, 3.0, 2.55, 1.95);
        p->lt.lt[0].size = 0.02;
        set3(p->lt.env.zen, 0.18, 0.34, 0.72);
        set3(p->lt.env.hor, 0.78, 0.76, 0.74);
        set3(p->lt.env.gnd, 0.26, 0.23, 0.19);
        p->lt.exposure = 0.8;
    }
}

static double smooth(double a, double b, double x) {
    double t = clamp01((x - a) / (b - a));
    return t * t * (3 - 2 * t);
}

static void lerp3(const double *a, const double *b, double t, double s, double *o) {
    int k;
    for (k = 0; k < 3; k++) o[k] = (a[k] + (b[k] - a[k]) * t) * s;
}

/* Other lighting (Studio's controls): the outdoor views' sun follows the time of day (rising in the
 * east at 6:00, south of the scene at noon, setting in the west), warmer and dimmer near the
 * horizon, with the sky to match; overcast dims the sun into a gray sky; the angle turns the
 * studio and raking lights about the view. */
static void apply_light(sheet *S, const mat_light *L) {
    static const double warm_sun[3] = {1.0, 0.42, 0.18}, noon_sun[3] = {1.0, 0.95, 0.87};
    static const double dusk_zen[3] = {0.10, 0.12, 0.26}, day_zen[3] = {0.16, 0.32, 0.75};
    static const double dusk_hor[3] = {0.85, 0.55, 0.38}, day_hor[3] = {0.62, 0.72, 0.86};
    static const double gray_zen[3] = {0.50, 0.52, 0.55}, gray_hor[3] = {0.62, 0.63, 0.65}, ground[3] = {0.26, 0.23, 0.19};
    double h = L->hour < 5 ? 5 : L->hour > 19 ? 19 : L->hour, e = 62 * sin(PI * (h - 6) / 12), az = -(h - 6) / 12 * PI;
    double day = smooth(-3, 12, e), warm = smooth(0, 30, e), o = clamp01(L->overcast), ex = pow(2, L->ev), sun[3], zen[3], hor[3], g[3];
    double a = L->angle * DEG;
    int k, p;
    if (e < 1.5) e = 1.5;
    lerp3(warm_sun, noon_sun, warm, 3.0 * (0.15 + 0.85 * day) * (1 - 0.92 * o), sun);
    lerp3(dusk_zen, day_zen, warm, 0.2 + 0.8 * day, zen);
    lerp3(dusk_hor, day_hor, warm, 0.2 + 0.8 * day, hor);
    for (k = 0; k < 3; k++) { /* overcast: the sky turns gray, brighter as the sun goes */
        zen[k] = zen[k] + (gray_zen[k] * (0.3 + 0.7 * day) - zen[k]) * o;
        hor[k] = hor[k] + (gray_hor[k] * (0.3 + 0.7 * day) - hor[k]) * o;
        g[k] = ground[k] * (0.25 + 0.75 * day);
    }
    for (p = 0; p < P_COUNT; p++) S->P[p].lt.exposure *= ex;
    { /* the sphere: the sun where the time puts it */
        lighting *lt = &S->P[P_SPHERE].lt;
        set3(lt->lt[0].dir, cos(e * DEG) * cos(az), cos(e * DEG) * sin(az), sin(e * DEG));
        memcpy(lt->lt[0].col, sun, sizeof sun);
        lt->lt[0].size = 0.02 + 0.25 * o;
        memcpy(lt->env.zen, zen, sizeof zen);
        memcpy(lt->env.hor, hor, sizeof hor);
        memcpy(lt->env.gnd, g, sizeof g);
        snprintf(S->P[P_SPHERE].label, sizeof S->P[P_SPHERE].label, "sphere 1 m, sun %d deg%s", (int)floor(e + 0.5),
                 o >= 0.5 ? ", overcast" : " + sky");
    }
    { /* the floor: the sun ahead (the view is about gloss toward it), as high as the time puts it */
        lighting *lt = &S->P[P_GRAZE].lt;
        double ag = 90 * DEG + (h - 12) * 8 * DEG;
        set3(lt->lt[0].dir, cos(e * DEG) * cos(ag), cos(e * DEG) * sin(ag), sin(e * DEG));
        memcpy(lt->lt[0].col, sun, sizeof sun);
        lt->lt[0].size = 0.02 + 0.25 * o;
        memcpy(lt->env.zen, zen, sizeof zen);
        memcpy(lt->env.hor, hor, sizeof hor);
        memcpy(lt->env.gnd, g, sizeof g);
    }
    { /* the cube's key light, turned about the vertical */
        lighting *lt = &S->P[P_CUBE].lt;
        double x = lt->lt[0].pos[0], y = lt->lt[0].pos[1];
        lt->lt[0].pos[0] = x * cos(a) - y * sin(a);
        lt->lt[0].pos[1] = x * sin(a) + y * cos(a);
    }
    { /* the raking light, turned in the wall's plane (from the upper left at 0) */
        lighting *lt = &S->P[P_RAKE].lt;
        double t = 35 * DEG + a;
        set3(lt->lt[0].dir, cos(8 * DEG) * -sin(t), -sin(8 * DEG), cos(8 * DEG) * cos(t));
    }
}

/* ------------------------------------------------------------------ the command */


const char *const mat_view_names[MAT_VIEW_COUNT] = {"cube", "sphere", "tiles", "raking", "grazing", "maps"};

/* The contact sheet of a loaded material (its params already set) into *out (rgb, malloc'd). times
 * (if given) gets the evaluation and drawing seconds and the evaluated grid's size. 0, or 1 with a
 * message in err. */
int mat_sheet(const plob_mat *m, const char *file, const char *node, int only, const mat_light *light_setup, int cw, int chh, int cap, int nthreads,
              rn_image *out, double *times, char *err, size_t errlen) {
    int i, k, w, h, cols = 3, rows = 2, W, H, head_h, foot_h;
    plob_mat_info info;
    plob_mat_eval *e;
    plob_host host = tools_host();
    sheet S;
    char hbuf[4096], fbuf[4096], stats[600] = "";
    char *head = NULL, *foot = NULL;
    size_t hl = 0;
    double t0, t1, t2;
    memset(out, 0, sizeof *out);
    hbuf[0] = fbuf[0] = 0;
    if (cap < 1) cap = GRID_CAP;
    if (nthreads <= 0) nthreads = mat_cpus();
    info = plob_mat_get_info(m);
    w = info.ref_width;
    h = info.ref_height;
    if ((w > h ? w : h) > cap) {
        double s = (double)cap / (w > h ? w : h);
        w = (int)(w * s + 0.5);
        h = (int)(h * s + 0.5);
        if (w < 1) w = 1;
        if (h < 1) h = 1;
    }
    t0 = mat_seconds();
    e = node ? plob_mat_begin_node(m, node, w, h, &host, err, sizeof err) : plob_mat_begin(m, w, h, (1u << PLOB_CH_COUNT) - 1, &host, err, sizeof err);
    if (!e) return 1;
    mat_eval_threads(e, h, nthreads);
    t1 = mat_seconds();

    /* the maps the views sample: level 0 packed from the channels, then the mips */
    memset(&S, 0, sizeof S);
    S.tile[0] = info.tile[0];
    S.tile[1] = info.tile[1];
    S.node = node != NULL;
    S.opacity = !node && plob_mat_channel_given(m, PLOB_CH_OPACITY);
    S.bg_lin = srgb_dec(((C_BG >> 16) & 255) / 255.0);
    S.tex.n = 1;
    S.tex.lv[0].w = w;
    S.tex.lv[0].h = h;
    S.tex.lv[0].px = (float *)malloc(sizeof(float) * (size_t)w * (size_t)h * TX_NC);
    if (!S.tex.lv[0].px) goto oom;
    {
        static const float dflt[TX_NC] = {0.8f, 0.8f, 0.8f, 0, 0, 1, 0.5f, 0, 1, 0, 0, 0, 1};
        size_t q, nq = (size_t)w * (size_t)h;
        float *px = S.tex.lv[0].px;
        for (q = 0; q < nq; q++) memcpy(px + q * TX_NC, dflt, sizeof dflt);
        if (node) {
            int nc;
            const float *v = plob_mat_channel(e, PLOB_CH_NODE, &nc);
            double mn[3] = {1e300, 1e300, 1e300}, mx[3] = {-1e300, -1e300, -1e300}, sum[3] = {0, 0, 0}, lo = 1e300, hi = -1e300;
            size_t sl = 0;
            for (q = 0; v && q < nq; q++)
                for (k = 0; k < nc && k < 3; k++) {
                    double x = v[q * (size_t)nc + (size_t)k];
                    if (x < mn[k]) mn[k] = x;
                    if (x > mx[k]) mx[k] = x;
                    sum[k] += x;
                }
            S.node_range[0] = 0;
            S.node_range[1] = 1;
            for (k = 0; v && k < nc && k < 3; k++) {
                if (mn[k] < lo) lo = mn[k];
                if (mx[k] > hi) hi = mx[k];
            }
            /* gray and vector values are shown clamped to 0..1, unless they use a sliver of it or
             * leave it: then stretched (vectors around 0) */
            if (v && nc < 3 && hi > lo && (lo < -1e-3 || hi > 1 + 1e-3 || hi - lo < 0.1)) {
                if (nc == 2) {
                    double a = fabs(lo) > fabs(hi) ? fabs(lo) : fabs(hi);
                    lo = -a;
                    hi = a;
                }
                S.node_range[0] = lo;
                S.node_range[1] = hi;
                S.node_stretched = 1;
            }
            for (q = 0; v && q < nq; q++) {
                for (k = 0; k < 3; k++) {
                    double x = v[q * (size_t)nc + (size_t)(k < nc ? k : 0)];
                    /* as the tiles panel shows it: a color as a linear color, gray and vectors as values */
                    if (nc == 3) px[q * TX_NC + TX_BASE + k] = (float)clamp01(x);
                    else if (nc == 2 && k == 2) px[q * TX_NC + TX_BASE + k] = 0;
                    else px[q * TX_NC + TX_BASE + k] = (float)srgb_dec(clamp01((x - S.node_range[0]) / (S.node_range[1] - S.node_range[0])));
                }
                px[q * TX_NC + TX_ROUGH] = 0.6f;
            }
            cat_f(stats, sizeof stats, &sl, "%s field", nc == 1 ? "gray" : nc == 2 ? "vector" : "color");
            for (k = 0; v && k < nc && k < 3; k++) {
                static const char *const comp[2][3] = {{"x", "y", ""}, {"r", "g", "b"}};
                cat_f(stats, sizeof stats, &sl, "\n%s: %.4g .. %.4g, mean %.4g", nc == 1 ? "values" : comp[nc == 3][k], mn[k], mx[k],
                                       sum[k] / (double)nq);
            }
            if (S.node_stretched) cat_f(stats, sizeof stats, &sl, "\nstretched: black %.4g, white %.4g", S.node_range[0], S.node_range[1]);
        } else {
            static const int CH[7] = {PLOB_CH_BASECOLOR, PLOB_CH_NORMAL, PLOB_CH_ROUGHNESS, PLOB_CH_METALLIC, PLOB_CH_AO, PLOB_CH_EMISSION, PLOB_CH_OPACITY};
            static const int OFF[7] = {TX_BASE, TX_NRM, TX_ROUGH, TX_METAL, TX_AO, TX_EMIT, TX_OPAC}, CNT[7] = {3, 3, 1, 1, 1, 3, 1};
            for (i = 0; i < 7; i++) {
                int nc, c;
                const float *v = plob_mat_channel(e, CH[i], &nc);
                if (!v || nc < 1) continue;
                for (q = 0; q < nq; q++)
                    for (c = 0; c < CNT[i]; c++) px[q * TX_NC + (size_t)OFF[i] + (size_t)c] = v[q * (size_t)nc + (size_t)(c < nc ? c : 0)];
            }
        }
    }
    if (build_mips(&S.tex) != 0) goto oom;

    /* the header: the file, the tile, the grids, the parameters */
    {
        char c[32], d[32];
        fmt_len(c, sizeof c, info.texel);
        cat_f(hbuf, sizeof hbuf, &hl, "%s  '%s'  tile %g x %g m  texel %s (grid %d x %d)", base_name(file), info.name, info.tile[0],
                               info.tile[1], c, info.ref_width, info.ref_height);
        fmt_len(c, sizeof c, info.tile[0] / w);
        fmt_len(d, sizeof d, info.tile[1] / h);
        if (!strcmp(c, d)) cat_f(hbuf, sizeof hbuf, &hl, "  shown at %d x %d (%s texels)", w, h, c);
        else cat_f(hbuf, sizeof hbuf, &hl, "  shown at %d x %d (%s x %s texels)", w, h, c, d);
        if (node || plob_mat_param_count(m)) cat_f(hbuf, sizeof hbuf, &hl, "\n");
        if (node) cat_f(hbuf, sizeof hbuf, &hl, "node '%s'%s", node, plob_mat_param_count(m) ? "   " : "");
        if (plob_mat_param_count(m)) {
            cat_f(hbuf, sizeof hbuf, &hl, "params:");
            for (k = 0; k < plob_mat_param_count(m); k++) {
                plob_mat_param pp = plob_mat_param_get(m, k);
                int set = pp.overridden;
                if (pp.ncomp == 3)
                    cat_f(hbuf, sizeof hbuf, &hl, "%s %s = [%g, %g, %g]%s", k ? "," : "", pp.name, pp.value[0], pp.value[1], pp.value[2],
                                           set ? " (set)" : "");
                else if (pp.is_switch)
                    cat_f(hbuf, sizeof hbuf, &hl, "%s %s = %s%s", k ? "," : "", pp.name, pp.value[0] != 0 ? "true" : "false", set ? " (set)" : "");
                else
                    cat_f(hbuf, sizeof hbuf, &hl, "%s %s = %g%s", k ? "," : "", pp.name, pp.value[0], set ? " (set)" : "");
            }
        }
    }
    if (light_setup) { /* other lighting than the fixed setup */
        int hh = (int)light_setup->hour, mm = (int)((light_setup->hour - hh) * 60 + 0.5);
        if (mm == 60) hh++, mm = 0;
        cat_f(hbuf, sizeof hbuf, &hl, "\nlight: %02d:%02d, overcast %d%%, exposure %+.1f EV, studio and raking lights turned %d deg", hh, mm,
              (int)(light_setup->overcast * 100 + 0.5), light_setup->ev, (int)floor(light_setup->angle + 0.5));
    }
    /* the footer: how to read the views */
    {
        char lo[32], hi[32];
        size_t fl = 0;
        fmt_len(lo, sizeof lo, info.height[0]);
        fmt_len(hi, sizeof hi, info.height[1]);
        if (node)
            cat_f(fbuf, sizeof fbuf, &fl,
                                   "node '%s': gray and vector (red, green) values clamped to 0..1 as plob mat export --node writes them, or "
                                   "stretched when they use a sliver of 0..1 or leave it; colors as linear colors; the 3D views use it as the base "
                                   "color.   One tile is %g x %g m on every surface.",
                                   node, info.tile[0], info.tile[1]);
        else if (light_setup && floor(light_setup->angle + 0.5) != 0)
            cat_f(fbuf, sizeof fbuf, &fl,
                  "One tile is %g x %g m on every surface.   The cube's key light and the raking light are turned %d deg from the upper "
                  "left; the sphere and the floor are lit by the sun of the time of day.   tiles: base color x ao x the normal's facing, "
                  "dashes on the tile edges.   maps as exported: normal RGB = xyz/2 + 0.5 (+y up), height black %s .. white %s, * = not in "
                  "the material (its default).   Lambert + GGX, metallic workflow, ACES.",
                  info.tile[0], info.tile[1], (int)floor(light_setup->angle + 0.5), lo, hi);
        else
            cat_f(fbuf, sizeof fbuf, &fl,
                                   "One tile is %g x %g m on every surface.   The cube, sphere and raking views are lit from the upper left "
                                   "(raking: 8 deg above the wall), so edges facing up and left are lit.   grazing: eyes 1.6 m up, sun 7 deg up "
                                   "ahead.   tiles: base color x ao x the normal's facing, dashes on the tile edges.   maps as exported: normal "
                                   "RGB = xyz/2 + 0.5 (+y up), height black %s .. white %s, * = not in the material (its default).   Lambert + "
                                   "GGX, metallic workflow, ACES.",
                                   info.tile[0], info.tile[1], lo, hi);
    }
    if (only >= 0 && only < P_COUNT) cols = rows = 1; /* one view, the cell its size */
    else only = -1;
    S.only = only;
    W = cols * cw;
    head = wrap(hbuf, (W - 16) / 12);
    foot = wrap(fbuf, (W - 16) / 12);
    if (!head || !foot) goto oom;
    head_h = count_lines(head) * 22 + 12;
    foot_h = count_lines(foot) * 22 + 14;
    H = head_h + rows * chh + foot_h;
    S.im.w = W;
    S.im.h = H;
    S.im.rgb = (uint8_t *)malloc((size_t)W * (size_t)H * 3);
    if (!S.im.rgb) goto oom;
    fill(&S.im, 0, 0, W, H, C_BG, 256);
    setup_panels(&S, cw, chh);
    if (light_setup) apply_light(&S, light_setup);
    for (i = 0; i < P_COUNT; i++) {
        int slot = only >= 0 ? 0 : i;
        S.P[i].x = (slot % cols) * cw;
        S.P[i].y = head_h + (slot / cols) * chh;
    }
    render_panels(&S, nthreads);
    if (only < 0 || only == P_MAPS) draw_maps(&S, &S.P[P_MAPS], m, e, w, h, &info, node, stats);
    t2 = mat_seconds();

    /* overlays, labels, separators, header, footer */
    if (only < 0 || only == P_TILES) draw_tile_edges(&S.im, &S.P[P_TILES]);
    if (only < 0 || only == P_RAKE) draw_scale_bar(&S.im, &S.P[P_RAKE], 0.1, "10 cm");
    if (node) snprintf(S.P[P_MAPS].label, sizeof S.P[P_MAPS].label, "node '%s', one tile", node);
    for (i = 0; i < P_COUNT; i++) {
        const panel *p = &S.P[i];
        int sc = text_w(p->label, 2) + 12 > p->w ? 1 : 2;
        if (only >= 0 && i != only) continue;
        label_box(&S.im, p->x + 6, p->y + 5, p->label, sc);
    }
    for (i = 1; i < cols; i++) fill(&S.im, i * cw - 1, head_h, i * cw + 1, head_h + rows * chh, C_SEP, 256);
    for (i = 1; i < rows; i++) fill(&S.im, 0, head_h + i * chh - 1, W, head_h + i * chh + 1, C_SEP, 256);
    fill(&S.im, 0, head_h - 1, W, head_h, C_SEP, 256);
    fill(&S.im, 0, head_h + rows * chh, W, head_h + rows * chh + 1, C_SEP, 256);
    draw_lines(&S.im, 8, 6, head, C_TEXT, 2);
    draw_lines(&S.im, 8, head_h + rows * chh + 8, foot, C_TEXT, 2);

    *out = S.im;
    S.im.rgb = NULL;
    if (times) {
        times[0] = t1 - t0;
        times[1] = t2 - t1;
        times[2] = w;
        times[3] = h;
    }
    free(head);
    free(foot);
    free_mips(&S.tex);
    plob_mat_end(e);
    return 0;
oom:
    snprintf(err, errlen, "out of memory");
    free(head);
    free(foot);
    free(S.im.rgb);
    free_mips(&S.tex);
    plob_mat_end(e);
    return 1;
}
