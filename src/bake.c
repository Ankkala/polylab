/* The baker (spec/bake.md): renders a bake's source object onto the UV layout of the owner faces
 * of its target object, into an RGBA8 texture.
 *
 * plob_bake_begin prepares everything that is read-only afterwards: the owner triangles and their
 * raster entries bucketed by texel row, the source triangles with a BVH, the file textures and the
 * lighting constants. plob_bake_rows computes whole texel rows, each from its own coordinates and
 * that read-only data only, so calls for disjoint row ranges may run on different threads and the
 * bytes don't depend on how the rows are split. plob_bake_end pads the islands and copies out.
 *
 * Nothing depends on the BVH: a hit is defined as the nearest intersection along the ray with
 * ties by lowest triangle index (spec/bake.md, "Rays"), and the BVH's boxes are widened so the
 * traversal can't miss one. */
#include "internal.h"
#include "topo.h"

#include <stdio.h>

enum { BK_LIT, BK_ALBEDO, BK_AO, BK_NORMAL, BK_ROUGHNESS, BK_METALLIC, BK_EMISSION, BK_OPACITY, BK_HEIGHT };

#define BK_BARY_EPS (1.0 / 1073741824.0) /* 2^-30: barycentric tolerance of the ray test */
#define BK_FAR 1e300                     /* "no limit" for ray lengths */
#define BK_MAX_UV 65536.0                /* owner UVs must lie within +-2^16 */
#define BK_MAX_ENTRIES (1 << 24)
#ifndef BK_MAX_BUCKET
#define BK_MAX_BUCKET (1 << 27) /* row bucket entries; beyond, rows scan every candidate */
#endif
#define BK_STACK 160
#define BK_MAX_DEPTH 48
#define BK_BINS 16

/* ------------------------------------------------------------------ data */

typedef struct bk_tri { /* a source triangle as the ray test reads it (BVH order) */
    v3 p0, e1, e2;
    int id;             /* index in source triangle order */
} bk_tri;

typedef struct bk_shade { /* a source triangle's shading data (source triangle order) */
    v3 n[3];
    v3 gn;              /* unit geometric normal */
    double uv[6];
    int tex;            /* texture slot, or -1 */
    v3 color, emit;
    double rough, metal;
    int cut;            /* a see-through material's texture: its alpha is the opacity */
    int mf;             /* material file slot, or -1 */
    v3 t[3];            /* vertex tangents and the first corner's sign (spec/output.md) */
    double tw;
    double lu, lv;      /* |dP/du|, |dP/dv|: meters per UV unit (0: no UV area) */
    double vc[3][4];    /* corner colors */
    int has_vc;         /* the face has colors (else they are white, and not applied) */
} bk_shade;

/* A face corner's color: its corner color, or white. */
static void bk_corner_color(const mesh *m, int f, int ci, double *out) {
    int j;
    for (j = 0; j < 4; j++) out[j] = (m->fflags[f] & FF_HAS_COLOR) ? m->ccol[4 * ci + j] : 1;
}

/* The corner colors (4 per corner, 3 corners) at barycentric (w0, w1, w2): rgb; *a is multiplied by
 * the alpha. */
static v3 bk_vcolor(const double *vc, double w0, double w1, double w2, double *a) {
    *a *= vc[3] * w0 + vc[7] * w1 + vc[11] * w2;
    return V3(vc[0] * w0 + vc[4] * w1 + vc[8] * w2, vc[1] * w0 + vc[5] * w1 + vc[9] * w2, vc[2] * w0 + vc[6] * w1 + vc[10] * w2);
}

typedef struct bk_level {
    int w, h;
    float *v;           /* nc per texel */
} bk_level;

typedef struct bk_chan { /* a material file channel's mip pyramid; nlev 0: not evaluated */
    int nc, nlev;
    bk_level *lev;
} bk_chan;

typedef struct bk_mfile {
    bk_chan ch[PLOB_CH_COUNT];
} bk_mfile;

typedef struct bk_node {
    double lo[3], hi[3];
    int a, n;           /* leaf: triangles a .. a+n-1 (n > 0); inner: children a, a+1 (n == 0) */
} bk_node;

typedef struct bk_low { /* an owner triangle */
    v3 p[3], n[3];
    double foot;        /* meters per sample (the larger of the u and v spacings) */
    double rough, metal;
    v3 t[3];            /* vertex tangents (spec/output.md) */
    double tw;          /* their handedness (the first corner's w) */
    double uv[6];
    double orient;      /* sign of the UV area */
    v3 gn;              /* unit geometric normal */
    v3 tu, tv;          /* dP/du and dP/dv, up to a positive factor (owning triangles only) */
    int tex;
    v3 color, emit;
    double vc[3][4];    /* corner colors */
    int has_vc;
} bk_low;

typedef struct bk_entry { /* an owner triangle at one tile offset, with its sample bounds */
    int tri, oi, oj;
    int x0, x1, y0, y1; /* inclusive sample columns and rows */
} bk_entry;

typedef struct bk_tex {
    int w, h;
    uint16_t *rgba;      /* RGBA16 as decoded */
    const double *lin;   /* sample to linear value: the sRGB table, or the linear one */
} bk_tex;

typedef struct bk_ray {
    v3 o, d;
    double inv[3];
} bk_ray;

typedef struct bk_hit {
    double t, u, v, det;
    int k;              /* index into tris (BVH order), -1: none */
    int id;
} bk_hit;

typedef struct bk_surf { /* the surface a sample shades */
    v3 h, g, s, albedo, emit;
    double rough, metal, opac, hmat; /* hmat: the material's height, meters */
} bk_surf;

struct plob_baker {
    int w, h, ss, m, map, floor, padding;
    double cage, reach, ao_dist, bias, z0;
    uint64_t seed;
    v3 sun, sun_t, sun_b, sun_color, sky, ground, wsun, wsky;
    double sun_k;
    uint32_t *vdc, *sob; /* the first m points of the 2D Sobol sequence */
    /* source */
    int ntris;
    bk_tri *tris;
    bk_shade *shade;
    int nnodes;
    bk_node *nodes;
    /* owners */
    int nlow;
    bk_low *low;
    int nent;
    bk_entry *ent;
    int *row_off, *row_ent;
    double *ucol, *vrow;
    /* file textures */
    int ntex;
    bk_tex *tex;
    /* material files the source uses */
    int nmf;
    bk_mfile *mf;
    double range[2];
    double *lut_srgb, *lut_lin; /* 65536 entries each, made when a texture needs them */
    uint8_t *out;
    pl_arena A;
};

/* ------------------------------------------------------------------ small helpers */

static v3 bk_add3(v3 a, v3 b, v3 c) { return v3_add(v3_add(a, b), c); }

/* a * w0 + b * w1 + c * w2 */
static v3 bk_lerp3(v3 a, v3 b, v3 c, double w0, double w1, double w2) {
    return bk_add3(v3_scale(a, w0), v3_scale(b, w1), v3_scale(c, w2));
}

/* Orthonormal basis (t, b) completing unit n to a right-handed frame (Duff et al. 2017). */
static void bk_onb(v3 n, v3 *t, v3 *b) {
    double sg = n.z >= 0 ? 1 : -1, a = -1 / (sg + n.z), bb = n.x * n.y * a;
    *t = V3(1 + sg * n.x * n.x * a, sg * bb, -sg * n.x);
    *b = V3(bb, sg + n.y * n.y * a, -n.y);
}

static uint32_t bk_bitrev(uint32_t x) {
    x = ((x >> 1) & 0x55555555u) | ((x & 0x55555555u) << 1);
    x = ((x >> 2) & 0x33333333u) | ((x & 0x33333333u) << 2);
    x = ((x >> 4) & 0x0F0F0F0Fu) | ((x & 0x0F0F0F0Fu) << 4);
    x = ((x >> 8) & 0x00FF00FFu) | ((x & 0x00FF00FFu) << 8);
    return (x >> 16) | (x << 16);
}

/* Second dimension of the Sobol sequence: direction numbers v1 = 2^31, v(k+1) = vk ^ (vk >> 1). */
static uint32_t bk_sobol2(uint32_t i) {
    uint32_t v = 0x80000000u, x = 0;
    for (; i; i >>= 1, v ^= v >> 1)
        if (i & 1) x ^= v;
    return x;
}

/* Point r of the 2D Sobol sequence with a digital shift (a, s): both in [0, 1), exact. */
static void bk_point(const plob_baker *b, int r, uint32_t a, uint32_t s, double *x1, double *x2) {
    *x1 = (double)(b->vdc[r] ^ a) * (1.0 / 4294967296.0);
    *x2 = (double)(b->sob[r] ^ s) * (1.0 / 4294967296.0);
}

/* Cosine-weighted direction about unit n with frame (t, bt). */
static v3 bk_cosine(v3 n, v3 t, v3 bt, double x1, double x2) {
    double rr = dm_sqrt(x1), z = dm_sqrt(1 - x1), s, c, x, y;
    dm_sincosd(360 * x2, &s, &c);
    x = rr * c;
    y = rr * s;
    return bk_add3(v3_scale(t, x), v3_scale(bt, y), v3_scale(n, z));
}

/* A direction toward the sun disk. */
static v3 bk_sun_dir(const plob_baker *b, double x1, double x2) {
    double rr = dm_sqrt(x1), s, c;
    dm_sincosd(360 * x2, &s, &c);
    return v3_norm(bk_add3(b->sun, v3_scale(b->sun_t, rr * c * b->sun_k), v3_scale(b->sun_b, rr * s * b->sun_k)));
}

/* Edge function of UV edge a -> b at p, evaluated from the lexicographically smaller endpoint so
 * the two triangles sharing an edge get exactly opposite values. */
static double bk_edge(const double *a, const double *b, double pu, double pv) {
    if (a[0] < b[0] || (a[0] == b[0] && a[1] < b[1])) return (b[0] - a[0]) * (pv - a[1]) - (b[1] - a[1]) * (pu - a[0]);
    return -((a[0] - b[0]) * (pv - b[1]) - (a[1] - b[1]) * (pu - b[0]));
}

/* Is (pu, pv) in owner triangle L (edges included)? Then its barycentric weights. */
static int bk_inside(const bk_low *L, double pu, double pv, double *w) {
    double e0 = bk_edge(L->uv, L->uv + 2, pu, pv), e1 = bk_edge(L->uv + 2, L->uv + 4, pu, pv);
    double e2 = bk_edge(L->uv + 4, L->uv, pu, pv), s;
    if (L->orient < 0) {
        e0 = -e0;
        e1 = -e1;
        e2 = -e2;
    }
    if (!(e0 >= 0 && e1 >= 0 && e2 >= 0)) return 0;
    s = e0 + e1 + e2;
    if (!(s > 0)) return 0;
    if (w) {
        w[0] = e1 / s;
        w[1] = e2 / s;
        w[2] = e0 / s;
    }
    return 1;
}

/* ------------------------------------------------------------------ textures */

static double bk_srgb_to_linear(double x) {
    return x <= 0.04045 ? x / 12.92 : dm_pow((x + 0.055) / 1.055, 2.4);
}

static int bk_wrap(int i, int n) { return i < 0 ? i + n : i >= n ? i - n : i; }

static v3 bk_texel(const plob_baker *b, const bk_tex *t, int x, int y) {
    const uint16_t *p = t->rgba + 4 * ((size_t)y * (size_t)t->w + (size_t)x);
    (void)b;
    return V3(t->lin[p[0]], t->lin[p[1]], t->lin[p[2]]);
}

/* Bilinear, repeating, linear color. */
static v3 bk_sample_tex(const plob_baker *b, const bk_tex *t, double u, double v) {
    double fu = u - dm_floor(u), fv = v - dm_floor(v), x, y, x0, y0, fx, fy;
    int ix, iy, ix1, iy1;
    v3 top, bot;
    if (!(fu >= 0 && fu <= 1)) fu = 0;
    if (!(fv >= 0 && fv <= 1)) fv = 0;
    x = fu * t->w - 0.5;
    y = fv * t->h - 0.5;
    x0 = dm_floor(x);
    y0 = dm_floor(y);
    fx = x - x0;
    fy = y - y0;
    ix = bk_wrap((int)x0, t->w);
    iy = bk_wrap((int)y0, t->h);
    ix1 = bk_wrap((int)x0 + 1, t->w);
    iy1 = bk_wrap((int)y0 + 1, t->h);
    top = v3_add(v3_scale(bk_texel(b, t, ix, iy), 1 - fx), v3_scale(bk_texel(b, t, ix1, iy), fx));
    bot = v3_add(v3_scale(bk_texel(b, t, ix, iy1), 1 - fx), v3_scale(bk_texel(b, t, ix1, iy1), fx));
    return v3_add(v3_scale(top, 1 - fy), v3_scale(bot, fy));
}

/* A texture's alpha, bilinear and repeating (the opacity of see-through materials). */
static double bk_sample_alpha(const bk_tex *t, double u, double v) {
    double fu = u - dm_floor(u), fv = v - dm_floor(v), x, y, x0, y0, fx, fy, a, bb, cc, d;
    int ix, iy, ix1, iy1;
    if (!(fu >= 0 && fu <= 1)) fu = 0;
    if (!(fv >= 0 && fv <= 1)) fv = 0;
    x = fu * t->w - 0.5;
    y = fv * t->h - 0.5;
    x0 = dm_floor(x);
    y0 = dm_floor(y);
    fx = x - x0;
    fy = y - y0;
    ix = bk_wrap((int)x0, t->w);
    iy = bk_wrap((int)y0, t->h);
    ix1 = bk_wrap((int)x0 + 1, t->w);
    iy1 = bk_wrap((int)y0 + 1, t->h);
    a = t->rgba[4 * ((size_t)iy * (size_t)t->w + (size_t)ix) + 3] / 65535.0;
    bb = t->rgba[4 * ((size_t)iy * (size_t)t->w + (size_t)ix1) + 3] / 65535.0;
    cc = t->rgba[4 * ((size_t)iy1 * (size_t)t->w + (size_t)ix) + 3] / 65535.0;
    d = t->rgba[4 * ((size_t)iy1 * (size_t)t->w + (size_t)ix1) + 3] / 65535.0;
    return (a * (1 - fx) + bb * fx) * (1 - fy) + (cc * (1 - fx) + d * fx) * fy;
}

/* ------------------------------------------------------------------ material files */

/* Level k + 1 of a pyramid (spec/bake.md): floor(w / 2) x floor(h / 2) (at least 1), each texel the
 * area average of the level below over its box, along x then along y, rounded to binary32. */
static void bk_mip_down(pl_arena *A, const bk_level *src, bk_level *dst, int nc) {
    int w = src->w, h = src->h, W = w / 2 > 0 ? w / 2 : 1, H = h / 2 > 0 ? h / 2 : 1, i, j, k, c;
    double sx = (double)w / W, sy = (double)h / H;
    float *tmp = PL_NEW(A, float, (size_t)W * (size_t)h * (size_t)nc);
    dst->w = W;
    dst->h = H;
    dst->v = PL_NEW(A, float, (size_t)W * (size_t)H * (size_t)nc);
    for (j = 0; j < h; j++)
        for (i = 0; i < W; i++) {
            double x0 = (double)i * w / W, x1 = (double)(i + 1) * w / W;
            for (c = 0; c < nc; c++) {
                double sum = 0;
                for (k = (int)dm_floor(x0); k < w && k < x1; k++) {
                    double ov = dm_min(k + 1, x1) - dm_max(k, x0);
                    sum += ov * src->v[((size_t)j * (size_t)w + (size_t)k) * (size_t)nc + (size_t)c];
                }
                tmp[((size_t)j * (size_t)W + (size_t)i) * (size_t)nc + (size_t)c] = (float)(sum / sx);
            }
        }
    for (j = 0; j < H; j++)
        for (i = 0; i < W; i++) {
            double y0 = (double)j * h / H, y1 = (double)(j + 1) * h / H;
            for (c = 0; c < nc; c++) {
                double sum = 0;
                for (k = (int)dm_floor(y0); k < h && k < y1; k++) {
                    double ov = dm_min(k + 1, y1) - dm_max(k, y0);
                    sum += ov * tmp[((size_t)k * (size_t)W + (size_t)i) * (size_t)nc + (size_t)c];
                }
                dst->v[((size_t)j * (size_t)W + (size_t)i) * (size_t)nc + (size_t)c] = (float)(sum / sy);
            }
        }
}

/* Bilinear in one level, repeating; out gets nc values. */
static void bk_level_sample(const bk_level *L, int nc, double u, double v, double *out) {
    double fu = u - dm_floor(u), fv = v - dm_floor(v), x, y, x0, y0, fx, fy;
    int ix, iy, ix1, iy1, c;
    if (!(fu >= 0 && fu <= 1)) fu = 0;
    if (!(fv >= 0 && fv <= 1)) fv = 0;
    x = fu * L->w - 0.5;
    y = fv * L->h - 0.5;
    x0 = dm_floor(x);
    y0 = dm_floor(y);
    fx = x - x0;
    fy = y - y0;
    ix = bk_wrap((int)x0, L->w);
    iy = bk_wrap((int)y0, L->h);
    ix1 = bk_wrap((int)x0 + 1, L->w);
    iy1 = bk_wrap((int)y0 + 1, L->h);
    for (c = 0; c < nc; c++) {
        double a = L->v[((size_t)iy * (size_t)L->w + (size_t)ix) * (size_t)nc + (size_t)c];
        double b = L->v[((size_t)iy * (size_t)L->w + (size_t)ix1) * (size_t)nc + (size_t)c];
        double d = L->v[((size_t)iy1 * (size_t)L->w + (size_t)ix) * (size_t)nc + (size_t)c];
        double e = L->v[((size_t)iy1 * (size_t)L->w + (size_t)ix1) * (size_t)nc + (size_t)c];
        double top = a + (b - a) * fx, bot = d + (e - d) * fx;
        out[c] = top + (bot - top) * fy;
    }
}

/* A channel at (u, v) (tile units) and mip level lam: trilinear between the two levels around it. */
static void bk_chan_sample(const bk_chan *ch, double u, double v, double lam, double *out) {
    double a[3], b[3], f;
    int l0, c;
    if (!(lam > 0)) {
        bk_level_sample(&ch->lev[0], ch->nc, u, v, out);
        return;
    }
    if (lam >= ch->nlev - 1) {
        bk_level_sample(&ch->lev[ch->nlev - 1], ch->nc, u, v, out);
        return;
    }
    l0 = (int)dm_floor(lam);
    f = lam - l0;
    bk_level_sample(&ch->lev[l0], ch->nc, u, v, a);
    bk_level_sample(&ch->lev[l0 + 1], ch->nc, u, v, b);
    for (c = 0; c < ch->nc; c++) out[c] = a[c] + (b[c] - a[c]) * f;
}

/* The channels a map reads from material files. */
static uint32_t bk_map_channels(int map) {
    switch (map) {
    case BK_LIT: return 1u << PLOB_CH_BASECOLOR | 1u << PLOB_CH_NORMAL | 1u << PLOB_CH_EMISSION;
    case BK_ALBEDO: return 1u << PLOB_CH_BASECOLOR;
    case BK_AO:
    case BK_NORMAL: return 1u << PLOB_CH_NORMAL;
    case BK_ROUGHNESS: return 1u << PLOB_CH_ROUGHNESS;
    case BK_METALLIC: return 1u << PLOB_CH_METALLIC;
    case BK_EMISSION: return 1u << PLOB_CH_EMISSION;
    case BK_OPACITY: return 1u << PLOB_CH_OPACITY;
    default: return 1u << PLOB_CH_HEIGHT;
    }
}

/* Evaluate the material files of the source's faces with UVs at their reference grids, with the
 * pyramids of the channels the map reads. mslot[material] = slot or -1. */
static int bk_load_materials(plob_baker *b, plob_result *r, const pl_ctx *c, const pl_bake *bk, int *mslot, char *err, size_t errlen) {
    uint32_t chans = bk_map_channels(b->map);
    int f, mt, k;
    for (mt = 0; mt < c->nmats; mt++) mslot[mt] = -1;
    for (f = 0; f < bk->high.nf; f++) {
        mt = bk->high.fmat[f];
        if (c->matdefs[mt].defined && c->matdefs[mt].file && (bk->high.fflags[f] & FF_HAS_UV)) mslot[mt] = -2;
    }
    b->mf = PL_NEW(&b->A, bk_mfile, c->nmats + 1);
    for (mt = 0; mt < c->nmats; mt++) {
        const plob_mat *m = c->matdefs[mt].mat;
        plob_mat_info info;
        plob_mat_eval *e;
        bk_mfile *M;
        char why[300];
        if (mslot[mt] != -2) continue;
        info = plob_mat_get_info(m);
        e = plob_mat_begin(m, info.ref_width, info.ref_height, chans, r ? pl_result_host(r) : NULL, why, sizeof why);
        if (!e) {
            if (err && errlen) snprintf(err, errlen, "material '%s' (%s): %s", c->mats[mt], c->matdefs[mt].file, why);
            return 0;
        }
        plob_mat_run(e);
        M = &b->mf[b->nmf];
        for (k = 0; k < PLOB_CH_COUNT; k++) {
            bk_chan *ch = &M->ch[k];
            const float *src;
            int nc, l, big, nlev = 1;
            size_t n;
            if (!(chans & (1u << k))) continue;
            src = plob_mat_channel(e, k, &nc);
            for (big = info.ref_width > info.ref_height ? info.ref_width : info.ref_height; big > 1; big /= 2) nlev++;
            ch->nc = nc;
            ch->nlev = nlev;
            ch->lev = PL_NEW(&b->A, bk_level, nlev);
            ch->lev[0].w = info.ref_width;
            ch->lev[0].h = info.ref_height;
            n = (size_t)info.ref_width * (size_t)info.ref_height * (size_t)nc;
            ch->lev[0].v = PL_NEW(&b->A, float, n);
            memcpy(ch->lev[0].v, src, sizeof(float) * n);
            for (l = 1; l < nlev; l++) bk_mip_down(&b->A, &ch->lev[l - 1], &ch->lev[l], nc);
        }
        plob_mat_end(e);
        mslot[mt] = b->nmf++;
    }
    return 1;
}

/* The mip level of a material file's channels for a sample covering `foot` meters (spec/bake.md):
 * log2 of the texels that span along the face's u or v, whichever is more. */
static double bk_mat_lambda(const bk_chan *ch, const bk_shade *S, double foot) {
    double x;
    if (!(S->lu > 0) || !(S->lv > 0) || !(foot > 0)) return 0;
    x = dm_max(foot * ch->lev[0].w / S->lu, foot * ch->lev[0].h / S->lv);
    return x > 1 ? dm_log(x) / dm_log(2.0) : 0;
}

/* A source hit with a material file: its channels at (u, v), filtered for the sample's footprint;
 * its normal map turns the shading normal (in the face's tangent frame). */
static void bk_mat_surface(const plob_baker *b, const bk_shade *S, double w0, double w1, double w2, double u, double v, double foot, bk_surf *sf) {
    const bk_mfile *M = &b->mf[S->mf];
    double x[3];
    int k;
    for (k = 0; k < PLOB_CH_COUNT; k++) {
        const bk_chan *ch = &M->ch[k];
        if (!ch->nlev) continue;
        bk_chan_sample(ch, u, v, bk_mat_lambda(ch, S, foot), x);
        if (ch->nc == 1) x[1] = x[2] = x[0];
        switch (k) {
        case PLOB_CH_BASECOLOR: sf->albedo = V3(x[0], x[1], x[2]); break;
        case PLOB_CH_EMISSION: sf->emit = V3(x[0], x[1], x[2]); break;
        case PLOB_CH_ROUGHNESS: sf->rough = x[0]; break;
        case PLOB_CH_METALLIC: sf->metal = x[0]; break;
        case PLOB_CH_OPACITY: sf->opac = x[0]; break;
        case PLOB_CH_HEIGHT: sf->hmat = x[0]; break;
        case PLOB_CH_NORMAL: {
            v3 n = v3_norm(V3(x[0], x[1], x[2])), Ti = bk_lerp3(S->t[0], S->t[1], S->t[2], w0, w1, w2), T, B, s;
            if (v3_len2(n) == 0) break;
            T = v3_norm(v3_sub(Ti, v3_scale(sf->s, v3_dot(sf->s, Ti))));
            if (v3_len2(T) == 0) break;
            B = v3_scale(v3_cross(sf->s, T), S->tw);
            s = v3_norm(bk_add3(v3_scale(T, n.x), v3_scale(B, n.y), v3_scale(sf->s, n.z)));
            if (v3_len2(s) > 0) sf->s = s;
            break;
        }
        default: break;
        }
    }
}

/* ------------------------------------------------------------------ rays */

static double bk_inv(double d) {
    if (dm_abs(d) > 1e-200) return 1 / d;
    return d < 0 ? -1e200 : 1e200;
}

static void bk_ray_set(bk_ray *r, v3 o, v3 d) {
    r->o = o;
    r->d = d;
    r->inv[0] = bk_inv(d.x);
    r->inv[1] = bk_inv(d.y);
    r->inv[2] = bk_inv(d.z);
}

/* Slab test against [tmin, tmax]; the entry distance in *tn. */
static int bk_box(const bk_node *nd, const bk_ray *r, double tmax, double *tn) {
    double t0 = 0, t1 = tmax, a, c;
    a = (nd->lo[0] - r->o.x) * r->inv[0];
    c = (nd->hi[0] - r->o.x) * r->inv[0];
    if (a > c) { double s = a; a = c; c = s; }
    if (a > t0) t0 = a;
    if (c < t1) t1 = c;
    a = (nd->lo[1] - r->o.y) * r->inv[1];
    c = (nd->hi[1] - r->o.y) * r->inv[1];
    if (a > c) { double s = a; a = c; c = s; }
    if (a > t0) t0 = a;
    if (c < t1) t1 = c;
    a = (nd->lo[2] - r->o.z) * r->inv[2];
    c = (nd->hi[2] - r->o.z) * r->inv[2];
    if (a > c) { double s = a; a = c; c = s; }
    if (a > t0) t0 = a;
    if (c < t1) t1 = c;
    *tn = t0;
    return t0 <= t1;
}

/* Möller-Trumbore in binary64, exactly as spec/bake.md writes it. cull: front faces only. */
static int bk_mt(const bk_tri *T, const bk_ray *r, int cull, double *t, double *u, double *v, double *det) {
    v3 pv = v3_cross(r->d, T->e2), tv, qv;
    double dt = v3_dot(T->e1, pv), inv, uu, vv;
    if (cull ? !(dt > 0) : dt == 0) return 0;
    inv = 1 / dt;
    tv = v3_sub(r->o, T->p0);
    uu = v3_dot(tv, pv) * inv;
    if (uu < -BK_BARY_EPS || uu > 1 + BK_BARY_EPS) return 0;
    qv = v3_cross(tv, T->e1);
    vv = v3_dot(r->d, qv) * inv;
    if (vv < -BK_BARY_EPS || uu + vv > 1 + BK_BARY_EPS) return 0;
    *t = v3_dot(T->e2, qv) * inv;
    *u = uu;
    *v = vv;
    *det = dt;
    return 1;
}

/* The nearest intersection with 0 <= t <= tmax, ties by lowest triangle id. */
static int bk_closest(const plob_baker *b, const bk_ray *r, double tmax, int cull, bk_hit *hit) {
    int stack[BK_STACK], sp = 0;
    double tst[BK_STACK], tn;
    hit->k = -1;
    hit->id = -1;
    hit->t = tmax;
    hit->u = hit->v = hit->det = 0;
    if (!bk_box(&b->nodes[0], r, tmax, &tn)) return 0;
    stack[sp] = 0;
    tst[sp++] = tn;
    while (sp) {
        const bk_node *nd;
        sp--;
        if (tst[sp] > hit->t) continue;
        nd = &b->nodes[stack[sp]];
        if (nd->n) {
            int k;
            for (k = nd->a; k < nd->a + nd->n; k++) {
                double t, u, v, det;
                const bk_tri *T = &b->tris[k];
                if (!bk_mt(T, r, cull, &t, &u, &v, &det)) continue;
                if (!(t >= 0)) continue;
                if (hit->k < 0 ? t <= tmax : (t < hit->t || (t == hit->t && T->id < hit->id))) {
                    hit->t = t;
                    hit->u = u;
                    hit->v = v;
                    hit->det = det;
                    hit->k = k;
                    hit->id = T->id;
                }
            }
        } else {
            double t0, t1;
            int h0 = bk_box(&b->nodes[nd->a], r, hit->t, &t0), h1 = bk_box(&b->nodes[nd->a + 1], r, hit->t, &t1);
            if (h0 && h1) {
                int nearer = t0 <= t1 ? nd->a : nd->a + 1;
                stack[sp] = nearer == nd->a ? nd->a + 1 : nd->a;
                tst[sp++] = nearer == nd->a ? t1 : t0;
                stack[sp] = nearer;
                tst[sp++] = nearer == nd->a ? t0 : t1;
            } else if (h0) {
                stack[sp] = nd->a;
                tst[sp++] = t0;
            } else if (h1) {
                stack[sp] = nd->a + 1;
                tst[sp++] = t1;
            }
        }
    }
    return hit->k >= 0;
}

/* Is there any intersection (either facing) with 0 <= t <= tmax? */
static int bk_any(const plob_baker *b, const bk_ray *r, double tmax) {
    int stack[BK_STACK], sp = 0;
    double tn;
    stack[sp++] = 0;
    while (sp) {
        const bk_node *nd = &b->nodes[stack[--sp]];
        if (!bk_box(nd, r, tmax, &tn)) continue;
        if (nd->n) {
            int k;
            for (k = nd->a; k < nd->a + nd->n; k++) {
                double t, u, v, det;
                if (bk_mt(&b->tris[k], r, 0, &t, &u, &v, &det) && t >= 0 && t <= tmax) return 1;
            }
        } else {
            stack[sp++] = nd->a + 1;
            stack[sp++] = nd->a;
        }
    }
    return 0;
}

/* Closest point of triangle T to p as barycentrics (u, v) of p0 + e1 * u + e2 * v (Ericson,
 * Real-Time Collision Detection 5.1.5, in the order spec/bake.md gives). */
static void bk_closest_point(const bk_tri *T, v3 p, double *u, double *v) {
    v3 ap = v3_sub(p, T->p0), bp = v3_sub(ap, T->e1), cp = v3_sub(ap, T->e2);
    double d1 = v3_dot(T->e1, ap), d2 = v3_dot(T->e2, ap), d3, d4, d5, d6, va, vb, vc;
    if (d1 <= 0 && d2 <= 0) {
        *u = 0;
        *v = 0;
        return;
    }
    d3 = v3_dot(T->e1, bp);
    d4 = v3_dot(T->e2, bp);
    if (d3 >= 0 && d4 <= d3) {
        *u = 1;
        *v = 0;
        return;
    }
    vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        *u = d1 / (d1 - d3);
        *v = 0;
        return;
    }
    d5 = v3_dot(T->e1, cp);
    d6 = v3_dot(T->e2, cp);
    if (d6 >= 0 && d5 <= d6) {
        *u = 0;
        *v = 1;
        return;
    }
    vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        *u = 0;
        *v = d2 / (d2 - d6);
        return;
    }
    va = d3 * d6 - d5 * d4;
    if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) {
        double t = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        *u = 1 - t;
        *v = t;
        return;
    }
    *u = vb / (va + vb + vc);
    *v = vc / (va + vb + vc);
}

static double bk_box_d2(const bk_node *nd, v3 p) {
    double d = 0, e;
    e = nd->lo[0] - p.x > 0 ? nd->lo[0] - p.x : p.x - nd->hi[0] > 0 ? p.x - nd->hi[0] : 0;
    d += e * e;
    e = nd->lo[1] - p.y > 0 ? nd->lo[1] - p.y : p.y - nd->hi[1] > 0 ? p.y - nd->hi[1] : 0;
    d += e * e;
    e = nd->lo[2] - p.z > 0 ? nd->lo[2] - p.z : p.z - nd->hi[2] > 0 ? p.z - nd->hi[2] : 0;
    d += e * e;
    return d;
}

/* The nearest point to p on a source triangle facing along n (dot(gn, n) > 0), with squared
 * distance <= maxd2; ties by lowest triangle id. */
static int bk_nearest(const plob_baker *b, v3 p, v3 n, double maxd2, bk_hit *hit) {
    int stack[BK_STACK], sp = 0;
    double dst[BK_STACK], best = maxd2;
    hit->k = -1;
    hit->id = -1;
    if (bk_box_d2(&b->nodes[0], p) > maxd2) return 0;
    stack[sp] = 0;
    dst[sp++] = 0;
    while (sp) {
        const bk_node *nd;
        sp--;
        if (dst[sp] > best) continue;
        nd = &b->nodes[stack[sp]];
        if (nd->n) {
            int k;
            for (k = nd->a; k < nd->a + nd->n; k++) {
                const bk_tri *T = &b->tris[k];
                double u, v, d2;
                if (!(v3_dot(b->shade[T->id].gn, n) > 0)) continue;
                bk_closest_point(T, p, &u, &v);
                d2 = v3_len2(v3_sub(v3_add(v3_add(T->p0, v3_scale(T->e1, u)), v3_scale(T->e2, v)), p));
                if (hit->k < 0 ? d2 <= maxd2 : (d2 < best || (d2 == best && T->id < hit->id))) {
                    best = d2;
                    hit->t = d2;
                    hit->u = u;
                    hit->v = v;
                    hit->det = 1;
                    hit->k = k;
                    hit->id = T->id;
                }
            }
        } else {
            double d0 = bk_box_d2(&b->nodes[nd->a], p), d1 = bk_box_d2(&b->nodes[nd->a + 1], p);
            int near = d0 <= d1 ? nd->a : nd->a + 1, far = near == nd->a ? nd->a + 1 : nd->a;
            double dn = d0 <= d1 ? d0 : d1, df = d0 <= d1 ? d1 : d0;
            if (df <= best) {
                stack[sp] = far;
                dst[sp++] = df;
            }
            if (dn <= best) {
                stack[sp] = near;
                dst[sp++] = dn;
            }
        }
    }
    return hit->k >= 0;
}

static int bk_visible(const plob_baker *b, v3 o, v3 d, double tmax) {
    bk_ray r;
    bk_ray_set(&r, o, d);
    return !bk_any(b, &r, tmax);
}

/* The floor plane z = z0 along a ray: rays going down hit it, at t = 0 when they start on or
 * under it. */
static int bk_floor_hit(const plob_baker *b, v3 o, v3 d, double *t) {
    if (!b->floor || !(d.z < 0)) return 0;
    *t = o.z <= b->z0 ? 0 : (b->z0 - o.z) / d.z;
    return 1;
}

/* ------------------------------------------------------------------ BVH */

typedef struct bk_job {
    int node, start, end, depth;
} bk_job;

static double bk_half_area(const double *lo, const double *hi) {
    double dx = hi[0] - lo[0], dy = hi[1] - lo[1], dz = hi[2] - lo[2];
    return dx * dy + dy * dz + dz * dx;
}

static void bk_grow(double *lo, double *hi, const double *blo, const double *bhi) {
    int k;
    for (k = 0; k < 3; k++) {
        if (blo[k] < lo[k]) lo[k] = blo[k];
        if (bhi[k] > hi[k]) hi[k] = bhi[k];
    }
}

/* Binned SAH over triangle boxes tlo/thi (widened) and centroids cen, all by id. Fills b->nodes
 * and b->tris in BVH order. The tree only speeds up the queries; results don't depend on it. */
static void bk_build_bvh(plob_baker *b, const bk_tri *byid, const double *tlo, const double *thi, const double *cen) {
    int n = b->ntris, njobs = 0, capjobs = 64, i;
    int *idx = PL_NEW(&b->A, int, n);
    bk_job *jobs = (bk_job *)pl_realloc(NULL, sizeof(bk_job) * (size_t)capjobs);
    b->nodes = PL_NEW(&b->A, bk_node, 2 * n + 1);
    b->nnodes = 1;
    for (i = 0; i < n; i++) idx[i] = i;
    jobs[njobs].node = 0;
    jobs[njobs].start = 0;
    jobs[njobs].end = n;
    jobs[njobs++].depth = 0;
    while (njobs) {
        bk_job jb = jobs[--njobs];
        bk_node *nd = &b->nodes[jb.node];
        int cnt = jb.end - jb.start, axis = 0, k, split = -1, mid;
        double clo[3], chi[3], ext = -1;
        for (k = 0; k < 3; k++) {
            nd->lo[k] = tlo[3 * idx[jb.start] + k];
            nd->hi[k] = thi[3 * idx[jb.start] + k];
            clo[k] = chi[k] = cen[3 * idx[jb.start] + k];
        }
        for (i = jb.start; i < jb.end; i++) {
            bk_grow(nd->lo, nd->hi, tlo + 3 * idx[i], thi + 3 * idx[i]);
            bk_grow(clo, chi, cen + 3 * idx[i], cen + 3 * idx[i]);
        }
        for (k = 0; k < 3; k++)
            if (chi[k] - clo[k] > ext) {
                ext = chi[k] - clo[k];
                axis = k;
            }
        if (cnt <= 2) {
            nd->a = jb.start;
            nd->n = cnt;
            continue;
        }
        mid = -1;
        if (jb.depth < BK_MAX_DEPTH && ext > 0) {
            int bcnt[BK_BINS], best = -1;
            double blo[BK_BINS][3], bhi[BK_BINS][3], rlo[3], rhi[3], rarea[BK_BINS], bestcost = 0, scale = BK_BINS / ext;
            int rcnt[BK_BINS];
            for (k = 0; k < BK_BINS; k++) bcnt[k] = 0;
            for (i = jb.start; i < jb.end; i++) {
                int bin = (int)((cen[3 * idx[i] + axis] - clo[axis]) * scale), q;
                if (bin >= BK_BINS) bin = BK_BINS - 1;
                if (bin < 0) bin = 0;
                if (!bcnt[bin])
                    for (q = 0; q < 3; q++) {
                        blo[bin][q] = tlo[3 * idx[i] + q];
                        bhi[bin][q] = thi[3 * idx[i] + q];
                    }
                else bk_grow(blo[bin], bhi[bin], tlo + 3 * idx[i], thi + 3 * idx[i]);
                bcnt[bin]++;
            }
            /* right-to-left sweep, then left-to-right choosing the cheapest split */
            {
                int c = 0, started = 0;
                for (k = BK_BINS - 1; k > 0; k--) {
                    if (bcnt[k]) {
                        if (!started) {
                            int q;
                            for (q = 0; q < 3; q++) {
                                rlo[q] = blo[k][q];
                                rhi[q] = bhi[k][q];
                            }
                            started = 1;
                        } else bk_grow(rlo, rhi, blo[k], bhi[k]);
                        c += bcnt[k];
                    }
                    rcnt[k] = c;
                    rarea[k] = started ? bk_half_area(rlo, rhi) : 0;
                }
            }
            {
                double llo[3], lhi[3];
                int c = 0, started = 0;
                for (k = 0; k < BK_BINS - 1; k++) {
                    if (bcnt[k]) {
                        if (!started) {
                            int q;
                            for (q = 0; q < 3; q++) {
                                llo[q] = blo[k][q];
                                lhi[q] = bhi[k][q];
                            }
                            started = 1;
                        } else bk_grow(llo, lhi, blo[k], bhi[k]);
                        c += bcnt[k];
                    }
                    if (c > 0 && rcnt[k + 1] > 0) {
                        double cost = bk_half_area(llo, lhi) * c + rarea[k + 1] * rcnt[k + 1];
                        if (best < 0 || cost < bestcost) {
                            bestcost = cost;
                            best = k;
                        }
                    }
                }
            }
            if (best >= 0) {
                if (cnt <= 4 && bestcost >= bk_half_area(nd->lo, nd->hi) * cnt) {
                    nd->a = jb.start;
                    nd->n = cnt;
                    continue;
                }
                split = best;
            }
        }
        if (split >= 0) {
            int lo = jb.start, hi = jb.end - 1;
            double scale = BK_BINS / ext;
            while (lo <= hi) {
                int bin = (int)((cen[3 * idx[lo] + axis] - clo[axis]) * scale);
                if (bin >= BK_BINS) bin = BK_BINS - 1;
                if (bin < 0) bin = 0;
                if (bin <= split) lo++;
                else {
                    int t = idx[lo];
                    idx[lo] = idx[hi];
                    idx[hi--] = t;
                }
            }
            mid = lo;
        }
        if (mid <= jb.start || mid >= jb.end) {
            if (cnt <= 8) {
                nd->a = jb.start;
                nd->n = cnt;
                continue;
            }
            mid = jb.start + cnt / 2;
        }
        nd->a = b->nnodes;
        nd->n = 0;
        b->nnodes += 2;
        if (njobs + 2 > capjobs) {
            capjobs *= 2;
            jobs = (bk_job *)pl_realloc(jobs, sizeof(bk_job) * (size_t)capjobs);
        }
        jobs[njobs].node = nd->a + 1;
        jobs[njobs].start = mid;
        jobs[njobs].end = jb.end;
        jobs[njobs++].depth = jb.depth + 1;
        jobs[njobs].node = nd->a;
        jobs[njobs].start = jb.start;
        jobs[njobs].end = mid;
        jobs[njobs++].depth = jb.depth + 1;
    }
    pl_free(jobs);
    b->tris = PL_NEW(&b->A, bk_tri, n);
    for (i = 0; i < n; i++) b->tris[i] = byid[idx[i]];
}

/* ------------------------------------------------------------------ preparation */

static int bk_fail(plob_baker *b, char *err, size_t errlen, const char *msg, const char *what) {
    if (err && errlen) snprintf(err, errlen, msg, what);
    if (b) {
        pl_arena_free(&b->A);
        pl_free(b);
    }
    return 0;
}

/* A material's texture at time 0: an animated one's frame 0 texture, if it has one. */
static int bk_texture_at0(const matdef *md) {
    if (md->defined && md->anim == PLOB_ANIM_FRAMES && md->frames[0].texture_index >= 0) return md->frames[0].texture_index;
    return md->texture;
}

/* UVs at time 0: frame 0's transform (an animated material's) */
static void bk_uv_at0(const matdef *md, double *uv) {
    if (md->defined && md->anim == PLOB_ANIM_FRAMES) {
        const double *m = md->frames[0].matrix;
        double u = uv[0], v = uv[1];
        uv[0] = m[0] * u + m[1] * v + m[2];
        uv[1] = m[3] * u + m[4] * v + m[5];
    }
}

static void bk_material(const pl_ctx *c, const int *slot, int mat, v3 *color, v3 *emit, int *tex) {
    const matdef *md = &c->matdefs[mat];
    *color = md->defined ? md->color : V3(0.8, 0.8, 0.8);
    *emit = md->emit;
    *tex = bk_texture_at0(md) >= 0 ? slot[bk_texture_at0(md)] : -1;
}

/* roughness, metallic, and whether its texture's alpha is the opacity */
static void bk_material_pbr(const pl_ctx *c, int mat, double *rough, double *metal, int *cut) {
    const matdef *md = &c->matdefs[mat];
    *rough = md->defined ? md->roughness : 0.8;
    *metal = md->metallic;
    *cut = md->defined && md->texture >= 0 && md->alpha && strcmp(md->alpha, "opaque") != 0;
}

/* |dP/du| and |dP/dv| of a triangle (meters per UV unit), 0 when it has no UV area */
static void bk_uv_scale(v3 p0, v3 p1, v3 p2, const double *uv, double *lu, double *lv) {
    v3 e1 = v3_sub(p1, p0), e2 = v3_sub(p2, p0);
    double du1 = uv[2] - uv[0], dv1 = uv[3] - uv[1], du2 = uv[4] - uv[0], dv2 = uv[5] - uv[1], r = du1 * dv2 - du2 * dv1;
    v3 su, sv;
    *lu = *lv = 0;
    if (r == 0) return;
    su = v3_sub(v3_scale(e1, dv2), v3_scale(e2, dv1));
    sv = v3_sub(v3_scale(e2, du1), v3_scale(e1, du2));
    *lu = v3_len(V3(su.x / r, su.y / r, su.z / r)); /* as the tangents' su and sv (spec/output.md) */
    *lv = v3_len(V3(sv.x / r, sv.y / r, sv.z / r));
}

/* File textures used by the source's faces with UVs and by the owner faces, ascending. */
static int bk_load_textures(plob_baker *b, plob_result *r, const pl_ctx *c, const pl_bake *bk, int *slot, char *err, size_t errlen) {
    uint8_t *need = PL_NEW(&b->A, uint8_t, c->ntextures + 1);
    int f, t;
    for (t = 0; t < c->ntextures; t++) slot[t] = -1;
    for (f = 0; f < bk->high.nf; f++) {
        t = bk_texture_at0(&c->matdefs[bk->high.fmat[f]]);
        if (t >= 0 && c->textures[t].file && (bk->high.fflags[f] & FF_HAS_UV)) need[t] = 1;
    }
    for (f = 0; f < bk->nowners; f++) {
        t = bk_texture_at0(&c->matdefs[bk->low.fmat[bk->owners[f]]]);
        if (t >= 0 && c->textures[t].file) need[t] = 1;
    }
    b->tex = PL_NEW(&b->A, bk_tex, c->ntextures + 1);
    for (t = 0; t < c->ntextures; t++) {
        const pl_texture *tx = &c->textures[t];
        uint8_t *data;
        size_t size;
        uint16_t *px;
        int w, h, k;
        char why[300];
        bk_tex *bt;
        if (!need[t] || !r) continue;
        if (!pl_result_fetch(r, tx->origin, tx->file, &data, &size, NULL, 0, why, sizeof why)) {
            if (err && errlen) snprintf(err, errlen, "texture '%s' (%s): %s", tx->name, tx->file, why);
            return 0;
        }
        k = plob_png_decode(data, size, tx->key, &w, &h, &px, why, sizeof why);
        pl_free(data);
        if (k != 0) {
            if (err && errlen) snprintf(err, errlen, "texture '%s' (%s): %s", tx->name, tx->file, why);
            return 0;
        }
        bt = &b->tex[b->ntex];
        bt->w = w;
        bt->h = h;
        bt->rgba = PL_NEW(&b->A, uint16_t, (size_t)w * (size_t)h * 4);
        memcpy(bt->rgba, px, sizeof(uint16_t) * (size_t)w * (size_t)h * 4);
        pl_free(px);
        if (tx->linear) {
            if (!b->lut_lin) {
                b->lut_lin = PL_NEW(&b->A, double, 65536);
                for (k = 0; k < 65536; k++) b->lut_lin[k] = k / 65535.0;
            }
            bt->lin = b->lut_lin;
        } else {
            if (!b->lut_srgb) {
                b->lut_srgb = PL_NEW(&b->A, double, 65536);
                for (k = 0; k < 65536; k++) b->lut_srgb[k] = bk_srgb_to_linear(k / 65535.0);
            }
            bt->lin = b->lut_srgb;
        }
        slot[t] = b->ntex++;
    }
    return 1;
}

/* Source triangles (faces ascending, triangulation order), their shading data, and the BVH. */
static int bk_prepare_source(plob_baker *b, const pl_ctx *c, pl_bake *bk, const int *slot, const int *mslot) {
    mesh *m = &bk->high;
    v3 *cn = PL_NEW(&b->A, v3, m->nc + 1);
    bk_tri *byid;
    double *tlo, *thi, *cen, lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0}, mabs = 0, ext, margin;
    int f, n = 0, k, first = 1;
    plob_tris rt; /* the source's vertex tangents: the frame of its materials' normal maps */
    int *cmap = PL_NEW(&b->A, int, m->nc + 1);
    corner_normals(m, &b->A, cn);
    pl_render_tris(m, &b->A, &rt, cmap);
    for (f = 0; f < m->nf; f++)
        if (m->fn[f] >= 3) n += m->fn[f] - 2;
    if (!n) return 0;
    b->ntris = n;
    b->shade = PL_NEW(&b->A, bk_shade, n);
    byid = PL_NEW(&b->A, bk_tri, n);
    n = 0;
    for (f = 0; f < m->nf; f++) {
        int *loc, nt, t;
        v3 color, emit;
        int tex;
        if (m->fn[f] < 3) continue;
        loc = PL_NEW(&b->A, int, 3 * m->fn[f]);
        nt = triangulate_face(m, f, loc, &b->A);
        bk_material(c, slot, m->fmat[f], &color, &emit, &tex);
        if (!(m->fflags[f] & FF_HAS_UV)) tex = -1;
        for (t = 0; t < nt; t++) {
            bk_shade *S = &b->shade[n];
            v3 p[3];
            bk_material_pbr(c, m->fmat[f], &S->rough, &S->metal, &S->cut);
            S->mf = (m->fflags[f] & FF_HAS_UV) ? mslot[m->fmat[f]] : -1;
            if (tex < 0) S->cut = 0;
            for (k = 0; k < 3; k++) {
                int ci = m->fc[f] + loc[3 * t + k];
                p[k] = m->co[m->cv[ci]];
                S->n[k] = cn[ci];
                S->t[k] = V3(rt.tangents[4 * cmap[ci]], rt.tangents[4 * cmap[ci] + 1], rt.tangents[4 * cmap[ci] + 2]);
                if (k == 0) S->tw = rt.tangents[4 * cmap[ci] + 3];
                S->uv[2 * k] = (m->fflags[f] & FF_HAS_UV) ? m->cuv[2 * ci] : 0;
                S->uv[2 * k + 1] = (m->fflags[f] & FF_HAS_UV) ? m->cuv[2 * ci + 1] : 0;
                {
                    const matdef *md = &c->matdefs[m->fmat[f]];
                    int l = md->anim == PLOB_ANIM_FRAMES ? md->frames[0].uv_layer : 0;
                    if (l > 0 && l < m->nuvl && (m->fuvl[f] >> l & 1)) { /* time 0 shows frame 0's UV layer */
                        S->uv[2 * k] = m->luv[l][2 * ci];
                        S->uv[2 * k + 1] = m->luv[l][2 * ci + 1];
                    }
                }
                if (m->fflags[f] & FF_HAS_UV) bk_uv_at0(&c->matdefs[m->fmat[f]], &S->uv[2 * k]);
                bk_corner_color(m, f, ci, S->vc[k]);
                S->has_vc = (m->fflags[f] & FF_HAS_COLOR) != 0;
                if (first) {
                    lo[0] = hi[0] = p[k].x;
                    lo[1] = hi[1] = p[k].y;
                    lo[2] = hi[2] = p[k].z;
                    first = 0;
                } else {
                    double q[3];
                    q[0] = p[k].x;
                    q[1] = p[k].y;
                    q[2] = p[k].z;
                    bk_grow(lo, hi, q, q);
                }
            }
            byid[n].p0 = p[0];
            byid[n].e1 = v3_sub(p[1], p[0]);
            byid[n].e2 = v3_sub(p[2], p[0]);
            byid[n].id = n;
            S->gn = v3_norm(v3_cross(byid[n].e1, byid[n].e2));
            S->tex = tex;
            S->color = color;
            S->emit = emit;
            bk_uv_scale(p[0], p[1], p[2], S->uv, &S->lu, &S->lv);
            n++;
        }
    }
    b->z0 = lo[2];
    ext = hi[0] - lo[0];
    if (hi[1] - lo[1] > ext) ext = hi[1] - lo[1];
    if (hi[2] - lo[2] > ext) ext = hi[2] - lo[2];
    b->bias = 1e-5 * (ext > 1 ? ext : 1);
    /* widen every triangle's box far beyond the rounding of the box and triangle tests */
    for (k = 0; k < 3; k++) {
        if (dm_abs(lo[k]) > mabs) mabs = dm_abs(lo[k]);
        if (dm_abs(hi[k]) > mabs) mabs = dm_abs(hi[k]);
    }
    margin = 1e-7 * (1 + mabs + ext);
    tlo = PL_NEW(&b->A, double, 3 * n);
    thi = PL_NEW(&b->A, double, 3 * n);
    cen = PL_NEW(&b->A, double, 3 * n);
    for (f = 0; f < n; f++) {
        v3 p[3];
        p[0] = byid[f].p0;
        p[1] = v3_add(byid[f].p0, byid[f].e1);
        p[2] = v3_add(byid[f].p0, byid[f].e2);
        for (k = 0; k < 3; k++) {
            double a = v3_comp(p[0], k), bb = v3_comp(p[1], k), cc = v3_comp(p[2], k);
            double l = dm_min(a, dm_min(bb, cc)), h = dm_max(a, dm_max(bb, cc));
            double e = margin + (h - l) * 1e-7;
            tlo[3 * f + k] = l - e;
            thi[3 * f + k] = h + e;
            cen[3 * f + k] = (l + h) * 0.5;
        }
    }
    bk_build_bvh(b, byid, tlo, thi, cen);
    return 1;
}

static int bk_cmp_entry(const void *ctx, int a, int b) {
    const bk_entry *e = (const bk_entry *)ctx;
    if (e[a].oj != e[b].oj) return e[a].oj < e[b].oj ? -1 : 1;
    if (e[a].oi != e[b].oi) return e[a].oi < e[b].oi ? -1 : 1;
    return 0;
}

/* Owner triangles, their raster entries in ownership order, and the per-row buckets. */
static int bk_prepare_owners(plob_baker *b, const pl_ctx *c, pl_bake *bk, const int *slot, char *err, size_t errlen) {
    mesh *m = &bk->low;
    v3 *cn = PL_NEW(&b->A, v3, m->nc + 1);
    int i, k, n = 0, nent = 0, cap = 0, total = 0, Ws = b->w * b->ss, Hs = b->h * b->ss;
    bk_entry *ent = NULL, *sorted;
    int *order, *fill;
    plob_tris rt; /* the render vertices: their tangents are the normal maps' frame */
    int *cmap = PL_NEW(&b->A, int, m->nc + 1);
    corner_normals(m, &b->A, cn);
    pl_render_tris(m, &b->A, &rt, cmap);
    for (i = 0; i < bk->nowners; i++)
        if (m->fn[bk->owners[i]] >= 3) n += m->fn[bk->owners[i]] - 2;
    b->low = PL_NEW(&b->A, bk_low, n + 1);
    n = 0;
    for (i = 0; i < bk->nowners; i++) {
        int f = bk->owners[i], nt, t, *loc;
        v3 color, emit;
        int tex;
        if (m->fn[f] < 3) continue;
        loc = PL_NEW(&b->A, int, 3 * m->fn[f]);
        nt = triangulate_face(m, f, loc, &b->A);
        bk_material(c, slot, m->fmat[f], &color, &emit, &tex);
        for (t = 0; t < nt; t++) {
            bk_low *L = &b->low[n];
            double d, du1, dv1, du2, dv2, umin, umax, vmin, vmax;
            v3 e1, e2;
            int oi, oj;
            for (k = 0; k < 3; k++) {
                int ci = m->fc[f] + loc[3 * t + k];
                L->p[k] = m->co[m->cv[ci]];
                L->n[k] = cn[ci];
                L->t[k] = V3(rt.tangents[4 * cmap[ci]], rt.tangents[4 * cmap[ci] + 1], rt.tangents[4 * cmap[ci] + 2]);
                if (k == 0) L->tw = rt.tangents[4 * cmap[ci] + 3];
                L->uv[2 * k] = m->cuv[2 * ci];
                L->uv[2 * k + 1] = m->cuv[2 * ci + 1];
                bk_corner_color(m, f, ci, L->vc[k]);
                L->has_vc = (m->fflags[f] & FF_HAS_COLOR) != 0;
                if (!(dm_abs(L->uv[2 * k]) <= BK_MAX_UV && dm_abs(L->uv[2 * k + 1]) <= BK_MAX_UV)) {
                    pl_free(ent);
                    if (err && errlen) snprintf(err, errlen, "owner face %d has UVs outside -65536..65536", f);
                    return 0;
                }
            }
            L->color = color;
            L->emit = emit;
            L->tex = tex;
            {
                int cut;
                double lu, lv;
                bk_material_pbr(c, m->fmat[f], &L->rough, &L->metal, &cut);
                bk_uv_scale(L->p[0], L->p[1], L->p[2], L->uv, &lu, &lv);
                L->foot = dm_max(lu / ((double)b->w * b->ss), lv / ((double)b->h * b->ss));
            }
            e1 = v3_sub(L->p[1], L->p[0]);
            e2 = v3_sub(L->p[2], L->p[0]);
            L->gn = v3_norm(v3_cross(e1, e2));
            if (v3_len2(L->gn) == 0) L->gn = mesh_face_normal(m, f);
            du1 = L->uv[2] - L->uv[0];
            dv1 = L->uv[3] - L->uv[1];
            du2 = L->uv[4] - L->uv[0];
            dv2 = L->uv[5] - L->uv[1];
            d = du1 * dv2 - dv1 * du2;
            n++;
            if (d == 0) continue; /* no area in UV space: owns nothing */
            L->orient = d > 0 ? 1 : -1;
            L->tu = v3_scale(v3_sub(v3_scale(e1, dv2), v3_scale(e2, dv1)), L->orient);
            L->tv = v3_scale(v3_sub(v3_scale(e2, du1), v3_scale(e1, du2)), L->orient);
            umin = dm_min(L->uv[0], dm_min(L->uv[2], L->uv[4]));
            umax = dm_max(L->uv[0], dm_max(L->uv[2], L->uv[4]));
            vmin = dm_min(L->uv[1], dm_min(L->uv[3], L->uv[5]));
            vmax = dm_max(L->uv[1], dm_max(L->uv[3], L->uv[5]));
            for (oj = (int)dm_floor(vmin); oj <= (int)dm_floor(vmax); oj++)
                for (oi = (int)dm_floor(umin); oi <= (int)dm_floor(umax); oi++) {
                    double x0 = dm_floor((umin - oi) * Ws - 0.5) - 1, x1 = dm_ceil((umax - oi) * Ws - 0.5) + 1;
                    double y0 = dm_floor((vmin - oj) * Hs - 0.5) - 1, y1 = dm_ceil((vmax - oj) * Hs - 0.5) + 1;
                    bk_entry *E;
                    if (x0 < 0) x0 = 0;
                    if (y0 < 0) y0 = 0;
                    if (x1 > Ws - 1) x1 = Ws - 1;
                    if (y1 > Hs - 1) y1 = Hs - 1;
                    if (x0 > x1 || y0 > y1) continue;
                    if (nent >= BK_MAX_ENTRIES) {
                        pl_free(ent);
                        if (err && errlen) snprintf(err, errlen, "the owner faces' UVs span too many texture repeats");
                        return 0;
                    }
                    PL_RESERVE(bk_entry, ent, cap, nent + 1);
                    E = &ent[nent++];
                    E->tri = n - 1;
                    E->oi = oi;
                    E->oj = oj;
                    E->x0 = (int)x0;
                    E->x1 = (int)x1;
                    E->y0 = (int)y0;
                    E->y1 = (int)y1;
                }
        }
    }
    b->nlow = n;
    /* ownership order: tile offset (j, then i), then owner triangle order */
    order = PL_NEW(&b->A, int, nent + 1);
    for (i = 0; i < nent; i++) order[i] = i;
    pl_sort_ints(&b->A, order, nent, bk_cmp_entry, ent);
    sorted = PL_NEW(&b->A, bk_entry, nent + 1);
    for (i = 0; i < nent; i++) sorted[i] = ent[order[i]];
    pl_free(ent);
    b->ent = sorted;
    b->nent = nent;
    /* texel row buckets (CSR), entries in ownership order within each; when they would be too
     * big, no buckets: every row scans all entries (same result, slower) */
    for (i = 0; i < nent && total <= BK_MAX_BUCKET; i++) total += sorted[i].y1 / b->ss - sorted[i].y0 / b->ss + 1;
    if (total <= BK_MAX_BUCKET) {
        b->row_off = PL_NEW(&b->A, int, b->h + 1);
        for (i = 0; i < nent; i++) {
            int y;
            for (y = sorted[i].y0 / b->ss; y <= sorted[i].y1 / b->ss; y++) b->row_off[y + 1]++;
        }
        for (i = 0; i < b->h; i++) b->row_off[i + 1] += b->row_off[i];
        b->row_ent = PL_NEW(&b->A, int, total + 1);
        fill = PL_NEW(&b->A, int, b->h + 1);
        for (i = 0; i < b->h; i++) fill[i] = b->row_off[i];
        for (i = 0; i < nent; i++) {
            int y;
            for (y = sorted[i].y0 / b->ss; y <= sorted[i].y1 / b->ss; y++) b->row_ent[fill[y]++] = i;
        }
    }
    /* sample centers */
    b->ucol = PL_NEW(&b->A, double, Ws);
    b->vrow = PL_NEW(&b->A, double, Hs);
    for (i = 0; i < Ws; i++) b->ucol[i] = (i + 0.5) / Ws;
    for (i = 0; i < Hs; i++) b->vrow[i] = (i + 0.5) / Hs;
    return 1;
}

plob_baker *plob_bake_begin(plob_result *r, int i, char *err, size_t errlen) {
    pl_ctx *c = pl_result_ctx(r);
    pl_bake *bk;
    plob_baker *b;
    int *slot, *mslot, k;
    double den;
    if (err && errlen) err[0] = 0;
    if (i < 0 || i >= c->nbakes) {
        if (err && errlen) snprintf(err, errlen, "no bake %d", i);
        return NULL;
    }
    bk = &c->bakes[i];
    b = (plob_baker *)pl_realloc(NULL, sizeof *b);
    memset(b, 0, sizeof *b);
    b->w = c->textures[bk->texture].w;
    b->h = c->textures[bk->texture].h;
    b->ss = bk->supersample;
    b->m = (bk->samples + b->ss * b->ss - 1) / (b->ss * b->ss);
    {
        static const char *const names[] = {"lit", "albedo", "ao", "normal", "roughness", "metallic", "emission", "opacity", "height"};
        b->map = BK_LIT;
        for (k = 0; k < (int)(sizeof names / sizeof names[0]); k++)
            if (!strcmp(bk->map, names[k])) b->map = k;
    }
    b->range[0] = bk->range[0];
    b->range[1] = bk->range[1];
    b->cage = bk->cage;
    b->reach = bk->reach;
    b->ao_dist = bk->ao_distance;
    b->floor = bk->floor;
    b->padding = bk->padding;
    b->seed = bk->seed;
    b->sun = bk->sun;
    b->sun_color = bk->sun_color;
    b->sky = bk->sky_color;
    b->ground = bk->ground_color;
    if (b->w < 1 || b->h < 1 || b->ss < 1 || b->m < 1) {
        bk_fail(b, err, errlen, "bake '%s' has no size or samples", c->textures[bk->texture].name);
        return NULL;
    }
    if (!(bk->sun_angle >= 0 && bk->sun_angle < 180)) {
        bk_fail(b, err, errlen, "%s: sunAngle must be 0 .. below 180 degrees", "bake");
        return NULL;
    }
    b->sun_k = dm_tand(bk->sun_angle / 2);
    bk_onb(b->sun, &b->sun_t, &b->sun_b);
    /* the floor's light: the share of its open-sky brightness that comes from the sun */
    den = dm_max(0, b->sun.z);
    for (k = 0; k < 3; k++) {
        double sc = v3_comp(b->sun_color, k) * den, sk = v3_comp(b->sky, k), d = sc + sk;
        v3_setcomp(&b->wsun, k, d > 0 ? sc / d : 0);
        v3_setcomp(&b->wsky, k, d > 0 ? sk / d : 1);
    }
    b->vdc = PL_NEW(&b->A, uint32_t, b->m);
    b->sob = PL_NEW(&b->A, uint32_t, b->m);
    for (k = 0; k < b->m; k++) {
        b->vdc[k] = bk_bitrev((uint32_t)k);
        b->sob[k] = bk_sobol2((uint32_t)k);
    }
    slot = PL_NEW(&b->A, int, c->ntextures + 1);
    if (!bk_load_textures(b, pl_result_has_host(r) ? r : NULL, c, bk, slot, err, errlen)) {
        bk_fail(b, NULL, 0, "", "");
        return NULL;
    }
    mslot = PL_NEW(&b->A, int, c->nmats + 1);
    if (!bk_load_materials(b, pl_result_has_host(r) ? r : NULL, c, bk, mslot, err, errlen)) {
        bk_fail(b, NULL, 0, "", "");
        return NULL;
    }
    if (!bk_prepare_source(b, c, bk, slot, mslot)) {
        bk_fail(b, err, errlen, "object '%s' has no faces to bake", c->objs[bk->source_obj].name);
        return NULL;
    }
    if (!bk_prepare_owners(b, c, bk, slot, err, errlen)) {
        bk_fail(b, NULL, 0, "", "");
        return NULL;
    }
    b->out = PL_NEW(&b->A, uint8_t, (size_t)b->w * (size_t)b->h * 4);
    return b;
}

/* ------------------------------------------------------------------ shading */

/* The surface a sample shades: the nearest front-facing source hit along the ray from the cage
 * inward; else the nearest point of a source triangle facing the same way within cage + reach;
 * else the low surface itself. */
static void bk_find_surface(const plob_baker *b, const bk_low *L, const double *w, double pu, double pv, v3 N, bk_surf *sf) {
    v3 P = bk_lerp3(L->p[0], L->p[1], L->p[2], w[0], w[1], w[2]);
    bk_ray ray;
    bk_hit hit;
    double lim = b->cage + b->reach;
    bk_ray_set(&ray, v3_add(P, v3_scale(N, b->cage)), v3_neg(N));
    if (bk_closest(b, &ray, lim, 1, &hit) || bk_nearest(b, P, N, lim * lim, &hit)) {
        const bk_tri *T = &b->tris[hit.k];
        const bk_shade *S = &b->shade[T->id];
        double w0 = 1 - hit.u - hit.v;
        sf->h = v3_add(v3_add(T->p0, v3_scale(T->e1, hit.u)), v3_scale(T->e2, hit.v));
        sf->g = S->gn;
        sf->s = v3_norm(bk_lerp3(S->n[0], S->n[1], S->n[2], w0, hit.u, hit.v));
        if (v3_len2(sf->s) == 0) sf->s = sf->g;
        double u = S->uv[0] * w0 + S->uv[2] * hit.u + S->uv[4] * hit.v;
        double v = S->uv[1] * w0 + S->uv[3] * hit.u + S->uv[5] * hit.v;
        sf->albedo = S->color;
        sf->rough = S->rough;
        sf->metal = S->metal;
        sf->opac = 1;
        sf->hmat = 0;
        if (S->tex >= 0) {
            sf->albedo = v3_mul(sf->albedo, bk_sample_tex(b, &b->tex[S->tex], u, v));
            if (S->cut) sf->opac = bk_sample_alpha(&b->tex[S->tex], u, v);
        }
        sf->emit = S->emit;
        if (S->mf >= 0) bk_mat_surface(b, S, w0, hit.u, hit.v, u, v, L->foot, sf);
        if (S->has_vc) sf->albedo = v3_mul(sf->albedo, bk_vcolor(&S->vc[0][0], w0, hit.u, hit.v, &sf->opac)); /* corner colors multiply */
    } else {
        sf->h = P;
        sf->g = L->gn;
        sf->s = N;
        sf->albedo = L->color;
        if (L->tex >= 0) sf->albedo = v3_mul(sf->albedo, bk_sample_tex(b, &b->tex[L->tex], pu, pv));
        sf->emit = L->emit;
        sf->rough = L->rough;
        sf->metal = L->metal;
        sf->opac = 1;
        sf->hmat = 0;
        if (L->has_vc) sf->albedo = v3_mul(sf->albedo, bk_vcolor(&L->vc[0][0], w[0], w[1], w[2], &sf->opac)); /* corner colors multiply */
    }
}

/* Sky (above the horizon) or ground (below) light from direction d. */
static v3 bk_env(const plob_baker *b, v3 d) { return d.z > 0 ? b->sky : b->ground; }

/* Light leaving a source hit toward the sample: its sun light and one sky/ground ray. */
static v3 bk_bounce(const plob_baker *b, const bk_hit *hit, v3 Lr, double x1, double x2) {
    const bk_tri *T = &b->tris[hit->k];
    const bk_shade *S = &b->shade[T->id];
    double w0 = 1 - hit->u - hit->v, ns;
    v3 h = v3_add(v3_add(T->p0, v3_scale(T->e1, hit->u)), v3_scale(T->e2, hit->v));
    v3 g = S->gn, s = v3_norm(bk_lerp3(S->n[0], S->n[1], S->n[2], w0, hit->u, hit->v)), o, light = V3(0, 0, 0), d2, t, bt, albedo;
    double ft;
    if (v3_len2(s) == 0) s = g;
    o = v3_add(h, v3_scale(g, b->bias));
    ns = v3_dot(s, Lr);
    if (ns > 0 && v3_dot(g, Lr) > 0 && !bk_floor_hit(b, o, Lr, &ft) && bk_visible(b, o, Lr, BK_FAR))
        light = v3_scale(b->sun_color, ns);
    bk_onb(s, &t, &bt);
    d2 = bk_cosine(s, t, bt, x1, x2);
    if (v3_dot(d2, g) > 0 && bk_visible(b, o, d2, BK_FAR)) light = v3_add(light, bk_env(b, d2));
    albedo = S->color;
    {
        double u = S->uv[0] * w0 + S->uv[2] * hit->u + S->uv[4] * hit->v;
        double v = S->uv[1] * w0 + S->uv[3] * hit->u + S->uv[5] * hit->v;
        v3 emit = S->emit;
        if (S->tex >= 0) albedo = v3_mul(albedo, bk_sample_tex(b, &b->tex[S->tex], u, v));
        if (S->mf >= 0) { /* a material file, unfiltered (level 0): bounced light is averaged anyway */
            const bk_mfile *M = &b->mf[S->mf];
            double x[3];
            if (M->ch[PLOB_CH_BASECOLOR].nlev) {
                bk_chan_sample(&M->ch[PLOB_CH_BASECOLOR], u, v, 0, x);
                albedo = M->ch[PLOB_CH_BASECOLOR].nc == 1 ? V3(x[0], x[0], x[0]) : V3(x[0], x[1], x[2]);
            }
            if (M->ch[PLOB_CH_EMISSION].nlev) {
                bk_chan_sample(&M->ch[PLOB_CH_EMISSION], u, v, 0, x);
                emit = M->ch[PLOB_CH_EMISSION].nc == 1 ? V3(x[0], x[0], x[0]) : V3(x[0], x[1], x[2]);
            }
        }
        if (S->has_vc) {
            double a = 1;
            albedo = v3_mul(albedo, bk_vcolor(&S->vc[0][0], w0, hit->u, hit->v, &a));
        }
        return v3_add(v3_mul(albedo, light), emit);
    }
}

/* Light leaving the floor at the point a ray from o along d reaches at distance tf. */
static v3 bk_floor_light(const plob_baker *b, v3 o, v3 d, double tf, v3 Lr, double x1, double x2) {
    v3 f = V3(o.x + d.x * tf, o.y + d.y * tf, b->z0 + b->bias), up = V3(0, 0, 1), t, bt, d3;
    double vs = Lr.z > 0 && bk_visible(b, f, Lr, BK_FAR) ? 1 : 0, vk;
    bk_onb(up, &t, &bt);
    d3 = bk_cosine(up, t, bt, x1, x2);
    vk = bk_visible(b, f, d3, BK_FAR) ? 1 : 0;
    return v3_mul(b->ground, v3_add(v3_scale(b->wsun, vs), v3_scale(b->wsky, vk)));
}

static double bk_ao(const plob_baker *b, const bk_surf *sf, const uint32_t *sh) {
    v3 o = v3_add(sf->h, v3_scale(sf->g, b->bias)), t, bt;
    int r, open = 0;
    bk_onb(sf->s, &t, &bt);
    for (r = 0; r < b->m; r++) {
        double x1, x2, tf;
        v3 d;
        bk_point(b, r, sh[2], sh[3], &x1, &x2);
        d = bk_cosine(sf->s, t, bt, x1, x2);
        if (!(v3_dot(d, sf->g) > 0)) continue;
        if (bk_floor_hit(b, o, d, &tf) && tf <= b->ao_dist) continue;
        if (bk_visible(b, o, d, b->ao_dist)) open++;
    }
    return (double)open / b->m;
}

static v3 bk_lit(const plob_baker *b, const bk_surf *sf, const uint32_t *sh) {
    v3 o = v3_add(sf->h, v3_scale(sf->g, b->bias)), t, bt, sun = V3(0, 0, 0), sky = V3(0, 0, 0), e;
    int r;
    bk_onb(sf->s, &t, &bt);
    for (r = 0; r < b->m; r++) {
        double x1, x2, ns, tf;
        v3 Lr, d;
        bk_ray ray;
        bk_hit hit;
        int fh, sh_hit;
        /* sun */
        bk_point(b, r, sh[0], sh[1], &x1, &x2);
        Lr = bk_sun_dir(b, x1, x2);
        ns = v3_dot(sf->s, Lr);
        if (ns > 0 && v3_dot(sf->g, Lr) > 0 && !bk_floor_hit(b, o, Lr, &tf) && bk_visible(b, o, Lr, BK_FAR))
            sun = v3_add(sun, v3_scale(b->sun_color, ns));
        /* sky, ground, floor and one bounce */
        bk_point(b, r, sh[2], sh[3], &x1, &x2);
        d = bk_cosine(sf->s, t, bt, x1, x2);
        if (!(v3_dot(d, sf->g) > 0)) continue;
        bk_point(b, r, sh[4], sh[5], &x1, &x2);
        bk_ray_set(&ray, o, d);
        sh_hit = bk_closest(b, &ray, BK_FAR, 0, &hit);
        fh = bk_floor_hit(b, o, d, &tf);
        if (sh_hit && (!fh || hit.t <= tf)) {
            if (hit.det > 0) sky = v3_add(sky, bk_bounce(b, &hit, Lr, x1, x2));
        } else if (fh) {
            sky = v3_add(sky, bk_floor_light(b, o, d, tf, Lr, x1, x2));
        } else {
            sky = v3_add(sky, bk_env(b, d));
        }
    }
    e = v3_add(sun, sky);
    e = V3(e.x / b->m, e.y / b->m, e.z / b->m);
    return v3_add(v3_mul(sf->albedo, e), sf->emit);
}

/* The source normal in the frame of the interpolated vertex tangents (spec/output.md), as a
 * shader rebuilds it: x along +u, y up the image (-v), z along the low normal. */
static v3 bk_tangent_normal(const bk_low *L, const double *w, v3 N, v3 s) {
    v3 Ti = bk_lerp3(L->t[0], L->t[1], L->t[2], w[0], w[1], w[2]);
    v3 T = v3_norm(v3_sub(Ti, v3_scale(N, v3_dot(N, Ti)))), B, tt, bb;
    if (v3_len2(T) == 0) {
        bk_onb(N, &tt, &bb);
        T = tt;
    }
    B = v3_scale(v3_cross(N, T), L->tw);
    return V3(v3_dot(s, T), v3_dot(s, B), v3_dot(s, N));
}

/* Per-sample digital shifts: SplitMix64 seeded from the bake seed and the sample's key. */
static void bk_shifts(const plob_baker *b, int x, int y, int q, uint32_t *sh) {
    dm_rng r;
    int k;
    dm_rng_seed(&r, (uint64_t)x | (uint64_t)y << 16 | (uint64_t)q << 32);
    dm_rng_seed(&r, b->seed ^ dm_rng_next(&r));
    for (k = 0; k < 6; k++) sh[k] = (uint32_t)(dm_rng_next(&r) >> 32);
}

static int bk_lin8(double x) {
    if (!(x > 0)) return 0;
    if (x >= 1) return 255;
    return (int)dm_floor(x * 255 + 0.5);
}

/* The lit map's highlight shoulder: linear up to 0.8, then rolls off smoothly toward 1 (same
 * slope at the knee), so sunlit bright surfaces keep their shading instead of clipping. */
static double bk_shoulder(double x) {
    double t;
    if (!(x > 0.8)) return x;
    t = (x - 0.8) / 0.2;
    return 0.8 + 0.2 * (t / (1 + t));
}

static int bk_srgb8(double x) {
    if (!(x > 0)) return 0;
    if (x >= 1) return 255;
    return bk_lin8(x <= 0.0031308 ? x * 12.92 : 1.055 * dm_pow(x, 1 / 2.4) - 0.055);
}

void plob_bake_rows(plob_baker *b, int y0, int y1) {
    int Ws = b->w * b->ss, ss = b->ss, y, x, k;
    int *own;
    if (y0 < 0) y0 = 0;
    if (y1 > b->h) y1 = b->h;
    if (y0 >= y1) return;
    own = (int *)pl_realloc(NULL, sizeof(int) * (size_t)Ws * (size_t)ss);
    for (y = y0; y < y1; y++) {
        /* ownership of this row's samples: entries in ownership order, first containing wins */
        for (k = 0; k < Ws * ss; k++) own[k] = -1;
        for (k = b->row_off ? b->row_off[y] : 0; k < (b->row_off ? b->row_off[y + 1] : b->nent); k++) {
            int ei = b->row_ent ? b->row_ent[k] : k;
            const bk_entry *E = &b->ent[ei];
            const bk_low *L = &b->low[E->tri];
            int Y = E->y0 > y * ss ? E->y0 : y * ss, Ye = E->y1 < y * ss + ss - 1 ? E->y1 : y * ss + ss - 1, X;
            for (; Y <= Ye; Y++) {
                double pv = b->vrow[Y] + E->oj;
                int *row = own + (size_t)(Y - y * ss) * (size_t)Ws;
                for (X = E->x0; X <= E->x1; X++)
                    if (row[X] < 0 && bk_inside(L, b->ucol[X] + E->oi, pv, NULL)) row[X] = ei;
            }
        }
        for (x = 0; x < b->w; x++) {
            uint8_t *px = b->out + 4 * ((size_t)y * (size_t)b->w + (size_t)x);
            v3 acc = V3(0, 0, 0);
            int cnt = 0, sx, sy;
            for (sy = 0; sy < ss; sy++)
                for (sx = 0; sx < ss; sx++) {
                    int X = x * ss + sx, Y = y * ss + sy, e = own[(size_t)sy * (size_t)Ws + (size_t)X];
                    const bk_entry *E;
                    const bk_low *L;
                    double w[3] = {0, 0, 0}, pu, pv; /* bk_inside fills w: the sample's owner contains it */
                    uint32_t sh[6];
                    v3 N, val;
                    bk_surf sf;
                    if (e < 0) continue;
                    E = &b->ent[e];
                    L = &b->low[E->tri];
                    pu = b->ucol[X] + E->oi;
                    pv = b->vrow[Y] + E->oj;
                    bk_inside(L, pu, pv, w);
                    N = v3_norm(bk_lerp3(L->n[0], L->n[1], L->n[2], w[0], w[1], w[2]));
                    if (v3_len2(N) == 0) N = L->gn;
                    bk_find_surface(b, L, w, pu, pv, N, &sf);
                    bk_shifts(b, x, y, sy * ss + sx, sh);
                    if (b->map == BK_ALBEDO) val = sf.albedo;
                    else if (b->map == BK_NORMAL) val = bk_tangent_normal(L, w, N, sf.s);
                    else if (b->map == BK_AO) {
                        double a = bk_ao(b, &sf, sh);
                        val = V3(a, a, a);
                    } else if (b->map == BK_ROUGHNESS) val = V3(sf.rough, sf.rough, sf.rough);
                    else if (b->map == BK_METALLIC) val = V3(sf.metal, sf.metal, sf.metal);
                    else if (b->map == BK_OPACITY) val = V3(sf.opac, sf.opac, sf.opac);
                    else if (b->map == BK_EMISSION) val = sf.emit;
                    else if (b->map == BK_HEIGHT) { /* the source's offset along the low normal, plus its material's height */
                        double hh = v3_dot(v3_sub(sf.h, bk_lerp3(L->p[0], L->p[1], L->p[2], w[0], w[1], w[2])), N) + sf.hmat;
                        val = V3(hh, hh, hh);
                    } else val = bk_lit(b, &sf, sh);
                    acc = v3_add(acc, val);
                    cnt++;
                }
            if (!cnt) {
                px[0] = px[1] = px[2] = px[3] = 0;
                continue;
            }
            if (b->map == BK_NORMAL) {
                v3 n = v3_norm(acc);
                if (v3_len2(n) == 0) n = V3(0, 0, 1);
                px[0] = (uint8_t)bk_lin8(n.x * 0.5 + 0.5);
                px[1] = (uint8_t)bk_lin8(n.y * 0.5 + 0.5);
                px[2] = (uint8_t)bk_lin8(n.z * 0.5 + 0.5);
            } else {
                v3 a = V3(acc.x / cnt, acc.y / cnt, acc.z / cnt);
                if (b->map == BK_AO || b->map == BK_ROUGHNESS || b->map == BK_METALLIC || b->map == BK_OPACITY) {
                    px[0] = px[1] = px[2] = (uint8_t)bk_lin8(a.x);
                } else if (b->map == BK_HEIGHT) {
                    px[0] = px[1] = px[2] = (uint8_t)bk_lin8((a.x - b->range[0]) / (b->range[1] - b->range[0]));
                } else {
                    if (b->map == BK_LIT) a = V3(bk_shoulder(a.x), bk_shoulder(a.y), bk_shoulder(a.z));
                    px[0] = (uint8_t)bk_srgb8(a.x);
                    px[1] = (uint8_t)bk_srgb8(a.y);
                    px[2] = (uint8_t)bk_srgb8(a.z);
                }
            }
            px[3] = 255;
        }
    }
    pl_free(own);
}

/* ------------------------------------------------------------------ padding and output */

void plob_bake_end(plob_baker *b, uint8_t *rgba_out) {
    int w = b->w, h = b->h, it, x, y;
    uint8_t *filled = (uint8_t *)pl_realloc(NULL, (size_t)w * (size_t)h);
    static const int nb[8][2] = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};
    for (it = 0; it < b->padding; it++) {
        int changed = 0;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) filled[(size_t)y * w + x] = b->out[4 * ((size_t)y * w + x) + 3] != 0;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                uint8_t *px = b->out + 4 * ((size_t)y * w + x);
                unsigned sum[3] = {0, 0, 0}, n = 0;
                int k;
                if (filled[(size_t)y * w + x]) continue;
                for (k = 0; k < 8; k++) {
                    int nx = bk_wrap(x + nb[k][0], w), ny = bk_wrap(y + nb[k][1], h);
                    const uint8_t *q = b->out + 4 * ((size_t)ny * w + nx);
                    if (!filled[(size_t)ny * w + nx]) continue;
                    sum[0] += q[0];
                    sum[1] += q[1];
                    sum[2] += q[2];
                    n++;
                }
                if (!n) continue;
                px[0] = (uint8_t)((sum[0] + n / 2) / n);
                px[1] = (uint8_t)((sum[1] + n / 2) / n);
                px[2] = (uint8_t)((sum[2] + n / 2) / n);
                px[3] = 255;
                changed = 1;
            }
        if (!changed) break;
    }
    pl_free(filled);
    if (rgba_out) memcpy(rgba_out, b->out, (size_t)w * (size_t)h * 4);
    pl_arena_free(&b->A);
    pl_free(b);
}

int plob_bake(plob_result *r, int i, uint8_t *rgba_out, char *err, size_t errlen) {
    plob_baker *b = plob_bake_begin(r, i, err, errlen);
    if (!b) return 1;
    plob_bake_rows(b, 0, b->h);
    plob_bake_end(b, rgba_out);
    return 0;
}
